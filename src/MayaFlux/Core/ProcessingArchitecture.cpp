#include "ProcessingArchitecture.hpp"

#include "MayaFlux/Core/Windowing/WindowManager.hpp"
#include "MayaFlux/Journal/Archivist.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Root/RootParallelAudioBuffer.hpp"
#include "MayaFlux/Nodes/NodeGraphManager.hpp"

#include "MayaFlux/Vruta/Scheduler.hpp"

#include "MayaFlux/Core/Input/InputManager.hpp"

namespace MayaFlux::Core {

BufferProcessingHandle::BufferProcessingHandle(
    std::shared_ptr<Buffers::BufferManager> manager,
    Buffers::ProcessingToken token)
    : m_manager(std::move(manager))
    , m_token(token)
    , m_locked(false)
{
}

void BufferProcessingHandle::ensure_valid() const
{
    if (!m_manager) {
        fatal(Journal::Component::Core, Journal::Context::BufferProcessing,
            std::source_location::current(),
            "Invalid buffer processing handle: BufferManager is null");
    }
}

void BufferProcessingHandle::acquire_write_lock()
{
    if (!m_locked) {
        m_locked = true;
    }
}

BufferProcessingHandle BufferProcessingHandle::for_token(Buffers::ProcessingToken token) const
{
    ensure_valid();
    return BufferProcessingHandle(m_manager, token);
}

uint32_t BufferProcessingHandle::channel_count() const
{
    ensure_valid();
    return m_manager->get_num_channels(m_token);
}

void BufferProcessingHandle::process(uint32_t processing_units)
{
    ensure_valid();
    m_manager->process_token(m_token, processing_units);
}

void BufferProcessingHandle::process_channel(uint32_t channel, uint32_t processing_units)
{
    ensure_valid();
    m_manager->process_channel(m_token, channel, processing_units);
}

void BufferProcessingHandle::process_channel_with_node_data(
    uint32_t channel,
    uint32_t processing_units,
    const std::vector<double>& node_data)
{
    ensure_valid();
    m_manager->process_channel(m_token, channel, processing_units, node_data);
}

void BufferProcessingHandle::destroy_window(const std::shared_ptr<Core::Window>& window)
{
    ensure_valid();
    m_manager->get_root_graphics_buffer(m_token)->detach_window(window);
}

void BufferProcessingHandle::process_input(double* input_data, uint32_t num_channels, uint32_t num_frames)
{
    m_manager->process_input(input_data, num_channels, num_frames);
}

std::span<const double> BufferProcessingHandle::read_channel_data(uint32_t channel) const
{
    ensure_valid();
    return m_manager->get_buffer_data(m_token, channel);
}

std::span<const double> BufferProcessingHandle::read_channel_block(uint32_t channel) const
{
    ensure_valid();
    return m_manager->get_root_audio_buffer(m_token, channel)->read_block();
}

std::span<const double> BufferProcessingHandle::read_channel_block_at(uint32_t channel, uint64_t position, uint32_t frames) const
{
    ensure_valid();
    auto root = m_manager->get_root_audio_buffer(m_token, channel);
    if (auto parallel = std::dynamic_pointer_cast<Buffers::RootParallelAudioBuffer>(root)) {
        return parallel->read_at(position, frames);
    }
    return root->read_block();
}

bool BufferProcessingHandle::parallel_has_landed(uint64_t position, uint32_t channels) const
{
    ensure_valid();
    if (m_token != Buffers::ProcessingToken::AUDIO_PARALLEL || channels == 0) {
        return false;
    }

    const uint64_t lead = static_cast<uint64_t>(m_manager->get_parallel_lead_blocks()) * m_manager->get_buffer_size(m_token);

    for (uint32_t channel = 0; channel < channels; ++channel) {
        auto parallel = std::dynamic_pointer_cast<Buffers::RootParallelAudioBuffer>(
            m_manager->get_root_audio_buffer(m_token, channel));
        if (!parallel || parallel->landed_end() < position + lead) {
            return false;
        }
    }
    return true;
}

bool BufferProcessingHandle::parallel_wants_block() const
{
    ensure_valid();
    if (m_token != Buffers::ProcessingToken::AUDIO_PARALLEL) {
        return false;
    }

    const uint32_t channels = m_manager->get_num_channels(m_token);
    if (channels == 0) {
        return false;
    }

    const uint64_t lead = static_cast<uint64_t>(m_manager->get_parallel_lead_blocks()) * m_manager->get_buffer_size(m_token);

    for (uint32_t channel = 0; channel < channels; ++channel) {
        auto parallel = std::dynamic_pointer_cast<Buffers::RootParallelAudioBuffer>(
            m_manager->get_root_audio_buffer(m_token, channel));
        if (!parallel) {
            continue;
        }
        const uint64_t landed = parallel->landed_end();
        const uint64_t playhead = parallel->playhead();
        const uint64_t ahead = landed > playhead ? landed - playhead : 0;
        if (ahead < lead) {
            return true;
        }
    }
    return false;
}

uint32_t BufferProcessingHandle::parallel_lead_blocks() const
{
    ensure_valid();
    return m_manager->get_parallel_lead_blocks();
}

std::span<double> BufferProcessingHandle::write_channel_data(uint32_t channel)
{
    ensure_valid();
    acquire_write_lock();
    return m_manager->get_buffer_data(m_token, channel);
}

void BufferProcessingHandle::update_routing_states()
{
    ensure_valid();
    m_manager->update_routing_states(m_token);
}

void BufferProcessingHandle::cleanup_completed_routing()
{
    ensure_valid();
    m_manager->cleanup_completed_routing(m_token);
}

void BufferProcessingHandle::setup_channels(uint32_t num_channels, uint32_t buffer_size)
{
    ensure_valid();
    m_manager->validate_num_channels(m_token, num_channels, buffer_size);
}

NodeProcessingHandle::NodeProcessingHandle(
    std::shared_ptr<Nodes::NodeGraphManager> manager,
    Nodes::ProcessingToken token)
    : m_manager(std::move(manager))
    , m_token(token)
{
}

void NodeProcessingHandle::process(uint32_t num_samples)
{
    m_manager->process_token(m_token, num_samples);
}

std::vector<double> NodeProcessingHandle::process_channel(uint32_t channel, uint32_t num_samples)
{
    return m_manager->process_channel(m_token, channel, num_samples);
}

double NodeProcessingHandle::process_sample(uint32_t channel)
{
    return m_manager->process_sample(m_token, channel);
}

std::vector<std::vector<double>> NodeProcessingHandle::process_audio_networks(uint32_t num_samples, uint32_t channel)
{
    return m_manager->process_audio_networks(m_token, num_samples, channel);
}

void NodeProcessingHandle::update_routing_states()
{
    m_manager->update_routing_states_for_cycle(m_token);
}

void NodeProcessingHandle::cleanup_completed_routing()
{
    m_manager->cleanup_completed_routing(m_token);
}

TaskSchedulerHandle::TaskSchedulerHandle(
    std::shared_ptr<Vruta::TaskScheduler> task_manager,
    Vruta::ProcessingToken token)
    : m_scheduler(std::move(task_manager))
    , m_token(token)
{
    if (!m_scheduler) {
        fatal(Journal::Component::Core, Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "TaskSchedulerHandle requires valid TaskScheduler");
    }
}

void TaskSchedulerHandle::register_token_processor(Vruta::token_processing_func_t processor)
{
    m_scheduler->register_token_processor(m_token, std::move(processor));
}

void TaskSchedulerHandle::register_clock(Vruta::ProcessingToken token, std::shared_ptr<Vruta::IClock> clock)
{
    m_scheduler->register_clock(token, std::move(clock));
}

void TaskSchedulerHandle::process(uint64_t processing_units)
{
    m_scheduler->process_token(m_token, processing_units);
}

void TaskSchedulerHandle::process_buffer_cycle()
{
    m_scheduler->process_buffer_cycle_tasks();
}

WindowManagerHandle::WindowManagerHandle(std::shared_ptr<Core::WindowManager> window_manager)
    : m_window_manager(std::move(window_manager))
{
}

void WindowManagerHandle::process()
{
    if (m_window_manager) {
        m_window_manager->process();
    }
}

std::vector<std::shared_ptr<Core::Window>> WindowManagerHandle::get_processing_windows() const
{
    if (m_window_manager) {
        return m_window_manager->get_processing_windows();
    }
    return {};
}

InputManagerHandle::InputManagerHandle(std::shared_ptr<InputManager> input_manager)
    : m_input_manager(std::move(input_manager))
{
}

void InputManagerHandle::start()
{
    if (m_input_manager) {
        m_input_manager->start();
    }
}

void InputManagerHandle::stop()
{
    if (m_input_manager) {
        m_input_manager->stop();
    }
}

void InputManagerHandle::unregister()
{
    if (m_input_manager) {
        m_input_manager->unregister_all_nodes();
    }
}

void InputManagerHandle::enqueue_input(const InputValue& value)
{
    if (m_input_manager) {
        m_input_manager->enqueue(value);
    }
}

void InputManagerHandle::on_device_change(const InputDeviceInfo& info, bool connected)
{
    if (m_input_manager) {
        m_input_manager->on_device_change(info, connected);
    }
}

void InputManagerHandle::setup_osc_bridge(const OSCConfigInfo& config)
{
    if (m_input_manager) {
        m_input_manager->setup_osc_bridge(config);
    }
}

SubsystemProcessingHandle::SubsystemProcessingHandle(
    std::shared_ptr<Buffers::BufferManager> buffer_manager,
    std::shared_ptr<Nodes::NodeGraphManager> node_manager,
    std::shared_ptr<Vruta::TaskScheduler> task_scheduler,
    std::shared_ptr<WindowManager> window_manager,
    std::shared_ptr<InputManager> input_manager,
    SubsystemTokens tokens)
    : buffers(std::move(buffer_manager), tokens.Buffer)
    , nodes(std::move(node_manager), tokens.Node)
    , tasks(std::move(task_scheduler), tokens.Task)
    , windows(std::move(window_manager))
    , inputs(std::move(input_manager))
    , m_tokens(tokens)
{
}

}
