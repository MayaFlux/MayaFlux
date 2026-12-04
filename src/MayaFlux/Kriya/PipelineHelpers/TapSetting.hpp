#pragma once

#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Kinesis/Tendency/TendencyFactories.hpp"
#include "MayaFlux/Kinesis/Tendency/TimeMap.hpp"

/**
 * @file TapSetting.hpp
 * @brief The timeline of one tap over a stream, and the StreamSlice that reads along it.
 */

namespace MayaFlux::Kriya {

/**
 * @struct TapSetting
 * @brief How one tap reads a stream. TapSetBuilder describes its taps with the same settings.
 */
struct TapSetting {
    /** @brief Speed relative to the source, not negative. Use backward to reverse. */
    double speed { 1.0 };

    /** @brief Read from the end of the region towards its start. */
    bool backward {};

    /** @brief Linear gain. */
    double level { 1.0 };

    /** @brief Source channel read. Unset, a voice reads the channel it plays on. */
    std::optional<uint32_t> source_channel;

    /**
     * @brief Trail the write head of a live ring by this many seconds, over time since the tap began.
     *
     * Replaces speed, backward and repeat.
     */
    std::shared_ptr<const Kinesis::TimeMap> lag;

    /** @brief Restart every so many seconds, read as each repeat begins. */
    std::shared_ptr<const Kinesis::TimeMap> repeat;

    /** @brief Loop the region, or read it once. */
    bool loop { true };

    /** @brief First frame of the region. */
    uint64_t start_frame {};

    /** @brief One past the last frame of the region, 0 for the end of the stream. */
    uint64_t end_frame {};

    /**
     * @brief Seconds between making the slice and starting it.
     *
     * Read by lag alone, which counts from the write head the tap will find then.
     * Whoever starts the slice does the waiting.
     */
    double enters_after {};
};

/**
 * @brief The slice that reads a stream as a tap does.
 *
 * Give it to a SamplingPipeline to hear it, or to Earshot::capture to analyse it.
 * A lag never goes below two blocks, so the tap stays behind the frames being
 * written. Each slice has its own position: give every voice one of its own.
 *
 * @param stream       Source stream.
 * @param tap          The tap's settings.
 * @param block_frames Engine buffer size in frames.
 * @param velocity     Frames per second, negative backwards, read while the slice
 *                     plays, so writing it changes speed without a jump. Null
 *                     takes the setting's speed for good. Unused with a lag.
 * @param head         Write head a lag counts from. Unset takes the stream's now.
 * @return Nothing when there is no stream or the region is under two frames.
 */
[[nodiscard]] inline std::optional<Kakshya::StreamSlice> tap_slice(
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    const TapSetting& tap,
    uint32_t block_frames,
    std::shared_ptr<const double> velocity = nullptr,
    std::optional<uint64_t> head = std::nullopt)
{
    if (!stream) {
        return std::nullopt;
    }

    const uint64_t frames = stream->get_num_frames();
    const uint64_t end = (tap.end_frame == 0 || tap.end_frame > frames) ? frames : tap.end_frame;
    if (tap.start_frame + 1 >= end) {
        return std::nullopt;
    }

    const auto rate = static_cast<double>(stream->get_sample_rate());

    auto slice = Kakshya::StreamSlice::from_frame_range(stream, tap.start_frame, end - 1);
    slice.looping = tap.loop;
    slice.scale = tap.level;
    slice.source_channel = tap.source_channel;

    if (tap.lag) {
        const double shortest = 2.0 * static_cast<double>(block_frames) / rate;
        Kinesis::TimeMap lag_frames { .fn = [lag = tap.lag, rate, shortest](const double& t) -> double {
            return std::max((*lag)(t), shortest) * rate;
        } };
        const double origin = static_cast<double>(head.value_or(stream->get_write_head(0))) + rate * tap.enters_after;
        slice.with_time_map(Kinesis::TimeMaps::lagged(origin, rate, std::move(lag_frames)));
        return slice;
    }

    slice.repeat = tap.repeat;
    if (!velocity) {
        velocity = std::make_shared<const double>((tap.backward ? -tap.speed : tap.speed) * rate);
    }
    const auto from = static_cast<double>(tap.backward ? end - 1 : tap.start_frame);
    slice.with_time_map(Kinesis::TimeMaps::integrated(from, std::move(velocity)));
    return slice;
}

} // namespace MayaFlux::Kriya
