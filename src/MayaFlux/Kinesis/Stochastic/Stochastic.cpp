#include "Stochastic.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <random>

#ifdef MAYAFLUX_ARCH_X64
#include <immintrin.h>
#endif
#ifdef MAYAFLUX_ARCH_ARM64
#include <arm_neon.h>
#endif

namespace MayaFlux::Kinesis::Stochastic {

namespace {

    constexpr uint64_t k_one_bits = 0x3FF0000000000000ULL;
    constexpr uint32_t k_layers = 256;

    uint64_t splitmix(uint64_t& state) noexcept
    {
        uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    constexpr uint64_t rotl(uint64_t x, int k) noexcept
    {
        return (x << k) | (x >> (64 - k));
    }

    double to_unit(uint64_t bits) noexcept
    {
        return std::bit_cast<double>((bits >> 12) | k_one_bits) - 1.0;
    }

    /** One xoshiro256++ step of a single stream. */
    uint64_t next(std::array<uint64_t, 4>& s) noexcept
    {
        const uint64_t result = rotl(s[0] + s[3], 23) + s[0];
        const uint64_t t = s[1] << 17;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = rotl(s[3], 45);
        return result;
    }

    /** Four xoshiro256++ streams stepped together, word k of lane j at w[k * 4 + j]; their values in [0, 1) in lane order. */
    void step_lanes(uint64_t* w, double* out) noexcept
    {
#if defined(MAYAFLUX_ARCH_X64)
        __m256i s0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w));
        __m256i s1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w + 4));
        __m256i s2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w + 8));
        __m256i s3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w + 12));
        const __m256i sum = _mm256_add_epi64(s0, s3);
        const __m256i result = _mm256_add_epi64(_mm256_or_si256(_mm256_slli_epi64(sum, 23), _mm256_srli_epi64(sum, 41)), s0);
        const __m256i t = _mm256_slli_epi64(s1, 17);
        s2 = _mm256_xor_si256(s2, s0);
        s3 = _mm256_xor_si256(s3, s1);
        s1 = _mm256_xor_si256(s1, s2);
        s0 = _mm256_xor_si256(s0, s3);
        s2 = _mm256_xor_si256(s2, t);
        s3 = _mm256_or_si256(_mm256_slli_epi64(s3, 45), _mm256_srli_epi64(s3, 19));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(w), s0);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(w + 4), s1);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(w + 8), s2);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(w + 12), s3);
        const __m256i bits = _mm256_or_si256(_mm256_srli_epi64(result, 12), _mm256_set1_epi64x(static_cast<int64_t>(k_one_bits)));
        _mm256_storeu_pd(out, _mm256_sub_pd(_mm256_castsi256_pd(bits), _mm256_set1_pd(1.0)));
#elif defined(MAYAFLUX_ARCH_ARM64)
        for (int h = 0; h < 4; h += 2) {
            uint64x2_t s0 = vld1q_u64(w + h);
            uint64x2_t s1 = vld1q_u64(w + 4 + h);
            uint64x2_t s2 = vld1q_u64(w + 8 + h);
            uint64x2_t s3 = vld1q_u64(w + 12 + h);
            const uint64x2_t sum = vaddq_u64(s0, s3);
            const uint64x2_t result = vaddq_u64(vorrq_u64(vshlq_n_u64(sum, 23), vshrq_n_u64(sum, 41)), s0);
            const uint64x2_t t = vshlq_n_u64(s1, 17);
            s2 = veorq_u64(s2, s0);
            s3 = veorq_u64(s3, s1);
            s1 = veorq_u64(s1, s2);
            s0 = veorq_u64(s0, s3);
            s2 = veorq_u64(s2, t);
            s3 = vorrq_u64(vshlq_n_u64(s3, 45), vshrq_n_u64(s3, 19));
            vst1q_u64(w + h, s0);
            vst1q_u64(w + 4 + h, s1);
            vst1q_u64(w + 8 + h, s2);
            vst1q_u64(w + 12 + h, s3);
            const uint64x2_t bits = vorrq_u64(vshrq_n_u64(result, 12), vdupq_n_u64(k_one_bits));
            vst1q_f64(out + h, vsubq_f64(vreinterpretq_f64_u64(bits), vdupq_n_f64(1.0)));
        }
