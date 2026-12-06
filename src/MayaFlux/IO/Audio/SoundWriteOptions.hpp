#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
}

#include "MayaFlux/IO/CodecContext/FFmpegDemuxContext.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"

/**
 * @file SoundWriteOptions.hpp
 * @brief What a sound file is written with, beyond its path.
 */

namespace MayaFlux::IO {

/**
 * @struct SoundWriteOptions
 * @brief How a SoundFileWriter encodes. The container is the path's extension, as ever.
 *
 * Every field left at its default is the container's own choice.
 */
struct SoundWriteOptions {
    /** Encoder override; AV_CODEC_ID_NONE = the container's default. */
    AVCodecID codec_id { AV_CODEC_ID_NONE };

    /**
     * Bits of each sample for an encoder that has a choice, 0 for the encoder's own. 16 is whole numbers of 16 bits,
     * 24 is 24 bits of whole numbers, 32 is floating point. With the codec left to the container, a wav asked for 24
     * or 32 is written as PCM of that depth.
     */
    uint32_t bit_depth { 0 };

    /** Bits a second for a lossy encoder, 0 for the encoder's own. Ignored by lossless ones. */
    int64_t bit_rate { 0 };

    /** The container's tags, as ContainerTags holds them when a file is read: a key and a value each, in this order. */
    ContainerTags tags;
};

MF_DESCRIBE(SoundWriteOptions)

} // namespace MayaFlux::IO

#include "SoundWriteOptions.describe.hpp"
