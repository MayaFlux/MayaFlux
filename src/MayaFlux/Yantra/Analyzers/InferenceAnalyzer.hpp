#pragma once

#include "Analyzer.hpp"
#include "MayaFlux/Yantra/Inference/WeightFile.hpp"

#include "MayaFlux/IO/Tensor/SafetensorsFormat.hpp"
#include "MayaFlux/IO/Tensor/TensorFormat.hpp"
#include "MayaFlux/IO/Tensor/TorchFormat.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/Tensor.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

/**
 * @file InferenceAnalyzer.hpp
 * @brief What analyzers backed by a native model share: the weights, the network and the input.
 */

namespace MayaFlux::Yantra {

/**
 * @class InferenceAnalyzer
 * @brief Base of an analyzer that runs one native network on one channel.
 *
 * Holds the weights, creates the network on first use, and reads the input.
 * Weights come from the file a config names, or from tensors the caller holds.
 *
 * These analyzers are not in the default registry. A grammar takes one as a
 * rule of its own, built from its config or from an instance:
 * ```cpp
 * grammar->add_operation_rule<StandardPitchAnalyzer>("pitch", matcher);
 *
 * auto built = ComputationGrammar::Builder()
 *                  .rule(MyStage::Pitch)
 *                  .uses(std::make_shared<StandardPitchAnalyzer>())
 *                  .build();
 * ```
 *
 * @tparam Model What runs. For adopt, load and follow it is constructible from a TensorSet and a recording and has a
 * static diagnose(TensorSet) that returns the reason a set is unusable. Any other is given to make_with.
 */
template <typename Model, ComputeData InputType, ComputeData OutputType>
class InferenceAnalyzer : public Analyzer<InputType, OutputType> {
public:
    using input_type = Datum<InputType>;

    static constexpr Target target = targets::vulkan;

    /**
     * @brief Append to a recording the caller shares with other work.
     *
     * With a shared recording the network goes to the device in the same
     * submission as the work recorded around it. Call it before the first
     * analysis. The network follows the recording's compute isolation.
     *
     * @throws std::logic_error when the network has already been created.
     */
    void share_recording(std::shared_ptr<GpuDispatchRecorder> recording)
    {
        if (m_model) {
            error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "The recording can only be shared before the network starts");
        }
        m_recording = std::move(recording);
    }

    /**
     * @brief One while a device is up, zero otherwise.
     */
    static float fitness(const input_type& /*input*/)
    {
        return Portal::Graphics::get_shader_foundry().is_initialized() ? 1.0F : 0.0F;
    }

protected:
    /** @throws std::invalid_argument When @p reason is not empty. */
    static void require(const std::string& reason, std::string_view analyzer)
    {
        if (!reason.empty()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "{}: {}", analyzer, reason);
        }
    }

    /**
     * @brief Check the weights against the network and hold them until it is created, which puts them on the device.
     * @throws std::invalid_argument When the network refuses the set, or there is none.
     */
    void adopt(std::shared_ptr<const Kakshya::TensorSet> weights, std::string_view analyzer)
    {
        require(weights ? Model::diagnose(*weights) : "there are no weights", analyzer);
        make_with([held = std::move(weights)](std::shared_ptr<GpuDispatchRecorder> recording) {
            return std::make_unique<Model>(*held, std::move(recording));
        });
    }

    /** @brief As above, for weights that are given away. */
    void adopt(Kakshya::TensorSet weights, std::string_view analyzer)
    {
        adopt(std::make_shared<const Kakshya::TensorSet>(std::move(weights)), analyzer);
    }

    /** @brief Create the network this way on its next use, dropping any made before. What make holds is let go of then. */
    void make_with(std::function<std::unique_ptr<Model>(std::shared_ptr<GpuDispatchRecorder>)> make)
    {
        m_make = std::move(make);
        m_model.reset();
    }

    /**
     * @brief Read the weights from a tensor file and adopt them, dropping any network made before.
     * @throws std::runtime_error When there is no file there or it cannot be read.
     * @throws std::invalid_argument When the network refuses the set.
     */
    void load(const std::string& path, std::string_view analyzer)
    {
        adopt(read_weight_file(path, analyzer), analyzer);
        m_loaded_path = path;
    }

    /**
     * @brief Load again when the weights came from a file and the config now names another.
     * @return Whether they were loaded, so that the caller can drop its stream state.
     */
    bool follow(const std::string& path, std::string_view analyzer)
    {
        if (m_loaded_path.empty() || path == m_loaded_path) {
            return false;
        }
        load(path, analyzer);
        return true;
    }

    Model& model() const
    {
        if (!m_model) {
            m_model = m_make(m_recording);
            m_make = nullptr;
        }
        return *m_model;
    }

    /**
     * @brief The one channel of an input as the network takes it. Floats are read where they lie.
     * @throws std::invalid_argument When the input does not hold exactly one channel.
     */
    FloatChannels samples_of(const input_type& input, DataStructureInfo& structure_info) const
    {
        auto [channels, info] = OperationHelper::extract_structured_float(const_cast<input_type&>(input));
        if (channels.size() != 1) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "{} analyses one channel and was given {}", this->get_name(), channels.size());
        }
        structure_info = std::move(info);
        return std::move(channels);
    }

    std::shared_ptr<GpuDispatchRecorder> m_recording;
    mutable std::unique_ptr<Model> m_model;

private:
    mutable std::function<std::unique_ptr<Model>(std::shared_ptr<GpuDispatchRecorder>)> m_make;
    std::string m_loaded_path;
};

} // namespace MayaFlux::Yantra
