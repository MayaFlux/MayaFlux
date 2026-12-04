#include "CursorAccessProcessor.hpp"

#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Utils/DataUtils.hpp"

#include "MayaFlux/Kinesis/Scalar.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Kakshya {

CursorAccessProcessor::CursorAccessProcessor(uint64_t frames_per_block)
    : m_frames_per_block(frames_per_block)
{
}

void CursorAccessProcessor::on_attach(const std::shared_ptr<SignalSourceContainer>& container)
{
    auto stream = std::dynamic_pointer_cast<DynamicSoundStream>(container);
    if (!stream) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "CursorAccessProcessor requires a DynamicSoundStream");
        return;
    }

    m_structure = container->get_structure();

    if (m_loop_start == 0 && m_loop_end == 0) {
        m_loop_end = m_structure.get_samples_count_per_channel();
    }

    m_slot_index = stream->allocate_dynamic_slot();

    const uint64_t num_channels = m_structure.get_channel_count();
    m_cursor.assign(num_channels, m_loop_start);
}

void CursorAccessProcessor::on_detach(const std::shared_ptr<SignalSourceContainer>& container)
{
    auto stream = std::dynamic_pointer_cast<DynamicSoundStream>(container);
    if (!stream) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "CursorAccessProcessor requires a DynamicSoundStream, slot index can potentially leak");
        return;
    }

    m_active = false;
    m_cursor.clear();
    stream->release_dynamic_slot(m_slot_index);
}

void CursorAccessProcessor::process(const std::shared_ptr<SignalSourceContainer>& container)
{
    m_is_processing.store(true, std::memory_order_relaxed);
    m_visited.clear();

    auto stream = std::dynamic_pointer_cast<DynamicSoundStream>(container);
    if (!stream) {
        MF_RT_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "CursorAccessProcessor requires a DynamicSoundStream");
        m_is_processing.store(false, std::memory_order_relaxed);
        return;
    }

    auto& pd = stream->get_dynamic_data(m_slot_index);

    const auto write_silence = [&] {
        const uint64_t num_channels = m_structure.get_channel_count();
        if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
            pd.resize(1);
            pd[0] = std::vector<double>(m_frames_per_block * num_channels, 0.0);
        } else {
            pd.resize(num_channels);
            for (auto& ch : pd)
                ch = std::vector<double>(m_frames_per_block, 0.0);
        }
    };

    if (!m_active) {
        write_silence();
        m_is_processing.store(false, std::memory_order_relaxed);
        return;
    }

    if ((m_time_map && m_time_map->fn) || m_speed != 1.0) {
        process_mapped(*stream, pd);
        m_is_processing.store(false, std::memory_order_relaxed);
        return;
    }

    const uint64_t frame = m_cursor.empty() ? 0 : m_cursor[0];

    const uint64_t total_frames = m_structure.get_samples_count_per_channel();
    const uint64_t loop_end = std::min(m_loop_end, total_frames);
    const uint64_t limit = loop_end > m_loop_start ? loop_end : total_frames;

    if (frame >= limit) {
        write_silence();
        m_active = false;
        m_speed_remainder = 0.0;
        m_cursor.assign(m_cursor.size(), m_loop_start);
        if (m_on_end)
            m_on_end();
        m_is_processing.store(false, std::memory_order_relaxed);
        return;
    }

    const uint64_t read_end = std::min(frame + m_frames_per_block - 1, limit - 1);

    const Region region {
        std::vector<uint64_t> { frame, 0 },
        std::vector<uint64_t> { read_end, m_structure.get_channel_count() - 1 }
    };

    auto region_data = container->get_region_data(region);
    m_visited.emplace_back(frame, read_end + 1);

    if (m_structure.organization == OrganizationStrategy::INTERLEAVED) {
        pd.resize(1);
        if (!region_data.empty())
            safe_copy_data_variant(region_data[0], pd[0]);
    } else {
        const uint64_t ch_count = std::min(
            static_cast<uint64_t>(region_data.size()),
            m_structure.get_channel_count());
        pd.resize(ch_count);
        for (size_t c = 0; c < ch_count; ++c)
            safe_copy_data_variant(region_data[c], pd[c]);
    }

    const double raw_advance = static_cast<double>(m_frames_per_block) * m_speed + m_speed_remainder;
    const auto int_advance = static_cast<uint64_t>(raw_advance);
    m_speed_remainder = raw_advance - static_cast<double>(int_advance);

    const uint64_t next = frame + int_advance;

    if (next >= loop_end) {
        if (m_looping) {
            if (m_loop_count > 0) {
                --m_loops_remaining;
                if (m_loops_remaining == 0) {
                    m_active = false;
                    m_speed_remainder = 0.0;
                    m_cursor.assign(m_cursor.size(), m_loop_start);
                    if (m_on_end)
                        m_on_end();
                    m_is_processing.store(false, std::memory_order_relaxed);
                    return;
                }
            }
            m_speed_remainder = 0.0;
            m_cursor.assign(m_cursor.size(), m_loop_start);
        } else {
            m_active = false;
            m_speed_remainder = 0.0;
            m_cursor.assign(m_cursor.size(), m_loop_start);
            if (m_on_end)
                m_on_end();
        }
    } else {
        m_cursor.assign(m_cursor.size(), next);
    }

    m_is_processing.store(false, std::memory_order_relaxed);
}

