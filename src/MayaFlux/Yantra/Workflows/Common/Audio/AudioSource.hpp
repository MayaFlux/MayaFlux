#pragma once

#include "CaptureSubject.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/TimeMapEditor.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/View.hpp"

#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Kakshya/Region/RegionSegment.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Kriya/PipelineHelpers/TapSetting.hpp"

namespace MayaFlux::Kriya {
class SamplingPipeline;
}

/**
 * @file AudioSource.hpp
 * @brief A stream held as something to measure, mark, edit and play, apart from whatever shows it.
 */

namespace MayaFlux::Yantra::Common {

/** @brief Transform length of the spectrum a source is measured with. */
inline constexpr uint32_t k_audio_window = 1024;

/** @brief Bands of that spectrum. */
inline constexpr uint32_t k_audio_bands = 64;

/** @brief Bins of that transform, up to Nyquist. */
inline constexpr size_t k_audio_bins = k_audio_window / 2;

/** @brief The colours the taps of a source take in turn. */
inline constexpr std::array<glm::vec3, 6> k_tap_colors { {
    { 0.95F, 0.62F, 0.25F },
    { 0.35F, 0.78F, 0.72F },
    { 0.78F, 0.52F, 0.92F },
    { 0.62F, 0.82F, 0.35F },
    { 0.95F, 0.45F, 0.55F },
    { 0.45F, 0.65F, 0.98F },
} };

/**
 * @brief The first FFT bin of each band, and the last bin after them. Bands widen as
 *        the square of their number and each holds at least one bin.
 */
[[nodiscard]] MAYAFLUX_API const std::array<size_t, k_audio_bands + 1>& band_bins();

/** @brief What a row of an AudioSource's stack does to its channels. */
enum class AudioAction : uint8_t {
    Edit, ///< A spectral selection edit, one region of AudioSource::queued, in order
    Pitch, ///< Move the pitch heard to the pitch drawn
    Level ///< Multiply by the level drawn
};

/** @brief Values drawn over a stream, one every hop frames, NaN where nothing was drawn. */
struct MAYAFLUX_API Curve {
    static constexpr uint32_t hop = 256;

    std::vector<float> values;
    bool drawn { false };

    void clear();
    void stroke(uint64_t from, double from_value, uint64_t to, double to_value);
    [[nodiscard]] std::optional<float> at(uint64_t frame) const;
};

/** @brief What can be drawn over a plot to read it by. */
enum class PlotGuide : uint8_t {
    Grid, ///< Lines at the times below and the values of the axis
    Axis, ///< Those values, written
    Legend ///< What the colours or the line stand for
};

/** @brief Which guides a plot shows, by PlotGuide. */
using PlotGuides = std::array<bool, 3>;

/**
 * @struct AudioCurves
 * @brief Lines over the frames of a stream they were measured at, shown by an editor as a lane.
 *
 * @code
 * source->curves.push_back(std::make_shared<AudioCurves>(AudioCurves { "mine", { 0, 512 }, { { 0.1, 0.4 } } }));
 * @endcode
 */
struct AudioCurves {
    std::string name; ///< Shown, never looked up
    std::vector<uint64_t> positions; ///< Frames, ascending
    std::vector<std::vector<double>> lines; ///< Each as long as positions
    PlotGuides guides {};
    Kinesis::AABB1D shown { .min = 0.0, .max = 1.0 }; ///< The part of its range drawn, as fractions
};

/**
 * @struct AudioTap
 * @brief One reader of a source: a Kriya::TapSetting and where it sounds.
 */
struct AudioTap {
    /** @brief Where it sounds: an output channel and the slot it holds there. */
    struct Seat {
        uint32_t output {};
        uint8_t slot {};
    };

    uint32_t id {}; ///< Stays with it as others come and go
    Kriya::TapSetting setting;
    std::shared_ptr<double> velocity; ///< Frames a second, negative backwards
    std::vector<Seat> seats;
    std::optional<TimeCurve> curve; ///< Read along this in place of the velocity
    std::shared_ptr<glm::dvec2> range; ///< First and last frame the curve covers
};

/**
 * @struct AudioSource
 * @brief A stream, what was measured of it and what was done over it.
 *
 * A player and an editor read and write it, so one can be put away and the other
 * made over it with the selection, zoom, regions, curves, taps and playback
 * carried over.
 *
 * A tap is a Kriya::TapSetting read through Kriya::tap_slice by a
 * Kriya::SamplingPipeline, one pipeline for each output. open_output and outputs
 * are given by whoever holds the source. The tap calls belong to one thread and
 * ignore an index there is no tap at.
 *
 * @code
 * const auto tap = source->add_tap({ 0, 48000 });
 * source->route_tap(*tap, 1, true);
 * source->play_tap(*tap);
 * @endcode
 */
struct AudioSource : std::enable_shared_from_this<AudioSource> {
    std::string name;
    std::shared_ptr<Kakshya::DynamicSoundStream> stream;
    std::optional<CaptureRecipe> made_from; ///< How it was captured, when it was
    uint64_t length { 0 };
    double rate { 48000.0 };
    float peak { 1.0F };

