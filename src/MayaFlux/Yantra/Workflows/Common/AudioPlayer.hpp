#pragma once

#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Kriya/PipelineHelpers/TapSetting.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Navigator.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Portal/Text/GlyphShapes.hpp"
#include "MayaFlux/Portal/Text/Icons.hpp"
#include "MayaFlux/Yantra/Workflows/Common/CaptureSubject.hpp"
#include "MayaFlux/Yantra/Workflows/Common/TimeMapEditor.hpp"

namespace MayaFlux::Kriya {
class SamplingPipeline;
}

/**
 * @file AudioPlayer.hpp
 * @brief A stream on a surface as something to play: waveform, regions and transport.
 */

namespace MayaFlux::Yantra::Common {

class RegionView;

/** @brief Frames [first, end). */
using Stretch = std::pair<uint64_t, uint64_t>;

/** @brief Transform length of the spectrum a source is measured with. */
inline constexpr uint32_t k_audio_window = 1024;

/** @brief Bands of that spectrum. */
inline constexpr uint32_t k_audio_bands = 64;

/** @brief The colours of the audio views. What is plotted keeps colours of its own. */
[[nodiscard]] inline const Portal::Forma::Pastelle::Palette& palette()
{
    static const Portal::Forma::Pastelle::Palette made = Portal::Forma::Pastelle::make_palette();
    return made;
}

using Portal::Text::k_back_shape;
using Portal::Text::k_bar_shape;
using Portal::Text::k_down_shape;
using Portal::Text::k_play_shape;
using Portal::Text::k_rewind_left_shape;
using Portal::Text::k_rewind_right_shape;
using Portal::Text::k_stop_shape;
using Portal::Text::k_up_shape;

/** @brief Lines of their own colours, seven floats each: two ends, then the colour. */
[[nodiscard]] MAYAFLUX_API Portal::Forma::GeometryFn<std::vector<float>> tinted_lines(float thickness);

/** @brief Rounded boxes of their own colours, seven floats each: left, right, bottom, top, then the colour. */
[[nodiscard]] MAYAFLUX_API Portal::Forma::GeometryFn<std::vector<float>> tinted_boxes(glm::vec2 pixel);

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
 * @struct AudioVoice
 * @brief One reader of a source, as a tap reads: its settings and where it sounds.
 */
struct AudioVoice {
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
 * made over it with the selection, zoom, regions, curves, voices and playback
 * carried over.
 *
 * A voice is a Kriya::TapSetting read through Kriya::tap_slice by a
 * Kriya::SamplingPipeline, one pipeline for each output. open_output and outputs
 * are given by whoever holds the source. The voice calls belong to one thread and
 * ignore an index there is no voice at.
 *
 * @code
 * const auto voice = source->add_voice({ 0, 48000 });
 * source->route_voice(*voice, 1, true);
 * source->play_voice(*voice);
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
    std::optional<std::pair<std::shared_ptr<Kakshya::RegionGroup>, size_t>> taken; ///< A group and a region of it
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

    std::vector<AudioVoice> voices;
    /** @brief A built pipeline playing this stream on an output, or null. */
    std::function<std::shared_ptr<Kriya::SamplingPipeline>(uint32_t output)> open_output;
    uint32_t outputs { 1 }; ///< Outputs a voice can be sent to
    std::vector<std::shared_ptr<Kriya::SamplingPipeline>> samplers; ///< By output, made when first used
    uint32_t next_voice { 1 }; ///< The id the next voice takes
    std::optional<uint32_t> mapped; ///< The voice whose time map a view shows in place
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
     *        its voices, regions, curves and what was measured. No view of it
     *        may be drawn afterwards, and it takes no new voice.
     */
    MAYAFLUX_API void release();

    /**
     * @brief A looping voice over a stretch, on the first output, at the source's
     *        volume and speed. It does not sound until played.
     * @return Its index, or nothing for a stretch under two frames or no output.
     */
    MAYAFLUX_API std::optional<size_t> add_voice(const Stretch& stretch);

    /** @brief Start a voice from the beginning of its stretch, restarting one that sounds. */
    MAYAFLUX_API void play_voice(size_t index);
    MAYAFLUX_API void stop_voice(size_t index);
    MAYAFLUX_API void stop_voices();
    MAYAFLUX_API void remove_voice(size_t index);

