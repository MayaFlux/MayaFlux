#pragma once

#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Yantra/Data/DataIO.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationRegistry.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioPlayer.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSourceUtils.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/SoundRender.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/StackView.hpp"

namespace MayaFlux::Vruta {
class TaskScheduler;
}

namespace MayaFlux::Yantra::Common {
class OperationsView;
class StackView;
class AnalysisView;
class ConfigView;
}

namespace MayaFlux::Buffers {
class BufferManager;
}

namespace MayaFlux::IO {
class IOManager;
}

/**
 * @file VoicedWorkflow.hpp
 * @brief Audio containers held as material: measured, marked, played, operated on and
 *        made into further containers, from code, with a view when one is wanted.
 */

namespace MayaFlux::Yantra::Voiced {

/** @brief A plot of a stream that can be shown or hidden. */
enum class VoicedPlot : uint8_t {
    Waveform,
    Spectrogram,
    Pitch
};

using Common::replaces;

/**
 * @struct VoicedOptions
 * @brief The window show() opens, and where the pitch network is.
 */
struct VoicedOptions {
    std::string title { "Voiced" };
    uint32_t width { 1600 };
    uint32_t height { 900 };
    /** @brief SwiftF0 weights. Without the file the pitch plot stays empty. */
    std::string pitch_weights { "data/tensors/swiftf0/weights.pt" };
    /** @brief Where the operations offered come from, make_default_registry() when null. */
    std::shared_ptr<const OperationRegistry> operations;
    /**
     * @brief Called on the configs and the results the operations view shows before they are shown, such as to give
     *        their values notes. Granular::explain gives those of the operations Granular adds to the registry.
     */
    std::function<void(AccessorTree&)> explain;
    /** @brief Opens audio files to capture from. Without it "open file" does nothing there. */
    std::shared_ptr<IO::IOManager> io;
    /** @brief Holds a stream as a new source of the workflow under a name, as VoicedWorkflow::add() does. */
    using Keep = std::function<void(std::shared_ptr<Kakshya::DynamicSoundStream>, std::string)>;