    std::vector<float> spectrum; ///< k_audio_bands values a window
    std::vector<uint64_t> windows;
    float spectrum_peak { 0.0F };

    std::vector<uint64_t> pitch_at;
    std::vector<float> pitch_hz;
    std::vector<float> pitch_sure;

    Curve level; ///< Gain, 0 to 2
    Curve target; ///< Pitch wanted, in octaves above 1 Hz
    std::vector<std::shared_ptr<Kakshya::RegionGroup>> groups; ///< Shown a lane each, in this order
    std::shared_ptr<Kakshya::RegionGroup> marked; ///< The one of groups that marking adds to, made when first used
    /** The group the picked operations run on, the marks once any are made. None runs them on the selection, else all of the stream. */
    std::shared_ptr<Kakshya::RegionGroup> chosen;
    /** The list of grains, one of grains, the picked operations run on in place of chosen; chosen and this are not both held. */
    std::shared_ptr<std::vector<Kakshya::RegionSegment>> chosen_grains;
    std::optional<std::pair<std::shared_ptr<Kakshya::RegionGroup>, size_t>> taken; ///< A group and a region of it
    /**
     * Grains as segments of the stream, each list named and shown a lane after the groups, in this order. A segment's
     * own values are what was set on that grain, and they travel with it through every operation.
     */
    std::vector<std::pair<std::string, std::shared_ptr<std::vector<Kakshya::RegionSegment>>>> grains;
    std::optional<std::pair<std::shared_ptr<std::vector<Kakshya::RegionSegment>>, size_t>> grain_taken; ///< A list of grains and one of it
    std::vector<std::shared_ptr<AudioCurves>> curves; ///< Shown a lane each by an editor, in this order
    std::array<PlotGuides, 3> guides {}; ///< Of the waveform, spectrogram and pitch
    /** The part of each of those drawn up and down, as fractions of its whole range. */
    std::array<Kinesis::AABB1D, 3> shown { { { .min = 0.0, .max = 1.0 }, { .min = 0.0, .max = 1.0 }, { .min = 0.0, .max = 1.0 } } };
    std::optional<Stretch> selected;
    /** Bins [first, end) of the k_audio_window transform that the selection reaches up and down, set by a right drag on the spectrogram. */
    std::optional<Stretch> band;
    /** The spectral edits waiting to be applied, a region each carrying a shared_ptr to the SpectralTransformerConfig that edits it. Shown as a group. */
    std::shared_ptr<Kakshya::RegionGroup> queued;
    /**
     * What is waiting to be applied, in the order it was made, and whether each takes part. An Edit stands for
     * the next region of queued, a Pitch or Level for the curve drawn. reconcile_stack() keeps it true to them.
     */
    std::vector<std::pair<AudioAction, bool>> stack;
    std::optional<uint64_t> position; ///< Where playing starts, set by a press on a plot, dropped by a new selection
    Stretch view { 0, 0 };

    bool loop { false };
    double volume { 1.0 };
    double speed { 1.0 };
    /** Playing the stream as it is: one pipeline for each channel that has an output, channel n on output n. */
    std::vector<std::shared_ptr<Kriya::SamplingPipeline>> audition;

    std::vector<AudioTap> taps;
    /** @brief A built pipeline playing this stream on an output, or null. */
    std::function<std::shared_ptr<Kriya::SamplingPipeline>(uint32_t output)> open_output;
    uint32_t outputs { 1 }; ///< Outputs a tap can be sent to
    std::vector<std::shared_ptr<Kriya::SamplingPipeline>> samplers; ///< By output, made when first used
    uint32_t next_tap { 1 }; ///< The id the next tap takes
    std::optional<uint32_t> mapped; ///< The tap whose time map a view shows in place
    std::vector<std::pair<uint32_t, std::shared_ptr<TimeMapWindow>>> map_windows; ///< Time maps in windows of their own

    bool editing { false }; ///< Shown by an editor
    bool for_render { false }; ///< Written to a file by the render pane's lanes
    std::array<bool, 3> hidden {}; ///< The editor's waveform, spectrogram and pitch

    [[nodiscard]] MAYAFLUX_API bool sounding() const;

    /** @brief Stop what audition plays. */
    MAYAFLUX_API void stop_audition();