    /** @brief Give a voice another stretch, heard from the next block. */
    MAYAFLUX_API void place_voice(size_t index, const Stretch& stretch);
    MAYAFLUX_API void loop_voice(size_t index, bool loop);

    /** @brief Turn a voice around from where it is. A voice with a curve is not affected. */
    MAYAFLUX_API void reverse_voice(size_t index, bool backward);

    /**
     * @brief Read a voice along a curve over its stretch, or at its velocity again
     *        when there is none. A sounding voice starts from the beginning.
     */
    MAYAFLUX_API void set_voice_curve(size_t index, std::optional<TimeCurve> curve);

    /**
     * @brief What a voice sounds, played through offline: a channel of samples for each output, up to the last it is routed to.
     *        An output it is not routed to is silent, so a channel stays the output it sounds on.
     *
     * Its speed, direction, level, loop and time map apply as they do when it plays. A looping voice goes round
     * @p passes times, and one with a time map lasts that many times the map's seconds, whether it repeats or not. A voice ends on a block of 64
     * frames, so what it comes to can run up to that much past its end, in silence. Nothing is played and the
     * voice is left as it was.
     *
     * @param index  The voice.
     * @param passes Times a looping voice goes round, at least 1.
     * @return Nothing for an index there is no voice at, or a voice with no output.
     */
    [[nodiscard]] MAYAFLUX_API std::optional<std::vector<std::vector<double>>> render_voice(size_t index, uint32_t passes = 1) const;

    /** @brief The index of the voice with an id. */
    [[nodiscard]] MAYAFLUX_API std::optional<size_t> voice_of(uint32_t id) const;

    /** @brief Seconds a sounding voice's curve has reached. */
    [[nodiscard]] MAYAFLUX_API std::optional<double> voice_elapsed(size_t index) const;

    /** @brief A voice's time map as an editor takes it. It holds this source weakly. */
    [[nodiscard]] MAYAFLUX_API TimeMapSubject voice_map(uint32_t id);

    /** @brief Show a voice's time map in a window of its own. One is kept for each voice. */
    MAYAFLUX_API void open_map_window(uint32_t id);

    /** @brief Add or drop an output of a voice. A sounding voice restarts so its outputs stay in step. */
    MAYAFLUX_API void route_voice(size_t index, uint32_t output, bool on);

    [[nodiscard]] MAYAFLUX_API bool voice_routed(size_t index, uint32_t output) const;
    [[nodiscard]] MAYAFLUX_API bool voice_sounding(size_t index) const;