#else
        for (int lane = 0; lane < 4; ++lane) {
            std::array<uint64_t, 4> s { w[lane], w[4 + lane], w[8 + lane], w[12 + lane] };
            out[lane] = to_unit(next(s));
            for (int k = 0; k < 4; ++k) {
                w[k * 4 + lane] = s[static_cast<size_t>(k)];
            }
        }
#endif
    }

    /**
     * Layer edges and densities of a 256 layer ziggurat (Marsaglia and Tsang, 2000): x[0] is the base strip's
     * width, x[1] = r, x[256] = 0.
     */
    struct Ziggurat {
        std::array<double, k_layers + 1> x {};
        std::array<double, k_layers + 1> f {};
        double r { 0.0 };
    };

    const Ziggurat& normal_table()
    {
        static const Ziggurat table = [] {
            Ziggurat z;
            z.r = 3.6541528853610088;
            constexpr double v = 0.00492867323399;
            const auto density = [](double x) { return std::exp(-0.5 * x * x); };
            z.x[0] = v / density(z.r);
            z.x[1] = z.r;
            for (uint32_t i = 1; i < k_layers - 1; ++i) {
                z.x[i + 1] = std::sqrt(-2.0 * std::log(v / z.x[i] + density(z.x[i])));
            }
            z.x[k_layers] = 0.0;
            for (uint32_t i = 0; i <= k_layers; ++i) {
                z.f[i] = density(z.x[i]);
            }
            return z;
        }();
        return table;
    }

    const Ziggurat& exponential_table()
    {
        static const Ziggurat table = [] {
            Ziggurat z;
            z.r = 7.69711747013104972;
            constexpr double v = 0.0039496598225815571993;
            const auto density = [](double x) { return std::exp(-x); };
            z.x[0] = v / density(z.r);
            z.x[1] = z.r;
            for (uint32_t i = 1; i < k_layers - 1; ++i) {
                z.x[i + 1] = -std::log(v / z.x[i] + density(z.x[i]));
            }
            z.x[k_layers] = 0.0;
            for (uint32_t i = 0; i <= k_layers; ++i) {
                z.f[i] = density(z.x[i]);
            }
            return z;
        }();
        return table;
    }

    size_t layer_of(double unit) noexcept
    {
        return static_cast<size_t>(unit * static_cast<double>(k_layers));
    }

    double reflected(double value, double low, double high) noexcept
    {
        if (!(high > low)) {
            return low;
        }
        for (int guard = 0; guard < 8 && (value < low || value > high); ++guard) {
            value = value > high ? 2.0 * high - value : 2.0 * low - value;
        }
        return std::clamp(value, low, high);
    }

    double fade(double t) noexcept
    {
        return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    }

    uint64_t lattice_hash(int64_t x, int64_t y, int64_t z, uint64_t seed) noexcept
    {
        uint64_t h = seed ^ (static_cast<uint64_t>(x) * 0x9E3779B97F4A7C15ULL);
        h ^= static_cast<uint64_t>(y) * 0xC2B2AE3D27D4EB4FULL;
        h ^= static_cast<uint64_t>(z) * 0x165667B19E3779F9ULL;
        return splitmix(h);
    }

    double gradient(uint64_t hash, double x, double y, double z) noexcept
    {
        const auto h = static_cast<uint32_t>(hash & 15U);
        const double u = h < 8 ? x : y;
        const double v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
        return ((h & 1U) == 0 ? u : -u) + ((h & 2U) == 0 ? v : -v);
    }

    /** Improved gradient noise (Perlin, 2002) at a point, its lattice hashed under the seed, about -1 to 1. */
    double gradient_noise(double x, double y, double z, uint64_t seed) noexcept
    {
        const double fx = std::floor(x);
        const double fy = std::floor(y);
        const double fz = std::floor(z);
        const auto ix = static_cast<int64_t>(fx);
        const auto iy = static_cast<int64_t>(fy);
        const auto iz = static_cast<int64_t>(fz);
        const double dx = x - fx;
        const double dy = y - fy;
        const double dz = z - fz;
        const double u = fade(dx);
        const double v = fade(dy);
        const double w = fade(dz);
        const auto corner = [&](int64_t a, int64_t b, int64_t c) {
            return gradient(lattice_hash(ix + a, iy + b, iz + c, seed), dx - static_cast<double>(a), dy - static_cast<double>(b),
                dz - static_cast<double>(c));
        };
        const auto lerp = [](double a, double b, double t) { return a + t * (b - a); };
        return lerp(
            lerp(lerp(corner(0, 0, 0), corner(1, 0, 0), u), lerp(corner(0, 1, 0), corner(1, 1, 0), u), v),
            lerp(lerp(corner(0, 0, 1), corner(1, 0, 1), u), lerp(corner(0, 1, 1), corner(1, 1, 1), u), v),
            w);
    }

    double fractal(double x, double y, double z, uint64_t seed, const StochasticSettings& s) noexcept
    {
        double sum = 0.0;
        double weight = 0.0;
        double amplitude = 1.0;
        double frequency = 1.0;
        for (uint32_t o = 0; o < std::max(s.octaves, 1U); ++o) {
            sum += amplitude * gradient_noise(x * frequency, y * frequency, z * frequency, seed + o);
            weight += amplitude;
            amplitude *= s.persistence;
            frequency *= s.lacunarity;
        }
        return weight > 0.0 ? std::clamp(sum / weight, -1.0, 1.0) : 0.0;
    }

    double mapped(double signed_unit, double min, double max) noexcept
    {
        return std::fma(0.5 * (signed_unit + 1.0), max - min, min);
    }

    void validate_range(double min, double max)
    {
        if (min > max) {
            error<std::invalid_argument>(Journal::Component::Kinesis, Journal::Context::Runtime, std::source_location::current(),
                "Stochastic: min must be at most max, given {} and {}", min, max);
        }
    }

    uint64_t entropy()
    {
        std::random_device device;
        return (static_cast<uint64_t>(device()) << 32) ^ static_cast<uint64_t>(device());
    }

    bool is_process(Algorithm algorithm) noexcept
    {
        return algorithm == Algorithm::PERLIN || algorithm == Algorithm::GENDY || algorithm == Algorithm::BROWNIAN
            || algorithm == Algorithm::PINK || algorithm == Algorithm::BLUE;
    }

}

