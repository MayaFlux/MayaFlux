#include "MayaFlux/Kriya/BufferPipeline.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kriya/Awaiters/DelayAwaiters.hpp"
#include "MayaFlux/Transitive/Memory/RingBuffer.hpp"

namespace MayaFlux::Kriya {

struct BufferPipeline::CaptureQueues {
    using Queue = Memory::LockFreeQueue<double, k_capture_queue_samples>;

    struct Lane {
        size_t operation;
        std::shared_ptr<Buffers::AudioBuffer> source;
        bool process_source;
        OperationFunction on_data;
        std::unique_ptr<Queue> queue;
    };

    std::vector<Lane> lanes;
    std::atomic<uint64_t> dropped { 0 };
};

void BufferPipeline::execute_capture_to_frame(uint64_t max_cycles)
{
    if (!m_scheduler) {
        error<std::runtime_error>(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
            std::source_location::current(), "Pipeline requires scheduler for execution");
    }
    if (is_running()) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
            std::source_location::current(), "Pipeline is already running");
    }

    auto queues = std::make_shared<CaptureQueues>();
    for (size_t i = 0; i < m_operations.size(); ++i) {
        auto& op = m_operations[i];
        if (op.get_type() == BufferOperation::OpType::CAPTURE) {
            if (!op.m_capture.get_audio_buffer()
                || op.m_capture.get_mode() != BufferCapture::CaptureMode::TRANSIENT
                || op.m_capture.get_cycle_count() > 1) {
                error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
                    std::source_location::current(),
                    "execute_capture_to_frame: capture {} must take an audio buffer, transient, once a cycle", i);
            }
            queues->lanes.push_back({
                .operation = i,
                .source = op.m_capture.get_audio_buffer(),
                .process_source = op.m_capture.get_processing_control() == BufferCapture::ProcessingControl::ON_CAPTURE,
                .on_data = op.m_capture.m_data_ready_callback,
                .queue = std::make_unique<CaptureQueues::Queue>(),
            });
        }
    }
    if (queues->lanes.empty()) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
            std::source_location::current(), "execute_capture_to_frame: the pipeline captures nothing");
    }
    prepare_displays();

    m_continuous_execution = max_cycles == 0;
    m_max_cycles = max_cycles == 0 ? UINT64_MAX : max_cycles;
    m_capture_queues = std::move(queues);

    auto process = std::make_shared<Vruta::GraphicsRoutine>(process_from_queues(m_max_cycles, m_continuous_execution));
    auto capture = std::make_shared<Vruta::SoundRoutine>(capture_into_queues(m_capture_queues));

    m_routine = process;
    m_capture_routine = capture;
    m_active_self = shared_from_this();

    m_scheduler->add_task(std::move(process));
    m_scheduler->add_task(std::move(capture));
}

uint64_t BufferPipeline::dropped_samples() const
{
    return m_capture_queues ? m_capture_queues->dropped.load(std::memory_order_relaxed) : 0;
}

void BufferPipeline::stop_capture()
{
    if (m_capture_routine && m_scheduler) {
        m_scheduler->cancel_task(m_capture_routine);
    }
    m_capture_routine.reset();
}

Vruta::SoundRoutine BufferPipeline::capture_into_queues(std::shared_ptr<CaptureQueues> queues)
{
    auto& promise = co_await Kriya::GetAudioPromise {};
    uint32_t cycle = 0;

    while (true) {
        co_await BufferDelay { 1 };

        if (promise.should_terminate) {
            break;
        }

        for (auto& lane : queues->lanes) {
            if (lane.process_source) {
                lane.source->process_default();
            }
            const auto& data = lane.source->get_data();

            for (size_t i = 0; i < data.size(); ++i) {
                if (!lane.queue->push(data[i])) {
                    queues->dropped.fetch_add(data.size() - i, std::memory_order_relaxed);
                    break;
                }
            }

            if (lane.on_data) {
                Kakshya::DataVariant block = std::vector<double>(data.begin(), data.end());
                lane.on_data(block, cycle);
            }
        }
        ++cycle;
    }
}

Vruta::GraphicsRoutine BufferPipeline::process_from_queues(uint64_t max_cycles, bool continuous)
{
    auto& promise = co_await Kriya::GetGraphicsPromise {};

    const auto queues = m_capture_queues;
    m_data_states.assign(m_operations.size(), DataState::EMPTY);

    uint64_t cycles_executed = 0;
    uint64_t reported = 0;
    std::vector<std::vector<double>> arrived(queues->lanes.size());

    while (cycles_executed < max_cycles && (!continuous || m_continuous_execution)) {
        co_await FrameDelay { .frames_to_wait = 1 };

        if (promise.should_terminate) {
            break;
        }

        bool any = false;
        for (size_t lane = 0; lane < queues->lanes.size(); ++lane) {
            arrived[lane].clear();
            while (const auto sample = queues->lanes[lane].queue->pop()) {
                arrived[lane].push_back(*sample);
            }
            any = any || !arrived[lane].empty();
        }

        if (const uint64_t dropped = queues->dropped.load(std::memory_order_relaxed); dropped != reported) {
            if (reported == 0) {
                MF_WARN(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
                    "Pipeline: the frame cadence is not keeping up with capture, {} samples dropped so far", dropped);
            }
            reported = dropped;
        }

        if (!any) {
            continue;
        }

        start_cycle();
        reset_cycle_state();

        for (size_t lane = 0; lane < queues->lanes.size(); ++lane) {
            const size_t index = queues->lanes[lane].operation;
            auto* op = &m_operations[index];
            if (arrived[lane].empty()) {
                m_operation_data.erase(op);
                continue;
            }
            m_operation_data[op] = arrived[lane];
            m_data_states[index] = DataState::READY;
        }

        for (size_t i = 0; i < m_operations.size(); ++i) {
            auto& op = m_operations[i];

            if (!BufferOperation::is_process_phase_operation(op)
                || m_data_states[i] == DataState::CONSUMED
                || !operation_due(op)) {
                continue;
            }

            process_operation(op, m_current_cycle);
            m_data_states[i] = DataState::READY;
        }

        const auto synchronous_tasks = dispatch_cycle_branches(true);

        while (any_active(synchronous_tasks)) {
            co_await FrameDelay { .frames_to_wait = 1 };
        }

        finish_cycle();

        m_current_cycle++;
        cycles_executed++;
    }

    stop_capture();

    if (m_routine && m_on_complete) {
        m_on_complete();
    }
}

}
