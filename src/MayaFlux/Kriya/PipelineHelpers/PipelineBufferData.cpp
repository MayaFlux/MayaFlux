#include "PipelineBufferData.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Source/DynamicVideoStream.hpp"

namespace MayaFlux::Kriya::detail {

Kakshya::DataVariant extract_buffer_data(const std::shared_ptr<Buffers::AudioBuffer>& buffer, bool should_process)
{
    auto audio_buffer = std::dynamic_pointer_cast<Buffers::AudioBuffer>(buffer);
    if (audio_buffer) {
        if (should_process) {
            audio_buffer->process_default();
        }
        const auto& data_span = audio_buffer->get_data();
        std::vector<double> data_vector(data_span.begin(), data_span.end());
        return data_vector;
    }

    return std::vector<double> {};
}

void write_to_buffer(const std::shared_ptr<Buffers::AudioBuffer>& buffer, const Kakshya::DataVariant& data)
{
    auto audio_buffer = std::dynamic_pointer_cast<Buffers::AudioBuffer>(buffer);
    if (audio_buffer) {
        try {
            auto audio_data = std::get<std::vector<double>>(data);
            auto& buffer_data = audio_buffer->get_data();

            if (buffer_data.size() != audio_data.size()) {
                buffer_data.resize(audio_data.size());
            }

            std::ranges::copy(audio_data, buffer_data.begin());

        } catch (const std::bad_variant_access& e) {
            error_rethrow(Journal::Component::Kriya,
                Journal::Context::CoroutineScheduling,
                std::source_location::current(),
                "Data type mismatch when writing to audio buffer: {}",
                e.what());
        }
    }
}

void write_to_container(const std::shared_ptr<Kakshya::DynamicSoundStream>& container, const Kakshya::DataVariant& data, uint32_t channel)
{
    try {
        const auto& audio_data = std::get<std::vector<double>>(data);
        std::span<const double> data_span(audio_data.data(), audio_data.size());

        container->append_frames(data_span, channel);

    } catch (const std::bad_variant_access& e) {
        error_rethrow(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Data type mismatch when writing to container: {}",
            e.what());
    } catch (const std::exception& e) {
        error_rethrow(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Error writing to container: {}",
            e.what());
    }
}

Kakshya::DataVariant read_from_container(const std::shared_ptr<Kakshya::DynamicSoundStream>& container,
    uint64_t start,
    uint32_t length)
{
    try {
        const uint64_t total = container->get_num_frames();
        if (start >= total) {
            return std::vector<double> {};
        }

        const uint64_t count = length == 0 ? total - start : std::min<uint64_t>(length, total - start);

        std::vector<uint64_t> frames(count);
        std::iota(frames.begin(), frames.end(), start);

        std::vector<double> output_data(static_cast<size_t>(count * container->get_num_channels()));
        container->gather_frames(frames, output_data);

        return output_data;

    } catch (const std::exception& e) {
        error_rethrow(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Error reading from container: {}",
            e.what());

        return std::vector<double> {};
    }
}

void write_to_container(const std::shared_ptr<Kakshya::DynamicVideoStream>& container, const Kakshya::DataVariant& data)
{
    try {
        const auto& pixels = std::get<std::vector<uint8_t>>(data);
        const size_t frame_bytes = container->get_frame_byte_size();

        if (frame_bytes == 0 || pixels.size() % frame_bytes != 0) {
            error<std::invalid_argument>(Journal::Component::Kriya,
                Journal::Context::CoroutineScheduling,
                std::source_location::current(),
                "Pixel data of {} bytes is not a whole number of {} byte frames",
                pixels.size(), frame_bytes);
        }

        for (size_t offset = 0; offset < pixels.size(); offset += frame_bytes) {
            container->append_frame(std::span<const uint8_t>(pixels.data() + offset, frame_bytes));
        }

    } catch (const std::bad_variant_access& e) {
        error_rethrow(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Data type mismatch when writing to video container: {}",
            e.what());
    } catch (const std::exception& e) {
        error_rethrow(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "Error writing to video container: {}",
            e.what());
    }
}

Kakshya::DataVariant read_from_container(const std::shared_ptr<Kakshya::VideoStreamContainer>& container,
    uint64_t start,
    uint32_t length)
{
    std::vector<uint8_t> output;

    const uint64_t total = container->get_total_source_frames();
    const uint64_t end = length == 0 ? total : std::min<uint64_t>(total, start + length);

    for (uint64_t frame = start; frame < end && container->is_frame_available(frame); ++frame) {
        const auto pixels = container->get_frame_pixels(frame);
        output.insert(output.end(), pixels.begin(), pixels.end());
    }

    return output;
}

void copy_decoded_frames(Kakshya::VideoStreamContainer& source, Kakshya::DynamicVideoStream& target,
    uint64_t& next_frame, uint32_t max_frames, bool displayed)
{
    if (source.get_width() != target.get_width() || source.get_height() != target.get_height()
        || source.get_format() != target.get_format()) {
        error<std::invalid_argument>(Journal::Component::Kriya,
            Journal::Context::CoroutineScheduling,
            std::source_location::current(),
            "The video decodes {}x{} frames and the stream holds {}x{} frames, or their formats differ",
            source.get_width(), source.get_height(), target.get_width(), target.get_height());
    }

    if (displayed && !source.is_frame_available(next_frame)) {
        next_frame = std::max(next_frame, source.get_read_position().front());
    }

    for (uint32_t copied = 0; (max_frames == 0 || copied < max_frames) && source.is_frame_available(next_frame); ++copied) {
        if (!target.append_frame(source.get_frame_pixels(next_frame))) {
            break;
        }
        ++next_frame;
    }

    if (!displayed) {
        source.update_read_position_for_channel(0, next_frame);
    }
}

}
