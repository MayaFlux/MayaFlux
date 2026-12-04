#pragma once

#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"
#include "MayaFlux/Yantra/Executors/Audio/ConvolutionChain.hpp"
#include "ConvolutionTransformer.hpp"

/**
 * @file GpuConvolutionTransformer.hpp
 * @brief The Vulkan candidate for every ConvolutionOperation.
 */

namespace MayaFlux::Yantra {

/**
 * @class GpuConvolutionTransformer
 * @brief Applies one convolution-family operation to every channel on the GPU, as ConvolutionTransformer does on the CPU.
 *
 * Takes the same settings and gives the same samples to rounding, in doubles on
 * word pairs, through ConvolutionChain.
 *
 * validate_input declines a channel whose transform would exceed
 * ConvolutionChain::max_points, so a grammar then takes the CPU candidate. It
 * judges the settings the operation holds before a call, so give kernels on the
 * rule rather than in a call's facets: a call the device cannot take passes its
 * input through unchanged, with a warning. fitness grows with the channel
 * length and is zero while no device is up.
 */
template <ComputeData OutputType = std::vector<Kakshya::DataVariant>>
class GpuConvolutionTransformer : public Transformer<std::vector<Kakshya::DataVariant>, OutputType> {
public:
    using base_type = Transformer<std::vector<Kakshya::DataVariant>, OutputType>;
    using input_type = typename base_type::input_type;
    using output_type = typename base_type::output_type;
    using supports = Supports<ConvolutionTransformerConfig>;

    static constexpr Target target = targets::vulkan;

    /** @brief Channel length at which this candidate scores the same as the CPU transformer. */
    static constexpr size_t fitness_scale = 16384;

    explicit GpuConvolutionTransformer(ConvolutionTransformerConfig config = {})
    {
        this->set_config(std::move(config));
    }

    [[nodiscard]] TransformationType get_transformation_type() const override
    {
        return TransformationType::CONVOLUTION;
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
        return static_cast<float>(longest_channel(input)) / static_cast<float>(fitness_scale);
    }

    /** @brief False when the device cannot take these settings on this input. */
    bool validate_input(const input_type& input) const override
    {
        return runs_on_device(this->template config<ConvolutionTransformerConfig>(), longest_channel(input))
            && base_type::validate_input(input);
    }

    /** @brief Whether the device runs these settings on channels of up to this length. */
    [[nodiscard]] static bool runs_on_device(const ConvolutionTransformerConfig& config, size_t samples)
    {
        size_t kernel = samples;
        switch (static_cast<ConvolutionOperation>(config.operation)) {
        case ConvolutionOperation::DIRECT_CONVOLUTION:
        case ConvolutionOperation::DECONVOLUTION:
            kernel = config.impulse_response.size();
            break;
        case ConvolutionOperation::CROSS_CORRELATION:
            kernel = config.template_signal.size();
            break;
        case ConvolutionOperation::MATCHED_FILTER:
            kernel = config.reference_signal.size();
            break;
        case ConvolutionOperation::AUTO_CORRELATION:
            break;
        }
        return samples == 0 || kernel == 0 || ConvolutionChain::points_for(samples, kernel) <= ConvolutionChain::max_points;
    }

protected:
    output_type transform_implementation(input_type& input) override
    {
        const auto& cfg = this->template config<ConvolutionTransformerConfig>();

        switch (static_cast<ConvolutionOperation>(cfg.operation)) {
        case ConvolutionOperation::DIRECT_CONVOLUTION:
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return m_chain.convolve(ch, cfg.impulse_response);
            });
        case ConvolutionOperation::CROSS_CORRELATION:
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return m_chain.cross_correlate(ch, cfg.template_signal, cfg.normalize);
            });
        case ConvolutionOperation::MATCHED_FILTER:
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return m_chain.cross_correlate(ch, cfg.reference_signal, true);
            });
        case ConvolutionOperation::DECONVOLUTION:
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return m_chain.deconvolve(ch, cfg.impulse_response, cfg.regularization);
            });
        case ConvolutionOperation::AUTO_CORRELATION:
            return apply_per_channel(input, [&](std::span<const double> ch) {
                return m_chain.auto_correlate(ch, cfg.normalize);
            });
        default:
            return create_output(input);
        }
    }

private:
    ConvolutionChain m_chain;

    static size_t longest_channel(const input_type& input)
    {
        size_t longest = 0;
        for (const auto& channel : input.data) {
            longest = std::max(longest, std::visit([](const auto& values) { return values.size(); }, channel));
        }
        return longest;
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