Stochastic::Stochastic(Algorithm algorithm)
    : Stochastic(algorithm, entropy())
{
}

Stochastic::Stochastic(Algorithm algorithm, uint64_t seed)
    : m_algorithm(algorithm)
{
    this->seed(seed);
}

void Stochastic::seed(uint64_t seed)
{
    m_seed = seed;
    uint64_t mix = seed;
    for (uint32_t lane = 0; lane < 4; ++lane) {
        for (uint32_t k = 0; k < 4; ++k) {
            m_lanes.words[k * 4 + lane] = splitmix(mix);
        }
    }
    for (auto& word : m_slow) {
        word = splitmix(mix);
    }
    m_ready_count = 0;
    reset_state();
}

void Stochastic::set_algorithm(Algorithm algorithm)
{
    if (m_algorithm != algorithm) {
        m_algorithm = algorithm;
        reset_state();
    }
}

void Stochastic::set_settings(const StochasticSettings& settings)
{
    const auto refuse = [](std::string_view why) {
        error<std::invalid_argument>(Journal::Component::Kinesis, Journal::Context::Runtime, std::source_location::current(),
            "Stochastic: {}", why);
    };
    if (!(settings.spread > 0.0)) {
        refuse("spread must be above 0");
    }
    if (settings.rows < 1 || settings.rows > 32) {
        refuse("rows must be from 1 to 32");
    }
    if (settings.breakpoints < 2 || settings.shortest < 1 || settings.longest < settings.shortest) {
        refuse("GENDY needs at least 2 breakpoints and 1 <= shortest <= longest");
    }
    if (!(settings.mean >= 0.0) || !(settings.step >= 0.0) || !(settings.amplitude_step >= 0.0) || !(settings.duration_step >= 0.0)) {
        refuse("mean and steps must be 0 or above");
    }
    const bool reshaped = settings.rows != m_settings.rows || settings.breakpoints != m_settings.breakpoints
        || settings.shortest != m_settings.shortest || settings.longest != m_settings.longest;
    m_settings = settings;
    if (reshaped) {
        reset_state();
    }
}

