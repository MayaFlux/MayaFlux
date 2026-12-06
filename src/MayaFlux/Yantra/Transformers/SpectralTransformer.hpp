#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Region/Region.hpp"
#include "MayaFlux/Kinesis/Discrete/Spectral.hpp"
#include "Transformer.hpp"

namespace MayaFlux::Yantra {

namespace D = MayaFlux::Kinesis::Discrete;

/**
 * @enum SpectralOperation
 * @brief Frequency-domain operations applied by SpectralTransformer
 */
enum class SpectralOperation : uint8_t {
    FREQUENCY_SHIFT, ///< Every component moved by the same number of Hz
    PITCH_SHIFT, ///< Phase-vocoder pitch shift, duration preserved
    SPECTRAL_FILTER, ///< Hard bandpass filter
    HARMONIC_ENHANCE, ///< Linear spectral tilt
    SPECTRAL_GATE, ///< Hard magnitude gate
    INVERT, ///< Every bin conjugated
    TIME_STRETCH, ///< Phase-vocoder time stretch, pitch preserved
    SELECTION_GAIN, ///< One gain inside a span of samples and a band, another outside
};

/**
 * @struct SpectralTransformerConfig
 * @brief Settings of SpectralTransformer, stored whole in the operation's facets.
 */
struct SpectralTransformerConfig : TransformerConfig {
    /** Spectral operation to apply. */
    Reflect::EnumByte<SpectralOperation> operation { SpectralOperation::FREQUENCY_SHIFT };
    /** FREQUENCY_SHIFT: shift applied to every component, in Hz. */
    double shift_hz { 0.0 };
    /** PITCH_SHIFT: frequency ratio, 2.0 is one octave up. */
    double pitch_ratio { 1.0 };
    /** TIME_STRETCH: output length over input length, above 1 is slower. */
    double stretch_factor { 1.0 };
    /** SPECTRAL_FILTER: lower edge of the passband, in Hz. SELECTION_GAIN: lower edge of the selection. */
    double low_freq { 20.0 };
    /** SPECTRAL_FILTER: upper edge of the passband, in Hz. SELECTION_GAIN: upper edge of the selection. */
    double high_freq { 20000.0 };
    /** HARMONIC_ENHANCE: gain at Nyquist relative to DC. */
    double enhancement_factor { 2.0 };
    /** SPECTRAL_GATE: magnitude threshold in dB. */
    double threshold { -40.0 };
    /** SELECTION_GAIN: first sample of the selection, from the one given by a region. */
    double selection_first { 0.0 };
    /** SELECTION_GAIN: last sample of the selection. */
    double selection_end { 0.0 };
    /** SELECTION_GAIN: gain inside the selection, between low_freq and high_freq. 0 is a hole. */
    double inside_gain { 0.0 };
    /** SELECTION_GAIN: gain outside it. 0 keeps only the selection. */
    double outside_gain { 1.0 };
    /** SELECTION_GAIN: width in samples of the fall outside the time edges. */
    double feather_samples { 0.0 };
    /** SELECTION_GAIN: width in Hz of the fall outside the frequency edges. */
    double feather_hz { 0.0 };
    /** Sample rate of the input, in Hz, used to map bins to frequencies. */
    double sample_rate { 48000.0 };
    /** STFT window length in samples. */
    uint32_t window_size { 1024 };
    /** STFT hop length in samples. */
    uint32_t hop_size { 512 };
};

MF_DESCRIBE(SpectralTransformerConfig)

/**
 * @brief The settings with their selection set to a spectral Region.
 *
 * The region's samples become selection_first and selection_end, and its bins
 * become low_freq and high_freq through the settings' window_size and
 * sample_rate. The operation is set to SELECTION_GAIN; gains and feathers keep
 * what they were.
 *
 * @param config Settings to start from.
 * @param region A region of two coordinates, as Region::spectral_span makes.
 * @throws std::invalid_argument When the region has fewer than two coordinates.
 */
[[nodiscard]] inline SpectralTransformerConfig with_selection(SpectralTransformerConfig config, const Kakshya::Region& region)
{
    if (region.start_coordinates.size() < 2 || region.end_coordinates.size() < 2) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "with_selection: a region of {} coordinates has no bins", region.start_coordinates.size());
    }
    const double bin_hz = config.sample_rate / static_cast<double>(config.window_size);
    config.operation = SpectralOperation::SELECTION_GAIN;
    config.selection_first = static_cast<double>(region.start_coordinates[0]);
    config.selection_end = static_cast<double>(region.end_coordinates[0]);
    config.low_freq = static_cast<double>(region.start_coordinates[1]) * bin_hz;
    config.high_freq = static_cast<double>(region.end_coordinates[1]) * bin_hz;
    return config;
}