    /**
     * @brief Views of other workflows offered as buttons beside the operations, each by its name, opened on the
     *        active source and given a way to keep what they make. Granular::GrainView::offer() makes one.
     */
    std::vector<std::pair<std::string, std::function<void(const std::shared_ptr<Common::AudioSource>&, Keep)>>> views;
};

/**
 * @class VoicedWorkflow
 * @brief Holds audio streams as material, and shows them when asked.
 *
 * It needs no view. add() holds a stream, and everything made from one is held as
 * another. samples() gives a source's channels as a datum for any operation,
 * pipeline, matrix or grammar, and splice() or add() takes what comes back.
 * Regions are Kakshya::RegionGroups on the source, so one with the source's stream
 * is a RegionGroupIO. Taps, play(), curves, mark() and apply() work the same with
 * a view or without. Without one every call belongs to one thread. With one, a
 * source that add(), splice(), place() or apply() makes is measured on another
 * thread and held on a later frame; until then it must not be read for its
 * spectrum, pitch or peak, and what apply() returns is empty. A failure there
 * is said in the view and logged, and that source never arrives. When the
 * view's window closes, what is in flight is waited for and held, and every
 * call after works as with no view.
 *
 * @code
 * auto voiced = std::make_shared<Voiced::VoicedWorkflow>(get_scheduler(), get_buffer_manager());
 * const auto audio = voiced->add(get_io_manager()->load_audio_bounded("res/audio.wav", 48000 * 30, true), "audio");
 * const auto fifth = voiced->splice(audio, grammar->process(voiced->samples(audio)), "fifth");
 * audio->groups.push_back(std::make_shared<Kakshya::RegionGroup>(phrases));
 * voiced->show(); // when it is to be seen
 * store(voiced);
 * @endcode
 *
 * show() needs Portal::Forma running. In the view each stream opens as a Common::AudioPlayer: its
 * waveform, regions and play controls. The "edit" button, key E or set_editing()
 * turns it into a Common::AudioEditor, which adds the spectrogram and pitch, and
 * "player" turns it back; selection, zoom, regions, curves and playback carry over.
 * While the active stream is an editor the toolbar also holds its tools. Plots
 * show channel 0. The buttons "waveform", "spectrogram" and "pitch", or keys 1, 2
 * and 3, lay each out or leave it out for every editor. The name beside a plot
 * hides or shows that stream's own, which keeps one row for its name. The other
 * plots take the room either way, and nothing is measured again.
 *
 * Each stream's taps lane reads it as a TapSet does, each tap with its own stretch,
 * direction, loop, outputs and time map. A time map opens below the time axis or
 * in a window of its own. The toolbar's stop silences them with everything else.
 *
 * "Focus", or key F, analyzes the shown stretch of the active spectrogram again,
 * as finely as it has pixels, and keeps that picture over its part as you move.
 *
 * The waveform is coloured by where its energy lies, red below 250 Hz, green to
 * 4 kHz and blue above, with its RMS brighter inside its peaks.
 *
 * The pitch heard is coloured by where it lies in its octave, continuously, and
 * the pitch drawn over it is white.
 *
 * A stream is held as a Common::AudioSource, which is how it is named to every call
 * here. Its name is only what is shown, and two may read alike. A call given a
 * source that is not held does nothing.
 *
 * While the active stream is an editor, the plot button in the toolbar lists each of
 * measures() under its analyzer, and picking one adds its curve below the pitch.
 *
 * "-" beside "+" in the toolbar removes the active source.
 * "+" in the toolbar opens a Common::CaptureWindow. "recapture" beside a stream's
 * play button opens one set as that stream was captured. For a stream that was
 * not captured it is set to the first input channel, with the stream itself
 * listed too. A stopped take is sent by "add here", by "new Voiced", or after
 * recapture by "replace", which keeps the source, its name and its taps, fitted to the new
 * length, and drops regions and drawn curves. Further pieces of a take are added.
 *
 * The "operations" button opens a Common::OperationsView over the registry, in a
 * window of its own, or on a surface with no window in a column on the right.
 * Its "apply" runs what is picked on the selection, or on all of the active
 * stream when nothing is selected. A result that is channels or rows becomes a
 * new stream, regions become a group with its own lane, and a matrix is plotted in the operations
 * view. Channels that say under Yantra::laid_from() where each piece came from become a stream with
 * a region over each piece. "preview", lit while on, here and in the regions pane's operations, makes
 * each run replace the stream the run before made; turned off, the last one stays.
 * Operations backed by a model are given channel 0 of a stream with more.
 *
 * - Right drag selects. A right press clears. Scroll zooms time and middle drag moves in it;
 *   with Shift held both act on the plot under the pointer, up and down.
 * - Left press on a plot sets where playing starts, and a drag scrubs, heard as it
 *   moves. A new selection drops it. Playing goes from there to the end of the
 *   selection it lies in, which a loop goes round, else to the end of the source.
 * - Shift and left drag on the waveform draws a level curve, 0 at the bottom, unchanged in
 *   the middle, twice at the top. Shift and left drag on the pitch plot draws the pitch
 *   wanted, 47 to 2094 Hz by octaves. apply() renders both into a new stream.
 * - A right drag that reaches into the spectrogram selects a band of its bins as well as time. "Edit" opens
 *   a panel of every operation of every transformer, and "add" in it makes the ones picked, in the order
 *   picked, one row of the stack for that time and band. Curves drawn on the waveform and the pitch plot are
 *   rows of it too. "Stack" shows the rows, in the order they were made, each with its own "to here" and the
 *   config of an edit; "Apply" renders them all.
 * - Left press on a region takes it, and opens what it carries of a PhonemeEvent
 *   and SpeechPresence in a window of its own.
 * - Keys: Space play or stop, L loop, Z zoom to selection, 0 show all, M mark,
 *   Delete remove the taken region, Enter apply, Backspace drop the curves, Page Up
 *   and Page Down move through streams that do not all fit.
 *
 * Once a view is shown add() may be called from any thread, and everything else
 * belongs to the frame, where the view's own callbacks run.
 */
class MAYAFLUX_API VoicedWorkflow {
public:
    using Stretch = std::pair<uint64_t, uint64_t>;