void Stochastic::reset_state()
{
    m_process = Process {};
}

void Stochastic::refill()
{
    step_lanes(m_lanes.words.data(), m_ready.data());
    m_ready_count = 4;
}

double Stochastic::unit()
{
    if (m_ready_count == 0) {
        refill();
    }
    return m_ready[4 - m_ready_count--];
}

double Stochastic::slow_unit()
{
    return to_unit(next(m_slow));
}

size_t Stochastic::index(size_t count)
{
    if (count == 0) {
        return 0;
    }
    return std::min(count - 1, static_cast<size_t>(unit() * static_cast<double>(count)));
}

double Stochastic::normal_rest(double u, size_t layer, double x)
{
    const Ziggurat& z = normal_table();
    for (;;) {
        if (layer == 0) {
            double a = 0.0;
            double b = 0.0;
            do {
                a = -std::log(1.0 - slow_unit()) / z.r;
                b = -std::log(1.0 - slow_unit());
            } while (b + b < a * a);
            return u < 0.0 ? -(z.r + a) : z.r + a;
        }
        if (z.f[layer + 1] + slow_unit() * (z.f[layer] - z.f[layer + 1]) < std::exp(-0.5 * x * x)) {
            return x;
        }
        u = 2.0 * slow_unit() - 1.0;
        layer = layer_of(slow_unit());
        x = u * z.x[layer];
        if (std::abs(x) < z.x[layer + 1]) {
            return x;
        }
    }
}

double Stochastic::exponential_rest(size_t layer, double x)
{
    const Ziggurat& z = exponential_table();
    for (;;) {
        if (layer == 0) {
            return z.r - std::log(1.0 - slow_unit());
        }
        if (z.f[layer + 1] + slow_unit() * (z.f[layer] - z.f[layer + 1]) < std::exp(-x)) {
            return x;
        }
        layer = layer_of(slow_unit());
        x = slow_unit() * z.x[layer];
        if (x < z.x[layer + 1]) {
            return x;
        }
    }
}

double Stochastic::draw_normal()
{
    const Ziggurat& z = normal_table();
    const double u = 2.0 * unit() - 1.0;
    const size_t layer = layer_of(unit());
    const double x = u * z.x[layer];
    return std::abs(x) < z.x[layer + 1] ? x : normal_rest(u, layer, x);
}

double Stochastic::draw_exponential()
{
    const Ziggurat& z = exponential_table();
    const double u = unit();
    const size_t layer = layer_of(unit());
    const double x = u * z.x[layer];
    return x < z.x[layer + 1] ? x : exponential_rest(layer, x);
}

double Stochastic::slow_normal()
{
    const Ziggurat& z = normal_table();
    const double u = 2.0 * slow_unit() - 1.0;
    const size_t layer = layer_of(slow_unit());
    const double x = u * z.x[layer];
    return std::abs(x) < z.x[layer + 1] ? x : normal_rest(u, layer, x);
}

double Stochastic::slow_exponential()
{
    const Ziggurat& z = exponential_table();
    const double u = slow_unit();
    const size_t layer = layer_of(slow_unit());
    const double x = u * z.x[layer];
    return x < z.x[layer + 1] ? x : exponential_rest(layer, x);
}

