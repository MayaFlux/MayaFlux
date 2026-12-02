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
        std::function<bool()> gate;
        std::unique_ptr<Queue> queue;

        BufferCapture::CaptureMode mode;
        uint32_t blocks;
        uint32_t window;
        uint32_t hop;
        std::vector<double> held {};
        bool fresh { false };

        /** Join what the queue holds onto what is already held. */
        void take()
        {
            while (const auto sample = queue->pop()) {
                held.push_back(*sample);
                fresh = true;
            }
            if (mode == BufferCapture::CaptureMode::CIRCULAR && held.size() > window) {
                held.erase(held.begin(), held.end() - window);
            }
        }

        /** The next delivery the capture's settings are satisfied by, if there is one. */
        [[nodiscard]] std::optional<std::vector<double>> next()
        {
            size_t size = 0;
            size_t advance = 0;

            switch (mode) {
            case BufferCapture::CaptureMode::WINDOWED:
                size = window;
                advance = hop;
                break;
            case BufferCapture::CaptureMode::ACCUMULATE:
                size = static_cast<size_t>(blocks) * source->get_data().size();
                advance = size;
                break;
            case BufferCapture::CaptureMode::CIRCULAR:
                if (!fresh) {
                    return std::nullopt;
                }
                fresh = false;
                return held;
            default:
                size = held.size();
                advance = size;
                break;
            }

            if (size == 0 || held.size() < size) {
                return std::nullopt;
            }
            std::vector<double> out(held.begin(), held.begin() + static_cast<std::ptrdiff_t>(size));
            held.erase(held.begin(), held.begin() + static_cast<std::ptrdiff_t>(advance));
            return out;
        }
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
            if (!op.m_capture.get_audio_buffer()) {
                error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
                    std::source_location::current(),
                    "execute_capture_to_frame: capture {} must take an audio buffer", i);
            }
            const auto mode = op.m_capture.get_mode();
            uint32_t window = 0;
            uint32_t hop = 0;
            if (mode == BufferCapture::CaptureMode::WINDOWED) {
                window = op.m_capture.get_window_size() > 0 ? op.m_capture.get_window_size() : 512;
                const float advance = static_cast<float>(window) * (1.0F - op.m_capture.get_overlap_ratio());
                hop = std::clamp(static_cast<uint32_t>(std::lround(std::max(advance, 0.0F))), 1U, window);
            } else if (mode == BufferCapture::CaptureMode::CIRCULAR) {
                window = op.m_capture.get_circular_size() > 0 ? op.m_capture.get_circular_size() : 4096;
            }
            queues->lanes.push_back({
                .operation = i,
                .source = op.m_capture.get_audio_buffer(),
                .process_source = op.m_capture.get_processing_control() == BufferCapture::ProcessingControl::ON_CAPTURE,
                .on_data = op.m_capture.m_data_ready_callback,
                .gate = mode == BufferCapture::CaptureMode::TRIGGERED ? op.m_capture.m_stop_condition : std::function<bool()> {},
                .queue = std::make_unique<CaptureQueues::Queue>(),
                .mode = mode,
                .blocks = std::max(op.m_capture.get_cycle_count(), 1U),
                .window = window,
                .hop = hop,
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

            if (lane.mode == BufferCapture::CaptureMode::TRIGGERED && !(lane.gate && lane.gate())) {
                if (lane.on_data) {
                    Kakshya::DataVariant block = std::vector<double>(data.begin(), data.end());
                    lane.on_data(block, cycle);
                }
                continue;
            }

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
    const auto running = [&] { return cycles_executed < max_cycles && (!continuous || m_continuous_execution); };

    while (running()) {
        co_await FrameDelay { .frames_to_wait = 1 };

        if (promise.should_terminate) {
            break;
        }

        for (auto& lane : queues->lanes) {
            lane.take();
        }

        if (const uint64_t dropped = queues->dropped.load(std::memory_order_relaxed); dropped != reported) {
            if (reported == 0) {
                MF_WARN(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
                    "Pipeline: the frame cadence is not keeping up with capture, {} samples dropped so far", dropped);
            }
            reported = dropped;
        }

        while (running()) {
            std::vector<std::optional<std::vector<double>>> ready;
            ready.reserve(queues->lanes.size());
            for (auto& lane : queues->lanes) {
                ready.push_back(lane.next());
            }
            if (std::ranges::none_of(ready, [](const auto& data) { return data.has_value(); })) {
                break;
            }

            start_cycle();
            reset_cycle_state();

            for (size_t lane = 0; lane < queues->lanes.size(); ++lane) {
                const size_t index = queues->lanes[lane].operation;
                auto* op = &m_operations[index];
                if (!ready[lane]) {
                    m_operation_data.erase(op);
                    continue;
                }
                m_operation_data[op] = std::move(*ready[lane]);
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
    }

    stop_capture();

    if (m_routine && m_on_complete) {
        m_on_complete();
    }
}

}
