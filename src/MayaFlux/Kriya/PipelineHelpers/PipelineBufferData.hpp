#pragma once

#include "MayaFlux/Kakshya/NDData/NDData.hpp"

namespace MayaFlux::Buffers {
class AudioBuffer;
}

namespace MayaFlux::Kakshya {
class DynamicSoundStream;
class DynamicVideoStream;
class VideoStreamContainer;
}

namespace MayaFlux::Kriya::detail {

Kakshya::DataVariant extract_buffer_data(const std::shared_ptr<Buffers::AudioBuffer>& buffer, bool should_process = false);
void write_to_buffer(const std::shared_ptr<Buffers::AudioBuffer>& buffer, const Kakshya::DataVariant& data);
void write_to_container(const std::shared_ptr<Kakshya::DynamicSoundStream>& container, const Kakshya::DataVariant& data, uint32_t channel);
Kakshya::DataVariant read_from_container(const std::shared_ptr<Kakshya::DynamicSoundStream>& container, uint64_t start, uint32_t length);

void write_to_container(const std::shared_ptr<Kakshya::DynamicVideoStream>& container, const Kakshya::DataVariant& data);
Kakshya::DataVariant read_from_container(const std::shared_ptr<Kakshya::VideoStreamContainer>& container, uint64_t start, uint32_t length);

/**
 * @brief Append the frames a video has decoded from next_frame on, and move next_frame past them.
 *
 * Moves the source's read position along, which is what asks for more frames,
 * unless a display already moves it. Throws std::invalid_argument when the two
 * hold frames of different size or format.
 */
void copy_decoded_frames(Kakshya::VideoStreamContainer& source, Kakshya::DynamicVideoStream& target,
    uint64_t& next_frame, uint32_t max_frames, bool displayed);

}
