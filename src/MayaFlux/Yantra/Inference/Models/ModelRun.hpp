#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"

/**
 * @file ModelRun.hpp
 * @brief The one run a model has outstanding, and what it holds.
 */

namespace MayaFlux::Yantra {

/**
 * @class ModelRun
 * @brief How much the run a model submitted holds, beside what follows the submission.
 *
 * The model records, hands the count of what it recorded to submit(), and takes it
 * back with take() once the device has finished. What the count means is the model's.
 *
 * A model whose last step is a graph gives the context that ran it. One that ends in other
 * work, or has no graph, gives the recording all of it is on.
 */
class ModelRun {
public:
    /** @param name Name of the model, used in its errors. */
    explicit ModelRun(std::string_view name)
        : m_name(name)
    {
    }

    /** @brief True while a run has not been taken. */
    [[nodiscard]] bool busy() const noexcept { return m_count.has_value(); }

    /** @throws std::logic_error While a run has not been taken. */
    void refuse_outstanding() const
    {
        if (busy()) {
            error<std::logic_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "{}: an earlier submit has not been collected", m_name);
        }
    }

    /**
     * @brief Submit what is recorded and hold it as the outstanding run.
     * @param last The context of the model that recorded last. It has to live until the run is taken or discarded.
     * @param count What the model recorded. Zero submits nothing and is complete at once.
     */
    void submit(InferenceExecutionContext& last, size_t count)
    {
        if (count > 0) {
            last.submit();
            m_followed = &last;
        }
        m_count = count;
    }

    /**
     * @brief Submit a recording and hold all that is on it as the outstanding run.
     * @param recording Where the model recorded, on any contexts.
     * @param count What the model recorded. Zero submits nothing and is complete at once.
     */
    void submit(GpuDispatchRecorder& recording, size_t count)
    {
        if (count > 0) {
            m_followed = recording.submit();
        }
        m_count = count;
    }

    /** @brief True when nothing is outstanding or the run has completed. Never waits. */
    [[nodiscard]] bool ready() const
    {
        if (const auto* context = std::get_if<InferenceExecutionContext*>(&m_followed)) {
            return (*context)->ready();
        }
        const auto* point = std::get_if<Core::TimelinePoint>(&m_followed);
        return !point || Portal::Graphics::get_command_relay().is_complete(*point);
    }

    /** @brief The count of the outstanding run once it has completed. Nothing before that or when there is none. Never waits. */
    [[nodiscard]] std::optional<size_t> take()
    {
        if (!ready()) {
            return std::nullopt;
        }
        if (const auto* context = std::get_if<InferenceExecutionContext*>(&m_followed)) {
            static_cast<void>((*context)->take());
        }
        m_followed = {};
        return std::exchange(m_count, std::nullopt);
    }

    /** @brief Wait for an outstanding run and forget it. */
    void discard()
    {
        if (const auto* context = std::get_if<InferenceExecutionContext*>(&m_followed)) {
            (*context)->discard();
        } else if (const auto* point = std::get_if<Core::TimelinePoint>(&m_followed)) {
            Portal::Graphics::get_command_relay().wait_for(*point);
        }
        m_followed = {};
        m_count.reset();
    }

private:
    std::string m_name;
    std::optional<size_t> m_count;
    /** What tells when the run is over: nothing for a run of zero. */
    std::variant<std::monostate, InferenceExecutionContext*, Core::TimelinePoint> m_followed;
};

} // namespace MayaFlux::Yantra
