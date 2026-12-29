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
    Slots emptied(slot_count());
    std::ranges::generate(emptied, [] { return std::make_shared<Slot>(); });
    m_slots.publish(std::move(emptied));
}

bool StreamSliceProcessor::is_compatible_with(const std::shared_ptr<Buffer>& buffer) const
{
    return std::dynamic_pointer_cast<AudioBuffer>(buffer) != nullptr;
}

StreamSliceProcessor::Slot::~Slot()
{
    if (proc)
        proc->on_detach(stream);
    if (fading.proc)
        fading.proc->on_detach(stream);
}

std::shared_ptr<StreamSliceProcessor::Slot> StreamSliceProcessor::slot_at(size_t index) const
{
    const auto slots = m_slots.read();
    return index < slots->size() ? (*slots)[index] : nullptr;
}

void StreamSliceProcessor::put(size_t index, const std::shared_ptr<Slot>& slot)
{
    m_slots.update([&](Slots& slots) {
        while (slots.size() <= index)
            slots.push_back(std::make_shared<Slot>());
        slots[index] = slot;
    });
}

std::shared_ptr<Kakshya::CursorAccessProcessor> StreamSliceProcessor::make_reader(size_t index, const Kakshya::StreamSlice& slice,
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream)
{
    auto proc = std::make_shared<Kakshya::CursorAccessProcessor>(m_frames_per_block);
    apply_slice(slice, *proc);

    proc->set_on_end([this, index, self = proc.get()] {
        const auto slot = slot_at(index);
        if (!slot || slot->proc.get() != self)
            return;
        slot->slice->active = false;
        if (m_on_end)
            m_on_end(index);
    });

    proc->on_attach(stream);
    return proc;
}

void StreamSliceProcessor::place(size_t index, const std::shared_ptr<Kakshya::StreamSlice>& slice)
{
    if (m_frames_per_block == 0) {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::BufferProcessing,
            "StreamSliceProcessor::load called before attachment to a buffer -- attach first");
        return;
    }

    if (!slice->stream)
        return;

    if (const size_t count = slot_count(); index > count) {
        MF_WARN(Journal::Component::Buffers, Journal::Context::Configuration,
            "StreamSliceProcessor::load index {} exceeds slot count {}; use {} for next available",
            index, count, count);
    }

    auto emptied = std::make_shared<Slot>();
    emptied->slice = slice;
    put(index, emptied);

    slice->active = false;
    slice->index = static_cast<uint8_t>(index);

    auto made = std::make_shared<Slot>();
    made->slice = slice;
    made->stream = slice->stream;
    made->proc = make_reader(index, *slice, made->stream);
    if (m_release > 0)
        made->fading.proc = make_reader(index, *slice, made->stream);

    put(index, made);
}

void StreamSliceProcessor::load(size_t index, Kakshya::StreamSlice slice)
{
    place(index, std::make_shared<Kakshya::StreamSlice>(std::move(slice)));
}

void StreamSliceProcessor::reload(size_t index)
{
    std::shared_ptr<Kakshya::StreamSlice> slice;
    if (const auto slot = slot_at(index))
        slice = slot->slice;
    if (slice)
        place(index, slice);
}

void StreamSliceProcessor::bind(size_t index, uint32_t offset)
{
    const auto slot = slot_at(index);
    if (!slot || !slot->proc)
        return;

    apply_slice(*slot->slice, *slot->proc);
    slot->proc->reset();
    slot->played = 0;
    slot->offset = offset;
    slot->started = ++m_starts;
    slot->slice->active = true;
}

std::optional<size_t> StreamSliceProcessor::idle_or_oldest() const
{
    const auto slots = m_slots.read();
    std::optional<size_t> oldest;
    for (size_t i = 0; i < slots->size(); ++i) {
        const auto& slot = *(*slots)[i];
        if (!slot.proc)
            continue;
        if (!slot.slice->active)
            return i;
        if (!oldest || slot.started < (*slots)[*oldest]->started)
            oldest = i;
    }
    return oldest;
}

