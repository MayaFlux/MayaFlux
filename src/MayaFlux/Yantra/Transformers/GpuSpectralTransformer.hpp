#pragma once

#include <bit>

#include "MayaFlux/Kinesis/Discrete/Transform.hpp"
#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"
#include "MayaFlux/Yantra/Executors/Audio/SpectralChain.hpp"
#include "SpectralTransformer.hpp"

/**
 * @file GpuSpectralTransformer.hpp
 * @brief The Vulkan candidate for every SpectralOperation.
 */

namespace MayaFlux::Yantra {

/**
 * @class GpuSpectralTransformer
 * @brief Applies one STFT-based operation to every channel on the GPU, as SpectralTransformer does on the CPU.
 *
 * Takes the same settings and gives the same samples to rounding, in doubles on
 * word pairs. PITCH_SHIFT and TIME_STRETCH transform and resynthesise on the
 * device and advance phases on the host. FREQUENCY_SHIFT turns the analytic
 * signal on the host.
 *
 * The device runs windows that are a power of two from 2 to 2048, hops up to
 * 4194304 samples and a pitch ratio or stretch factor whose stretched hop does
 * not round to 0.
 * validate_input declines anything else, so the grammar then takes the CPU
 * candidate. A grammar judges the settings the operation holds before a call,
 * so give settings that differ in this respect on the rule, not in the call's
 * facets: a call whose merged settings the device cannot run passes its input
 * through unchanged, with a warning. fitness grows with the channel length and
 * is zero while no device is up.
 */
template <ComputeData OutputType = std::vector<Kakshya::DataVariant>>
class GpuSpectralTransformer : public Transformer<std::vector<Kakshya::DataVariant>, OutputType> {
public:
    using base_type = Transformer<std::vector<Kakshya::DataVariant>, OutputType>;
    using input_type = typename base_type::input_type;
    using output_type = typename base_type::output_type;
    using supports = Supports<SpectralTransformerConfig>;

    static constexpr Target target = targets::vulkan;

    /** @brief Channel length at which this candidate scores the same as the CPU transformer. */
    static constexpr size_t fitness_scale = 4096;

    /** @brief Largest hop the device path takes. */
    static constexpr uint32_t max_hop = 1U << 22;

    explicit GpuSpectralTransformer(SpectralTransformerConfig config = {})
    {
        this->set_config(std::move(config));
    }

    [[nodiscard]] TransformationType get_transformation_type() const override
    {
        return TransformationType::SPECTRAL;
    }

    [[nodiscard]] ConfigRefs configs() const override
    {
        return this->stored_configs(supports {});
    }

    /** @brief Longest channel over fitness_scale, or zero while no device is up. */
    static float fitness(const input_type& input)
    {
        if (!Portal::Graphics::get_shader_foundry().is_initialized()) {
            return 0.0F;
        }
        size_t longest = 0;
        for (const auto& channel : input.data) {
            longest = std::max(longest, std::visit([](const auto& values) { return values.size(); }, channel));
        }
        return static_cast<float>(longest) / static_cast<float>(fitness_scale);
    }

    /** @brief False for settings the device cannot run, and for input the base transformer refuses. */
    bool validate_input(const input_type& input) const override
    {
        return runs_on_device(this->template config<SpectralTransformerConfig>()) && base_type::validate_input(input);
    }

    /** @brief Whether the device runs these settings. */
    [[nodiscard]] static bool runs_on_device(const SpectralTransformerConfig& config)
    {
        const uint32_t window = config.window_size;
        if (window < 2 || window > SpectralChain::max_points || !std::has_single_bit(window)) {
            return false;
        }
        if (config.hop_size == 0 || config.hop_size > max_hop) {
            return false;
        }
        const auto operation = static_cast<SpectralOperation>(config.operation);
        if (operation != SpectralOperation::PITCH_SHIFT && operation != SpectralOperation::TIME_STRETCH) {
            return true;
        }
        const double factor = operation == SpectralOperation::PITCH_SHIFT ? config.pitch_ratio : config.stretch_factor;
        if (!std::isfinite(factor) || factor <= 0.0) {
            return false;
        }
        const double stretched = std::round(config.hop_size * factor);
        return stretched >= 1.0 && stretched <= static_cast<double>(max_hop);
    }

protected:
    output_type transform_implementation(input_type& input) override
    {
        const auto& cfg = this->template config<SpectralTransformerConfig>();
        const uint32_t hop = cfg.hop_size;

        switch (static_cast<SpectralOperation>(cfg.operation)) {
        case SpectralOperation::FREQUENCY_SHIFT: {
            const auto gains = Kinesis::Discrete::frequency_shift_gains(cfg.shift_hz, cfg.sample_rate, cfg.window_size);
            std::vector<double> response(gains.size() * 2, 0.0);
            for (size_t k = 1; k < gains.size(); ++k) {
                if (2 * k == gains.size()) {
                    continue;
                }
                response[2 * k + 1] = 2 * k < gains.size() ? -gains[k] : gains[k];
            }
            return apply_per_channel(input, [&](std::span<const double> ch) {
                const auto real = chain().apply_gains(ch, hop, gains);
                const auto hilbert = chain().apply_response(ch, hop, response);
                return Kinesis::Discrete::rotate_analytic(real, hilbert, cfg.shift_hz, cfg.sample_rate);
            });
        }

        case SpectralOperation::INVERT:
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return chain().invert(ch, hop);
            });

