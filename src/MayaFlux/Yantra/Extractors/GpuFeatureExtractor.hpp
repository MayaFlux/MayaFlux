#pragma once

#include <bit>

#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"
#include "MayaFlux/Yantra/Executors/Audio/WindowPasses.hpp"
#include "FeatureExtractor.hpp"

/**
 * @file GpuFeatureExtractor.hpp
 * @brief The Vulkan candidate for every ExtractionMethod.
 */

namespace MayaFlux::Yantra {

/**
 * @class GpuFeatureExtractor
 * @brief FeatureExtractor with its window values measured on the GPU, in doubles on word pairs.
 *
 * The values agree with the CPU ones to rounding, so a window that sits on a
 * threshold can fall on the other side of it. ONSET_DATA normalises its flux,
 * so a signal with no change at all picks positions out of rounding noise, and
 * those differ. Positions are picked and samples copied by the same code, on
 * the host; PEAK_DATA, ZERO_CROSSING_DATA and OVERLAPPING_WINDOWS measure
 * nothing and run there entirely.
 *
 * HIGH_SPECTRAL_DATA needs a window, cut to the channel length, that is a power
 * of two from 2 to 2048, and ONSET_DATA the same of its FFT window.
 * validate_input declines anything else, so a grammar then takes the CPU
 * candidate. fitness grows with the channel length and is zero while no device
 * is up.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = std::vector<std::vector<double>>>
class GpuFeatureExtractor : public FeatureExtractor<InputType, OutputType> {
public:
    using base_type = FeatureExtractor<InputType, OutputType>;
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;

    static constexpr Target target = targets::vulkan;

    /** @brief Channel length at which this candidate scores the same as the CPU extractor. */
    static constexpr size_t fitness_scale = 4096;

    explicit GpuFeatureExtractor(FeatureExtractorConfig config = {})
        : base_type(std::move(config))
    {
        m_measures.rms = [this](std::span<const double> data, size_t, uint32_t hop, uint32_t window) {
            auto values = m_passes.reduce(data, window, hop,
                Portal::Graphics::KernelOp::Sum, Portal::Graphics::ReductionMap::Square);
            for (double& value : values) {
                value = std::sqrt(value / static_cast<double>(window));
            }
            return values;
        };
        m_measures.mean = [this](std::span<const double> data, size_t, uint32_t hop, uint32_t window) {
            auto values = m_passes.reduce(data, window, hop,
                Portal::Graphics::KernelOp::Sum, Portal::Graphics::ReductionMap::Identity);
            for (double& value : values) {
                value /= static_cast<double>(window);
            }
            return values;
        };
        m_measures.spectral_energy = [this](std::span<const double> data, size_t, uint32_t hop, uint32_t window) {
            std::vector<double> weights(static_cast<size_t>(window) / 2 + 1, 2.0);
            weights.front() = 1.0;
            weights.back() = 1.0;
            auto values = m_passes.power_sums(data, window, hop, weights);
            for (double& value : values) {
                value /= static_cast<double>(window);
            }
            return values;
        };
        m_measures.onsets = [this](std::span<const double> data, uint32_t window, uint32_t hop, double threshold) {
            return Kinesis::Discrete::onset_peaks(m_passes.spectral_flux(data, window, hop), hop, threshold);
        };
    }

    GpuFeatureExtractor(const GpuFeatureExtractor&) = delete;
    GpuFeatureExtractor& operator=(const GpuFeatureExtractor&) = delete;
    GpuFeatureExtractor(GpuFeatureExtractor&&) = delete;
    GpuFeatureExtractor& operator=(GpuFeatureExtractor&&) = delete;
    ~GpuFeatureExtractor() override = default;

    [[nodiscard]] std::string get_name() const override
    {
        return "GpuFeatureExtractor";
    }

    /** @brief Longest channel over fitness_scale, or zero while no device is up. */
    static float fitness(const input_type& input)
    {
        if (!Portal::Graphics::get_shader_foundry().is_initialized()) {
            return 0.0F;
        }
        size_t longest = 0;
        for (const size_t length : channel_lengths(input)) {
            longest = std::max(longest, length);
        }
        return static_cast<float>(longest) / static_cast<float>(fitness_scale);
    }

    /** @brief False for settings the device cannot run on this input. */
    bool validate_input(const input_type& input) const override
    {
        const auto& cfg = this->template config<FeatureExtractorConfig>();
        const auto lengths = channel_lengths(input);
        return std::ranges::all_of(lengths, [&](size_t length) { return runs_on_device(cfg, length); })
            && base_type::validate_input(input);
    }

    /** @brief Whether the device runs these settings on a channel of this length. */
    [[nodiscard]] static bool runs_on_device(const FeatureExtractorConfig& config, size_t samples)
    {
        const auto transformable = [](size_t window) {
            return window >= 2 && window <= WindowPasses::max_points && std::has_single_bit(window);
        };
        switch (static_cast<ExtractionMethod>(config.method)) {
        case ExtractionMethod::HIGH_SPECTRAL_DATA:
            return samples == 0 || transformable(std::min<size_t>(config.window_size, samples));
        case ExtractionMethod::ONSET_DATA:
        case ExtractionMethod::ONSET_PIECES:
            return transformable(config.onset_fft_window_size);
        default:
            return true;
        }
    }

protected:
    [[nodiscard]] const ExtractionMeasures& measures() override
    {
        return m_measures;
    }

private:
    WindowPasses m_passes;
    ExtractionMeasures m_measures;

    static std::vector<size_t> channel_lengths(const input_type& input)
    {
        std::vector<size_t> out;
        const auto measure = [&out](const std::vector<Kakshya::DataVariant>& channels) {
            for (const auto& channel : channels) {
                out.push_back(std::visit([](const auto& values) { return values.size(); }, channel));
            }
        };
        if constexpr (std::is_same_v<InputType, std::vector<Kakshya::DataVariant>>) {
            measure(input.data);
        } else if constexpr (std::is_same_v<InputType, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
            if (input.data) {
                measure(input.data->get_data());
            }
        }
        return out;
    }
};

/// Standard device feature extractor
using StandardGpuFeatureExtractor = GpuFeatureExtractor<std::vector<Kakshya::DataVariant>, std::vector<std::vector<double>>>;

/// Container device feature extractor
using ContainerGpuFeatureExtractor = GpuFeatureExtractor<std::shared_ptr<Kakshya::SignalSourceContainer>, std::vector<std::vector<double>>>;

/// Regions out, measured on the device
using GroupGpuFeatureExtractor = GpuFeatureExtractor<std::vector<Kakshya::DataVariant>, Kakshya::RegionGroup>;

/// Regions out of a container, measured on the device
using ContainerGroupGpuFeatureExtractor = GpuFeatureExtractor<std::shared_ptr<Kakshya::SignalSourceContainer>, Kakshya::RegionGroup>;

/// Segments of a container, measured on the device
using ContainerSegmentGpuFeatureExtractor = GpuFeatureExtractor<std::shared_ptr<Kakshya::SignalSourceContainer>, std::vector<Kakshya::RegionSegment>>;

} // namespace MayaFlux::Yantra
