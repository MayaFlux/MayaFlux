#include "MayaFlux/Kinesis/ColorSpace.hpp"

#ifdef MAYAFLUX_ARCH_X64
#include <immintrin.h>
#endif

#ifdef MAYAFLUX_ARCH_ARM64
#include <arm_neon.h>
#endif

namespace MayaFlux::Kinesis {

namespace {

constexpr uint32_t kSegments = 4096;
constexpr float kInv255 = 1.0F / 255.0F;
constexpr float kInv65535 = 1.0F / 65535.0F;
constexpr float kLinearThreshold = 0.04045F;
constexpr float kInvLinearSlope = 1.0F / 12.92F;

struct TransferTables {
    std::array<float, 256> u8 {};
    std::vector<float> u16;
    std::vector<float> segments;
};

float eotf(float encoded)
{
    return srgb_to_linear(glm::vec3 { encoded }).x;
}

const TransferTables& tables()
{
    static const TransferTables built = [] {
        TransferTables t;
        for (uint32_t i = 0; i < 256; ++i) {
            t.u8[i] = eotf(static_cast<float>(i) * kInv255);
        }
        t.u16.resize(65536);
        for (uint32_t i = 0; i < 65536; ++i) {
            t.u16[i] = eotf(static_cast<float>(i) * kInv65535);
        }
        t.segments.resize(kSegments + 1);
        for (uint32_t i = 0; i <= kSegments; ++i) {
            t.segments[i] = eotf(static_cast<float>(i) / static_cast<float>(kSegments));
        }
        return t;
    }();
    return built;
}

bool has_alpha(uint32_t channels)
{
    return channels == 2 || channels == 4;
}

bool is_alpha(size_t element, uint32_t channels)
{
    return has_alpha(channels) && (element % channels) == channels - 1;
}

float decode_float(float x, const float* segments)
{
    if (x <= kLinearThreshold) {
        return x * kInvLinearSlope;
    }
    if (!(x <= 1.0F)) {
        return std::pow((x + 0.055F) / 1.055F, 2.4F);
    }
    const float t = x * static_cast<float>(kSegments);
    auto index = static_cast<uint32_t>(t);
    index = std::min(index, kSegments - 1);
    const float frac = t - static_cast<float>(index);
    return segments[index] + frac * (segments[index + 1] - segments[index]);
}

#ifdef MAYAFLUX_ARCH_X64

__m256i alpha_lane_mask(uint32_t channels)
{
    alignas(32) std::array<int32_t, 8> lanes {};
    for (size_t j = 0; j < lanes.size(); ++j) {
        lanes[j] = is_alpha(j, channels) ? -1 : 0;
    }
    return _mm256_load_si256(reinterpret_cast<const __m256i*>(lanes.data()));
}

void decode_u8_avx2(const uint8_t* src, float* dst, size_t count, uint32_t channels)
{
    const float* lut = tables().u8.data();
    const __m256i alpha = alpha_lane_mask(channels);
    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m128i bytes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + i));
        const __m256i index = _mm256_cvtepu8_epi32(bytes);
        const __m256 encoded = _mm256_i32gather_ps(lut, index, 4);
        const __m256 scaled = _mm256_mul_ps(_mm256_cvtepi32_ps(index), _mm256_set1_ps(kInv255));
        const __m256 out = _mm256_blendv_ps(encoded, scaled, _mm256_castsi256_ps(alpha));
        _mm256_storeu_ps(dst + i, out);
    }
    for (; i < count; ++i) {
        dst[i] = is_alpha(i, channels)
            ? static_cast<float>(src[i]) * kInv255
            : lut[src[i]];
    }
}

void decode_u16_avx2(const uint16_t* src, float* dst, size_t count, uint32_t channels)
{
    const float* lut = tables().u16.data();
    const __m256i alpha = alpha_lane_mask(channels);
    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m128i words = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        const __m256i index = _mm256_cvtepu16_epi32(words);
        const __m256 encoded = _mm256_i32gather_ps(lut, index, 4);
        const __m256 scaled = _mm256_mul_ps(_mm256_cvtepi32_ps(index), _mm256_set1_ps(kInv65535));
        const __m256 out = _mm256_blendv_ps(encoded, scaled, _mm256_castsi256_ps(alpha));
        _mm256_storeu_ps(dst + i, out);
    }
    for (; i < count; ++i) {
        dst[i] = is_alpha(i, channels)
            ? static_cast<float>(src[i]) * kInv65535
            : lut[src[i]];
    }
}

