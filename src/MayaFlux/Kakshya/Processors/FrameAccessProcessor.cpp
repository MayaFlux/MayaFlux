#include "FrameAccessProcessor.hpp"

#include "MayaFlux/Kakshya/Source/VideoStreamContainer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Kakshya {

// =========================================================================
// Lifecycle
// =========================================================================

void FrameAccessProcessor::on_attach(const std::shared_ptr<SignalSourceContainer>& container)
{
    if (!container) {
        return;
    }

    m_source_container_weak = container;

    try {
        store_metadata(container);
        validate();

        m_prepared = true;
        m_has_output = false;
        container->mark_ready_for_processing(true);

        m_last_process_time = std::chrono::steady_clock::now();
        m_frame_accumulator = 0.0;

        MF_INFO(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "FrameAccessProcessor attached: {}×{}×{} frames={}, frame_bytes={}, batch={}",
            m_width, m_height, m_channels, m_total_frames,
            m_frame_byte_size, m_frames_per_batch);

    } catch (const std::exception& e) {
        m_prepared = false;
        error_rethrow(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            std::source_location::current(),
            "Failed to attach FrameAccessProcessor: {}",
            e.what());
    }
}

void FrameAccessProcessor::on_detach(const std::shared_ptr<SignalSourceContainer>& /*container*/)
{
    m_source_container_weak.reset();
    m_prepared = false;
    m_has_output = false;
    m_total_frames = 0;
    m_frame_byte_size = 0;
    m_current_frame = 0;
}

// =========================================================================
// Metadata
// =========================================================================

void FrameAccessProcessor::store_metadata(const std::shared_ptr<SignalSourceContainer>& container)
{
    m_structure = container->get_structure();

    const auto& dims = m_structure.dimensions;

    m_total_frames = ContainerDataStructure::get_frame_count(dims);
    m_height = ContainerDataStructure::get_height(dims);
    m_width = ContainerDataStructure::get_width(dims);
    m_channels = ContainerDataStructure::get_channel_count(dims);

    m_frame_byte_size = m_width * m_height * m_channels;

    if (auto vc = std::dynamic_pointer_cast<VideoStreamContainer>(container)) {
        m_looping_enabled = vc->is_looping();
        m_loop_region = vc->get_loop_region();
        m_frame_rate = vc->get_frame_rate();
        m_frame_byte_size = vc->get_frame_byte_size();

        const auto& stream_positions = vc->get_read_position();
        if (!stream_positions.empty())
            m_current_frame = stream_positions[0];
    } else if (auto stream = std::dynamic_pointer_cast<StreamContainer>(container)) {
        m_looping_enabled = stream->is_looping();
        m_loop_region = stream->get_loop_region();

        const auto& stream_positions = stream->get_read_position();
        if (!stream_positions.empty())
            m_current_frame = stream_positions[0];
    }

    if (auto vc = std::dynamic_pointer_cast<VideoStreamContainer>(container))
        m_frame_rate = vc->get_frame_rate();
}

void FrameAccessProcessor::validate()
{
    if (m_structure.modality != DataModality::VIDEO_COLOR
        && m_structure.modality != DataModality::IMAGE_COLOR
        && m_structure.modality != DataModality::VIDEO_DEPTH
        && m_structure.modality != DataModality::DEPTH_MAP) {
        error<std::runtime_error>(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            std::source_location::current(),
            "FrameAccessProcessor requires a frame-structured modality "
            "(VIDEO_COLOR, IMAGE_COLOR, VIDEO_DEPTH, DEPTH_MAP), got {}",
            static_cast<int>(m_structure.modality));
    }

    if (m_width == 0 || m_height == 0) {
        error<std::runtime_error>(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            std::source_location::current(),
            "Frame dimensions cannot be zero ({}×{})",
            m_width, m_height);
    }

    if (m_channels == 0) {
        error<std::runtime_error>(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            std::source_location::current(),
            "Channel count cannot be zero");
    }

    if (m_total_frames == 0) {
        MF_WARN(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "FrameAccessProcessor: container has zero frames");
    }

    if (m_frames_per_batch > m_total_frames && m_total_frames > 0) {
        MF_WARN(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "FrameAccessProcessor: batch size {} exceeds total frames {}, clamping",
            m_frames_per_batch, m_total_frames);
        m_frames_per_batch = m_total_frames;
    }

    MF_INFO(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
        "FrameAccessProcessor validated: {}×{}×{}, {} total frames, batch {}",
        m_width, m_height, m_channels, m_total_frames, m_frames_per_batch);
}

// =========================================================================
// Processing
// =========================================================================

