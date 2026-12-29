#include "DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Utils/DataUtils.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Kakshya {

DynamicSoundStream::DynamicSoundStream(uint32_t sample_rate, uint32_t num_channels)
    : SoundStreamContainer(sample_rate, num_channels)
    , m_auto_resize(true)
{
}

uint64_t DynamicSoundStream::validate(std::vector<std::span<const double>>& data, uint64_t start_frame)
{
    if (data.empty() || data[0].empty()) {
        return 0;
    }

    uint64_t num_frames {};
    if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
        num_frames = data[0].size() / get_num_channels();

    } else {
        if (data.size() < get_num_channels()) {
            MF_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing, "Insufficient channel data for planar organization: expected {}, got {}", get_num_channels(), data.size());

            return 0;
        }
        num_frames = data[0].size();

        if (!std::ranges::all_of(data | std::views::drop(1) | std::views::take(get_num_channels() - 1),
                [num_frames](const auto& span) { return span.size() == num_frames; })) {
            MF_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing, "Mismatched frame counts across channels in planar organization. Expected {} frames, but found a channel with a different frame count.", num_frames);
            return 0;
        }
    }

    if (num_frames == 0) {
        MF_WARN(Journal::Component::Kakshya, Journal::Context::ContainerProcessing, "Attempting to write with insufficient data for complete frame. Data frames: {}, Channels: {}. Returning without writing.", num_frames, get_num_channels());
        return 0;
    }

    if (uint64_t required_end_frame = start_frame + num_frames; m_auto_resize) {
        if (required_end_frame > get_num_frames()) {
            expand_to(required_end_frame);
        }
    } else {
        uint64_t available_frames = (start_frame < get_num_frames()) ? (get_num_frames() - start_frame) : 0;

        if (available_frames == 0) {
            return 0;
        }

        if (num_frames > available_frames) {
            num_frames = available_frames;
        }

    }
    return num_frames;
}

uint64_t DynamicSoundStream::validate_single_channel(std::span<const double> data, uint64_t start_frame, uint32_t channel)
{
    if (data.empty()) {
        return 0;
    }

    if (channel >= get_num_channels()) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing, "Channel index {} exceeds available channels ({})", channel, get_num_channels());
        return 0;
    }

    uint64_t num_frames = data.size();
    uint64_t required_end_frame = start_frame + num_frames;

    if (m_auto_resize) {
        if (required_end_frame > get_num_frames()) {
            expand_to(required_end_frame);
        }
    } else {
        uint64_t available_frames = (start_frame < get_num_frames()) ? (get_num_frames() - start_frame) : 0;

        if (available_frames == 0) {
            return 0;
        }

        if (num_frames > available_frames) {
            num_frames = available_frames;
        }

    }

    return num_frames;
}

uint64_t DynamicSoundStream::write_frames(std::vector<std::span<const double>> data, uint64_t start_frame)
{
    auto num_frames = validate(data, start_frame);

    if (!num_frames)
        return 0;

    if (m_is_circular && start_frame + num_frames > m_circular_capacity) {
        uint64_t frames_to_end = m_circular_capacity - start_frame;
        uint64_t frames_from_start = num_frames - frames_to_end;
        const uint64_t samples_per_frame = m_structure.organization == OrganizationStrategy::INTERLEAVED ? get_num_channels() : 1;

        if (frames_to_end > 0) {
            std::vector<std::span<const double>> first_part;
            first_part.reserve(data.size());
            for (const auto& span : data) {
                first_part.emplace_back(span.subspan(0, frames_to_end * samples_per_frame));
            }
            write_frames(first_part, start_frame);
        }

        if (frames_from_start > 0) {
            std::vector<std::span<const double>> second_part;
            second_part.reserve(data.size());
            for (const auto& span : data) {
                second_part.emplace_back(span.subspan(frames_to_end * samples_per_frame, frames_from_start * samples_per_frame));
            }
            write_frames(second_part, 0);
        }

        return num_frames;
    }

    Region write_region {
        { start_frame, 0 },
        { start_frame + num_frames - 1, get_num_channels() - 1 }
    };

    std::vector<DataVariant> data_variants;

    if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
        uint64_t samples_to_write = num_frames * get_num_channels();
        data_variants.emplace_back(
            std::vector<double>(data[0].begin(), data[0].begin() + samples_to_write));
    } else {
        data_variants = data
            | std::views::take(get_num_channels())
            | std::views::transform([num_frames](const auto& span) -> DataVariant {
                  return DataVariant(std::vector<double>(span.begin(), span.begin() + num_frames));
              })
            | std::ranges::to<std::vector>();
    }

    set_region_data(write_region, data_variants);

    if (m_is_circular) {
        m_num_frames = std::min(m_circular_capacity, m_num_frames);
    }

    return num_frames;
}

