#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"

/**
 * @file ModelRun.hpp
 * @brief The one submission a model has outstanding.
 */

namespace MayaFlux::Yantra {

/**
 * @class ModelRun
 * @brief The recording a model's contexts share, and the submission it has not given the result of.
 *
 * The model records, hands the count of what it recorded to submit(), and takes it
 * back with take() once the device has finished. What the count means is the model's.
 */
class ModelRun {
public:
    /**
     * @param name Name of the model, used in its errors.
     * @param recording Recording to append to. Null makes one, compute isolated.
     */
    ModelRun(std::string_view name, std::shared_ptr<GpuDispatchRecorder> recording)
        : m_name(name)
        , m_recording(recording ? std::move(recording) : std::make_shared<GpuDispatchRecorder>(true))
    {
    }

    [[nodiscard]] const std::shared_ptr<GpuDispatchRecorder>& recording() const noexcept { return m_recording; }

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
        m_outstanding = Outstanding { .count = count, .point = count > 0 ? m_recording->submit() : Core::TimelinePoint {} };
    }

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const { return !m_outstanding || m_recording->is_complete(m_outstanding->point); }

    /** @brief The count of the outstanding run once it has completed. Nothing before that or when there is none. Never waits. */
    [[nodiscard]] std::optional<size_t> take()
    {
        if (!m_outstanding || !ready()) {
            return std::nullopt;
        }
        return std::exchange(m_outstanding, std::nullopt)->count;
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
        Core::TimelinePoint point;
    };

    std::string m_name;
    std::shared_ptr<GpuDispatchRecorder> m_recording;
    std::optional<Outstanding> m_outstanding;
};

} // namespace MayaFlux::Yantra
