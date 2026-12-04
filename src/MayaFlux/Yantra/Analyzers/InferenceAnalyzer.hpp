#pragma once

#include "Analyzer.hpp"

#include "MayaFlux/IO/Tensor/SafetensorsFormat.hpp"
#include "MayaFlux/IO/Tensor/TensorFormat.hpp"
#include "MayaFlux/IO/Tensor/TorchFormat.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/Tensor.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

/**
 * @file InferenceAnalyzer.hpp
 * @brief What analyzers backed by a native model share: the weights, the network and the input.
 */

namespace MayaFlux::Yantra {

class GpuDispatchRecorder;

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
 * @tparam Network Constructible from a TensorSet and a recording, with a static diagnose(TensorSet) that
 * returns the reason a set is unusable.
 */
template <typename Network, ComputeData InputType, ComputeData OutputType>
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
     * @brief Check the weights against the network and keep a copy of them.
     * @throws std::invalid_argument When the network refuses the set.
     */
    void adopt(const Kakshya::TensorSet& weights, std::string_view analyzer)
    {
        require(Network::diagnose(weights), analyzer);
        m_weights = std::make_shared<const Kakshya::TensorSet>(weights);
    }

    /**
     * @brief Read the weights from a tensor file and adopt them, dropping any network made before.
     * @throws std::runtime_error When there is no file there or it cannot be read.
     * @throws std::invalid_argument When the network refuses the set.
     */
    void load(const std::string& path, std::string_view analyzer)
    {
        if (!std::filesystem::exists(path)) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::FileIO,
                std::source_location::current(),
                "{}: no weights at '{}'. Fetch them in Weave, or set the weights path in the config", analyzer, path);
        }
        auto& formats = IO::TensorFormatRegistry::instance();
        if (!formats.find("safetensors")) {
            IO::SafetensorsReader::register_with_registry();
        }
        if (!formats.find("torch")) {
            IO::TorchCheckpointReader::register_with_registry();
        }
        const auto reader = formats.create_reader(path);
        std::optional<Kakshya::TensorSet> tensors;
        if (reader && reader->open(path)) {
            tensors = reader->read_tensors();
        }
        if (!tensors) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::FileIO,
                std::source_location::current(), "{}: the weights at '{}' cannot be read", analyzer, path);
        }
        adopt(*tensors, analyzer);
        m_loaded_path = path;
        m_model.reset();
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

    Network& network() const
    {
        if (!m_model) {
            m_model = std::make_unique<Network>(*m_weights, m_recording);
        }
        return *m_model;
    }

    /** @throws std::invalid_argument When the input does not hold exactly one channel. */
    std::vector<float> samples_of(const input_type& input, DataStructureInfo& structure_info) const
    {
        auto [data_span, info] = OperationHelper::extract_structured_double(const_cast<input_type&>(input));
        if (data_span.size() != 1) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "{} analyses one channel and was given {}", this->get_name(), data_span.size());
        }
        structure_info = info;
        return { data_span[0].begin(), data_span[0].end() };
    }

    std::shared_ptr<const Kakshya::TensorSet> m_weights;
    std::shared_ptr<GpuDispatchRecorder> m_recording;
    mutable std::unique_ptr<Network> m_model;

private:
    std::string m_loaded_path;
};

} // namespace MayaFlux::Yantra
