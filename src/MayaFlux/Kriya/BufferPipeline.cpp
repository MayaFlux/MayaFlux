#include "BufferPipeline.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/BufferProcessingChain.hpp"
#include "MayaFlux/Buffers/Staging/AudioWriteProcessor.hpp"
#include "MayaFlux/Buffers/Staging/DataReadProcessor.hpp"
#include "MayaFlux/Buffers/Staging/DataWriteProcessor.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"

namespace MayaFlux::Kriya {

BufferPipeline::BufferPipeline(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    std::shared_ptr<Buffers::BufferManager> buffer_manager,
    std::shared_ptr<IO::IOManager> io_manager)
    : m_buffer_manager(std::move(buffer_manager))
    , m_io_manager(std::move(io_manager))
    , m_scheduler(scheduler)
{
}

BufferPipeline::~BufferPipeline()
{
    stop_capture();

    for (auto& [key, entry] : m_readers) {
        entry.buffer->get_processing_chain()->remove_processor(entry.processor, entry.buffer);
    }

    if (!m_buffer_manager) {
        return;
    }

    for (auto& op : m_operations) {
        if (op.m_attached_processor) {
            const bool detachable = op.get_type() == BufferOperation::OpType::ROUTE
                || op.get_type() == BufferOperation::OpType::LOAD
                || op.get_type() == BufferOperation::OpType::FUSE
                || op.get_type() == BufferOperation::OpType::MODIFY;

            if (detachable && op.m_target_audio_buffer) {
                m_buffer_manager->remove_processor(op.m_attached_processor, op.m_target_audio_buffer);
            }
            if (detachable && op.m_target_graphics_buffer) {
                m_buffer_manager->remove_processor(op.m_attached_processor, op.m_target_graphics_buffer);
            }
            op.m_attached_processor = nullptr;
        }
    }
}

BufferPipeline& BufferPipeline::with_lifecycle(
    std::function<void(uint32_t)> on_cycle_start,
    std::function<void(uint32_t)> on_cycle_end)
{
    m_cycle_start_callback = std::move(on_cycle_start);
    m_cycle_end_callback = std::move(on_cycle_end);
    return *this;
}

void BufferPipeline::execute_buffer_rate(uint64_t max_cycles)
{
    if (m_scheduler.expired()) {
        error<std::runtime_error>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Pipeline requires scheduler for execution");
    }

    if (max_cycles == 0) {
        max_cycles = UINT64_MAX;
        m_continuous_execution = true;
    }
    m_max_cycles = max_cycles;

    begin_run();
    launch(std::make_shared<Vruta::SoundRoutine>(execute_internal(max_cycles, 0)));
}

void BufferPipeline::execute_frame_rate(uint64_t max_cycles, uint64_t frames_per_operation)
{
    if (m_scheduler.expired()) {
        error<std::runtime_error>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Pipeline requires scheduler for execution");
    }

    if (max_cycles == 0) {
        max_cycles = UINT64_MAX;
        m_continuous_execution = true;
    }
    m_max_cycles = max_cycles;

    begin_run();
    launch(std::make_shared<Vruta::GraphicsRoutine>(execute_frame_internal(max_cycles, frames_per_operation)));
}

void BufferPipeline::execute_once()
{
    if (m_scheduler.expired()) {
        error<std::runtime_error>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Pipeline requires scheduler for execution");
    }
    m_max_cycles = 1;
    begin_run();
    launch(std::make_shared<Vruta::SoundRoutine>(execute_internal(1, 0)));
}

void BufferPipeline::execute_for_cycles(uint64_t cycles)
{
    if (m_scheduler.expired()) {
        error<std::runtime_error>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Pipeline requires scheduler for execution");
    }

    if (cycles == 0) {
        cycles = UINT64_MAX;
        m_continuous_execution = true;
    }
    m_max_cycles = cycles;
    begin_run();
    launch(std::make_shared<Vruta::SoundRoutine>(execute_internal(cycles, 0)));
}

void BufferPipeline::execute_continuous()
{
    m_continuous_execution = true;
    execute_for_cycles(0);
}

void BufferPipeline::execute_scheduled(
    uint64_t max_cycles,
    uint64_t samples_per_operation)
{
    if (m_scheduler.expired()) {
        error<std::runtime_error>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Pipeline must have scheduler for scheduled execution");
    }

    if (max_cycles == 0) {
        max_cycles = UINT64_MAX;
        m_continuous_execution = true;
    }

    m_max_cycles = max_cycles;

    begin_run();
    launch(std::make_shared<Vruta::SoundRoutine>(execute_internal(max_cycles, samples_per_operation)));
}

void BufferPipeline::execute_scheduled_at_rate(
    uint32_t max_cycles,
    double seconds_per_operation)
{
    if (m_scheduler.expired()) {
        error<std::runtime_error>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Pipeline must have scheduler for scheduled execution");
    }

    if (const auto scheduler = m_scheduler.lock()) {
        execute_scheduled(max_cycles, scheduler->seconds_to_samples(seconds_per_operation));
    }
}

void BufferPipeline::end()
{
    m_continuous_execution = false;
    stop_capture();

    const auto routine = std::move(m_routine);
    const auto run = m_run;

    if (!routine) {
        return;
    }

    const bool running = routine->is_active() && run && !run->finished.exchange(true);

    if (const auto scheduler = m_scheduler.lock()) {
        scheduler->cancel_task(routine);
    }

    if (running) {
        silence_output();
        if (m_on_complete) {
            m_on_complete();
        }
    }
}

void BufferPipeline::launch(const std::shared_ptr<Vruta::Routine>& routine)
{
    m_routine = routine;
    m_run->routine = routine;
    if (!m_run->is_branch) {
        routine->set_state(RunningPipeline { weak_from_this() });
    }
    routine->on_complete([pipeline = weak_from_this(), run = m_run] {
        if (const auto ended = pipeline.lock()) {
            if (run == ended->m_run) {
                ended->silence_output();
            }
            ended->finish_run(*run);
        }
    });
    if (const auto scheduler = m_scheduler.lock()) {
        scheduler->add_task(routine, { .subject = held_by_tasks() });
    }
}

std::shared_ptr<void> BufferPipeline::held_by_tasks()
{
    auto subject = m_subject.lock();
    return subject ? subject : shared_from_this();
}

void BufferPipeline::leave(const Run& run)
{
    if (const auto scheduler = m_scheduler.lock()) {
        scheduler->cancel_task(run.routine.lock());
    }
}

void BufferPipeline::silence_output()
{
    if (m_output) {
        std::ranges::fill(m_output->get_data(), 0.0);
    }
}

bool BufferPipeline::is_running() const
{
    return !m_scheduler.expired() && m_routine && m_routine->is_active() && !m_routine->get_should_terminate() && m_run && !m_run->finished.load();
}

void BufferPipeline::begin_run(bool is_branch)
{
    auto run = std::make_shared<Run>();
    run->is_branch = is_branch;
    m_run = std::move(run);
}

void BufferPipeline::finish_run(Run& run)
{
    if (!run.finished.exchange(true) && m_on_complete) {
        Vruta::invoke_routine_completion(m_on_complete);
    }
}

void BufferPipeline::report_failure(std::string_view reason)
{
    MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
        "BufferPipeline stopped: {}", reason);
}