    /** @brief The frame a voice reads next, on its first output. */
    [[nodiscard]] MAYAFLUX_API std::optional<uint64_t> voice_position(size_t index) const;

private:
    [[nodiscard]] std::optional<Kakshya::StreamSlice> slice_of(const AudioVoice& voice, const AudioVoice::Seat& seat) const;
    bool seat_voice(AudioVoice& voice, uint32_t output);
};

/** @brief What the window cursor shows over a view. */
enum class AudioPointer : uint8_t {
    Arrow, ///< The system's
    Select, ///< Over a plot, where a right drag selects
    Edit, ///< Over a plot that a held Shift lets be drawn on
    Grab, ///< Over a voice, which can be taken and moved
    Move, ///< While a drag moves what it holds
    Seeking, ///< While a left press on a plot carries the playhead
    Selecting ///< While a right drag marks out a selection
};

/** @brief The lanes a view can lay out, top to bottom. */
enum class AudioLane : uint8_t {
    Waveform,
    Spectrogram,
    Pitch,
    Regions,
    Voices,
    Curves ///< An editor's measured curves, a part for each
};

inline constexpr size_t k_audio_lanes = 6;

/** @brief A part of an AudioPlayer beside its lanes. */
enum class AudioPart : uint8_t {
    Time,
    Play,
    Recapture,
    Switch,
    Zoom,
    AddVoice,
    PlayVoices,
    Height ///< The upright slider zooming every plot up and down
};

/** @brief A part of one voice's row. Its outputs are AudioPlayer::output_area(). */
enum class VoicePart : uint8_t {
    Bar,
    Play,
    Restart,
    Reverse,
    Loop,
    Map,
    Remove
};

/**
 * @class AudioPlayer
 * @brief The waveform of a source with its regions, time axis, playhead and play controls.
 *
 * With Events::recapture set, "recapture" stands beside play.
 *
 * The view of one AudioSource in a stretch of a surface. It plays nothing itself:
 * its controls write the source and call Events, and it follows the source's voice.
 * Right drag selects. Scroll zooms time, and with Shift held the plot under the
 * pointer up and down. Middle drag moves in time, and with Shift held that plot
 * up and down. The upright slider beside the time one zooms every plot up and down. A left press on a plot sets
 * where playing starts and a drag moves it along, which the playhead shows. With
 * Shift held it is left to an editor. A left press on a region
 * takes it and selects its frames, so that playing plays it. Regions that overlap are stacked in rows, each a line of text high,
 * and the waveform takes the rest. "grid", "axis" and "key" under a plot's name
 * switch its guides. The slider across zooms time about the middle of what
 * is shown.
 *
 * The voices lane sits above the regions, which take a lane for each group. "+" makes a voice over the selection, or
 * over all of the source. Each voice has a row: play or stop, restart, reverse,
 * loop, a button for each output, "map" and remove, and a bar over its stretch
 * which a left drag moves, or reshapes from an end. "map" opens a TimeMapEditor
 * for the voice below the time axis, one at a time, from which it can be moved
 * into a window of its own. A sounding voice shows where it is on its row
 * and on the waveform, in its colour. The header plays or stops them all.
 *
 * Use it from the graphics thread. Hold it by shared_ptr, build() it,
 * and clear() it before letting go.
 */
class MAYAFLUX_API AudioPlayer : public std::enable_shared_from_this<AudioPlayer> {
public:
    /** @brief Sizes on a surface, from its extent and the default font. */
    struct MAYAFLUX_API Metrics {
        glm::vec2 pixel { 0.0F };
        glm::vec2 margin { 0.0F };
        glm::vec2 pad { 0.0F };
        glm::vec2 gap { 0.0F };
        float row { 0.06F };
        float line { 0.05F };

        [[nodiscard]] static Metrics of(const Portal::Forma::Surface& surface);

        /** @brief The width a button holding this text takes. */
        [[nodiscard]] float width_of(const std::string& content) const;
    };

    /** @brief A line of text on a surface. */
    struct Label {
        Portal::Forma::Element element;
        uint32_t id {};
    };

    /** @brief What the view asks of whoever holds it. */
    struct Events {
        std::function<void()> pressed; ///< The view was pressed in
        std::function<void()> play; ///< Start or stop playing the source
        std::function<void()> switched; ///< Turn into the other view
        std::function<void()> selected; ///< The selection changed
        std::function<void()> recapture; ///< Capture it again. Without one there is no button
        std::function<void()> taken; ///< A press took a region
        std::function<void()> sought; ///< A press or drag on a plot set the source's position
        std::function<void()> released; ///< That press or drag ended
    };

    /** @brief A filled rounded box that takes no input. @return Its id, also added to @p owned. */
    static uint32_t dress(Portal::Forma::Surface& surface, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const glm::vec4& color, float radius);

    /** @brief One line of text centred up and down within a box and set in from its left. */
    static Label label(Portal::Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color = palette().text);

    static void relabel(Portal::Forma::Surface& surface, const Metrics& metrics, Label& text,
        const Kinesis::AABB2D& box, const std::string& content);

    /** @brief A box with text that calls @p act on a left press. */
    static Label button(Portal::Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, const std::string& content, std::function<void()> act,
        const glm::vec4& color = palette().control);

    /**
     * @brief An unseen strip where a layout divides, dragged to move the division.
     *
     * Made on the first call and moved by later ones, so it stays held while the
     * layout around it is made again. @p dragged is given the pointer as it
     * moves; lay out from your next frame, not from within the call. Take it off
     * with Surface::destroy().
     */
    static void divider(Portal::Forma::Surface& surface, std::optional<uint32_t>& strip,
        const Kinesis::AABB2D& box, std::function<void(glm::vec2)> dragged);

