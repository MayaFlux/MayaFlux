#include "MayaFlux/Kriya/BufferPipeline.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kriya/Awaiters/DelayAwaiters.hpp"
#include "MayaFlux/Transitive/Memory/RingBuffer.hpp"

namespace MayaFlux::Kriya {

struct BufferPipeline::CaptureQueues {
    using Stretch = std::pair<uint64_t, uint64_t>;

    /**
     * Says where the samples from index on came from. With end zero they follow
     * one another from first; otherwise they were read from [first, end).
     */
    struct Mark {
        uint64_t index;
        uint64_t first;
        uint64_t end;
    };

    using Queue = Memory::LockFreeQueue<double, k_capture_queue_samples>;
    using Marks = Memory::LockFreeQueue<Mark, size_t { 1 } << 13>;

    /** Held samples that share one account of where they came from. */
    struct Run {
        size_t samples { 0 };
        uint64_t first { 0 };
        bool follows { false };
        std::vector<Stretch> read {};
    };

    struct Lane {
        size_t operation;
        std::shared_ptr<Buffers::AudioBuffer> source;
        bool process_source;
        OperationFunction on_data;
        std::function<bool()> gate;
        std::function<std::span<const Stretch>()> origin;
        std::shared_ptr<Kakshya::DynamicSoundStream> keep;
        uint32_t keep_channel;
        std::unique_ptr<Queue> queue;
        std::unique_ptr<Marks> marks;

        BufferCapture::CaptureMode mode;
        uint32_t blocks;
        uint32_t window;
        uint32_t hop;

        uint64_t seen { 0 };
        uint64_t pushed { 0 };
        uint64_t expected { std::numeric_limits<uint64_t>::max() };

        std::vector<double> held {};
        std::vector<Run> runs {};
        std::optional<Mark> pending {};
        std::vector<Stretch> delivered {};
        uint64_t taken { 0 };
        bool fresh { false };

        /** One block, on the capture side. False when part of it could not be queued. */
        [[nodiscard]] size_t offer(std::span<const double> data, std::span<const Stretch> read, uint64_t first)
        {
            if (origin) {
                for (const auto& [from, to] : read) {
                    if (!marks->push({ .index = pushed, .first = from, .end = to })) {
                        return data.size();
                    }
                }
            } else if (first != expected && !marks->push({ .index = pushed, .first = first, .end = 0 })) {
                return data.size();
            }

            size_t count = 0;
            while (count < data.size() && queue->push(data[count])) {
                ++count;
            }
            pushed += count;
            expected = first + count;
            return data.size() - count;
        }

        /** Join what the queue holds onto what is already held. */
        void take()
        {
            while (const auto sample = queue->pop()) {
                bool opened = false;
                while (true) {
                    if (!pending) {
                        pending = marks->pop();
                    }
                    if (!pending || pending->index != taken) {
                        break;
                    }
                    if (!opened) {
                        runs.emplace_back();
                        opened = true;
                    }
                    if (pending->end == 0) {
                        runs.back().follows = true;
                        runs.back().first = pending->first;
                    } else {
                        runs.back().read.emplace_back(pending->first, pending->end);
                    }
                    pending.reset();
                }
                held.push_back(*sample);
                ++runs.back().samples;
                ++taken;
                fresh = true;
            }
            if (mode == BufferCapture::CaptureMode::CIRCULAR && held.size() > window) {
                forget(held.size() - window);
            }
        }

        /** Where the oldest count held samples came from, touching stretches joined. */
        [[nodiscard]] std::vector<Stretch> stretches(size_t count) const
        {
            std::vector<Stretch> out;
            const auto add = [&out](Stretch stretch) {
                if (!out.empty() && stretch.first >= out.back().first && stretch.first <= out.back().second) {
                    out.back().second = std::max(out.back().second, stretch.second);
                } else {
                    out.push_back(stretch);
                }
            };
            for (const auto& run : runs) {
                const size_t part = std::min(count, run.samples);
                if (part == 0) {
                    continue;
                }
                if (run.follows) {
                    add({ run.first, run.first + part });
                } else {
                    std::ranges::for_each(run.read, add);
                }
                count -= part;
            }
            return out;
        }

        /** Drop the oldest count held samples. The newest run stays, for what follows it without a mark. */
        void forget(size_t count)
        {
            held.erase(held.begin(), held.begin() + static_cast<std::ptrdiff_t>(count));
            while (count > 0) {
                auto& run = runs.front();
                if (runs.size() > 1 && run.samples <= count) {
                    count -= run.samples;
                    runs.erase(runs.begin());
                    continue;
                }
                run.samples -= count;
                run.first += count;
                count = 0;
            }
        }

        /** The next delivery the capture's settings are satisfied by, if there is one. */
        [[nodiscard]] std::optional<std::vector<double>> next()
        {
            delivered.clear();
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
                delivered = stretches(held.size());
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
            delivered = stretches(size);
            forget(advance);
            return out;
        }
    };

    std::vector<Lane> lanes;
    std::atomic<uint64_t> dropped { 0 };
    std::atomic<bool> failed { false };

    /**
     * Runs one step of a run on behalf of its coroutine, which holds no handlers
     * of its own: MSVC 14.51 fails to compile them there. False once the step has
     * thrown.
     */
    template <typename Step>
    [[nodiscard]] bool guard(Step&& step)
    {
        try {
            std::forward<Step>(step)();
            return true;
        } catch (const std::exception& e) {
            report_failure(e.what());
        } catch (...) {
            report_failure("unknown exception");
        }
        failed.store(true, std::memory_order_release);
        return false;
    }

