#pragma once

#include <bit>

#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"
#include "MayaFlux/Yantra/Executors/Audio/WindowPasses.hpp"
#include "EnergyAnalyzer.hpp"

/**
 * @file GpuEnergyAnalyzer.hpp
 * @brief The Vulkan candidate for every EnergyMethod.
 */

namespace MayaFlux::Yantra {

/**
 * @class GpuEnergyAnalyzer
 * @brief EnergyAnalyzer with its window values measured on the GPU, in doubles on word pairs.
 *
 * The values agree with the CPU ones to rounding. Everything derived from them
 * is the same code: summaries, classifications, and the event positions of PEAK
 * and ZERO_CROSSING, which are found on the host from the samples. The square
 * root of RMS and the logarithm of DYNAMIC_RANGE are taken on the host.
 *
 * The device takes windows of at least 2 samples; SPECTRAL and HARMONIC need a
 * power of two up to 2048. validate_input declines anything else, so a grammar
 * then takes the CPU candidate, and a direct call reports a failed analysis.
 * Give settings that differ in this respect on a grammar rule, not in a call's
 * facets. PEAK and DYNAMIC_RANGE of samples that hold a NaN differ from the
 * CPU, which passes over it. fitness grows with the channel length and is zero
 * while no device is up.
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = Eigen::VectorXd>
class GpuEnergyAnalyzer : public EnergyAnalyzer<InputType, OutputType> {
public:
    using base_type = EnergyAnalyzer<InputType, OutputType>;
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;

    static constexpr Target target = targets::vulkan;

    /** @brief Channel length at which this candidate scores the same as the CPU analyzer. */
    static constexpr size_t fitness_scale = 4096;

    explicit GpuEnergyAnalyzer(EnergyAnalyzerConfig config = {})
        : base_type(std::move(config))
    {
    }

    [[nodiscard]] std::string get_name() const override
    {
        return "GpuEnergyAnalyzer";
    }

    /** @brief Longest channel over fitness_scale, or zero while no device is up. */
    static float fitness(const input_type& input)
    {
        if (!Portal::Graphics::get_shader_foundry().is_initialized()) {
            return 0.0F;
        }
        size_t longest = 0;
        const auto measure = [&longest](const std::vector<Kakshya::DataVariant>& channels) {
            for (const auto& channel : channels) {
                longest = std::max(longest, std::visit([](const auto& values) { return values.size(); }, channel));
            }
        };
        if constexpr (std::is_same_v<InputType, std::vector<Kakshya::DataVariant>>) {
            measure(input.data);
        } else if constexpr (std::is_same_v<InputType, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
            if (input.data) {
                measure(input.data->get_data());
            }
        }
        return static_cast<float>(longest) / static_cast<float>(fitness_scale);
    }

    /** @brief False for settings the device cannot run. */
    bool validate_input(const input_type& input) const override
    {
        return runs_on_device(this->template config<EnergyAnalyzerConfig>()) && base_type::validate_input(input);
    }

    /** @brief Whether the device runs these settings. */
    [[nodiscard]] static bool runs_on_device(const EnergyAnalyzerConfig& config)
    {
        if (config.window_size < 2 || config.hop_size == 0) {
            return false;
        }
        const auto method = static_cast<EnergyMethod>(config.method);
        if (method != EnergyMethod::SPECTRAL && method != EnergyMethod::HARMONIC) {
            return true;
        }
        return config.window_size <= WindowPasses::max_points && std::has_single_bit(config.window_size);
    }

protected:
    std::vector<double> compute_energy_values(std::span<const double> data, const EnergyAnalyzerConfig& cfg) override
    {
        using Portal::Graphics::KernelOp;
        using Portal::Graphics::ReductionMap;

        const uint32_t window = cfg.window_size;
        const uint32_t hop = cfg.hop_size;
        if (!runs_on_device(cfg)) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "GpuEnergyAnalyzer cannot run a window of {} under this method", window);
        }

        switch (static_cast<EnergyMethod>(cfg.method)) {
        case EnergyMethod::PEAK:
            return m_passes.reduce(data, window, hop, KernelOp::Max, ReductionMap::Abs);

        case EnergyMethod::POWER:
            return m_passes.reduce(data, window, hop, KernelOp::Sum, ReductionMap::Square);

        case EnergyMethod::ZERO_CROSSING: {
            auto values = m_passes.sign_changes(data, window, hop);
            for (double& value : values) {
                value /= static_cast<double>(window - 1);
            }
            return values;
        }

        case EnergyMethod::DYNAMIC_RANGE: {
            constexpr double floor = 1e-10;
            auto values = m_passes.reduce(data, window, hop, KernelOp::Max, ReductionMap::Abs);
            const auto smallest = m_passes.reduce(data, window, hop, KernelOp::Min, ReductionMap::Abs);
            for (size_t i = 0; i < values.size(); ++i) {
                values[i] = 20.0 * std::log10(values[i] / std::max(smallest[i], floor));
            }
            return values;
        }

        case EnergyMethod::SPECTRAL: {
            std::vector<double> weights(static_cast<size_t>(window) / 2 + 1, 2.0);
            weights.front() = 1.0;
            weights.back() = 1.0;
            return per_bin(m_passes.power_sums(data, window, hop, weights), window);
        }

        case EnergyMethod::HARMONIC: {
            constexpr double low_fraction = 0.125;
            const int low_bins = std::max(1, static_cast<int>(static_cast<double>(window) / 2 * low_fraction));
            std::vector<double> weights(static_cast<size_t>(window) / 2 + 1, 0.0);
            std::fill(weights.begin() + 1, weights.begin() + std::max(low_bins, 1), 1.0);
            return per_bin(m_passes.power_sums(data, window, hop, weights), static_cast<uint32_t>(low_bins));
        }

        case EnergyMethod::RMS:
        default: {
            auto values = m_passes.reduce(data, window, hop, KernelOp::Sum, ReductionMap::Square);
            for (double& value : values) {
                value = std::sqrt(value / static_cast<double>(window));
            }
            return values;
        }
        }
    }

private:
    WindowPasses m_passes;

    static std::vector<double> per_bin(std::vector<double> values, uint32_t bins)
    {
        for (double& value : values) {
            value /= static_cast<double>(bins);
        }
        return values;
    }
};

/// Standard device energy analyzer: DataVariant -> MatrixXd
using StandardGpuEnergyAnalyzer = GpuEnergyAnalyzer<std::vector<Kakshya::DataVariant>, Eigen::MatrixXd>;

/// Container device energy analyzer: SignalContainer -> MatrixXd
using ContainerGpuEnergyAnalyzer = GpuEnergyAnalyzer<std::shared_ptr<Kakshya::SignalSourceContainer>, Eigen::MatrixXd>;

} // namespace MayaFlux::Yantra