    /**
     * @brief A filled icon centred in a box, as tall as most of it. It takes no input.
     * @return Its id, also added to @p owned.
     */
    static uint32_t glyph(Portal::Forma::Surface& surface, std::vector<uint32_t>& owned,
        const Kinesis::AABB2D& box, std::span<const glm::vec2> shape);

    AudioPlayer(Portal::Forma::Surface surface, std::shared_ptr<AudioSource> source, Events events);
    virtual ~AudioPlayer() = default;

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;
    AudioPlayer(AudioPlayer&&) = delete;
    AudioPlayer& operator=(AudioPlayer&&) = delete;

    /** @brief The least height its lanes, controls and time labels need. */
    [[nodiscard]] float least_height() const;

    /** @brief Share of spare height it takes beside other views. */
    [[nodiscard]] virtual float weight() const { return 3.0F; }

    /** @brief Place it between two heights, with its panel ending at @p edge, and draw it. */
    void build(float top, float bottom, float edge);

    /** @brief Take it off the surface. */
    void clear();

    /**
     * @brief Take what its controls and the source's voice now say. Call once a frame.
     * @return True when its layout has to be made again.
     */
    bool follow();

    /** @brief Draw what the source now holds. */
    void draw();

    void set_active(bool active);

    /** @brief Where a part is. Nothing for what is not shown. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(AudioPart part) const;

    /** @brief Where a lane is, or nothing when it is not drawn. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(AudioLane lane) const;

    /** @brief Where a part of the row of the voice at an index is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(VoicePart part, size_t voice) const;

    /** @brief Where the button that sends a voice to an output is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> output_area(size_t voice, uint32_t output) const;

    /** @brief Where a part of the open time map is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(TimeMapPart part) const;

    /** @brief Where the open time map's button for a shape is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(TimeShape shape) const;

    /** @brief The element over its lanes, which takes keyboard focus. */
    [[nodiscard]] uint32_t backdrop() const { return m_backdrop; }

    /** @brief Whether an element is one of its own. */
    [[nodiscard]] bool owns(uint32_t element) const;

    [[nodiscard]] const std::shared_ptr<AudioSource>& source() const { return m_source; }

    void zoom(const Stretch& stretch);
    void show_all();

    /** @brief Mark out the source's selection, or none. */
    void show_selection();

    void toggle_loop();

    /** @brief Analyze what is shown more finely. False where there is nothing to. */
    virtual bool focus() { return false; }

    /**
     * @brief Move one edge of the selection to where the pointer last was, in place of dragging one out.
     *
     * The edge is the time under the pointer; with @p band it is the height under it, on a spectrogram.
     * The other edge stays, or is the end of the view where nothing is selected. Edges that cross change
     * places. False where the pointer has not been over the view, or the edge would leave nothing selected.
     *
     * @param end  The later edge, else the earlier.
     * @param band The vertical extent, else the time.
     */
    bool set_edge(bool end, bool band);

    /** @brief What the window cursor shows now. */
    [[nodiscard]] AudioPointer pointer() const { return m_pointer; }

protected:
    struct LaneSpec {
        AudioLane lane;
        bool laid; ///< Takes room
        bool open; ///< Is drawn
        bool eye; ///< Its name hides and shows it
    };

    [[nodiscard]] virtual std::vector<LaneSpec> lanes() const;
    [[nodiscard]] virtual std::string switch_name() const { return "edit"; }

    virtual void build_lanes() { }
    virtual void clear_lanes() { }
    virtual void draw_lanes() { }
    virtual void attached() { }

    /** @brief The selection changed. Called after the source's own is set, with nothing when it was cleared. */
    virtual void chosen(const std::optional<Portal::Forma::NavigatorSelection>& selection) { static_cast<void>(selection); }
    virtual void pressed(glm::vec2 at);
    virtual void dragged(glm::vec2 at);

    /** @brief The height the navigator marks for the selection, where it is not the whole. */
    [[nodiscard]] virtual std::optional<Kinesis::AABB1D> selection_up() const { return std::nullopt; }

    /** @brief What the cursor shows with the pointer at a point, a Shift held or not. */
    [[nodiscard]] virtual AudioPointer pointer_at(glm::vec2 at) const;

