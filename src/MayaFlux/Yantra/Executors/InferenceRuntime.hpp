#pragma once

#include "ShaderExecutionContext.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

/**
 * @file InferenceRuntime.hpp
 * @brief What every native model holds apart from its graph: the context, the recording and the outstanding run.
 */

namespace MayaFlux::Yantra {

/**
 * @class InferenceRuntime
 * @brief The device side of a model: one compute context, its recording, and one submission at a time.
 *
 * The model records its stages on context() and either reads them back at once,
 * or hands the count of what it recorded to submit() and takes it back with
 * take() once the device has finished. The weights, the graph and the meaning
 * of the count belong to the model.
 */
class InferenceRuntime {
public:
    /**
     * @param name Name of the model, used in its errors.
     * @param config Config the context is built with, any one of the model's kernels.
     * @param recording Recording to append to. A null recording gives the model its own, compute isolated.
     * @throws std::runtime_error When no device is available.
     */
    InferenceRuntime(std::string name, const GpuComputeConfig& config, std::shared_ptr<GpuDispatchRecorder> recording)
        : m_name(std::move(name))
        , m_recording(recording ? std::move(recording) : std::make_shared<GpuDispatchRecorder>(true))
        , m_context(std::make_unique<ShaderExecutionContext<>>(
              config, std::vector<GpuBufferBinding> {}, m_name, m_recording->compute_isolated()))
    {
        m_context->set_recording(m_recording);
        if (!m_context->ensure_gpu_ready()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "{} needs a graphics device and none is available", m_name);
        }
    }

    [[nodiscard]] ShaderExecutionContext<>& context() const noexcept { return *m_context; }

    /** @brief The recording the model appends to. */
    [[nodiscard]] const std::shared_ptr<GpuDispatchRecorder>& recording() const noexcept { return m_recording; }

    /** @brief Device address of one of the model's shared buffers. */
    [[nodiscard]] uint64_t address(uint32_t binding) const { return m_context->shared_buffer_address(0, binding); }

    /** @brief True while a submission has not been taken. */
    [[nodiscard]] bool busy() const noexcept { return m_outstanding.has_value(); }

    /** @throws std::logic_error While a submission has not been taken. */
    void refuse_outstanding() const
    {
        if (m_outstanding) {
            error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "{}: an earlier submit has not been collected", m_name);
        }
    }

    /**
     * @brief Submit what is recorded and hold it as the outstanding run.
     * @param count What the model recorded. Zero submits nothing and is complete at once.
     */
    void submit(size_t count)
    {
        m_outstanding = Outstanding { .count = count,
            .fence = count > 0 ? m_recording->submit() : Portal::Graphics::INVALID_FENCE };
    }

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const
    {
        return !m_outstanding || m_recording->is_complete(m_outstanding->fence);
    }

    /**
     * @brief The count of the outstanding run, once it has completed. Never waits.
     * @return Nothing when nothing is outstanding or it has not completed.
     */
    [[nodiscard]] std::optional<size_t> take()
    {
        if (!m_outstanding || !ready()) {
            return std::nullopt;
        }
        const size_t count = m_outstanding->count;
        m_outstanding.reset();
        return count;
    }

    /** @brief Wait for an outstanding run and forget it. */
    void discard()
    {
        if (m_outstanding) {
            m_recording->wait();
            m_outstanding.reset();
        }
    }

private:
    struct Outstanding {
        size_t count { 0 };
        Portal::Graphics::FenceID fence { Portal::Graphics::INVALID_FENCE };
    };

    std::string m_name;
    std::shared_ptr<GpuDispatchRecorder> m_recording;
    std::unique_ptr<ShaderExecutionContext<>> m_context;
    std::optional<Outstanding> m_outstanding;
};

} // namespace MayaFlux::Yantra
