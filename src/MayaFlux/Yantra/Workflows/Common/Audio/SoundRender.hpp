#pragma once

#include "MayaFlux/IO/Audio/SoundWriteOptions.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"

/**
 * @file SoundRender.hpp
 * @brief What rendering sound to a file takes, and the names of the files a render makes.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @struct SoundRenderConfig
 * @brief What a render of regions, lanes or the sound playing needs to know.
 *
 * One config serves all three. Nothing in it is corrected on the way: the path is the writer's to resolve and
 * to refuse, and a length is whatever the sound comes to.
 *
 * @code
 * Common::SoundRenderConfig config { .path = "out/take.wav", .separate = true };
 * const auto files = voiced->render_regions(group, config);
 * @endcode
 */
struct SoundRenderConfig {
    /** The file to make, its extension naming the format. When several are made it is what each name is made from, see render_name(). */
    std::string path;

    /** The encoder, AV_CODEC_ID_NONE for the one the path's extension names. pcm_s24le, flac or vorbis, for instance. */
    AVCodecID codec_id { AV_CODEC_ID_NONE };

    /** Bits of each sample for an encoder that has a choice: 16, 24 or 32 (floating point), 0 for the encoder's own. */
    uint32_t bit_depth { 0 };

    /** Kilobits a second of a lossy format, 0 for the encoder's own. */
    uint32_t bit_rate { 0 };

    /** What the file says about itself. */
    IO::ContainerTags tags;

    /** Regions or lanes: a file for each, else one file of them all, joined as a new lane is made from regions. */
    bool separate { true };

    /** Regions in one file: those that overlap are summed where they lie and the rest follow one another, else all follow one another. */
    bool overlap_add { false };

    /** Regions in one file with overlap_add: frames each region is tapered by at both ends, 0 for none. */
    uint32_t crossfade { 0 };

    /** Times the sound is repeated end to end in each file, at least 1. Not for a recording. */
    uint32_t loop_count { 1 };

    /** Seconds each file fades in from silence, and out to it, after the loops: 0 for none. Not for a recording. */
    double fade_in { 0.0 };
    double fade_out { 0.0 };

    /** Seconds of silence after the end of each file. Not for a recording. */
    double tail { 0.0 };

    /** Scale each file so its largest sample is peak_db, before the fades. Not for a recording. */
    bool normalize { false };
    double peak_db { -1.0 };

    /** Recording what is playing: stop after this many seconds, 0 to go on until stopped. */
    double seconds { 0.0 };
};

MF_DESCRIBE(SoundRenderConfig)

/**
 * @brief The name of one of several files made from a path: its stem, then a space and what it is for, then its extension.
 *
 * "dir/take.wav" and "region 1" give "dir/take region 1.wav". With nothing to say what it is for, the place it has
 * counting from 1 is used. Nothing else is done to the name: the writer resolves the path, as IO::resolve_write_path
 * does, so a bare name goes to the output directory and a separator in @p of makes a directory.
 *
 * @param path  The path the render was given.
 * @param of    A label, such as a region's or a lane's name. May be empty.
 * @param index Where the file comes in the render, counting from 0.
 */
[[nodiscard]] MAYAFLUX_API std::string render_name(const std::string& path, std::string_view of, size_t index);

/** @brief What the writer is given for a config: its bit depth, bit rate (in bits) and tags. */
[[nodiscard]] MAYAFLUX_API IO::SoundWriteOptions write_options(const SoundRenderConfig& config);

/**
 * @brief Shape a sound by a config: normalised, repeated loop_count times, faded in and out, then given a tail.
 *
 * @param channels One vector for each channel, all of one length.
 * @param rate     Frames a second, which turns the seconds of the config into frames.
 */
MAYAFLUX_API void shape(std::vector<std::vector<double>>& channels, double rate, const SoundRenderConfig& config);

} // namespace MayaFlux::Yantra::Common

#include "SoundRender.describe.hpp"