void decode_f32_avx2(const float* src, float* dst, size_t count, uint32_t channels)
{
    const float* segments = tables().segments.data();
    const __m256i alpha = alpha_lane_mask(channels);
    const __m256 zero = _mm256_setzero_ps();
    const __m256 one = _mm256_set1_ps(1.0F);
    const __m256 threshold = _mm256_set1_ps(kLinearThreshold);
    const __m256i last_segment = _mm256_set1_epi32(static_cast<int32_t>(kSegments - 1));
    const __m256 inv_slope = _mm256_set1_ps(kInvLinearSlope);

    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256 x = _mm256_loadu_ps(src + i);
        const __m256 in_range = _mm256_cmp_ps(x, one, _CMP_LE_OQ);
        if (_mm256_movemask_ps(in_range) != 0xFF) {
            for (size_t j = i; j < i + 8; ++j) {
                dst[j] = is_alpha(j, channels) ? src[j] : decode_float(src[j], segments);
            }
            continue;
        }

        const __m256 clamped = _mm256_min_ps(_mm256_max_ps(x, zero), one);
        const __m256 t = _mm256_mul_ps(clamped, _mm256_set1_ps(static_cast<float>(kSegments)));
        const __m256i index = _mm256_min_epi32(_mm256_cvttps_epi32(t), last_segment);
        const __m256 frac = _mm256_sub_ps(t, _mm256_cvtepi32_ps(index));
        const __m256 lo = _mm256_i32gather_ps(segments, index, 4);
        const __m256 hi = _mm256_i32gather_ps(segments + 1, index, 4);
        const __m256 curve = _mm256_fmadd_ps(frac, _mm256_sub_ps(hi, lo), lo);

        const __m256 linear = _mm256_mul_ps(x, inv_slope);
        const __m256 in_linear = _mm256_cmp_ps(x, threshold, _CMP_LE_OQ);
        __m256 out = _mm256_blendv_ps(curve, linear, in_linear);
        out = _mm256_blendv_ps(out, x, _mm256_castsi256_ps(alpha));
        _mm256_storeu_ps(dst + i, out);
    }
    for (; i < count; ++i) {
        dst[i] = is_alpha(i, channels) ? src[i] : decode_float(src[i], segments);
    }
}

#endif

#ifdef MAYAFLUX_ARCH_ARM64

// NEON has no gather, so table lookups are scalar loads; the arithmetic,
// alpha selection and the segment interpolation are vectorised.
uint32x4_t alpha_lane_mask_neon(size_t first, uint32_t channels)
{
    alignas(16) std::array<uint32_t, 4> lanes {};
    for (size_t j = 0; j < lanes.size(); ++j) {
        lanes[j] = is_alpha(first + j, channels) ? 0xFFFFFFFFU : 0U;
    }
    return vld1q_u32(lanes.data());
}

void decode_u8_neon(const uint8_t* src, float* dst, size_t count, uint32_t channels)
{
    const float* lut = tables().u8.data();
    const float32x4_t scale = vdupq_n_f32(kInv255);
    size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        uint32_t packed = 0;
        for (size_t j = 0; j < 4; ++j) {
            packed |= static_cast<uint32_t>(src[i + j]) << (8U * j);
        }
        const uint8x8_t bytes = vcreate_u8(static_cast<uint64_t>(packed));
        const uint32x4_t wide = vmovl_u16(vget_low_u16(vmovl_u8(bytes)));
        const float32x4_t scaled = vmulq_f32(vcvtq_f32_u32(wide), scale);

        alignas(16) std::array<float, 4> encoded {};
        for (size_t j = 0; j < 4; ++j) {
            encoded[j] = lut[src[i + j]];
        }
        const float32x4_t lookup = vld1q_f32(encoded.data());
        vst1q_f32(dst + i, vbslq_f32(alpha_lane_mask_neon(i, channels), scaled, lookup));
    }
    for (; i < count; ++i) {
        dst[i] = is_alpha(i, channels)
            ? static_cast<float>(src[i]) * kInv255
            : lut[src[i]];
    }
}

void decode_u16_neon(const uint16_t* src, float* dst, size_t count, uint32_t channels)
{
    const float* lut = tables().u16.data();
    const float32x4_t scale = vdupq_n_f32(kInv65535);
    size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        const uint32x4_t wide = vmovl_u16(vld1_u16(src + i));
        const float32x4_t scaled = vmulq_f32(vcvtq_f32_u32(wide), scale);

        alignas(16) std::array<float, 4> encoded {};
        for (size_t j = 0; j < 4; ++j) {
            encoded[j] = lut[src[i + j]];
        }
        const float32x4_t lookup = vld1q_f32(encoded.data());
        vst1q_f32(dst + i, vbslq_f32(alpha_lane_mask_neon(i, channels), scaled, lookup));
    }
    for (; i < count; ++i) {
        dst[i] = is_alpha(i, channels)
            ? static_cast<float>(src[i]) * kInv65535
            : lut[src[i]];
    }
}