std::optional<size_t> StreamSliceProcessor::start(const Kakshya::Region& region, uint32_t offset)
{
    const auto index = idle_or_oldest();
    if (!index)
        return std::nullopt;

    const auto held = slot_at(*index);
    auto& slot = *held;
    if (m_release > 0 && slot.fading.proc && slot.slice->active && slot.played > 0) {
        std::swap(slot.proc, slot.fading.proc);
        slot.fading.envelope = slot.slice->envelope;
        slot.fading.source_channel = slot.slice->source_channel;
        slot.fading.scale = slot.slice->scale;
        slot.fading.played = slot.played;
        slot.fading.offset = offset;
        slot.fading.length = m_release;
        slot.fading.left = m_release;
    }

    slot.slice->region.start_coordinates = region.start_coordinates;
    slot.slice->region.end_coordinates = region.end_coordinates;
    bind(*index, offset);
    return index;
}

std::optional<size_t> StreamSliceProcessor::start(const Kakshya::Region& region, uint32_t offset, double level)
{
    const auto index = start(region, offset);
    if (index)
        slice(*index).scale = level;
    return index;
}

std::optional<size_t> StreamSliceProcessor::start(const Kakshya::Region& region, uint32_t offset, double level,
    std::shared_ptr<const Kinesis::TimeMap> envelope)
{
    const auto index = start(region, offset, level);
    if (index && envelope)
        slice(*index).envelope = std::move(envelope);
    return index;
}

void StreamSliceProcessor::set_release(uint32_t frames)
{
    m_release = frames;
    const auto slots = m_slots.read();
    for (size_t i = 0; i < slots->size(); ++i) {
        auto& slot = *(*slots)[i];
        if (!slot.proc)
            continue;
        if (frames > 0 && !slot.fading.proc) {
            slot.fading.proc = make_reader(i, *slot.slice, slot.stream);
        } else if (frames == 0 && slot.fading.proc) {
            slot.fading.proc->on_detach(slot.stream);
            slot.fading = {};
        }
    }
}

void StreamSliceProcessor::unbind(size_t index)
{
    const auto slot = slot_at(index);
    if (!slot || !slot->proc)
        return;

    slot->proc->stop();
    slot->slice->active = false;
}

bool StreamSliceProcessor::any_active() const
{
    const auto slots = m_slots.read();
    return std::ranges::any_of(*slots, [](const auto& slot) {
        return slot->slice->active || (slot->fading.left > 0 && slot->fading.proc && slot->fading.proc->is_active());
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

    const auto slots = m_slots.read();
    for (const auto& held : *slots) {
        auto& slot = *held;
        slot.visited.clear();
        if (!slot.stream || !slot.slice->stream)
            continue;

        auto& fading = slot.fading;
        if (fading.left > 0 && fading.proc && fading.proc->is_active()) {
            const size_t block = dst.size();
            fading.proc->process(slot.stream);
            if (read(*fading.proc, *slot.stream, fading.source_channel.value_or(ch), block)) {
                const auto rate = static_cast<double>(slot.stream->get_sample_rate());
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

        if (!slot.slice->active || !slot.proc)
            continue;

        if (slot.offset >= dst.size()) {
            slot.offset -= static_cast<uint32_t>(dst.size());
            continue;
        }

        const size_t offset = slot.offset;
        const size_t frames = dst.size() - offset;

        if (offset > 0)
            slot.proc->set_frames_per_block(frames);

        apply_slice(*slot.slice, *slot.proc);
        slot.proc->process(slot.stream);
        const auto visited = slot.proc->visited();
        slot.visited.assign(visited.begin(), visited.end());

        if (offset > 0) {
            slot.proc->set_frames_per_block(m_frames_per_block);
            slot.offset = 0;
        }

        const uint64_t first = slot.played;
        slot.played += frames;

        if (!read(*slot.proc, *slot.stream, slot.slice->source_channel.value_or(ch), frames))
            continue;

        const auto& envelope = slot.slice->envelope;
        if (envelope && envelope->fn) {
            const auto rate = static_cast<double>(slot.stream->get_sample_rate());
            for (size_t s = 0; s < frames; ++s)
                dst[offset + s] += m_read[s] * slot.slice->scale * (*envelope)(static_cast<double>(first + s) / rate);
            continue;
        }

        for (size_t s = 0; s < frames; ++s)
            dst[offset + s] += m_read[s] * slot.slice->scale;
    }
}

} // namespace MayaFlux::Buffers