    /** @brief Show a pointer on the window, where it is not already, from the icon font if there is one. */
    void show_pointer(AudioPointer which);

    /** @brief Show what a drag going on, or else what is under the pointer, shows. */
    void refresh_pointer();

    /** @brief Whether a point is on the waveform, spectrogram, pitch or a measured curve. */
    [[nodiscard]] bool on_plot(glm::vec2 at) const;

    /** @brief Values of a plot's axis, as heights from 0 to 1 and what each reads. */
    using Ticks = std::vector<std::pair<float, std::string>>;

    [[nodiscard]] virtual Ticks ticks_of(AudioLane lane) const;

    /** @brief Evenly spaced ticks over the part of a range that is shown, read by @p value of a fraction of it. */
    [[nodiscard]] static Ticks spread(const Kinesis::AABB1D& shown, size_t count, const std::function<std::string(double)>& value);

    /** @brief Where a fraction of a plot's range lies in its box, as the shown part puts it. */
    [[nodiscard]] static float lift(const Kinesis::AABB1D& shown, double fraction);

    /** @brief Each plot on screen with the part of its range it shows. */
    [[nodiscard]] virtual std::vector<std::pair<Kinesis::AABB2D, Kinesis::AABB1D*>> plot_boxes();

    /** @brief Draw the guides of plots beyond the waveform, spectrogram and pitch. */
    virtual void draw_lane_guides() { }
    [[nodiscard]] virtual std::string legend_of(AudioLane lane) const;

    /** @brief Draw over a plot what is switched on. */
    void draw_guides(const Kinesis::AABB2D& box, const PlotGuides& shows, const Ticks& ticks, const std::string& legend);

    /** @brief Draw every plot's guides again. */
    void redraw_guides();

    /** @brief A switch for each guide, in a row. @p of gives what they switch, or null once it is gone. */
    void guide_switches(const Kinesis::AABB2D& row, const std::function<PlotGuides*()>& of);

    [[nodiscard]] bool open(AudioLane lane) const { return m_open[static_cast<size_t>(lane)]; }
    [[nodiscard]] const Kinesis::AABB2D& lane_box(AudioLane lane) const { return m_boxes[static_cast<size_t>(lane)]; }
    [[nodiscard]] bool within(AudioLane lane, glm::vec2 at) const;

    [[nodiscard]] Kinesis::AABB2D time_area() const;
    [[nodiscard]] uint64_t frame_at(float x) const;
    [[nodiscard]] float x_of(uint64_t frame) const;
    [[nodiscard]] size_t columns_of(size_t most) const;
    [[nodiscard]] static uint64_t column_start(const Stretch& view, size_t column, size_t columns);

    Portal::Forma::Mapped<std::vector<float>> shape(
        Portal::Forma::GeometryFn<std::vector<float>> geometry, Portal::Graphics::PrimitiveTopology topology);
    void put(Portal::Forma::Mapped<std::vector<float>>& into, std::vector<float> state);

    Portal::Forma::Surface m_surface;
    std::shared_ptr<AudioSource> m_source;
    Events m_events;
    Metrics m_metrics;
    float m_left { 0.0F };
    float m_right { 0.0F };
    float m_names_left { 0.0F }; ///< Where lane names and their switches start
    Portal::Forma::Navigator m_navigator;
    Portal::Forma::Mapped<float> m_playhead;
    std::vector<uint32_t> m_elements;

private:
    [[nodiscard]] Kinesis::AABB2D side_box(int index, int column = 0, int columns = 3) const;
    [[nodiscard]] Kinesis::AABB2D tick_box(size_t index) const;
    void build_controls();
    void listen();
    void seek(float x);
    void zoom_up(glm::vec2 at, double steps);
    void pan_up(glm::vec2 to);
    /** Zoom every plot to the extent the height slider asks, each about its middle. */
    void show_height(float along);
    void reflect_height();
    /** Draw again after a plot shows another part of its range. */
    void reshown();

    /** What every plot and curve of the source is set to show. */
    [[nodiscard]] std::vector<PlotGuides> guides_now() const;
    void attach();
    void draw_wave();
    void draw_regions();
    void draw_ticks();

    /** Each group and the rows it needs. */
    [[nodiscard]] std::vector<std::pair<const Kakshya::RegionGroup*, size_t>> grouping() const;
    [[nodiscard]] float rows_of(AudioLane lane) const;