void decode_f32_neon(const float* src, float* dst, size_t count, uint32_t channels)
{
    const float* segments = tables().segments.data();
    const float32x4_t zero = vdupq_n_f32(0.F);
    const float32x4_t one = vdupq_n_f32(1.F);
    const float32x4_t threshold = vdupq_n_f32(kLinearThreshold);
    const float32x4_t inv_slope = vdupq_n_f32(kInvLinearSlope);
    const float32x4_t segment_scale = vdupq_n_f32(static_cast<float>(kSegments));
    const int32x4_t last_segment = vdupq_n_s32(static_cast<int32_t>(kSegments - 1));

    size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        const float32x4_t x = vld1q_f32(src + i);
        const uint32x4_t alpha = alpha_lane_mask_neon(i, channels);
        const uint32x4_t in_range = vcleq_f32(x, one);
        if (vminvq_u32(vorrq_u32(in_range, alpha)) != 0xFFFFFFFFU) {
            for (size_t j = i; j < i + 4; ++j) {
                dst[j] = is_alpha(j, channels) ? src[j] : decode_float(src[j], segments);
            }
            continue;
        }

        const float32x4_t clamped = vminq_f32(vmaxq_f32(x, zero), one);
        const float32x4_t t = vmulq_f32(clamped, segment_scale);
        const int32x4_t index = vminq_s32(vcvtq_s32_f32(t), last_segment);
        const float32x4_t frac = vsubq_f32(t, vcvtq_f32_s32(index));

        alignas(16) std::array<int32_t, 4> idx {};
        vst1q_s32(idx.data(), index);
        alignas(16) std::array<float, 4> lo {};
        alignas(16) std::array<float, 4> hi {};
        for (size_t j = 0; j < 4; ++j) {
            lo[j] = segments[idx[j]];
            hi[j] = segments[idx[j] + 1];
        }
        const float32x4_t low = vld1q_f32(lo.data());
        const float32x4_t high = vld1q_f32(hi.data());
        const float32x4_t curve = vfmaq_f32(low, frac, vsubq_f32(high, low));

        const float32x4_t linear = vmulq_f32(x, inv_slope);
        float32x4_t out = vbslq_f32(vcleq_f32(x, threshold), linear, curve);
        out = vbslq_f32(alpha, x, out);
        vst1q_f32(dst + i, out);
    }
    for (; i < count; ++i) {
        dst[i] = is_alpha(i, channels) ? src[i] : decode_float(src[i], segments);
    }
}

#endif

void decode_u8_scalar(const uint8_t* src, float* dst, size_t count, uint32_t channels)
{
    const float* lut = tables().u8.data();
    for (size_t i = 0; i < count; ++i) {
        dst[i] = is_alpha(i, channels)
            ? static_cast<float>(src[i]) * kInv255
            : lut[src[i]];
    }
}

void decode_u16_scalar(const uint16_t* src, float* dst, size_t count, uint32_t channels)
{
    const float* lut = tables().u16.data();
    for (size_t i = 0; i < count; ++i) {
        dst[i] = is_alpha(i, channels)
            ? static_cast<float>(src[i]) * kInv65535
            : lut[src[i]];
    }
}

void decode_f32_scalar(const float* src, float* dst, size_t count, uint32_t channels)
{
    const float* segments = tables().segments.data();
    for (size_t i = 0; i < count; ++i) {
        dst[i] = is_alpha(i, channels) ? src[i] : decode_float(src[i], segments);
    }
}

} // namespace

void srgb_decode_u8(std::span<const uint8_t> source, std::span<float> linear, uint32_t channels)
{
    const size_t count = std::min(source.size(), linear.size());
    if (channels == 0 || channels > 4) {
        return;
    }
#if defined(MAYAFLUX_ARCH_X64)
    decode_u8_avx2(source.data(), linear.data(), count, channels);
#elif defined(MAYAFLUX_ARCH_ARM64)
    decode_u8_neon(source.data(), linear.data(), count, channels);
#else
    decode_u8_scalar(source.data(), linear.data(), count, channels);
#endif
}

void srgb_decode_u16(std::span<const uint16_t> source, std::span<float> linear, uint32_t channels)
{
    const size_t count = std::min(source.size(), linear.size());
    if (channels == 0 || channels > 4) {
        return;
    }
#if defined(MAYAFLUX_ARCH_X64)
    decode_u16_avx2(source.data(), linear.data(), count, channels);
#elif defined(MAYAFLUX_ARCH_ARM64)
    decode_u16_neon(source.data(), linear.data(), count, channels);
#else
    decode_u16_scalar(source.data(), linear.data(), count, channels);
#endif
}

void srgb_decode_f32(std::span<const float> source, std::span<float> linear, uint32_t channels)
{
    const size_t count = std::min(source.size(), linear.size());
    if (channels == 0 || channels > 4) {
        return;
    }
#if defined(MAYAFLUX_ARCH_X64)
    decode_f32_avx2(source.data(), linear.data(), count, channels);
#elif defined(MAYAFLUX_ARCH_ARM64)
    decode_f32_neon(source.data(), linear.data(), count, channels);
#else
    decode_f32_scalar(source.data(), linear.data(), count, channels);
#endif
}

} // namespace MayaFlux::Kinesis
