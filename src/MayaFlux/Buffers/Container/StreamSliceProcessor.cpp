#include "StreamSliceProcessor.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Buffers {

namespace {

    void apply_slice(const Kakshya::StreamSlice& slice, Kakshya::CursorAccessProcessor& proc)
    {
        proc.set_loop_region(slice.start_frame(), slice.end_frame() + 1);
        proc.set_looping(slice.looping);
        proc.set_speed(slice.speed);
        proc.set_time_map(slice.time_map);
        proc.set_repeat(slice.repeat);

        if (slice.loop_count != proc.loop_count())
            proc.set_loop_count(slice.loop_count);
    }

}

void StreamSliceProcessor::on_attach(const std::shared_ptr<Buffer>& buffer)
{
    auto audio = std::dynamic_pointer_cast<AudioBuffer>(buffer);
    if (!audio) {
        MF_RT_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "StreamSliceProcessor requires an AudioBuffer");
        return;
    }
    m_frames_per_block = static_cast<uint32_t>(audio->get_num_samples());
}

void StreamSliceProcessor::on_detach(const std::shared_ptr<Buffer>&)
{
    for (size_t i = 0; i < m_slots.size(); ++i)
        detach_slot(i);
}

bool StreamSliceProcessor::is_compatible_with(const std::shared_ptr<Buffer>& buffer) const
{
    return std::dynamic_pointer_cast<AudioBuffer>(buffer) != nullptr;
}

void StreamSliceProcessor::detach_slot(size_t index)
{
    auto& slot = m_slots[index];
    if (slot.slice.stream) {
        if (slot.proc)
            slot.proc->on_detach(slot.slice.stream);
        if (slot.fading.proc)
            slot.fading.proc->on_detach(slot.slice.stream);
    }
    slot = {};
}

std::shared_ptr<Kakshya::CursorAccessProcessor> StreamSliceProcessor::make_reader(size_t index, const Kakshya::StreamSlice& slice)
{
    auto proc = std::make_shared<Kakshya::CursorAccessProcessor>(m_frames_per_block);
    apply_slice(slice, *proc);

    proc->set_on_end([this, index, self = proc.get()] {
        if (m_slots[index].proc.get() != self)
            return;
        m_slots[index].slice.active = false;
        if (m_on_end)
            m_on_end(index);
    });

    proc->on_attach(slice.stream);
    return proc;
}

void StreamSliceProcessor::load(size_t index, Kakshya::StreamSlice slice)
{
    if (m_frames_per_block == 0) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "StreamSliceProcessor::load called before attachment to a buffer -- attach first");
        return;
    }

    if (!slice.stream)
        return;

    if (index > m_slots.size()) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::Configuration,
            "StreamSliceProcessor::load index {} exceeds slot count {}; use {} for next available",
            index, m_slots.size(), m_slots.size());
    }

    if (index >= m_slots.size())
        m_slots.resize(index + 1);

    detach_slot(index);

    slice.active = false;
    slice.index = static_cast<uint8_t>(index);

    m_slots[index].proc = make_reader(index, slice);
    if (m_release > 0)
        m_slots[index].fading.proc = make_reader(index, slice);

    m_slots[index].slice = std::move(slice);
}

void StreamSliceProcessor::bind(size_t index, uint32_t offset)
{
    if (index >= m_slots.size() || !m_slots[index].proc)
        return;

    apply_slice(m_slots[index].slice, *m_slots[index].proc);
    m_slots[index].proc->reset();
    m_slots[index].played = 0;
    m_slots[index].offset = offset;
    m_slots[index].started = ++m_starts;
    m_slots[index].slice.active = true;
}

std::optional<size_t> StreamSliceProcessor::idle_or_oldest() const
{
    std::optional<size_t> oldest;
    for (size_t i = 0; i < m_slots.size(); ++i) {
        const auto& slot = m_slots[i];
        if (!slot.proc)
            continue;
        if (!slot.slice.active)
            return i;
        if (!oldest || slot.started < m_slots[*oldest].started)
            oldest = i;
    }
    return oldest;
}

std::optional<size_t> StreamSliceProcessor::start(const Kakshya::Region& region, uint32_t offset)
{
    const auto index = idle_or_oldest();
    if (!index)
        return std::nullopt;

    auto& slot = m_slots[*index];
    if (m_release > 0 && slot.fading.proc && slot.slice.active && slot.played > 0) {
        std::swap(slot.proc, slot.fading.proc);
        slot.fading.envelope = slot.slice.envelope;
        slot.fading.source_channel = slot.slice.source_channel;
        slot.fading.scale = slot.slice.scale;
        slot.fading.played = slot.played;
        slot.fading.offset = offset;
        slot.fading.length = m_release;
        slot.fading.left = m_release;
    }

    slot.slice.region.start_coordinates = region.start_coordinates;
    slot.slice.region.end_coordinates = region.end_coordinates;
    bind(*index, offset);
    return index;
}

std::optional<size_t> StreamSliceProcessor::start(const Kakshya::Region& region, uint32_t offset, double level)
{
    const auto index = start(region, offset);
    if (index)
        m_slots[*index].slice.scale = level;
    return index;
}

