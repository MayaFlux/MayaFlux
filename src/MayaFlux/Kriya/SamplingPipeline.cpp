#include "SamplingPipeline.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferManager.hpp"

#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kriya/Awaiters/DelayAwaiters.hpp"
#include "MayaFlux/Kriya/Awaiters/GetPromise.hpp"
#include "MayaFlux/Vruta/ChronUtils.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Kriya {

namespace {

    /** @brief Blocks without a sound before a sampler counts as silent, so its last one is heard. */
    constexpr uint32_t k_quiet_blocks = 3;

    /** @brief Runs while a voice sounds. What its task holds goes when it returns. */
    Vruta::SoundRoutine until_silent(
        std::shared_ptr<Buffers::StreamSliceProcessor> voices,
        std::shared_ptr<BufferPipeline> pipeline,
        std::shared_ptr<std::atomic<bool>> watched,
        uint64_t now)
    {
        auto& promise = co_await GetAudioPromise {};
        promise.next_buffer_cycle = now;
        const auto sounding = [&] { return pipeline->is_running() && voices->any_active(); };

        uint32_t quiet = 0;
        while (!promise.should_terminate) {
            co_await BufferDelay { 1 };
            quiet = sounding() ? 0 : quiet + 1;
            if (quiet < k_quiet_blocks) {
                continue;
            }
            watched->store(false);
            if (!sounding() || watched->exchange(true)) {
                co_return;
            }
            quiet = 0;
        }
    }

} // namespace

SamplingPipeline::SamplingPipeline(
    std::shared_ptr<Kakshya::DynamicSoundStream> stream,
    Buffers::BufferManager& mgr,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    uint32_t channel,
    uint32_t buf_size)
    : m_stream(std::move(stream))
    , m_processor(std::make_shared<Buffers::StreamSliceProcessor>())
    , m_mgr(mgr)
    , m_capture(nullptr)
    , m_scheduler(scheduler)
    , m_channel(channel)
    , m_buf_size(buf_size)
{
    m_buffer = std::make_shared<Buffers::AudioBuffer>(channel, buf_size);

    m_buffer->set_default_processor(m_processor);

    m_capture = CaptureBuilder(m_buffer);
    m_capture.on_capture_processing().for_cycles(1);

    m_pipeline = BufferPipeline::create(scheduler);
    m_pipeline->m_output = m_buffer;
}

SamplingPipeline::~SamplingPipeline()
{
    if (m_built) {
        m_pipeline->end();
        m_mgr.remove_supplied_buffer(m_buffer,
            Buffers::ProcessingToken::AUDIO_BACKEND, m_channel);
    }
}

BufferPipeline& SamplingPipeline::pipeline()
{
    return *m_pipeline;
}

CaptureBuilder& SamplingPipeline::capture()
{
    return m_capture;
}

void SamplingPipeline::build()
{
    if (m_built)
        return;

    m_mgr.supply_buffer_to(m_buffer,
        Buffers::ProcessingToken::AUDIO_BACKEND, m_channel, 1.0, true);

    m_pipeline >> static_cast<BufferOperation>(m_capture);

    m_pipeline->execute_buffer_rate(0);

    m_built = true;
}

void SamplingPipeline::build_for(uint64_t milliseconds)
{
    if (m_built)
        return;

    m_mgr.supply_buffer_to(m_buffer,
        Buffers::ProcessingToken::AUDIO_BACKEND, m_channel, 1.0, true);

    m_pipeline >> static_cast<BufferOperation>(m_capture);

    const double seconds = static_cast<double>(milliseconds) / 1000.0;
    const uint64_t cycles = Vruta::seconds_to_blocks(
        seconds, m_mgr.get_sample_rate(), m_mgr.get_buffer_size(Buffers::ProcessingToken::AUDIO_BACKEND));

    m_pipeline->execute_buffer_rate(cycles);

    m_built = true;
}

void SamplingPipeline::rebuild_for(uint64_t milliseconds)
{
    if (!m_built) {
        MF_WARN(Journal::Component::Kriya, Journal::Context::Configuration,
            "SamplingPipeline::rebuild_for called before build. Use build_for instead to avoid redundant setup.");
        return;
    }
    m_pipeline->stop_continuous();

    const double seconds = static_cast<double>(milliseconds) / 1000.0;
    const uint64_t cycles = Vruta::seconds_to_blocks(
        seconds, m_mgr.get_sample_rate(), m_mgr.get_buffer_size(Buffers::ProcessingToken::AUDIO_BACKEND));

    m_pipeline->execute_buffer_rate(cycles);
}

void SamplingPipeline::play(size_t index)
{
    if (index >= m_processor->slot_count()) {
        MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
            "SamplingPipeline::play index {} exceeds slot count {}", index, m_processor->slot_count());
        return;
    }

    m_processor->reload(index);
    m_processor->bind(index);
    hold_until_silent();
}

void SamplingPipeline::play(size_t index, Kakshya::StreamSlice slice)
{
    m_processor->load(index, std::move(slice));
    if (!m_built) {
        build();
    }

    m_processor->bind(index);
    hold_until_silent();
}

void SamplingPipeline::play_continuous(size_t index)
{
    if (index >= m_processor->slot_count()) {
        MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
            "SamplingPipeline::play_continuous index {} exceeds slot count {}", index, m_processor->slot_count());
        return;
    }

    m_processor->slice(index).looping = true;
    m_processor->reload(index);
    m_processor->bind(index);
    hold_until_silent();
}

void SamplingPipeline::play_continuous(size_t index, Kakshya::StreamSlice slice)
{
    slice.looping = true;
    m_processor->load(index, std::move(slice));

    if (!m_built) {
        build();
    }

    m_processor->bind(index);
    hold_until_silent();
}

void SamplingPipeline::hold_until_silent()
{
    const auto scheduler = m_scheduler.lock();
    if (!scheduler || !m_kept || m_watched->exchange(true)) {
        return;
    }
    scheduler->add_task(
        std::make_shared<Vruta::SoundRoutine>(until_silent(m_processor, m_pipeline, m_watched, scheduler->get_current_buffer_cycle())),
        { .subject = shared_from_this() });
}

void SamplingPipeline::trigger(size_t index, uint32_t offset)
{
    if (index >= m_processor->slot_count()) {
        MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
            "SamplingPipeline::trigger index {} exceeds slot count {}", index, m_processor->slot_count());
        return;
    }

    m_processor->bind(index, offset);
}

std::optional<size_t> SamplingPipeline::start(const Kakshya::Region& region, uint32_t offset)
{
    return m_processor->start(region, offset);
}

std::optional<size_t> SamplingPipeline::start(const Kakshya::Region& region, uint32_t offset, double level)
{
    return m_processor->start(region, offset, level);
}

void SamplingPipeline::set_release(uint32_t frames)
{
    m_processor->set_release(frames);
}

void SamplingPipeline::stop(size_t index)
{
    if (index >= m_processor->slot_count()) {
        MF_WARN(Journal::Component::Kriya, Journal::Context::Configuration,
            "SamplingPipeline::stop index {} exceeds slot count {}", index, m_processor->slot_count());
        return;
    }
    m_processor->unbind(index);
}

Kakshya::StreamSlice& SamplingPipeline::slice(size_t index)
{
    return m_processor->slice(index);
}

} // namespace MayaFlux::Kriya