    /** One block from every lane, on the capture side. */
    void gather(uint32_t cycle)
    {
        for (auto& lane : lanes) {
            if (lane.process_source) {
                lane.source->process_default();
            }
            const auto& data = lane.source->get_data();
            const uint64_t first = lane.seen;
            lane.seen += data.size();

            if (lane.keep) {
                static_cast<void>(lane.keep->append_frames(data, lane.keep_channel));
            }

            const auto read = lane.origin ? lane.origin() : std::span<const Stretch> {};
            const bool sounding = !lane.origin || !read.empty();
            const bool refused = lane.mode == BufferCapture::CaptureMode::TRIGGERED && !(lane.gate && lane.gate());

            if (sounding && !refused) {
                if (const size_t lost = lane.offer(data, read, first); lost > 0) {
                    dropped.fetch_add(lost, std::memory_order_relaxed);
                }
            }

            if (lane.on_data) {
                Kakshya::DataVariant block = std::vector<double>(data.begin(), data.end());
                lane.on_data(block, cycle);
            }
        }
    }
};

void BufferPipeline::execute_capture_to_frame(uint64_t max_cycles)
{
    const auto scheduler = m_scheduler.lock();
    if (!scheduler) {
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
                .origin = op.m_capture.m_origin,
                .keep = op.m_capture.m_keep,
                .keep_channel = op.m_capture.m_keep_channel,
                .queue = std::make_unique<CaptureQueues::Queue>(),
                .marks = std::make_unique<CaptureQueues::Marks>(),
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
    begin_run();

    auto process = std::make_shared<Vruta::GraphicsRoutine>(process_from_queues(m_max_cycles, m_continuous_execution));
    auto capture = std::make_shared<Vruta::SoundRoutine>(capture_into_queues(m_capture_queues, m_scheduler));

    m_capture_routine = capture;

    launch(process);
    scheduler->add_task(std::move(capture), { .subject = held_by_tasks() });
}

uint64_t BufferPipeline::dropped_samples() const
{
    return m_capture_queues ? m_capture_queues->dropped.load(std::memory_order_relaxed) : 0;
}

std::vector<std::pair<uint64_t, uint64_t>> BufferPipeline::capture_stretches(size_t operation) const
{
    if (m_capture_queues) {
        for (const auto& lane : m_capture_queues->lanes) {
            if (lane.operation == operation) {
                return lane.delivered;
            }
        }
    }
    return {};
}

void BufferPipeline::stop_capture()
{
    if (const auto scheduler = m_scheduler.lock(); scheduler && m_capture_routine) {
        scheduler->cancel_task(m_capture_routine);
    }
    m_capture_routine.reset();
}

Vruta::SoundRoutine BufferPipeline::capture_into_queues(
    std::shared_ptr<CaptureQueues> queues, std::weak_ptr<Vruta::TaskScheduler> clock)
{
    auto& promise = co_await Kriya::GetAudioPromise {};
    if (const auto scheduler = clock.lock()) {
        promise.next_buffer_cycle = scheduler->get_current_buffer_cycle();
    }
    uint32_t cycle = 0;

    while (true) {
        co_await BufferDelay { 1 };

        if (promise.should_terminate || !queues->guard([&] { queues->gather(cycle++); })) {
            break;
        }
    }
}

Vruta::GraphicsRoutine BufferPipeline::process_from_queues(uint64_t max_cycles, bool continuous)
{
    const auto run = m_run;
    auto& promise = co_await Kriya::GetGraphicsPromise {};

    const auto queues = m_capture_queues;
    m_data_states.assign(m_operations.size(), DataState::EMPTY);

    uint64_t cycles_executed = 0;
    uint64_t reported = 0;
    const auto running = [&] {
        return cycles_executed < max_cycles
            && (!continuous || m_continuous_execution)
            && !queues->failed.load(std::memory_order_acquire);
    };

    while (running()) {
        co_await FrameDelay { .frames_to_wait = 1 };

        if (promise.should_terminate) {
            break;
        }

        const bool taken = queues->guard([&] {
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
        });
        if (!taken) {
            break;
        }

        while (running()) {
            std::optional<std::vector<std::shared_ptr<Vruta::Routine>>> synchronous_tasks;

            const bool started = queues->guard([&] {
                std::vector<std::optional<std::vector<double>>> ready;
                ready.reserve(queues->lanes.size());
                for (auto& lane : queues->lanes) {
                    ready.push_back(lane.next());
                }
                if (std::ranges::none_of(ready, [](const auto& data) { return data.has_value(); })) {
                    return;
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

                    if (op.get_type() == BufferOperation::OpType::CONDITION) {
                        if (!lets_on(i)) {
                            break;
                        }
                        continue;
                    }

                    if (!BufferOperation::is_process_phase_operation(op)
                        || m_data_states[i] == DataState::CONSUMED
                        || !operation_due(op)) {
                        continue;
                    }

                    process_operation(op, m_current_cycle);
                    m_data_states[i] = DataState::READY;
                }

                synchronous_tasks = dispatch_cycle_branches(true);
            });
            if (!started || !synchronous_tasks) {
                break;
            }

            while (any_active(*synchronous_tasks)) {
                co_await FrameDelay { .frames_to_wait = 1 };
            }

            if (!queues->guard([&] { finish_cycle(); })) {
                break;
            }

            m_current_cycle++;
            cycles_executed++;
        }
    }

    if (run == m_run) {
        stop_capture();
    }

    finish_run(*run);

    while (awaits_last_write(run) && !promise.should_terminate) {
        co_await FrameDelay { .frames_to_wait = 1 };
    }

    leave(*run);
}

}
