#pragma once

#include "Chain.hpp"
#include "PipelineHelpers/TapSetting.hpp"
#include "SamplingPipeline.hpp"

namespace MayaFlux::Kriya {

/** @brief One tap of a TapSet, and where it is. */
struct TapState {
    /** @brief The voice that plays one of its outputs. */
    struct Voice {
        std::weak_ptr<SamplingPipeline> sampler;
        size_t slot {}; ///< Of the sampler, which other taps on the same channel share.
    };

    bool waits {}; ///< It has yet to enter.
    bool sounds {}; ///< One of its voices plays.
    double enters_after {}; ///< Seconds after the start of the set.
    double speed {}; ///< Relative to the source, negative backwards. Without effect where it has a lag.
    bool lagged {}; ///< It trails the write head and has no speed of its own.
    double level {}; ///< Of its first output.
    std::optional<uint64_t> position; ///< Of its first output, in frames of the stream.
    std::vector<Voice> voices; ///< One for each output, in the order its channels were given.
};

/**
 * @class TapSet
 * @brief One stream read by several independent taps.
 *
 * Like several samplers sharing a stream, each tap has its own entry time,
 * speed, direction, level and output channels. Made by TapSetBuilder::start().
 * Taps are numbered in the order they were declared. Copies share the same
 * taps. Taps that play or have yet to enter do so whether or not a copy is kept.
 */
class MAYAFLUX_API TapSet {
public:
    TapSet() = default;

    /**
     * @brief Number of taps.
     */
    [[nodiscard]] size_t tap_count() const { return m_taps.size(); }

    /**
     * @brief Change the level of a tap on all of its outputs.
     * @param tap  Tap number, in declaration order.
     * @param gain Linear gain.
     */
    void level(size_t tap, double gain);

    /**
     * @brief Change the speed of a tap while it plays.
     *
     * The tap carries on from where it is, so the change never jumps, and all
     * of its outputs change together. Zero holds the tap in place and a
     * negative ratio reads backwards. It has no effect on a tap made with lag.
     *
     * @param tap   Tap number, in declaration order.
     * @param ratio Speed relative to the source.
     */
    void speed(size_t tap, double ratio);

    /**
     * @brief The slice behind one output of a tap, for looping and region edits.
     *
     * Changes take effect on the next block and apply to that output only. Use
     * level() and speed() to change every output of a tap at once.
     *
     * @param tap    Tap number, in declaration order.
     * @param output Which of the tap's outputs, in the order its channels were given.
     */
    [[nodiscard]] Kakshya::StreamSlice& slice(size_t tap, size_t output = 0);

    /**
     * @brief Where a tap is in its stream, in frames. See SamplingPipeline::position.
     * @param tap    Tap number, in declaration order.
     * @param output Which of the tap's outputs, in the order its channels were given.
     */
    [[nodiscard]] std::optional<uint64_t> position(size_t tap, size_t output = 0) const;

    /**
     * @brief The sampling pipeline that plays one output of a tap.
     *
     * Taps on the same output channel share one pipeline. Its buffer can be
     * routed to another channel while the taps play.
     *
     * @param tap    Tap number, in declaration order.
     * @param output Which of the tap's outputs, in the order its channels were given.
     */
    [[nodiscard]] std::shared_ptr<SamplingPipeline> sampler(size_t tap, size_t output = 0) const;

    /** @brief Where each tap is, in declaration order. */
    [[nodiscard]] std::vector<TapState> state() const;

    /**
     * @brief state() to ask again and again without keeping the taps.
     * @return Nothing when asked once none of their samplers is left.
     */
    [[nodiscard]] std::function<std::optional<std::vector<TapState>>()> watch() const;

    /**
     * @brief Silence every tap and cancel entries that have not happened yet.
     */
    void stop();

private:
    friend class TapSetBuilder;

    struct Seat {
        std::shared_ptr<SamplingPipeline> sampler;
        size_t slot;
    };

    struct Tap {
        std::vector<Seat> seats;
        std::shared_ptr<double> velocity;
        double rate;
        bool lagged {};
        double enters_after {};
        std::optional<size_t> entry; ///< Step of m_entries that starts it. Nothing for one that enters at once.
    };