double Stochastic::draw_poisson(double mean)
{
    if (!(mean > 0.0)) {
        return 0.0;
    }
    if (mean < 30.0) {
        const double floor = std::exp(-mean);
        double product = 1.0;
        double count = -1.0;
        do {
            product *= unit();
            count += 1.0;
        } while (product > floor);
        return count;
    }
    const double root = std::sqrt(mean);
    const double log_mean = std::log(mean);
    const double b = 0.931 + 2.53 * root;
    const double a = -0.059 + 0.02483 * b;
    const double inverse_alpha = 1.1239 + 1.1328 / (b - 3.4);
    const double ratio = 0.9277 - 3.6224 / (b - 2.0);
    for (;;) {
        const double u = unit() - 0.5;
        const double v = unit();
        const double us = 0.5 - std::abs(u);
        const double k = std::floor((2.0 * a / us + b) * u + mean + 0.43);
        if (us >= 0.07 && v <= ratio) {
            return k;
        }
        if (k < 0.0 || (us < 0.013 && v > us)) {
            continue;
        }
        if (std::log(v) + std::log(inverse_alpha) - std::log(a / (us * us) + b) <= -mean + k * log_mean - std::lgamma(k + 1.0)) {
            return k;
        }
    }
}

double Stochastic::pink(double min, double max)
{
    auto& p = m_process;
    const uint32_t rows = m_settings.rows;
    if (!p.started) {
        p.rows_sum = 0.0;
        for (uint32_t r = 0; r < rows; ++r) {
            p.rows[r] = 2.0 * unit() - 1.0;
            p.rows_sum += p.rows[r];
        }
        p.started = true;
    }
    ++p.count;
    const auto row = static_cast<uint32_t>(std::countr_zero(p.count));
    if (row < rows) {
        p.rows_sum -= p.rows[row];
        p.rows[row] = 2.0 * unit() - 1.0;
        p.rows_sum += p.rows[row];
    }
    const double value = (p.rows_sum + 2.0 * unit() - 1.0) / static_cast<double>(rows + 1);
    if (m_algorithm == Algorithm::PINK) {
        return mapped(value, min, max);
    }
    const double rise = 0.5 * (value - p.previous);
    p.previous = value;
    return mapped(rise, min, max);
}

double Stochastic::gendy(double min, double max)
{
    auto& p = m_process;
    const auto& s = m_settings;
    const auto n = static_cast<size_t>(s.breakpoints);
    const auto shortest = static_cast<double>(s.shortest);
    const auto longest = static_cast<double>(s.longest);
    if (!p.started) {
        p.amplitudes.resize(n);
        p.durations.resize(n);
        for (size_t k = 0; k < n; ++k) {
            p.amplitudes[k] = 2.0 * unit() - 1.0;
            p.durations[k] = shortest + unit() * (longest - shortest);
        }
        p.segment = 0;
        p.elapsed = 0.0;
        p.started = true;
    }
    const double from = p.amplitudes[p.segment];
    const double to = p.amplitudes[(p.segment + 1) % n];
    const double length = std::max(p.durations[p.segment], 1.0);
    const double value = from + (to - from) * (p.elapsed / length);

    p.elapsed += 1.0;
    if (p.elapsed >= length) {
        p.elapsed -= length;
        const size_t passed = p.segment;
        p.amplitudes[passed] = reflected(p.amplitudes[passed] + (2.0 * unit() - 1.0) * s.amplitude_step, -1.0, 1.0);
        p.durations[passed] = reflected(p.durations[passed] + (2.0 * unit() - 1.0) * s.duration_step * (longest - shortest), shortest, longest);
        p.segment = (p.segment + 1) % n;
    }
    return mapped(value, min, max);
}