bool BufferPipeline::has_pending_writes() const
{
    const bool own = std::ranges::any_of(m_operations, [](const BufferOperation& op) {
        if (const auto audio = std::dynamic_pointer_cast<Buffers::AudioWriteProcessor>(op.m_attached_processor)) {
            return audio->has_pending();
        }
        const auto graphics = std::dynamic_pointer_cast<Buffers::DataWriteProcessor>(op.m_attached_processor);
        return graphics && graphics->has_pending();
    });

    return own || std::ranges::any_of(m_branches, [](const BranchInfo& branch) {
        return branch.pipeline->has_pending_writes();
    });
}

bool BufferPipeline::awaits_last_write(const std::shared_ptr<Run>& run) const
{
    return run == m_run && !run->is_branch && has_pending_writes();
}

void BufferPipeline::mark_data_consumed(uint32_t operation_index)
{
    if (operation_index < m_data_states.size()) {
        m_data_states[operation_index] = DataState::CONSUMED;
    }
}

std::vector<std::shared_ptr<BufferPipeline>> BufferPipeline::branches() const
{
    std::vector<std::shared_ptr<BufferPipeline>> pipelines;
    pipelines.reserve(m_branches.size());
    for (const auto& branch : m_branches) {
        pipelines.push_back(branch.pipeline);
    }
    return pipelines;
}