    std::vector<std::shared_ptr<SamplingPipeline>> m_pipelines;
    std::vector<Tap> m_taps;
    std::shared_ptr<EventChain> m_entries;
};

/**
 * @class TapSetBuilder
 * @brief Describes a tap set one tap at a time, then starts it.
 *
 * Each tap() begins a tap with defaults: enters at once, normal speed, forward,
 * full level, output channel 0. The calls that follow describe that tap until
 * the next tap(). Calling one before any tap() starts the first. loop() and
 * region() apply to every tap.
 *
 * @code
 * auto taps = MayaFlux::create_tap_set("res/h.wav")
 *     .tap().speed(1.0)
 *     .tap().enters_after(2.0).speed(3.0 / 2.0).level(0.8)
 *     .tap().enters_after(4.0).speed(2.0).backward().level(0.6).on_channels({ 0, 1 })
 *     .start();
 *
 * taps.speed(0, 0.5);
 * taps.stop();
 * @endcode
 *
 * Two taps at speeds 1.0 and 1.001 drift slowly out of phase. Speeds change
 * pitch, since taps read with interpolation.
 *
 * A tap plays the source channel with the same number as each output channel,
 * wrapping when the source has fewer, so a mono source sounds on every output
 * and a stereo one keeps left and right. from_channel() picks one source
 * channel for all of a tap's outputs.
 */
class MAYAFLUX_API TapSetBuilder {
public:
    /**
     * @param stream    Source stream. Null gives an empty set from start().
     * @param mgr       BufferManager the taps are supplied through.
     * @param scheduler Scheduler for the pipelines and the entries.
     * @param buf_size  Engine buffer size in frames.
     */
    TapSetBuilder(
        std::shared_ptr<Kakshya::DynamicSoundStream> stream,
        Buffers::BufferManager& mgr,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        uint32_t buf_size);

    /**
     * @brief Begin a new tap.
     */
    TapSetBuilder& tap();

    /**
     * @brief Seconds after start() before the current tap enters.
     */
    TapSetBuilder& enters_after(double seconds);

    /**
     * @brief Speed of the current tap relative to the source. Negative also reads backwards.
     */
    TapSetBuilder& speed(double ratio);

    /**
     * @brief Read the current tap backwards from the end of the region.
     */
    TapSetBuilder& backward(bool enable = true);

    /**
     * @brief Linear gain of the current tap on each of its outputs.
     */
    TapSetBuilder& level(double gain);

    /**
     * @brief Output channel of the current tap.
     */
    TapSetBuilder& on_channel(uint32_t channel);

    /**
     * @brief Several output channels for the current tap, which stay in step.
     *
     * An empty list is ignored.
     */
    TapSetBuilder& on_channels(const std::vector<uint32_t>& channels);

    /**
     * @brief Source channel the current tap plays on every output.
     */
    TapSetBuilder& from_channel(uint32_t channel);

    /**
     * @brief Make the current tap trail the write head of a live ring by @p seconds.
     *
     * For a stream that is being filled through append_frames in circular mode,
     * for example one made by create_ring and fed by record_into. The tap plays
     * what was written that long ago. It replaces speed and direction, so speed()
     * and repeat_every do not apply to it. Lags shorter than two blocks are
     * raised to two blocks so the tap stays behind the frames being written.
     */
    TapSetBuilder& lag(double seconds);

    /**
     * @brief Make the current tap trail a live ring by a lag that follows a time map.
     * @param seconds Map from seconds since the tap entered to the lag in seconds.
     *        A lag that grows plays slower and one that shrinks plays faster, so a
     *        moving lag glides or wobbles in pitch.
     */
    TapSetBuilder& lag(Kinesis::TimeMap seconds);

    /**
     * @brief Restart the current tap every @p seconds.
     *
     * Each repeat plays from the start of the region. Shorten it by giving a time
     * map instead: it is read at the start of each repeat, so a shrinking length
     * gives a stutter or bouncing repeat.
     */
    TapSetBuilder& repeat_every(double seconds);

    /**
     * @brief Restart the current tap with a repeat length that follows a time map.
     * @param seconds Map from seconds since start() to the length of the repeat
     *        that begins then, in seconds, for example TimeMaps::exponential.
     */
    TapSetBuilder& repeat_every(Kinesis::TimeMap seconds);

    /**
     * @brief Whether taps loop the region (default) or play it once.
     */
    TapSetBuilder& loop(bool enable = true);

    /**
     * @brief Restrict every tap to a region of the stream.
     * @param start_frame First frame.
     * @param end_frame   One past the last frame, 0 for the end of the stream.
     */
    TapSetBuilder& region(uint64_t start_frame, uint64_t end_frame = 0);

    /**
     * @brief Build the taps and start them.
     * @return The running set, empty if the stream or region is unusable.
     */
    [[nodiscard]] TapSet start();

private:
    struct Spec {
        TapSetting tap;
        std::vector<uint32_t> channels { 0 };
    };

    Spec& current();

    std::shared_ptr<Kakshya::DynamicSoundStream> m_stream;
    Buffers::BufferManager& m_mgr;
    std::shared_ptr<Vruta::TaskScheduler> m_scheduler;
    uint32_t m_buf_size;

    std::vector<Spec> m_specs;
    bool m_looping { true };
    uint64_t m_start_frame {};
    uint64_t m_end_frame {};
};

} // namespace MayaFlux::Kriya