uint64_t DynamicSoundStream::write_frames(
    std::span<const double> data, uint64_t start_frame, uint32_t channel)
{
    auto num_frames = validate_single_channel(data, start_frame, channel);
    if (!num_frames)
        return 0;

    if (m_is_circular && start_frame + num_frames > m_circular_capacity) {
        uint64_t frames_to_end = m_circular_capacity - start_frame;
        uint64_t frames_from_start = num_frames - frames_to_end;
        if (frames_to_end > 0)
            write_frames(data.subspan(0, frames_to_end), start_frame, channel);
        if (frames_from_start > 0)
            write_frames(data.subspan(frames_to_end, frames_from_start), 0, channel);
        return num_frames;
    }

    if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
        Memory::SeqlockWriteGuard g(m_data_lock);
        if (m_data.empty())
            expand_to(start_frame + num_frames);

        auto& interleaved_data = std::get<std::vector<double>>(m_data[0]);
        const uint32_t num_channels = get_num_channels();

        for (uint64_t frame = 0; frame < num_frames; ++frame) {
            uint64_t idx = (start_frame + frame) * num_channels + channel;
            if (idx < interleaved_data.size())
                interleaved_data[idx] = data[frame];
        }
    } else {
        Memory::SeqlockWriteGuard g(m_data_lock);
        if (channel >= m_data.size())
            return 0;

        auto dest_span = convert_variant<double>(m_data[channel]);
        if (start_frame + num_frames > dest_span.size()) {
            std::vector<double> current_data(dest_span.begin(), dest_span.end());
            current_data.resize(start_frame + num_frames, 0.0);
            m_data[channel] = DataVariant(std::move(current_data));
            dest_span = convert_variant<double>(m_data[channel]);
        }

        std::copy(data.begin(), data.begin() + num_frames,
            dest_span.begin() + start_frame);
    }

    if (m_is_circular)
        m_num_frames = std::min(m_circular_capacity, m_num_frames);

    invalidate_span_cache();
    m_double_extraction_dirty.store(true, std::memory_order_release);
    return num_frames;
}

uint64_t DynamicSoundStream::append_frames(std::span<const double> data, uint32_t channel)
{
    if (data.empty() || channel >= get_num_channels()) {
        return 0;
    }

    if (m_write_heads.size() < get_num_channels()) {
        m_write_heads.resize(get_num_channels(), 0);
    }

    uint64_t& head = m_write_heads[channel];

    if (!m_is_circular) {
        const uint64_t written = write_frames(data, head, channel);
        head += written;
        return written;
    }

    if (data.size() > m_circular_capacity) {
        const uint64_t skip = data.size() - m_circular_capacity;
        head = (head + skip) % m_circular_capacity;
        data = data.subspan(skip);
    }

    const uint64_t first = std::min<uint64_t>(data.size(), m_circular_capacity - head);
    uint64_t written = write_frames(data.subspan(0, first), head, channel);

    if (first < data.size()) {
        written += write_frames(data.subspan(first), 0, channel);
    }

    head = (head + data.size()) % m_circular_capacity;
    return written;
}

