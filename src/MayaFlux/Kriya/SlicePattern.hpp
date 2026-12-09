#pragma once

#include "Pattern.hpp"

#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"

namespace MayaFlux::Buffers {
class StreamSliceProcessor;
}

namespace MayaFlux::Vruta {
class TaskScheduler;
class SoundRoutine;
}

namespace MayaFlux::Kriya {

/**
 * @concept SliceReading
 * @brief What a slice_pattern starts at each step: a Region; a pair of a Region and a level for each output; or a
 *        tuple of a Region, a level for each output and the envelope the reading sounds under
 */
template <typename Value>
concept SliceShaped = requires(const Value& value) {
    requires (std::tuple_size<std::remove_cvref_t<Value>>::value >= 3);
    { std::get<0>(value) } -> std::convertible_to<const Kakshya::Region&>;
    { *std::ranges::begin(std::get<1>(value)) } -> std::convertible_to<double>;
    { std::get<2>(value) } -> std::convertible_to<std::shared_ptr<const Kinesis::TimeMap>>;
};

template <typename Value>
concept SliceReading = std::convertible_to<const Value&, const Kakshya::Region&>
    || requires(const Value& value) {
           { value.first } -> std::convertible_to<const Kakshya::Region&>;
           { *std::ranges::begin(value.second) } -> std::convertible_to<double>;
       }
    || SliceShaped<Value>;

/**
 * @brief A pattern whose steps start readings on pools of voices, each on its own frame
 * @tparam Index Step index type, default uint64_t
 * @param scheduler Runs the routine, which adds itself to it. Its sample clock places the steps.
 * @param outputs   Processors whose loaded slots are the voices, one for each output, all attached
 *                  to buffers of one length.
 * @param values    As pattern(): a generator, a range or `recurring(range)`, of SliceReading values.
 * @param durations As pattern(): seconds between steps, at the scheduler's sample rate.
 * @return The routine, or nullptr for a null scheduler, no outputs, a null or unattached
 *         output, or values or durations pattern() refuses.
 *
 * The routine resumes once a block, in the scheduler's buffer pass, and starts every step that
 * falls in that block with StreamSliceProcessor::start, offset to its frame. The first step is
 * on the first frame of the first block after it is added. Steps are at least a frame apart; the
 * seconds are summed and rounded once, so the spacing does not drift. A Region starts on every
 * output; a pair starts on output n at level n, skips a level of zero or less and outputs
 * past its levels; a tuple starts as a pair does, each voice it starts under its envelope, which
 * stays on the voice for the readings after it. A step with no idle voice takes the one started
 * longest ago.
 *
 * Voices are processed in the same buffer pass, so a routine added after a SamplingPipeline is
 * built sounds every step one block after its frame, all alike.
 *
 * ```cpp
 * auto grains = Kriya::slice_pattern(get_scheduler(), { left->processor(), right->processor() },
 *     Kriya::recurring(std::vector {
 *         std::pair { left->slice_from_range(0, 2399).region, std::vector { 0.9, 0.2 } },
 *         std::pair { left->slice_from_range(9600, 11999).region, std::vector { 0.2, 0.9 } } }),
 *     { 0.02, 0.03 });
 * ```
 */
template <std::incrementable Index = uint64_t, typename Values, typename Durations = std::vector<double>>
    requires PatternValues<Values, Index>
    && SliceReading<std::remove_cvref_t<pattern_value_t<Values, Index>>>
    && PatternDurations<Durations>
std::shared_ptr<Vruta::SoundRoutine> slice_pattern(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    std::vector<std::shared_ptr<Buffers::StreamSliceProcessor>> outputs,
    Values values,
    Durations durations);

/**
 * @brief What a slice_pattern sounds, played through offline on outputs of its own
 * @tparam Index Step index type, default uint64_t
 * @param voices      For each output, the slices loaded as its voices, in slot order. Output n
 *                    reads stream channel n unless a slice's source_channel says otherwise.
 * @param values      As slice_pattern().
 * @param durations   As slice_pattern().
 * @param most_frames Frames after which it stops, whatever still sounds.
 * @param block       Frames of a block.
 * @param release     As StreamSliceProcessor::set_release.
 * @return A channel of samples for each output, all one length, a whole number of blocks.
 *         Empty when nothing could be made to sound.
 *
 * Live and offline are one path: the same routine runs on a TaskScheduler and a
 * StreamSliceProcessor on a buffer of its own for each output, a block at a time, until the
 * pattern has ended and no voice sounds, or most_frames. The scheduler is made at the rates
 * already registered, so nothing live changes. Nothing is played.
 */
template <std::incrementable Index = uint64_t, typename Values, typename Durations = std::vector<double>>
    requires PatternValues<Values, Index>
    && SliceReading<std::remove_cvref_t<pattern_value_t<Values, Index>>>
    && PatternDurations<Durations>
std::vector<std::vector<double>> render_slice_pattern(
    std::vector<std::vector<Kakshya::StreamSlice>> voices,
    Values values,
    Durations durations,
    uint64_t most_frames,
    uint32_t block = 64,
    uint32_t release = 0);

namespace Detail {

    using SliceOutputs = std::vector<std::shared_ptr<Buffers::StreamSliceProcessor>>;

    MAYAFLUX_API std::vector<std::vector<double>> render_slices(
        std::vector<std::vector<Kakshya::StreamSlice>> voices,
        uint64_t most_frames,
        uint32_t block,
        uint32_t release,
        const std::function<std::shared_ptr<Vruta::SoundRoutine>(const std::shared_ptr<Vruta::TaskScheduler>&, SliceOutputs)>& make);

} // namespace Detail

} // namespace MayaFlux::Kriya

#include "SlicePattern.inl"