    /** @brief Hold material, with no view until show(). */
    VoicedWorkflow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        VoicedOptions options = {});

    /**
     * @brief As above, then show() on a surface of yours, in a window or an image.
     * @throws std::runtime_error When Forma is not running.
     */
    VoicedWorkflow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        Portal::Forma::Surface surface,
        VoicedOptions options = {});

    /** @brief Stops what is playing and takes the view off the surface. */
    ~VoicedWorkflow();

    VoicedWorkflow(const VoicedWorkflow&) = delete;
    VoicedWorkflow& operator=(const VoicedWorkflow&) = delete;
    VoicedWorkflow(VoicedWorkflow&&) = delete;
    VoicedWorkflow& operator=(VoicedWorkflow&&) = delete;

    /**
     * @brief Open a window with the view in it. Does nothing when there is a view.
     * @throws std::runtime_error When Forma is not running.
     */
    void show();

    /** @brief As above, on a surface of yours. */
    void show(Portal::Forma::Surface surface);

    [[nodiscard]] bool has_view() const;

    /**
     * @brief Measure a stream and hold it.
     *
     * The spectrum and pitch are measured over what the stream holds now: here
     * without a view, otherwise on another thread, and the source appears on the
     * frame after. In a view it may be called from any thread.
     *
     * @param name What is shown beside it.
     * @return The source.
     * @throws std::invalid_argument When there is no stream or it holds nothing.
     */
    std::shared_ptr<Common::AudioSource> add(std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name);

    /**
     * @brief Stop a source and drop it, as Common::AudioSource::release() does.
     *
     * The one after it, or else before, becomes active. A capture window opened to
     * capture it again is closed. With a view, the release follows on the next
     * frame. The stream itself is freed once nothing else holds it.
     *
     * @return False for a source that is not held.
     */
    bool remove(const std::shared_ptr<Common::AudioSource>& source);

    /**
     * @brief Hold the stream an operation or matrix answered with.
     * @throws std::invalid_argument When it is not a DynamicSoundStream holding something.
     */
    std::shared_ptr<Common::AudioSource> add(const ContainerIO& answer, std::string name);

    /**
     * @brief Every channel of a source, or of frames [first, end) of it, with a
     *        container of the same frames. Empty for a source not held or no frames.
     */
    [[nodiscard]] DataIO samples(const std::shared_ptr<Common::AudioSource>& source, std::optional<Stretch> over = {}) const;

    /**
     * @brief Hold what was answered for a source, or for frames [first, end) of it,
     *        as a new source.
     *
     * With as many channels as the source, the new one is the whole of it with that
     * stretch replaced, whatever its length, and keeps the region groups, less those
     * regions that reach a change of length. With any other number it is the answer
     * alone. Shorter channels are filled with silence.
     *
     * @param name What is shown after the source's own.
     * @return The new source, made active, or null for a source not held or when
     *         nothing would be left.
     */
    std::shared_ptr<Common::AudioSource> splice(const std::shared_ptr<Common::AudioSource>& from,
        const DataIO& answer, const std::string& name, std::optional<Stretch> over = {});

    /**
     * @brief The regions of a group of a source, as data for any operation.
     *
     * The group is any group: marks, the answer of an operation, regions drawn or found. Only the
     * time of a region is read, so a region of a spectrum is its stretch of samples. A region past
     * the end of the source is clipped, and one with nothing left is left out.
     *
     * @param each One datum for each region, in the group's order. Otherwise one datum of the
     *             samples of all of them joined in order.
     * @return Empty for a source not held, no group, or no region that lies in the source.
     */
    [[nodiscard]] std::vector<DataIO> samples(const std::shared_ptr<Common::AudioSource>& source,
        const std::shared_ptr<Kakshya::RegionGroup>& group, bool each) const;

    /**
     * @brief What operations answered for the regions of a group, as regions.
     *
     * The answer is a RegionGroupIO like any other: its container holds the pieces joined, its group
     * names where each piece lies, and each region carries replaces when it is known which stretch
     * it came from. It can be placed, or given to anything that takes regions.
     *
     * @param answers One for each region of samples(source, group, true), in order, when each is
     *                true. Otherwise one answer to the joined datum. If that answer is as long as
     *                the regions together and has the source's channels it is cut back into a piece
     *                for each region, and otherwise it is a single piece that replaces nothing.
     * @param name    The name of the group made.
     * @throws std::invalid_argument When the number of answers does not fit, or one holds nothing.
     */
    [[nodiscard]] RegionGroupIO answered(const std::shared_ptr<Common::AudioSource>& source,
        const std::shared_ptr<Kakshya::RegionGroup>& group, const std::vector<DataIO>& answers,
        bool each, const std::string& name) const;

    /**
     * @brief Hold what was answered for regions, as the caller chooses. The new source is made active, and its
     *        length is what the work gave: nothing is added or taken away to make it fit anything.
     *
     * - Neither flag: the pieces one after the other, with the answer's group on them. The source it came from is
     *   left as it was.
     * - @p overlap_add: the pieces of regions that overlap are summed where they lie, so the overlap is overlap
     *   added. Regions that do not overlap follow one another with no gap between, in the order of their starts.
     *   Each piece is tapered by @p crossfade frames at both ends, none for 0. Every region of the answer needs
     *   replaces.
     * - @p in_place: the whole of the old source with every piece written over its stretch. Each region of the
     *   answer needs replaces, the stretches must not overlap, and the pieces need the source's channels. Where a
     *   piece is as long as its stretch, @p crossfade frames at each end of the stretch blend from the old samples
     *   into the piece and out again, and any other length is joined hard, as there is nothing to blend with. The
     *   other groups of the source follow: a region after a piece that changed length moves by the difference, a
     *   region of exactly a stretch takes the piece's length, and any other region that overlaps a stretch is dropped.
     *
     * @return The new source, or null for a source not held, or an answer that cannot be placed so.
     */
    std::shared_ptr<Common::AudioSource> place(const std::shared_ptr<Common::AudioSource>& source,
        const RegionGroupIO& answer, bool in_place, uint32_t crossfade, const std::string& name, bool overlap_add = false);

    /**
     * @brief Open a capture window whose take can be added here or to a new
     *        workflow, and replace a source when one is given. Belongs to the frame.
     *        Code with no use for a window captures with CaptureSubject.
     * @return The capture it shows, or null for a source that is not held or
     *         when Forma is not running.
     */
    std::shared_ptr<Common::CaptureSubject> capture(const std::shared_ptr<Common::AudioSource>& replacing = {});

    /** @brief The sources on screen or paged off it, in the order added. */
    [[nodiscard]] std::vector<std::shared_ptr<Common::AudioSource>> sources() const;

    /** @brief Work on this one, bringing it on screen. */
    void activate(const std::shared_ptr<Common::AudioSource>& source);

    /** @brief The one worked on, null for none. */
    [[nodiscard]] std::shared_ptr<Common::AudioSource> active() const;

    /** @brief Show a source as an editor, or as a player, from the next frame. */
    void set_editing(const std::shared_ptr<Common::AudioSource>& source, bool editing);

    /** @brief Frames [first, end) of the active stream that are selected. */
    [[nodiscard]] std::optional<Stretch> selection() const;

    /** @brief Select frames of the active stream, or nothing when end is not past first. */
    void select(uint64_t first, uint64_t end);

    /** @brief Frames of the active stream that are shown. */
    [[nodiscard]] Stretch shown() const;

    void zoom_to_selection();
    void show_all();

    /** @brief Show or hide a plot, of every stream. */
    void show_plot(VoicedPlot plot, bool shown);

    [[nodiscard]] bool plot_shown(VoicedPlot plot) const;

    /** @brief Show or hide one source's plot. Its other plots take the room from the next frame. */
    void set_visible(const std::shared_ptr<Common::AudioSource>& source, VoicedPlot plot, bool visible);

    /** @brief Whether a source's plot is laid out and not hidden. */
    [[nodiscard]] bool visible(const std::shared_ptr<Common::AudioSource>& source, VoicedPlot plot) const;

    /**
     * @brief Analyze again what the active spectrogram shows.
     * @return False when there is no spectrogram of it on screen to focus.
     */
    bool focus();

    /** @brief Draw gain over the active stream, straight from one point to the other, 0 to 2. */
    void draw_level(uint64_t from, double from_gain, uint64_t to, double to_gain);

    /** @brief Draw the pitch wanted in Hz over the active stream. */
    void draw_pitch(uint64_t from, double from_hz, uint64_t to, double to_hz);

    /**
     * @brief Bins [first, end) of the k_audio_window transform that the active source's selection
     *        reaches up and down, set by a right drag on its spectrogram or by select_band().
     */
    [[nodiscard]] std::optional<Stretch> band() const;

    /** @brief Select bins of the active source, or no band when end is not past first or is beyond Nyquist. */
    void select_band(uint64_t first, uint64_t end);

    /**
     * @brief Add a row to the active source's stack that multiplies its selection and band by
     *        @p inside_gain and all the rest by @p outside_gain.
     *
     * Gain 0 inside is a hole, 0 outside keeps only the selection. The edge is soft, a half window in time
     * and four bins in frequency. The row is a region of the source's "edits" group, which carries its
     * configs, changeable after: any other operation than SELECTION_GAIN runs on the selected samples alone.
     * Nothing is rendered until apply().
     *
     * @return False, adding nothing, without both a selection and a band.
     */
    bool edit(double inside_gain, double outside_gain);

    /**
     * @brief Add a row to the active source's stack of any operations of the transformers, run one after the
     *        other in the order given, over its selection and band.
     *
     * The configs are used as given. A selection gain reads the selection and band from its config and runs on
     * the whole signal. Any other operation runs on the samples of the selection alone, which it is replaced by
     * whatever length comes back, and a pitch synchronous one with no contour follows the pitch heard there. The
     * region is the whole source with no time selected and every bin with no band, so either alone will do.
     *
     * @return False, adding nothing, without a selection or a band, or with no configs.
     */
    bool edit(std::vector<Common::EditConfig> configs);

    /**
     * @brief Show or hide the panel to make an edit from: every operation of every transformer, by its class,
     *        lit as it is picked, in the order picked, and its "add" turning those picked into one row of the
     *        stack and showing the stack with it selected. The toolbar's "Edit" does the same. It shares its
     *        place with the stack, the analysis sidebar and the regions pane, and showing one hides the others.
     */
    void show_edit(bool shown);

    [[nodiscard]] bool edit_shown() const;

    /** @brief The edit panel from the next frame it is shown, or null while it is not. */
    [[nodiscard]] std::shared_ptr<Common::AnalysisView> edit_panel() const;

    /**
     * @brief Write the regions of a group of the active source to files, in the background.
     *
     * Each region is read as it lies in the source, every channel of it. With config.separate there is a file for each,
     * named by render_name() from config.path and the region's label. Otherwise there is one file at config.path:
     * the regions one after the other, or with config.overlap_add those that overlap summed where they lie and
     * the rest one after the other, each tapered by config.crossfade frames. The length of a file is what the
     * regions come to. Writing needs VoicedOptions::io. The IOManager finishes the files, which its
     * wait_for_pending_saves() waits for.
     *
     * @return The paths started, empty with no path, no group, no region in the source or no IOManager.
     */
    std::vector<std::string> render_regions(const std::shared_ptr<Kakshya::RegionGroup>& group,
        const Common::SoundRenderConfig& config);

    /**
     * @brief Write what the taps of the active source sound, in the background, a file for each named by
     *        render_name() as "tap 1", or with config.separate off one file at config.path, the taps one
     *        after the other.
     *
     * A tap is rendered as it plays, by AudioSource::render_tap(): its speed, direction, level, loop and time map
     * apply, which render_regions() leaves out because it reads the stream as it lies. A looping tap goes round
     * config.loop_count times, and for taps that count is not applied again to the file, while the rest of the
     * shaping is. A file has a channel for each output up to the last its tap is routed to, silent where it is not, so
     * a channel is the output it sounds on. Joined taps are as wide as the widest, the narrower ones silent beyond
     * their own outputs.
     *
     * @return The paths started, empty without a path, a tap or an IOManager.
     */
    std::vector<std::string> render_taps(const Common::SoundRenderConfig& config);

    /**
     * @brief Write lanes to files, in the background: with config.separate a file for each, named as render_regions()
     *        names them, else one file at config.path with the lanes one after the other. Lanes of other channel
     *        counts or rates are not joined, and a lane that is not held is left out.
     *
     * A lane is written as it is held: rows waiting in its stack are not applied.
     *
     * @return The paths started, empty for what render_regions() gives nothing for, or lanes that cannot be joined.
     */
    std::vector<std::string> render_lanes(const std::vector<std::shared_ptr<Common::AudioSource>>& lanes,
        const Common::SoundRenderConfig& config);

    /**
     * @brief Record what the engine is playing to config.path until stop_recording(), or for config.seconds when
     *        that is above 0. Everything sounding on the output is recorded, not only what Voiced plays.
     * @return False with no path, no IOManager, a recording under way, or no audio backend to record from.
     */
    bool record(const Common::SoundRenderConfig& config);

    /** @brief End the recording, which the IOManager then finishes. Nothing without one. */
    void stop_recording();

    [[nodiscard]] bool recording() const;

    /** @brief The settings the render pane edits, which its buttons render and record by. */
    [[nodiscard]] std::shared_ptr<Common::SoundRenderConfig> render_config() const;

    /**
     * @brief Show or hide the render view, the one view every render is made from, however it was started. It is a
     *        window of its own, or on a surface with no window the pane that shares its place with the others.
     *
     *        A window is made once and holds the lanes there were when it was opened, so showing it again after a
     *        lane is added or renamed makes it anew.
     *
     * It holds the file ("path") and "separate" (a file for each region or lane, else one file of them all). Under
     * "file" it holds the "codec" by the name FFmpeg gives it (the path's extension names the container, and
     * "from path" leaves the encoder to it), "bit_depth" and "bit_rate", under "tags" the container's tags, which
     * are title, artist, album, genre, date, comment, copyright and encoded_by, under "shaping" "loop_count", "normalize" to "peak_db", "fade_in",
     * "fade_out" and a "tail" of silence, applied to each file written and not to a recording. Under "regions" it holds
     * "overlap_add" and "crossfade", for the group chosen in the regions pane, under "lanes" a tick for each lane held,
     * and under "recording" the seconds a recording lasts. Its buttons "render regions",
     * "render lanes", "render taps" and "record" render the chosen group, the ticked lanes and the taps, and start
     * a recording of the engine output; while it records, "record" reads "stop" and ends it.
     * The regions pane's "render" and the toolbar's "Render" open it; "Render" closes it again. It shares its place with the stack, the analysis sidebar, the edit panel and
     * the regions pane, and showing one hides the others.
     */
    void show_render(bool shown);

    [[nodiscard]] bool render_shown() const;

    /** @brief The render pane from the next frame it is shown, or null while it is not. */
    [[nodiscard]] std::shared_ptr<Common::ConfigView> render_panel() const;

    /**
     * @brief What the active source has waiting, in the order it was made, and whether each row is on.
     *
     * A curve drawn, by hand or by draw_level() and draw_pitch(), is a row of its own, and so is each
     * edit(). Rows take part in apply() in this order.
     */
    [[nodiscard]] std::vector<std::pair<Common::AudioAction, bool>> stack() const;

    /**
     * @brief Where a toolbar part is, by the name it has there, or nothing when it is not shown.
     *
     * The buttons are "+", "-", "Mark" (while a time is selected; it reads "Unmark" while the selection is the
     * mark taken, and is found by whichever it reads), "Render" (opening and closing the render pane, where recording starts and stops), and
     * in an editor "Focus" (while zoomed in time), "Edit" (while a time or a band is selected, opening the panel to
     * make an edit from), "Plots", "Actions" (while a time or a band is selected, a curve is drawn or a region is
     * marked) and "operations". While a menu is open its rows are found by their captions: "waveform", "spectrogram",
     * "pitch", "analysis", "Stack", "Regions", "Apply" and "Revert".
     */
    [[nodiscard]] std::optional<Kinesis::AABB2D> toolbar_area(std::string_view part) const;

    /**
     * @brief Show or hide the stack in the column beside the views, or give it room there. The toolbar's
     *        "Stack" does the same. It takes the place of the operations column on a surface with no window.
     */
    void show_stack(bool shown);

    [[nodiscard]] bool stack_shown() const;

    /**
     * @brief Show or hide the sidebar of analyzers and their methods, each of which can be drawn under the
     *        plots of the active source. The toolbar's Plots menu does the same. It shares its place with the
     *        stack, and showing one hides the other.
     */
    void show_analysis(bool shown);

    [[nodiscard]] bool analysis_shown() const;

    /** @brief The analysis sidebar from the next frame it is shown, or null while it is not. */
    [[nodiscard]] std::shared_ptr<Common::AnalysisView> analysis_panel() const;

    /** @brief The stack's panel from the next frame it is shown, or null while it is not. */
    [[nodiscard]] std::shared_ptr<Common::StackView> stack_panel() const;

    /**
     * @brief Show or hide the panel that says which regions the regions operations run on, and how the answer
     *        is placed.
     *
     *        Its values are "on" (none, or one of the active source's groups, the marks once any are made),
     *        "each" (one run for each region, else one on all joined), "in_place" (written over the regions),
     *        "overlap_add" (when not in place, the pieces of regions that overlap summed where they lie, the rest joined
     *        one after the other) and "crossfade" (frames blended or tapered at each end of a piece). Its "render"
     *        opens the render pane, which renders the group chosen here. Its "operations"
     *        button opens an operations view of its own, a window or on a surface with none a picker folded in
     *        under the values, whose apply runs on the regions of the group chosen. The toolbar's "operations"
     *        is left to the selection or the whole stream. The toolbar's Actions menu does the same as this. It
     *        shares its place with the stack and the analysis sidebar, and showing one hides the others.
     */
    void show_regions(bool shown);

    [[nodiscard]] bool regions_shown() const;

    /** @brief The regions panel from the next frame it is shown, or null while it is not. */
    [[nodiscard]] std::shared_ptr<Common::ConfigView> regions_panel() const;

    /** @brief The operations view of the regions pane, made when its "operations" is first pressed. Null before. */
    [[nodiscard]] std::shared_ptr<Common::OperationsView> regions_operations() const;

    /**
     * @brief What pressing the regions pane's "operations" does, from code: opens them in a window of their own, or on
     *        a surface with no window shows them beside the pane, or hides them when they are shown there.
     * @return Them, or null with no surface.
     */
    std::shared_ptr<Common::OperationsView> open_regions_operations();

    /** @brief Remove a row of the active source's stack and what it stands for. Nothing for an index past the end. */
    void remove_row(size_t row);

    /** @brief Take a row of the active source's stack in or out of apply(). */
    void enable_row(size_t row, bool on);

    /** @brief Drop every row of the active stream's stack, the curves and edits drawn over it. */
    void revert();

    /**
     * @brief Render the first @p rows rows of the active stream's stack that are on, in order, into a new
     *        stream kept beside it, which becomes active.
     *
     * Pitch moves with TemporalOperation::PITCH_SYNCHRONOUS where a pitch was heard and one was drawn.
     * The new stream is measured afresh, drawn to the scales of the one it came from so the change
     * shows. In a view the edits and the measuring run on another thread over the stack as it is now, and
     * the source is filled and held on a later frame. The stack is left as it was, so a longer prefix can be
     * applied next.
     *
     * @param rows How many rows from the start, all by default.
     * @return The new source, or null when no row of those is on.
     */
    std::shared_ptr<Common::AudioSource> apply(size_t rows = std::numeric_limits<size_t>::max());

    /**
     * @brief What can be plotted, as an analyzer and one of its methods: every
     *        method of the energy, statistical, spectral and waveform analyzers.
     */
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> measures() const;

    /**
     * @brief Run one of measures() on channel 0 of a source and add what it
     *        answers to the source's curves, at the analyzer's windows.
     * @return The curves, or null for a source not held, or when it fails.
     */
    std::shared_ptr<Common::AudioCurves> add_measure(const std::shared_ptr<Common::AudioSource>& source, size_t index);

    /**
     * @brief The view the operations are picked in, opened if it is not. What was
     *        picked is still there after its window is closed. Null with no view.
     */
    std::shared_ptr<Common::OperationsView> operations();

    /** @brief Put the operations away, dropping what was picked in a window. */
    void close_operations();

    /**
     * @brief Run the picked operations on every channel of the active stream's
     *        selection, or of all of it, keeping each result as a new stream.
     *
     * With as many channels as were given, the new stream is the whole of the
     * old one with that stretch replaced by the result, whatever its length.
     * Marks follow when the length is unchanged, otherwise those before the
     * stretch. With any other number it is the result alone. Shorter channels
     * are filled with silence.
     *
     * @return The new source, or null when nothing is picked or no channels came of it.
     */
    std::shared_ptr<Common::AudioSource> apply_operation();

    /**
     * @brief Run what is picked in the regions pane's own picker on the regions of a group of the active stream.
     *        The picker of the toolbar's "operations", and its apply, are not used.
     *
     * The operations are given a RegionGroupIO over the stream, as any chain is, so a class with a form for
     * regions receives them as they are and any other the samples of the regions joined. Each region is run on
     * its own, or all of them in one run. What comes back is held by what it is: channels are placed as place()
     * does, regions or grains become a lane of the active source, and numbers or records are shown where the operations
     * are. Nothing is placed unless every run answered.
     *
     * @param each Run on each region, else once on all of them.
     * @param in_place Write channels over their regions.
     * @param crossfade Frames of blend at each end of a stretch written in place, or of taper on a piece overlap added.
     * @param overlap_add When not in place, sum the pieces where their regions lie. Otherwise they are joined.
     * @return The new source, or null when nothing is picked, a run failed or nothing was placed as a source.
     */
    std::shared_ptr<Common::AudioSource> apply_operation(const std::shared_ptr<Kakshya::RegionGroup>& over,
        bool each = true, bool in_place = false, uint32_t crossfade = 0, bool overlap_add = false);

    /**
     * @brief As above, on a list of grains of the active stream, one of Common::AudioSource::grains or any other.
     *
     * The grains are given as a SegmentIO over the stream, each with its own values, so a class with a form for
     * segments receives them as they are, one with a form for regions the spans they cover, and any other their
     * samples joined. Grains answered become a grain lane of the active source. A grain reaching past the end
     * of the stream is left out.
     */
    std::shared_ptr<Common::AudioSource> apply_operation(const std::shared_ptr<std::vector<Kakshya::RegionSegment>>& over,
        bool each = true, bool in_place = false, uint32_t crossfade = 0, bool overlap_add = false);

    /**
     * @brief What the taken region of the active source carries of a PhonemeEvent
     *        and SpeechPresence, a tree for each. Empty with none of them.
     */
    [[nodiscard]] AccessorTree records() const;

    /** @brief Add the selection to the active source's marked group. */
    void mark();

    /** @brief Remove the taken region. A group left empty goes, unless it is the marked one. */
    void erase();

    /** @brief The pitch heard in a source, in Hz by frame, 0 where none was. */
    [[nodiscard]] std::vector<std::pair<uint64_t, double>> pitch(const std::shared_ptr<Common::AudioSource>& source) const;

    /** @brief Play the active stream from its position, else its selection, else what is shown of it. */
    void play();

    void stop();
    void stop_all();
    [[nodiscard]] bool playing() const;

    /**
     * @brief The view of a source, to ask where its parts are, or null when it is
     *        not on screen. It is made again when the layout is, so do not keep it.
     */
    [[nodiscard]] std::shared_ptr<Common::AudioPlayer> view(const std::shared_ptr<Common::AudioSource>& source) const;

    /** @throws std::runtime_error With no view. */
    [[nodiscard]] Portal::Forma::Surface& surface();

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Yantra::Voiced
