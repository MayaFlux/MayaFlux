#include "RootParallelAudioBuffer.hpp"

namespace MayaFlux::Buffers {

RootParallelAudioBuffer::RootParallelAudioBuffer(uint32_t channel_id, uint32_t num_samples)
    : RootAudioBuffer(channel_id, num_samples)
{
    m_preferred_processing_token = ProcessingToken::AUDIO_PARALLEL;
    m_token_enforcement_strategy = TokenEnforcementStrategy::IGNORE;

    reset_ring(get_num_samples());
}

void RootParallelAudioBuffer::reset_ring(uint32_t num_samples)
{
    m_block = std::max<uint32_t>(num_samples, 1U);
    m_ring.assign(static_cast<size_t>(m_block) * k_capacity_blocks, 0.0);
    m_stamps = std::make_unique<std::atomic<uint64_t>[]>(k_capacity_blocks);
    for (uint32_t i = 0; i < k_capacity_blocks; ++i) {
        m_stamps[i].store(k_empty, std::memory_order_relaxed);
    }

    m_started = false;
    m_next = 0;
    m_landed.store(0, std::memory_order_release);
}

void RootParallelAudioBuffer::resize(uint32_t num_samples)
{
    RootAudioBuffer::resize(num_samples);
    reset_ring(num_samples);
}

void RootParallelAudioBuffer::handle_cycle_complete()
{
    const uint64_t block = m_block;

    if (!m_started) {
        m_next = m_playhead.load(std::memory_order_acquire);
        m_origin.store(m_next, std::memory_order_relaxed);
        m_started = true;
    }

    const uint64_t playhead = m_playhead.load(std::memory_order_acquire);
    if (m_next < playhead) {
        const uint64_t origin = m_origin.load(std::memory_order_relaxed);
        const uint64_t resume = origin + (playhead - origin + block - 1) / block * block;
        m_skipped.fetch_add((resume - m_next) / block, std::memory_order_relaxed);
        m_next = resume;
    }

    const uint64_t limit = playhead + block * k_capacity_blocks;
    if (m_next + block > limit) {
        m_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    const uint64_t index = (m_next - m_origin.load(std::memory_order_relaxed)) / block;
    const auto slot = static_cast<size_t>(index % k_capacity_blocks);
    const auto destination = m_ring.begin() + static_cast<std::ptrdiff_t>(slot * block);

    const auto& mix = get_data();
    const size_t copied = std::min<size_t>(mix.size(), block);
    std::copy_n(mix.begin(), copied, destination);
    std::fill(destination + static_cast<std::ptrdiff_t>(copied), destination + static_cast<std::ptrdiff_t>(block), 0.0);

    m_stamps[slot].store(m_next, std::memory_order_release);
    m_next += block;
    m_landed.store(m_next, std::memory_order_release);
}

std::span<const double> RootParallelAudioBuffer::read_at(uint64_t position, uint32_t frames)
{
    if (m_scratch.size() < frames) {
        m_scratch.resize(frames);
    }
    const std::span<double> out(m_scratch.data(), frames);

    bool complete = true;
    const uint64_t landed = m_landed.load(std::memory_order_acquire);

    if (landed == 0) {
        std::ranges::fill(out, 0.0);
        complete = frames == 0;
    } else {
        const uint64_t block = m_block;
        const uint64_t origin = m_origin.load(std::memory_order_relaxed);
        size_t done = 0;

        while (done < frames) {
            const uint64_t at = position + done;
            const size_t remaining = frames - done;

            if (at < origin) {
                const auto run = static_cast<size_t>(std::min<uint64_t>(remaining, origin - at));
                std::fill_n(out.begin() + static_cast<std::ptrdiff_t>(done), run, 0.0);
                complete = false;
                done += run;
                continue;
            }

            const uint64_t index = (at - origin) / block;
            const uint64_t start = origin + index * block;
            const auto offset = static_cast<size_t>(at - start);
            const size_t run = std::min<size_t>(remaining, block - offset);
            const auto slot = static_cast<size_t>(index % k_capacity_blocks);
            const auto target = out.begin() + static_cast<std::ptrdiff_t>(done);

            if (m_stamps[slot].load(std::memory_order_acquire) == start) {
                std::copy_n(m_ring.begin() + static_cast<std::ptrdiff_t>(slot * block + offset), run, target);
                m_generation = index + 1;
            } else {
                std::fill_n(target, run, 0.0);
                complete = false;
            }

            done += run;
        }
    }

    m_playhead.store(position + frames, std::memory_order_release);

    if (!complete) {
        m_late.fetch_add(1, std::memory_order_relaxed);
    }

    return out;
}

std::span<const double> RootParallelAudioBuffer::read_block()
{
    return read_at(m_playhead.load(std::memory_order_relaxed), m_block);
}

uint64_t RootParallelAudioBuffer::landed_end() const
{
    return m_landed.load(std::memory_order_acquire);
}

uint64_t RootParallelAudioBuffer::playhead() const
{
    return m_playhead.load(std::memory_order_acquire);
}

uint64_t RootParallelAudioBuffer::block_generation() const
{
    return m_generation;
}

uint64_t RootParallelAudioBuffer::late_reads() const
{
    return m_late.load(std::memory_order_relaxed);
}

uint64_t RootParallelAudioBuffer::dropped_blocks() const
{
    return m_dropped.load(std::memory_order_relaxed);
}

uint64_t RootParallelAudioBuffer::skipped_blocks() const
{
    return m_skipped.load(std::memory_order_relaxed);
}

}