/** @brief The selection the settings hold, edges from low_freq to high_freq, first_sample to end_sample. */
[[nodiscard]] inline Kinesis::Discrete::SpectralSelection selection_of(const SpectralTransformerConfig& config)
{
    return { .first = config.selection_first,
        .end = config.selection_end,
        .low_hz = config.low_freq,
        .high_hz = config.high_freq,
        .feather_samples = config.feather_samples,
        .feather_hz = config.feather_hz };
}

/**
 * @class SpectralTransformer
 * @brief Applies one STFT-based operation to every channel, as set by its config.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = InputType>
class SpectralTransformer final : public Transformer<InputType, OutputType> {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using supports = Supports<SpectralTransformerConfig>;

    /**
     * @brief Construct a spectral transformer from its settings.
     * @param config Operation and its parameters.
     */
    explicit SpectralTransformer(SpectralTransformerConfig config = {})
    {
        this->set_config(std::move(config));
    }

    [[nodiscard]] TransformationType get_transformation_type() const override
    {
        return TransformationType::SPECTRAL;
    }

    /**
     * @brief The stored settings, or defaults when none were set.
     */
    [[nodiscard]] ConfigRefs configs() const override
    {
        return this->stored_configs(supports {});
    }

protected:
    output_type transform_implementation(input_type& input) override
    {
        const auto& cfg = this->template config<SpectralTransformerConfig>();
        const auto window = cfg.window_size;
        const auto hop = cfg.hop_size;
        const auto sample_rate = cfg.sample_rate;

        switch (static_cast<SpectralOperation>(cfg.operation)) {
        case SpectralOperation::FREQUENCY_SHIFT: {
            const double shift = cfg.shift_hz;
            return apply_per_channel(input,
                [shift, sample_rate, window, hop](std::span<double> ch) {
                    return D::frequency_shift(ch, shift, sample_rate, window, hop);
                });
        }
        case SpectralOperation::PITCH_SHIFT: {
            const double ratio = cfg.pitch_ratio;
            return apply_per_channel(input,
                [ratio, window, hop](std::span<double> ch) {
                    return D::pitch_shift(ch, ratio, window, hop);
                });
        }
        case SpectralOperation::SPECTRAL_FILTER: {
            const double lo = cfg.low_freq;
            const double hi = cfg.high_freq;
            return apply_per_channel(input,
                [lo, hi, sample_rate, window, hop](std::span<double> ch) {
                    return D::spectral_filter(ch, lo, hi, sample_rate, window, hop);
                });
        }
        case SpectralOperation::HARMONIC_ENHANCE: {
            const double factor = cfg.enhancement_factor;
            return apply_per_channel(input,
                [factor, window, hop](std::span<double> ch) {
                    return D::harmonic_enhance(ch, factor, window, hop);
                });
        }
        case SpectralOperation::SPECTRAL_GATE: {
            const double threshold = cfg.threshold;
            return apply_per_channel(input,
                [threshold, window, hop](std::span<double> ch) {
                    return D::spectral_gate(ch, threshold, window, hop);
                });
        }
        case SpectralOperation::INVERT:
            return apply_per_channel(input,
                [window, hop](std::span<double> ch) {
                    return D::spectral_invert(ch, window, hop);
                });
        case SpectralOperation::TIME_STRETCH: {
            const double factor = cfg.stretch_factor;
            return apply_per_channel(input,
                [factor, window, hop](std::span<double> ch) {
                    return D::phase_vocoder_stretch(ch, factor, window, hop);
                });
        }
        case SpectralOperation::SELECTION_GAIN: {
            const auto selection = selection_of(cfg);
            const double inside = cfg.inside_gain;
            const double outside = cfg.outside_gain;
            return apply_per_channel(input,
                [&](std::span<double> ch) {
                    return D::select_gain(ch, selection, inside, outside, sample_rate, window, hop);
                });
        }
        default:
            return create_output(input);
        }
    }

private:
    mutable std::vector<std::vector<double>> m_working_buffer;

    template <typename Func>
    output_type apply_per_channel(input_type& input, Func&& func)
    {
        auto [channels, structure_info] = OperationHelper::extract_structured_double(input);
        m_working_buffer.resize(channels.size());
        for (size_t i = 0; i < channels.size(); ++i)
            m_working_buffer[i] = func(channels[i]);
        if (this->is_in_place())
            for (size_t i = 0; i < channels.size(); ++i)
                std::ranges::copy_n(m_working_buffer[i].begin(),
                    static_cast<std::ptrdiff_t>(std::min(m_working_buffer[i].size(), channels[i].size())),
                    channels[i].begin());
        return create_output(
            OperationHelper::reconstruct_from_double<input_type>(m_working_buffer, structure_info));
    }

    output_type create_output(const input_type& input)
    {
        if constexpr (std::is_same_v<InputType, OutputType>) {
            return input;
        } else {
            auto [result_data, metadata] = OperationHelper::extract_structured_double(input);
            return this->convert_result(result_data, metadata);
        }
    }
};

}
#include "SpectralTransformer.describe.hpp"