double Stochastic::draw_process(double min, double max)
{
    auto& p = m_process;
    switch (m_algorithm) {
    case Algorithm::BROWNIAN: {
        if (!p.started) {
            p.value = 0.5 * (min + max);
            p.started = true;
        }
        p.value = reflected(p.value + (2.0 * unit() - 1.0) * m_settings.step * (max - min), min, max);
        return p.value;
    }
    case Algorithm::PINK:
    case Algorithm::BLUE:
        return pink(min, max);
    case Algorithm::GENDY:
        return gendy(min, max);
    case Algorithm::PERLIN:
    default: {
        const double value = fractal(p.phase, 0.5, 0.5, m_seed, m_settings);
        p.phase += m_settings.rate;
        return mapped(value, min, max);
    }
    }
}

double Stochastic::operator()(double min, double max)
{
    validate_range(min, max);
    const double range = max - min;
    switch (m_algorithm) {
    case Algorithm::UNIFORM:
        return std::fma(unit(), range, min);
    case Algorithm::NORMAL: {
        const double mean = 0.5 * (min + max);
        const double deviation = range / m_settings.spread;
        double y = std::fma(draw_normal(), deviation, mean);
        while (range > 0.0 && (y < min || y > max)) {
            y = std::fma(slow_normal(), deviation, mean);
        }
        return range > 0.0 ? y : min;
    }
    case Algorithm::EXPONENTIAL: {
        const double scale = range / m_settings.spread;
        double y = std::fma(draw_exponential(), scale, min);
        while (range > 0.0 && y > max) {
            y = std::fma(slow_exponential(), scale, min);
        }
        return range > 0.0 ? y : min;
    }
    case Algorithm::POISSON: {
        const double mean = m_settings.mean > 0.0 ? m_settings.mean : 0.5 * range;
        double y = min + draw_poisson(mean);
        for (int guard = 0; y > max && guard < 1024; ++guard) {
            y = min + draw_poisson(mean);
        }
        return std::min(y, max);
    }
    default:
        return draw_process(min, max);
    }
}

void Stochastic::fill_units(std::span<double> out, double min, double max)
{
    const double range = max - min;
    size_t i = 0;
    while (i < out.size() && m_ready_count > 0) {
        out[i++] = std::fma(unit(), range, min);
    }
    for (; i + 4 <= out.size(); i += 4) {
        step_lanes(m_lanes.words.data(), out.data() + i);
#if defined(MAYAFLUX_ARCH_X64)
        const __m256d u = _mm256_loadu_pd(out.data() + i);
        _mm256_storeu_pd(out.data() + i, _mm256_fmadd_pd(u, _mm256_set1_pd(range), _mm256_set1_pd(min)));
#elif defined(MAYAFLUX_ARCH_ARM64)
        for (size_t h = 0; h < 4; h += 2) {
            const float64x2_t u = vld1q_f64(out.data() + i + h);
            vst1q_f64(out.data() + i + h, vfmaq_f64(vdupq_n_f64(min), u, vdupq_n_f64(range)));
        }
#else
        for (size_t k = 0; k < 4; ++k) {
            out[i + k] = std::fma(out[i + k], range, min);
        }
#endif
    }
    for (; i < out.size(); ++i) {
        out[i] = std::fma(unit(), range, min);
    }
}

