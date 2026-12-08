#pragma once

#include "AudioSource.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/View.hpp"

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
#include "MayaFlux/Yantra/Workflows/Common/Audio/CaptureSubject.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/TimeMapEditor.hpp"

/**
 * @file AudioPlayer.hpp
 * @brief A stream on a surface as something to play: waveform, regions and transport.
 */

namespace MayaFlux::Yantra::Common {

class RegionView;

/** @brief What the window cursor shows over a view. */
enum class AudioPointer : uint8_t {
    Arrow, ///< The system's
    Select, ///< Over a plot, where a right drag selects
    Edit, ///< Over a plot that a held Shift lets be drawn on
    Grab, ///< Over a tap, which can be taken and moved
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
    Taps,
    Curves, ///< An editor's measured curves, a part for each
    Own ///< A lane a subclass lays out and draws itself, sized by own_rows() and named by own_name()
};

inline constexpr size_t k_audio_lanes = 7;

/** @brief A part of an AudioPlayer beside its lanes. */
enum class AudioPart : uint8_t {
    Time,
    Play,
    Recapture,
    Switch,
    Zoom,
    AddTap,
    PlayTaps,
    Height ///< The upright slider zooming every plot up and down
};

/** @brief A part of one tap's row. Its outputs are AudioPlayer::output_area(). */
enum class TapPart : uint8_t {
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
 * its controls write the source and call Events, and it follows the source's tap.
 * Right drag selects. Scroll zooms time, and with Shift held the plot under the
 * pointer up and down. Middle drag moves in time, and with Shift held that plot
 * up and down. The upright slider beside the time one zooms every plot up and down. A left press on a plot sets
 * where playing starts and a drag moves it along, which the playhead shows. With
 * Shift held it is left to an editor. A left press on a region, or on a grain,
 * takes it and selects its frames, so that playing plays it. Regions that overlap are stacked in rows, each a line of text high,
 * and the waveform takes the rest. "grid", "axis" and "key" under a plot's name
 * switch its guides. The slider across zooms time about the middle of what
 * is shown.
 *
 * The taps lane sits above the regions, which take a lane for each group and then
 * for each list of grains. "+" makes a tap over the selection, or
 * over all of the source. Each tap has a row: play or stop, restart, reverse,
 * loop, a button for each output, "map" and remove, and a bar over its stretch
 * which a left drag moves, or reshapes from an end. "map" opens a TimeMapEditor
 * for the tap below the time axis, one at a time, from which it can be moved
 * into a window of its own. A sounding tap shows where it is on its row
 * and on the waveform, in its colour. The header plays or stops them all.
 *
 * Use it from the graphics thread. Hold it by shared_ptr, build() it,
 * and clear() it before letting go.
 */
class MAYAFLUX_API AudioPlayer : public std::enable_shared_from_this<AudioPlayer> {
public:
    /** @brief What the view asks of whoever holds it. */
    struct Events {
        std::function<void()> pressed; ///< The view was pressed in
        std::function<void()> play; ///< Start or stop playing the source
        std::function<void()> switched; ///< Turn into the other view. Without one there is no button
        std::function<void()> selected; ///< The selection changed
        std::function<void()> recapture; ///< Capture it again. Without one there is no button
        std::function<void()> taken; ///< A press took a region
        std::function<void()> sought; ///< A press or drag on a plot set the source's position
        std::function<void()> released; ///< That press or drag ended
    };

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
     * @brief Take what its controls and the source's tap now say. Call once a frame.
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

    /** @brief Where a part of the row of the tap at an index is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(TapPart part, size_t tap) const;

    /** @brief Where the button that sends a tap to an output is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> output_area(size_t tap, uint32_t output) const;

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

    /** @brief Rows AudioLane::Own takes beside the other plots, when a subclass lays it out. */
    [[nodiscard]] virtual float own_rows() const { return 1.0F; }

    /** @brief The name written beside AudioLane::Own. */
    [[nodiscard]] virtual std::string own_name() const { return {}; }

    /** @brief Whether what the play button starts is sounding, which shows it as stop. The source sounding, here. */
    [[nodiscard]] virtual bool sounding() const;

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
    View::Metrics m_metrics;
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

    /** Each group, then each list of grains, and the rows it needs. */
    [[nodiscard]] std::vector<std::pair<const void*, size_t>> grouping() const;
    [[nodiscard]] float rows_of(AudioLane lane) const;

    /** Zoom about the middle of what is shown, keeping @p span frames. */
    void show_span(double span);
    void reflect_zoom();

    /** What is held of a bar being dragged. */
    struct Grab {
        size_t tap {};
        int end {}; ///< -1 its start, 1 its end, 0 all of it
        int64_t offset {}; ///< Frames from its start to where it was taken
    };

    [[nodiscard]] float tap_pitch() const;
    [[nodiscard]] Kinesis::AABB2D tap_row(size_t index) const;
    [[nodiscard]] Kinesis::AABB2D tap_cell(size_t index, float from, float cells) const;
    [[nodiscard]] float cell_width() const;
    [[nodiscard]] Kinesis::AABB2D header_cell(int from_right) const;
    [[nodiscard]] std::vector<uint32_t> tap_state() const;
    void build_taps();
    void draw_taps();
    void follow_taps();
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
    std::vector<std::shared_ptr<RegionView>> m_region_views; ///< One for each group, then each list of grains, top down
    std::vector<View::Label> m_ticks;
    uint32_t m_play_icon { 0 };
    uint32_t m_stop_icon { 0 };
    View::Label m_speed_text;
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
    std::vector<std::pair<const void*, size_t>> m_laid_groups; ///< What the regions lane was laid out for
    std::vector<std::shared_ptr<AudioCurves>> m_laid_curves; ///< What the layout was made for
    std::vector<PlotGuides> m_laid_guides;
    std::vector<uint32_t> m_guide_ids;
    Portal::Forma::Mapped<float> m_height;
    uint64_t m_height_seen { 0 };
    std::optional<std::pair<Kinesis::AABB1D*, glm::vec2>> m_lifting; ///< The plot moved up or down, and from where
    Kinesis::AABB2D m_lifting_box {};
    Portal::Forma::Mapped<std::vector<float>> m_bars;
    Portal::Forma::Mapped<std::vector<float>> m_heads;
    std::vector<std::array<uint32_t, 2>> m_tap_icons; ///< Play and stop of each row
    std::array<uint32_t, 2> m_all_icons {};
    std::vector<uint32_t> m_tap_laid; ///< What the rows were laid out for
    std::vector<uint64_t> m_tap_drawn; ///< The stretches the bars show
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