void FrameAccessProcessor::process(const std::shared_ptr<SignalSourceContainer>& container)
{
    if (!m_prepared) {
        MF_RT_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "FrameAccessProcessor not prepared for processing");
        return;
    }

    auto source_container = m_source_container_weak.lock();
    if (!source_container || source_container.get() != container.get()) {
        MF_RT_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "FrameAccessProcessor: source container mismatch or expired");
        return;
    }

    m_is_processing = true;
    m_last_process_time = std::chrono::steady_clock::now();

    const auto video_container = std::dynamic_pointer_cast<VideoStreamContainer>(source_container);
    if (video_container) {
        refresh_loop(*video_container);
    }

    try {
        uint64_t boundary = m_total_frames;
        if (m_looping_enabled && m_total_frames > 0 && m_current_frame <= loop_bounds().second) {
            boundary = loop_bounds().second + 1;
        }

        uint64_t frames_to_extract = std::min(m_frames_per_batch,
            boundary > m_current_frame ? boundary - m_current_frame : 0UL);

        if (frames_to_extract == 0 && m_looping_enabled && m_total_frames > 0) {
            m_current_frame = loop_bounds().first;
            frames_to_extract = std::min(m_frames_per_batch, loop_bounds().second + 1 - m_current_frame);
        }

        if (frames_to_extract == 0) {
            m_is_processing = false;
            return;
        }

        if (!video_container) {
            MF_RT_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
                "FrameAccessProcessor: container is not a VideoStreamContainer");
            m_is_processing = false;
            return;
        }

        const uint64_t byte_count = frames_to_extract * m_frame_byte_size;

        auto& processed_data_vector = container->get_processed_data();
        processed_data_vector.resize(1);

        auto* dest = std::get_if<std::vector<uint8_t>>(&processed_data_vector[0]);
        if (!dest) {
            processed_data_vector[0] = std::vector<uint8_t>();
            dest = std::get_if<std::vector<uint8_t>>(&processed_data_vector[0]);
        }
        dest->resize(byte_count);

        bool all_ok = true;
        for (uint64_t i = 0; i < frames_to_extract; ++i) {
            if (video_container->get_frame_pixels(m_current_frame + i).empty()) {
                all_ok = false;
                break;
            }
        }

        if (all_ok) {
            uint8_t* write_ptr = dest->data();
            for (uint64_t i = 0; i < frames_to_extract; ++i) {
                auto pixels = video_container->get_frame_pixels(m_current_frame + i);
                std::memcpy(write_ptr, pixels.data(), m_frame_byte_size);
                write_ptr += m_frame_byte_size;
            }
            m_has_output = true;
        } else {
            MF_RT_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
                "FrameAccessProcessor: frame {} not decoded in time, {}",
                m_current_frame,
                m_has_output ? "repeating the previous output" : "outputting black");
            if (!m_has_output)
                std::memset(dest->data(), 0, byte_count);
        }

        if (m_auto_advance) {
            if (m_frame_rate > 0.0) {
                m_frame_accumulator += m_frame_rate / m_global_fps;
                auto frames_to_advance = static_cast<uint64_t>(m_frame_accumulator);
                if (frames_to_advance > 0) {
                    m_frame_accumulator -= static_cast<double>(frames_to_advance);
                    advance_frame(frames_to_advance);
                }
            } else {
                advance_frame(frames_to_extract);
            }
        }

    } catch (const std::exception& e) {
        MF_RT_ERROR(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "FrameAccessProcessor::process failed: {}", e.what());
    }

    m_is_processing = false;
}

// =========================================================================
// Configuration
// =========================================================================

void FrameAccessProcessor::set_frames_per_batch(uint64_t count)
{
    if (count == 0) {
        MF_WARN(Journal::Component::Kakshya, Journal::Context::ContainerProcessing,
            "FrameAccessProcessor: batch size cannot be zero, clamping to 1");
        count = 1;
    }
    m_frames_per_batch = count;
}

// =========================================================================
// Frame advancement
// =========================================================================

void FrameAccessProcessor::refresh_loop(const VideoStreamContainer& video)
{
    m_looping_enabled = video.is_looping();
    if (m_looping_enabled) {
        m_loop_region = video.get_loop_region();
    }
}

std::pair<uint64_t, uint64_t> FrameAccessProcessor::loop_bounds() const
{
    const uint64_t end = m_total_frames > 0 ? m_total_frames - 1 : 0;
    const uint64_t first = m_loop_region.start_coordinates.empty()
        ? 0
        : std::min<uint64_t>(m_loop_region.start_coordinates[0], end);
    const uint64_t last = m_loop_region.end_coordinates.empty()
        ? end
        : std::clamp<uint64_t>(m_loop_region.end_coordinates[0], first, end);
    return { first, last };
}

void FrameAccessProcessor::advance_frame(uint64_t frames_to_advance)
{
    uint64_t new_frame = m_current_frame + frames_to_advance;

    if (m_looping_enabled && m_total_frames > 0) {
        const auto [first, last] = loop_bounds();
        if (new_frame > last) {
            new_frame = first + (new_frame - last - 1) % (last - first + 1);
        }
    } else if (new_frame >= m_total_frames) {
        new_frame = m_total_frames > 0 ? m_total_frames - 1 : 0;
    }

    m_current_frame = new_frame;

    if (auto stream = std::dynamic_pointer_cast<StreamContainer>(m_source_container_weak.lock())) {
        stream->update_read_position_for_channel(0, m_current_frame);
    }
}

} // namespace MayaFlux::Kakshya