void Stochastic::fill_ziggurat(std::span<double> out, double min, double max, bool normal)
{
    const double range = max - min;
    if (!(range > 0.0)) {
        std::ranges::fill(out, min);
        return;
    }
#if defined(MAYAFLUX_ARCH_X64)
    const Ziggurat& z = normal ? normal_table() : exponential_table();
    const double offset = normal ? 0.5 * (min + max) : min;
    const double scale = range / m_settings.spread;
    const __m256d offset4 = _mm256_set1_pd(offset);
    const __m256d scale4 = _mm256_set1_pd(scale);
    const __m256d low4 = _mm256_set1_pd(min);
    const __m256d high4 = _mm256_set1_pd(max);
    const __m256d sign = _mm256_set1_pd(-0.0);
    alignas(32) std::array<double, 8> units {};
    alignas(32) std::array<double, 4> us {};
    alignas(32) std::array<double, 4> xs {};
    alignas(32) std::array<int32_t, 4> layers {};

    size_t i = 0;
    for (; i + 4 <= out.size(); i += 4) {
        if (m_ready_count == 0) {
            step_lanes(m_lanes.words.data(), units.data());
            step_lanes(m_lanes.words.data(), units.data() + 4);
        } else {
            for (double& u : units) {
                u = unit();
            }
        }
        const __m256d a = _mm256_load_pd(units.data());
        const __m256d b = _mm256_load_pd(units.data() + 4);
        __m256d u = _mm256_permute4x64_pd(_mm256_unpacklo_pd(a, b), 0xD8);
        const __m256d picks = _mm256_permute4x64_pd(_mm256_unpackhi_pd(a, b), 0xD8);
        if (normal) {
            u = _mm256_sub_pd(_mm256_add_pd(u, u), _mm256_set1_pd(1.0));
        }
        const __m128i layer = _mm256_cvttpd_epi32(_mm256_mul_pd(picks, _mm256_set1_pd(static_cast<double>(k_layers))));
        const __m256d edge = _mm256_i32gather_pd(z.x.data(), layer, 8);
        const __m256d inner = _mm256_i32gather_pd(z.x.data() + 1, layer, 8);
        const __m256d x = _mm256_mul_pd(u, edge);
        const __m256d magnitude = normal ? _mm256_andnot_pd(sign, x) : x;
        const __m256d fast = _mm256_cmp_pd(magnitude, inner, _CMP_LT_OQ);
        const __m256d y = _mm256_fmadd_pd(x, scale4, offset4);
        const __m256d inside = _mm256_and_pd(_mm256_cmp_pd(y, low4, _CMP_GE_OQ), _mm256_cmp_pd(y, high4, _CMP_LE_OQ));
        const int accepted = _mm256_movemask_pd(_mm256_and_pd(fast, inside));
        _mm256_storeu_pd(out.data() + i, y);
        if (accepted == 0xF) {
            continue;
        }
        _mm256_store_pd(us.data(), u);
        _mm256_store_pd(xs.data(), x);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(layers.data()), layer);
        const int quick = _mm256_movemask_pd(fast);
        for (int k = 0; k < 4; ++k) {
            if ((accepted >> k) & 1) {
                continue;
            }
            const auto lane = static_cast<size_t>(k);
            double variate = xs[lane];
            if (((quick >> k) & 1) == 0) {
                const auto layer_k = static_cast<size_t>(layers[lane]);
                variate = normal ? normal_rest(us[lane], layer_k, xs[lane]) : exponential_rest(layer_k, xs[lane]);
            }
            double value = std::fma(variate, scale, offset);
            while (value < min || value > max) {
                value = std::fma(normal ? slow_normal() : slow_exponential(), scale, offset);
            }
            out[i + lane] = value;
        }
    }
    for (; i < out.size(); ++i) {
        out[i] = (*this)(min, max);
    }
#else
    for (double& value : out) {
        value = (*this)(min, max);
    }
#endif
}

void Stochastic::fill(std::span<double> out, double min, double max)
{
    validate_range(min, max);
    switch (m_algorithm) {
    case Algorithm::UNIFORM:
        fill_units(out, min, max);
        return;
    case Algorithm::NORMAL:
        fill_ziggurat(out, min, max, true);
        return;
    case Algorithm::EXPONENTIAL:
        fill_ziggurat(out, min, max, false);
        return;
    default:
        for (double& value : out) {
            value = (*this)(min, max);
        }
        return;
    }
}

std::vector<double> Stochastic::batch(double min, double max, size_t count)
{
    std::vector<double> out(count);
    fill(out, min, max);
    return out;
}

double Stochastic::at(double x, double y, double z) const
{
    return fractal(x, y, z, m_seed, m_settings);
}

}