std::shared_ptr<DynamicSoundStream> DynamicSoundStream::snapshot(uint64_t frames) const
{
    const uint64_t head = get_write_head(0);
    const uint64_t available = m_is_circular ? m_circular_capacity : head;
    const uint64_t count = std::min(frames, available);

    if (count == 0) {
        return nullptr;
    }

    const uint64_t first = m_is_circular ? head + m_circular_capacity - count : head - count;

    std::vector<uint64_t> indices(count);
    for (uint64_t i = 0; i < count; ++i) {
        indices[i] = m_is_circular ? (first + i) % m_circular_capacity : first + i;
    }

    const uint64_t channels = get_num_channels();
    std::vector<double> taps(count * channels);
    gather_frames(indices, taps);

    auto copy = std::make_shared<DynamicSoundStream>(get_sample_rate(), get_num_channels());

    if (copy->get_structure().organization == OrganizationStrategy::INTERLEAVED) {
        copy->write_frames(std::vector<std::span<const double>> { taps }, 0);
        return copy;
    }

    std::vector<std::vector<double>> planar(channels, std::vector<double>(count));
    for (uint64_t i = 0; i < count; ++i) {
        for (uint64_t c = 0; c < channels; ++c) {
            planar[c][i] = taps[i * channels + c];
        }
    }

    std::vector<std::span<const double>> spans(planar.begin(), planar.end());
    copy->write_frames(std::move(spans), 0);
    return copy;
}

std::span<const double> DynamicSoundStream::get_channel_frames(uint32_t channel, uint64_t start_frame, uint64_t num_frames) const
{
    if (channel >= get_num_channels())
        return {};

    if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
        MF_WARN(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "Direct span access not supported for interleaved data. "
            "Use get_frames() or Kakshya::extract_channel_data() instead.");
        return {};
    }

    std::span<const double> result;
    seqlock_read_void(m_data_lock, 8, [&] {
        if (channel >= m_data.size())
            return;
        const auto& channel_data = std::get<std::vector<double>>(m_data[channel]);
        if (start_frame >= channel_data.size())
            return;
        uint64_t available_frames = channel_data.size() - start_frame;
        uint64_t actual_frames = std::min(num_frames, available_frames);
        result = { channel_data.data() + start_frame, actual_frames };
    });
    return result;
}

void DynamicSoundStream::get_channel_frames(std::span<double> output, uint32_t channel, uint64_t start_frame) const
{
    if (channel >= get_num_channels() || output.empty())
        return;

    const uint64_t num_frames = output.size();

    if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
        seqlock_read_void(m_data_lock, 8, [&] {
            if (m_data.empty()) {
                std::ranges::fill(output, 0.0);
                return;
            }
            const auto& interleaved_data = std::get<std::vector<double>>(m_data[0]);
            const uint32_t num_channels = get_num_channels();
            for (uint64_t frame = 0; frame < num_frames; ++frame) {
                uint64_t idx = (start_frame + frame) * num_channels + channel;
                output[frame] = (idx < interleaved_data.size()) ? interleaved_data[idx] : 0.0;
            }
        });
    } else {
        seqlock_read_void(m_data_lock, 8, [&] {
            if (channel >= m_data.size()) {
                std::ranges::fill(output, 0.0);
                return;
            }
            const auto& channel_data = std::get<std::vector<double>>(m_data[channel]);
            for (uint64_t frame = 0; frame < num_frames; ++frame) {
                uint64_t idx = start_frame + frame;
                output[frame] = (idx < channel_data.size()) ? channel_data[idx] : 0.0;
            }
        });
    }
}

void DynamicSoundStream::ensure_capacity(uint64_t required_frames)
{
    if (uint64_t current_frames = get_total_elements() / get_num_channels();
        required_frames > current_frames) {
        expand_to(required_frames);
    }
}

void DynamicSoundStream::enable_circular_buffer(uint64_t capacity)
{
    ensure_capacity(capacity);

    Region circular_region {
        { 0, 0 },
        { capacity - 1, get_num_channels() - 1 }
    };

    set_loop_region(circular_region);
    set_looping(true);

    m_circular_capacity = capacity;
    m_is_circular = true;

    for (uint64_t& head : m_write_heads) {
        head %= capacity;
    }
}