void CursorAccessProcessor::process_mapped(DynamicSoundStream& stream, std::vector<DataVariant>& pd)
{
    const uint64_t block = m_frames_per_block;
    const uint64_t channels = m_structure.get_channel_count();
    const bool interleaved = m_structure.organization == OrganizationStrategy::INTERLEAVED;

    const auto rate = static_cast<double>(stream.get_sample_rate());
    const uint64_t loop_end = std::min(m_loop_end, m_structure.get_samples_count_per_channel());
    const auto lo = static_cast<double>(m_loop_start);
    const auto hi = static_cast<double>(loop_end);
    m_gather_frames.resize(2 * block);
    m_gather_weights.resize(block);

    const bool implicit = !(m_time_map && m_time_map->fn);
    const bool repeating = !implicit && m_repeat && m_repeat->fn;
    bool exited = loop_end <= m_loop_start;
    double last_position = lo;
    uint64_t valid = 0;
    size_t laps = 0;
    const double start_position = (m_cursor.empty() ? lo : static_cast<double>(m_cursor[0])) + m_speed_remainder;

    while (!exited && valid < block) {
        const uint64_t clock = m_clock_frames + valid;
        uint64_t stop = block;

        if (repeating) {
            if (m_repeat_length == 0 || clock - m_repeat_start >= m_repeat_length) {
                m_repeat_start = clock;
                const double seconds = std::max((*m_repeat)(static_cast<double>(clock) / rate), 0.0);
                m_repeat_length = std::max<uint64_t>(1, static_cast<uint64_t>(std::llround(seconds * rate)));
            }

            stop = std::min(block, valid + (m_repeat_start + m_repeat_length - clock));
        }

        const uint64_t origin = repeating ? m_repeat_start : 0;
        const uint64_t begin = valid;
        const uint64_t frames = stop - begin;
        const auto span = static_cast<double>(frames);
        const double p_a = implicit
            ? start_position
            : (*m_time_map)(static_cast<double>(clock - origin) / rate);
        const double p_b = implicit
            ? start_position + m_speed * span
            : (*m_time_map)(static_cast<double>(clock + frames - origin) / rate);
        last_position = p_b;

        if (m_looping && m_loop_count > 0 && hi > lo) {
            const double range = hi - lo;
            laps += static_cast<size_t>(std::abs(std::floor((p_b - lo) / range) - std::floor((p_a - lo) / range)));
        }

        for (; valid < stop; ++valid) {
            const double u = p_a + (p_b - p_a) * static_cast<double>(valid - begin) / span;

            if (!m_looping && (u < lo || u >= hi)) {
                exited = true;
                break;
            }

            const double s = m_looping ? Kinesis::wrap<double>(u, lo, hi) : u;
            const double whole = std::floor(s);
            const uint64_t i = std::min(static_cast<uint64_t>(whole), loop_end - 1);
            const uint64_t next = i + 1 < loop_end ? i + 1 : (m_looping ? m_loop_start : i);

            m_gather_frames[2 * valid] = i;
            m_gather_frames[2 * valid + 1] = next;
            m_gather_weights[valid] = s - whole;
        }
    }

    if (valid > 0) {
        const uint64_t half = (loop_end - m_loop_start) / 2;
        const auto reach = [this](uint64_t n) {
            const uint64_t i = m_gather_frames[2 * n];
            return m_gather_frames[2 * n + 1] == i + 1 && m_gather_weights[n] > 0.0 ? i + 1 : i;
        };
        uint64_t low = m_gather_frames[0];
        uint64_t high = reach(0);
        uint64_t previous = low;
        for (uint64_t n = 1; n < valid; ++n) {
            const uint64_t i = m_gather_frames[2 * n];
            if ((i > previous ? i - previous : previous - i) > half) {
                m_visited.emplace_back(low, high + 1);
                low = i;
                high = reach(n);
            } else {
                low = std::min(low, i);
                high = std::max(high, reach(n));
            }
            previous = i;
        }
        m_visited.emplace_back(low, high + 1);
    }

    m_gather_taps.resize(2 * block * channels);
    stream.gather_frames(
        std::span<const uint64_t>(m_gather_frames.data(), 2 * valid),
        std::span<double>(m_gather_taps.data(), 2 * valid * channels));

    const auto blend = [&](uint64_t n, uint64_t c) {
        const double w = m_gather_weights[n];
        return m_gather_taps[(2 * n) * channels + c] * (1.0 - w)
            + m_gather_taps[(2 * n + 1) * channels + c] * w;
    };

    if (interleaved) {
        pd.resize(1);
        auto& out = std::get<std::vector<double>>(pd[0]);
        out.assign(block * channels, 0.0);
        for (uint64_t n = 0; n < valid; ++n) {
            for (uint64_t c = 0; c < channels; ++c) {
                out[n * channels + c] = blend(n, c);
            }
        }
    } else {
        pd.resize(channels);
        for (uint64_t c = 0; c < channels; ++c) {
            auto& out = std::get<std::vector<double>>(pd[c]);
            out.assign(block, 0.0);
            for (uint64_t n = 0; n < valid; ++n) {
                out[n] = blend(n, c);
            }
        }
    }

    if (!exited) {
        if (implicit && !m_looping && last_position >= hi) {
            exited = true;
        } else if (laps > 0) {
            m_loops_remaining = laps >= m_loops_remaining ? 0 : m_loops_remaining - laps;
            exited = m_loops_remaining == 0;
        }
    }

    m_clock_frames += block;

    if (exited) {
        m_active = false;
        m_speed_remainder = 0.0;
        m_clock_frames = 0;
        m_cursor.assign(m_cursor.size(), m_loop_start);
        if (m_on_end)
            m_on_end();
        return;
    }

    const double end = std::max(m_looping ? Kinesis::wrap<double>(last_position, lo, hi) : std::clamp(last_position, lo, hi - 1.0), lo);
    m_cursor.assign(m_cursor.size(), static_cast<uint64_t>(end));
    m_speed_remainder = end - std::floor(end);
}