std::optional<size_t> StreamSliceProcessor::start(const Kakshya::Region& region, uint32_t offset, double level,
    std::shared_ptr<const Kinesis::TimeMap> envelope)
{
    const auto index = start(region, offset, level);
    if (index && envelope)
        m_slots[*index].slice.envelope = std::move(envelope);
    return index;
}

void StreamSliceProcessor::set_release(uint32_t frames)
{
    m_release = frames;
    for (size_t i = 0; i < m_slots.size(); ++i) {
        auto& slot = m_slots[i];
        if (!slot.proc || !slot.slice.stream)
            continue;
        if (frames > 0 && !slot.fading.proc) {
            slot.fading.proc = make_reader(i, slot.slice);
        } else if (frames == 0 && slot.fading.proc) {
            slot.fading.proc->on_detach(slot.slice.stream);
            slot.fading = {};
        }
    }
}

void StreamSliceProcessor::unbind(size_t index)
{
    if (index >= m_slots.size() || !m_slots[index].proc)
        return;

    m_slots[index].proc->stop();
    m_slots[index].slice.active = false;
}

bool StreamSliceProcessor::any_active() const
{
    return std::ranges::any_of(m_slots, [](const auto& slot) {
        return slot.slice.active || (slot.fading.left > 0 && slot.fading.proc && slot.fading.proc->is_active());
    });
}

bool StreamSliceProcessor::read(Kakshya::CursorAccessProcessor& proc, Kakshya::DynamicSoundStream& stream, uint32_t channel, size_t frames)
{
    const auto& pd = stream.get_dynamic_data(proc.get_slot_index());
    if (pd.empty())
        return false;

    if (m_read.size() < frames)
        m_read.resize(frames);

    const auto structure = stream.get_structure();
    Kakshya::extract_processed_data(pd, structure.organization, structure.get_channel_count(),
        channel, std::span<double>(m_read.data(), frames));
    return true;
}

void StreamSliceProcessor::processing_function(const std::shared_ptr<Buffer>& buffer)
{
    auto audio = std::dynamic_pointer_cast<AudioBuffer>(buffer);
    if (!audio)
        return;

    const uint32_t ch = audio->get_channel_id();
    auto& dst = audio->get_data();
    std::ranges::fill(dst, 0.0);

    for (auto& slot : m_slots) {
        slot.visited.clear();
        if (!slot.slice.stream)
            continue;

        auto& fading = slot.fading;
        if (fading.left > 0 && fading.proc && fading.proc->is_active()) {
            const size_t block = dst.size();
            fading.proc->process(slot.slice.stream);
            if (read(*fading.proc, *slot.slice.stream, fading.source_channel.value_or(ch), block)) {
                const auto rate = static_cast<double>(slot.slice.stream->get_sample_rate());
                const uint32_t done = fading.length - fading.left;
                for (size_t s = 0; s < block; ++s) {
                    double weight = fading.scale;
                    if (s >= fading.offset) {
                        const size_t into = done + (s - fading.offset);
                        weight *= into < fading.length ? 1.0 - static_cast<double>(into) / fading.length : 0.0;
                    }
                    if (fading.envelope && fading.envelope->fn)
                        weight *= (*fading.envelope)(static_cast<double>(fading.played + s) / rate);
                    dst[s] += m_read[s] * weight;
                }
            }
            fading.played += block;
            const size_t past = block > fading.offset ? block - fading.offset : 0;
            fading.left -= static_cast<uint32_t>(std::min<size_t>(fading.left, past));
            fading.offset = fading.offset > block ? fading.offset - static_cast<uint32_t>(block) : 0;
            if (fading.left == 0)
                fading.proc->stop();
        }

        if (!slot.slice.active || !slot.proc)
            continue;

        if (slot.offset >= dst.size()) {
            slot.offset -= static_cast<uint32_t>(dst.size());
            continue;
        }

        const size_t offset = slot.offset;
        const size_t frames = dst.size() - offset;

        if (offset > 0)
            slot.proc->set_frames_per_block(frames);

        apply_slice(slot.slice, *slot.proc);
        slot.proc->process(slot.slice.stream);
        const auto visited = slot.proc->visited();
        slot.visited.assign(visited.begin(), visited.end());

        if (offset > 0) {
            slot.proc->set_frames_per_block(m_frames_per_block);
            slot.offset = 0;
        }

        const uint64_t first = slot.played;
        slot.played += frames;

        if (!read(*slot.proc, *slot.slice.stream, slot.slice.source_channel.value_or(ch), frames))
            continue;

        const auto& envelope = slot.slice.envelope;
        if (envelope && envelope->fn) {
            const auto rate = static_cast<double>(slot.slice.stream->get_sample_rate());
            for (size_t s = 0; s < frames; ++s)
                dst[offset + s] += m_read[s] * slot.slice.scale * (*envelope)(static_cast<double>(first + s) / rate);
            continue;
        }

        for (size_t s = 0; s < frames; ++s)
            dst[offset + s] += m_read[s] * slot.slice.scale;
    }
}

} // namespace MayaFlux::Buffers