    /**
     * @brief Make stack agree with what is drawn and queued.
     *
     * A curve drawn with no row gets one at the end, a row of a curve that was cleared goes, and so do
     * Edit rows beyond the regions of queued and regions beyond the Edit rows are given rows at the end.
     */
    MAYAFLUX_API void reconcile_stack();

    /** @brief Drop the row at an index, and what it stands for: its region or its curve. */
    MAYAFLUX_API void drop_row(size_t row);

    /**
     * @brief Stop it and let go of its stream, its pipelines and their buffers,
     *        its taps, regions, curves and what was measured. No view of it
     *        may be drawn afterwards, and it takes no new tap.
     */
    MAYAFLUX_API void release();

    /**
     * @brief A looping tap over a stretch, on the first output, at the source's
     *        volume and speed. It does not sound until played.
     * @return Its index, or nothing for a stretch under two frames or no output.
     */
    MAYAFLUX_API std::optional<size_t> add_tap(const Stretch& stretch);

    /** @brief Start a tap from the beginning of its stretch, restarting one that sounds. */
    MAYAFLUX_API void play_tap(size_t index);
    MAYAFLUX_API void stop_tap(size_t index);
    MAYAFLUX_API void stop_taps();
    MAYAFLUX_API void remove_tap(size_t index);

    /** @brief Give a tap another stretch, heard from the next block. */
    MAYAFLUX_API void place_tap(size_t index, const Stretch& stretch);
    MAYAFLUX_API void loop_tap(size_t index, bool loop);

    /** @brief Turn a tap around from where it is. A tap with a curve is not affected. */
    MAYAFLUX_API void reverse_tap(size_t index, bool backward);

    /** @brief Set a tap's level, heard from the next block. */
    MAYAFLUX_API void level_tap(size_t index, double level);

    /**
     * @brief Read a tap from one channel of the stream on every output it is routed to, heard from the
     *        next block. With none, each output reads the channel of its own number, wrapping round the
     *        stream's channels. A channel the stream does not have is ignored.
     */
    MAYAFLUX_API void channel_tap(size_t index, std::optional<uint32_t> channel);

    /**
     * @brief Read a tap along a curve over its stretch, or at its velocity again
     *        when there is none. A sounding tap starts from the beginning.
     */
    MAYAFLUX_API void set_tap_curve(size_t index, std::optional<TimeCurve> curve);

    /**
     * @brief What a tap sounds, played through offline: a channel of samples for each output, up to the last it is routed to.
     *        An output it is not routed to is silent, so a channel stays the output it sounds on.
     *
     * Its speed, direction, level, loop and time map apply as they do when it plays. A looping tap goes round
     * @p passes times, and one with a time map lasts that many times the map's seconds, whether it repeats or not. A tap ends on a block of 64
     * frames, so what it comes to can run up to that much past its end, in silence. Nothing is played and the
     * tap is left as it was.
     *
     * @param index  The tap.
     * @param passes Times a looping tap goes round, at least 1.
     * @return Nothing for an index there is no tap at, or a tap with no output.
     */
    [[nodiscard]] MAYAFLUX_API std::optional<std::vector<std::vector<double>>> render_tap(size_t index, uint32_t passes = 1) const;

    /** @brief The index of the tap with an id. */
    [[nodiscard]] MAYAFLUX_API std::optional<size_t> tap_of(uint32_t id) const;

    /** @brief Seconds a sounding tap's curve has reached. */
    [[nodiscard]] MAYAFLUX_API std::optional<double> tap_elapsed(size_t index) const;

    /** @brief A tap's time map as an editor takes it. It holds this source weakly. */
    [[nodiscard]] MAYAFLUX_API TimeMapSubject tap_map(uint32_t id);

    /** @brief Show a tap's time map in a window of its own. One is kept for each tap. */
    MAYAFLUX_API void open_map_window(uint32_t id);

    /** @brief Add or drop an output of a tap. A sounding tap restarts so its outputs stay in step. */
    MAYAFLUX_API void route_tap(size_t index, uint32_t output, bool on);

    [[nodiscard]] MAYAFLUX_API bool tap_routed(size_t index, uint32_t output) const;
    [[nodiscard]] MAYAFLUX_API bool tap_sounding(size_t index) const;

    /** @brief The frame a tap reads next, on its first output. */
    [[nodiscard]] MAYAFLUX_API std::optional<uint64_t> tap_position(size_t index) const;

private:
    [[nodiscard]] uint32_t channel_of(const AudioTap& tap, const AudioTap::Seat& seat) const;
    [[nodiscard]] std::optional<Kakshya::StreamSlice> slice_of(const AudioTap& tap, const AudioTap::Seat& seat) const;
    bool seat_tap(AudioTap& tap, uint32_t output);
};

} // namespace MayaFlux::Yantra::Common