void CursorAccessProcessor::set_time_map(const std::shared_ptr<const Kinesis::TimeMap>& map)
{
    if (map == m_time_map)
        return;

    m_time_map = map;
    m_clock_frames = 0;
    m_repeat_start = 0;
    m_repeat_length = 0;
}

void CursorAccessProcessor::set_repeat(const std::shared_ptr<const Kinesis::TimeMap>& length)
{
    if (length == m_repeat)
        return;

    m_repeat = length;
    m_repeat_start = 0;
    m_repeat_length = 0;
}

void CursorAccessProcessor::reset()
{
    m_cursor.assign(m_cursor.size(), m_loop_start);
    m_loops_remaining = m_loop_count;
    m_speed_remainder = 0.0;
    m_clock_frames = 0;
    m_repeat_start = 0;
    m_repeat_length = 0;
    m_active = true;
}

void CursorAccessProcessor::set_speed(double speed)
{
    if (speed > 0.0)
        m_speed = speed;
}

void CursorAccessProcessor::stop()
{
    m_active = false;
}

void CursorAccessProcessor::set_loop_count(size_t n)
{
    m_loop_count = n;
    m_loops_remaining = n;
}

void CursorAccessProcessor::set_frames_per_block(uint64_t frames_per_block)
{
    m_frames_per_block = frames_per_block;
}

void CursorAccessProcessor::set_loop_region(uint64_t start_frame, uint64_t end_frame)
{
    m_loop_start = start_frame;
    m_loop_end = end_frame;
}

} // namespace MayaFlux::Kakshya