    /** Zoom about the middle of what is shown, keeping @p span frames. */
    void show_span(double span);
    void reflect_zoom();

    /** What is held of a bar being dragged. */
    struct Grab {
        size_t voice {};
        int end {}; ///< -1 its start, 1 its end, 0 all of it
        int64_t offset {}; ///< Frames from its start to where it was taken
    };

    [[nodiscard]] float voice_pitch() const;
    [[nodiscard]] Kinesis::AABB2D voice_row(size_t index) const;
    [[nodiscard]] Kinesis::AABB2D voice_cell(size_t index, float from, float cells) const;
    [[nodiscard]] float cell_width() const;
    [[nodiscard]] Kinesis::AABB2D header_cell(int from_right) const;
    [[nodiscard]] std::vector<uint32_t> voice_state() const;
    void build_voices();
    void draw_voices();
    void follow_voices();
    [[nodiscard]] float map_height() const;
    void build_map(float bottom);

    std::array<Kinesis::AABB2D, k_audio_lanes> m_boxes {};
    std::array<bool, k_audio_lanes> m_open {};
    float m_top { 0.0F };
    float m_bottom { 0.0F };
    float m_side_start { 0.0F };
    float m_side_end { 0.0F };
    uint32_t m_backdrop { 0 };
    uint32_t m_highlight { 0 };

    Portal::Forma::Mapped<std::vector<float>> m_wave;
    std::vector<std::shared_ptr<RegionView>> m_region_views; ///< One for each group, top down
    std::vector<Label> m_ticks;
    uint32_t m_play_icon { 0 };
    uint32_t m_stop_icon { 0 };
    Label m_speed_text;
    Portal::Forma::Mapped<bool> m_loop;
    Portal::Forma::Mapped<float> m_volume;
    Portal::Forma::Mapped<float> m_speed;
    std::array<uint64_t, 3> m_seen {};
    std::array<Portal::Forma::Mapped<bool>, 3> m_eyes;
    std::array<uint64_t, 3> m_eyes_seen {};
    std::array<bool, 3> m_has_eye {};
    bool m_sounding { false };
    Portal::Forma::Mapped<float> m_zoom;
    uint64_t m_zoom_seen { 0 };
    bool m_zooming { false }; ///< The slider is moving the view, so it is not moved back
    std::vector<std::pair<const Kakshya::RegionGroup*, size_t>> m_laid_groups; ///< What the regions lane was laid out for
    std::vector<std::shared_ptr<AudioCurves>> m_laid_curves; ///< What the layout was made for
    std::vector<PlotGuides> m_laid_guides;
    std::vector<uint32_t> m_guide_ids;
    Portal::Forma::Mapped<float> m_height;
    uint64_t m_height_seen { 0 };
    std::optional<std::pair<Kinesis::AABB1D*, glm::vec2>> m_lifting; ///< The plot moved up or down, and from where
    Kinesis::AABB2D m_lifting_box {};
    Portal::Forma::Mapped<std::vector<float>> m_bars;
    Portal::Forma::Mapped<std::vector<float>> m_heads;
    std::vector<std::array<uint32_t, 2>> m_voice_icons; ///< Play and stop of each row
    std::array<uint32_t, 2> m_all_icons {};
    std::vector<uint32_t> m_voice_laid; ///< What the rows were laid out for
    std::vector<uint64_t> m_voice_drawn; ///< The stretches the bars show
    std::optional<Grab> m_grab;
    bool m_seeking { false }; ///< A plot is held, so the playhead follows the pointer
    std::shared_ptr<TimeMapEditor> m_map;
    bool m_heads_shown { false };
    std::optional<glm::vec2> m_hover; ///< Where the pointer last was over the view
    AudioPointer m_pointer { AudioPointer::Arrow };
    std::array<std::shared_ptr<const Core::CursorImage>, 7> m_cursors; ///< Made when first shown
    std::optional<AudioPointer> m_during; ///< What a drag that is going shows, whatever is under it
    bool m_showing { false }; ///< The navigator is being told the source's selection, not choosing one
};

} // namespace MayaFlux::Yantra::Common