bool BufferPipeline::has_pending_data() const
{
    return std::ranges::any_of(m_data_states,
        [](DataState state) { return state == DataState::READY; });
}

BufferPipeline& BufferPipeline::on_complete(std::function<void()> cb)
{
    m_on_complete = std::move(cb);
    return *this;
}

Vruta::SoundRoutine BufferPipeline::execute_internal(uint64_t max_cycles, uint64_t samples_per_operation)
{
    prepare_displays();

    switch (m_execution_strategy) {
    case ExecutionStrategy::PHASED:
        return execute_phased(max_cycles, samples_per_operation);

    case ExecutionStrategy::STREAMING:
        return execute_streaming(max_cycles, samples_per_operation);

    default:
        error<std::runtime_error>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Unknown execution strategy in BufferPipeline");
    }
}

namespace {

    bool recording_arguments_valid(
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Kakshya::DynamicSoundStream>& stream)
    {
        if (scheduler && buffer_manager && stream) {
            return true;
        }
        MF_ERROR(Journal::Component::Kriya, Journal::Context::BufferManagement,
            "recording requires a scheduler, a buffer manager and a stream");
        return false;
    }

    std::shared_ptr<BufferPipeline> run_recording(
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
        const std::shared_ptr<Buffers::AudioBuffer>& listener,
        uint32_t input_channel,
        uint64_t cycles,
        std::optional<uint32_t> monitor,
        uint32_t stream_channel)
    {
        auto pipeline = BufferPipeline::create(scheduler, buffer_manager);
        pipeline >> BufferOperation::capture_from(listener).for_cycles(1)
            >> BufferOperation::route_to_container(stream, stream_channel);
        pipeline->on_complete([buffer_manager, listener, input_channel, monitor] {
            buffer_manager->unregister_input_listener(listener, input_channel);
            if (monitor) {
                buffer_manager->remove_buffer(listener, Buffers::ProcessingToken::AUDIO_BACKEND, *monitor);
            }
        });
        pipeline->execute_buffer_rate(cycles);
        return pipeline;
    }

}

std::pair<std::shared_ptr<BufferPipeline>, std::shared_ptr<Buffers::AudioBuffer>> record(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    uint32_t input_channel,
    uint64_t cycles,
    std::optional<uint32_t> monitor,
    uint32_t stream_channel)
{
    if (!recording_arguments_valid(scheduler, buffer_manager, stream)) {
        return { nullptr, nullptr };
    }

    auto listener = BufferOperation::capture_input_from(buffer_manager, input_channel, monitor).get_audio_buffer();
    auto pipeline = run_recording(scheduler, buffer_manager, stream, listener, input_channel, cycles, monitor, stream_channel);

    return { std::move(pipeline), std::move(listener) };
}

std::shared_ptr<BufferPipeline> record_into(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    const std::shared_ptr<Buffers::AudioBuffer>& listener,
    uint32_t input_channel,
    uint64_t cycles,
    std::optional<uint32_t> monitor,
    uint32_t stream_channel)
{
    if (!listener || !recording_arguments_valid(scheduler, buffer_manager, stream)) {
        return nullptr;
    }

    buffer_manager->register_input_listener(listener, input_channel);
    if (monitor) {
        buffer_manager->add_buffer(listener, Buffers::ProcessingToken::AUDIO_BACKEND, *monitor);
    }

    return run_recording(scheduler, buffer_manager, stream, listener, input_channel, cycles, monitor, stream_channel);
}

}