        case SpectralOperation::TIME_STRETCH:
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return chain().stretch(ch, hop, cfg.stretch_factor);
            });

        case SpectralOperation::SPECTRAL_FILTER:
            return apply_band(input, cfg.low_freq, cfg.high_freq);

        case SpectralOperation::HARMONIC_ENHANCE: {
            const uint32_t window = cfg.window_size;
            const double nyquist_bin = static_cast<double>(window) / 2.0;
            std::vector<double> gains(window, 1.0);
            for (uint32_t k = 1; k < window; ++k) {
                const double t = static_cast<double>(std::min(k, window - k)) / nyquist_bin;
                gains[k] = 1.0 + (cfg.enhancement_factor - 1.0) * t;
            }
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return chain().apply_gains(ch, hop, gains);
            });
        }

        case SpectralOperation::SPECTRAL_GATE: {
            const double magnitude = std::pow(10.0, cfg.threshold / 20.0);
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return chain().gate(ch, hop, magnitude * magnitude);
            });
        }

        case SpectralOperation::PITCH_SHIFT: {
            if (cfg.pitch_ratio == 1.0) {
                return apply_per_channel(input, [](std::span<const double> ch) {
                    return std::vector<double>(ch.begin(), ch.end());
                });
            }
            const double factor = cfg.pitch_ratio;
            return apply_per_channel(input, [&](std::span<const double> ch) {
                const auto stretched = chain().stretch(ch, hop, factor);
                if (stretched.empty()) {
                    return std::vector<double> {};
                }
                std::vector<double> out(ch.size());
                Kinesis::Discrete::interpolate_linear(stretched, out);
                return out;
            });
        }

        case SpectralOperation::SELECTION_GAIN: {
            const auto selection = selection_of(cfg);
            const uint32_t window = cfg.window_size;
            const double lead = static_cast<double>(window) / 2.0 - static_cast<double>(window);
            return apply_per_channel(input, [&](std::span<const double> ch) {
                if (ch.empty()) {
                    return std::vector<double> {};
                }
                const auto padded = Kinesis::Discrete::autoregressive_extension(ch, window);
                const double last = static_cast<double>(ch.size() - 1);
                const auto edited = chain().apply_gain_rows(padded, hop, [&](size_t first, size_t count) {
                    std::vector<double> rows;
                    rows.reserve(count * window);
                    for (size_t frame = first; frame < first + count; ++frame) {
                        const double centre = std::clamp(static_cast<double>(frame * hop) + lead, 0.0, last);
                        const auto row = Kinesis::Discrete::selection_gains(
                            selection, cfg.inside_gain, cfg.outside_gain, centre, cfg.sample_rate, window);
                        rows.insert(rows.end(), row.begin(), row.end());
                    }
                    return rows;
                });
                return std::vector<double>(edited.begin() + window,
                    edited.begin() + window + static_cast<std::ptrdiff_t>(ch.size()));
            });
        }

        default:
            return create_output(input);
        }
    }

private:
    std::unique_ptr<SpectralChain> m_chain;

    /** The chain of the configured window, made on first use so a transformer can be created before any device. */
    SpectralChain& chain()
    {
        const uint32_t window = this->template config<SpectralTransformerConfig>().window_size;
        if (!m_chain || m_chain->points() != window) {
            m_chain = std::make_unique<SpectralChain>(window);
        }
        return *m_chain;
    }

    output_type apply_band(input_type& input, double low, double high)
    {
        const auto& cfg = this->template config<SpectralTransformerConfig>();
        const uint32_t window = cfg.window_size;
        const uint32_t hop = cfg.hop_size;
        const double bin_hz = cfg.sample_rate / static_cast<double>(window);

        std::vector<double> gains(window, 1.0);
        for (uint32_t k = 0; k < window; ++k) {
            const double frequency = static_cast<double>(std::min(k, window - k)) * bin_hz;
            if (frequency < low || frequency > high) {
                gains[k] = 0.0;
            }
        }
        return apply_per_channel(input, [&](std::span<const double> ch) {
            return chain().apply_gains(ch, hop, gains);
        });
    }

    template <typename Func>
    output_type apply_per_channel(input_type& input, const Func& func)
    {
        auto [channels, structure_info] = OperationHelper::extract_structured_double(input);
        std::vector<std::vector<double>> results(channels.size());
        for (size_t i = 0; i < channels.size(); ++i) {
            results[i] = func(std::span<const double> { channels[i].data(), channels[i].size() });
        }
        if (this->is_in_place()) {
            for (size_t i = 0; i < channels.size(); ++i) {
                std::ranges::copy_n(results[i].begin(),
                    static_cast<std::ptrdiff_t>(std::min(results[i].size(), channels[i].size())),
                    channels[i].begin());
            }
        }
        return create_output(OperationHelper::reconstruct_from_double<input_type>(results, structure_info));
    }

    output_type create_output(const input_type& input)
    {
        if constexpr (std::is_same_v<std::vector<Kakshya::DataVariant>, OutputType>) {
            return input;
        } else {
            auto [result_data, metadata] = OperationHelper::extract_structured_double(input);
            return this->convert_result(result_data, metadata);
        }
    }
};

} // namespace MayaFlux::Yantra