uint32_t DynamicSoundStream::allocate_dynamic_slot()
{
    {
        const auto slots = m_dynamic_slots.read();
        for (uint32_t i = 0; i < slots->size(); ++i) {
            auto& slot = *(*slots)[i];
            if (!slot.taken.exchange(true)) {
                slot.data.clear();
                return i;
            }
        }
    }

    const auto made = std::make_shared<DynamicSlot>();
    uint32_t index {};
    m_dynamic_slots.update([&](DynamicSlots& slots) {
        index = static_cast<uint32_t>(slots.size());
        slots.push_back(made);
    });
    return index;
}

void DynamicSoundStream::release_dynamic_slot(uint32_t index)
{
    const auto slots = m_dynamic_slots.read();
    if (index < slots->size()) {
        auto& slot = *(*slots)[index];
        slot.data.clear();
        slot.taken.store(false);
    }
}

std::vector<DataVariant>& DynamicSoundStream::get_dynamic_data(uint32_t index)
{
    return m_dynamic_slots.read()->at(index)->data;
}

const std::vector<DataVariant>& DynamicSoundStream::get_dynamic_data(uint32_t index) const
{
    return m_dynamic_slots.read()->at(index)->data;
}

void DynamicSoundStream::disable_circular_buffer()
{
    set_looping(false);
    m_is_circular = false;
    m_circular_capacity = 0;
}

void DynamicSoundStream::set_all_data(const std::vector<DataVariant>& data)
{
    {
        Memory::SeqlockWriteGuard g(m_data_lock);
        m_data.resize(data.size());
        std::ranges::for_each(std::views::zip(data, m_data),
            [](auto&& pair) {
                auto&& [source, dest] = pair;
                safe_copy_data_variant(source, dest);
            });

        m_num_frames = std::visit([](const auto& vec) {
            return static_cast<uint64_t>(vec.size());
        },
            m_data[0]);
        if (m_structure.organization == OrganizationStrategy::INTERLEAVED)
            m_num_frames = (get_num_channels() > 0) ? m_num_frames / get_num_channels() : 0;

        setup_dimensions();
    }

    update_processing_state(ProcessingState::READY);
}

void DynamicSoundStream::set_all_data(const DataVariant& data)
{
    set_all_data(std::vector<DataVariant> { data });
}

void DynamicSoundStream::expand_to(uint64_t target_frames)
{
    uint64_t current_frames = get_total_elements() / get_num_channels();
    uint64_t new_capacity = std::max(target_frames, current_frames * 2);

    std::vector<DataVariant> new_data = create_expanded_data(new_capacity);
    set_all_data(new_data);
}

std::vector<DataVariant> DynamicSoundStream::create_expanded_data(uint64_t new_frame_count)
{
    if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
        std::vector<DataVariant> expanded_data(1);

        if (m_data.empty()) {
            expanded_data[0] = DataVariant(std::vector<double>(new_frame_count * get_num_channels(), 0.0));
        } else {
            std::vector<double> current_data;
            extract_from_variant(m_data[0], current_data);

            std::vector<double> expanded_buffer(new_frame_count * get_num_channels(), 0.0);

            std::ranges::copy_n(current_data.begin(),
                std::min<size_t>(current_data.size(), expanded_buffer.size()),
                expanded_buffer.begin());

            expanded_data[0] = DataVariant(std::move(expanded_buffer));
        }
        return expanded_data;
    }

    return std::views::iota(0U, get_num_channels())
        | std::views::transform([this, new_frame_count](uint32_t ch) -> DataVariant {
              if (ch < m_data.size()) {
                  std::vector<double> current_channel_data;
                  extract_from_variant(m_data[ch], current_channel_data);

                  std::vector<double> expanded_channel(new_frame_count, 0.0);
                  std::ranges::copy_n(current_channel_data.begin(),
                      std::min<size_t>(current_channel_data.size(), expanded_channel.size()),
                      expanded_channel.begin());

                  return { std::move(expanded_channel) };
              }

              return { std::vector<double>(new_frame_count, 0.0) };
          })
        | std::ranges::to<std::vector>();
}

}
