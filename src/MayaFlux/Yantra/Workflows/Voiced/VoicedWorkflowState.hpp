#pragma once

#include "VoicedWorkflow.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/GlobalGraphicsInfo.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"
#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Located.hpp"
#include "MayaFlux/Portal/Forma/Tend.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"
#include "MayaFlux/Yantra/Analyzers/EnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PhonemeAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/SpectralAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/StatisticalAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/WaveformAnalyzer.hpp"
#include "MayaFlux/Yantra/Extractors/SpeechSegmenter.hpp"
#include "MayaFlux/Yantra/Transformers/SpectralTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/TemporalTransformer.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AnalysisView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioEditor.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSourceUtils.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSubject.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/CaptureView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/StackView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/OperationsView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/TreeWindow.hpp"

#include <filesystem>

/**
 * @file VoicedWorkflowState.hpp
 * @brief What a VoicedWorkflow holds while it shows its streams: the view, its panes and the toolbar, over an AudioSubject.
 *
 * Private to the workflow. Its functions are defined in VoicedWorkflow.cpp, VoicedWorkflowShell.cpp,
 * VoicedWorkflowPanes.cpp, VoicedWorkflowCapture.cpp and VoicedWorkflowOperations.cpp.
 */

namespace MayaFlux::Yantra::Voiced {


namespace Forma = Portal::Forma;
namespace View = Common::View;
using Common::AudioEditor;
using Common::AudioPlayer;
using Common::AudioSource;
using Stretch = VoicedWorkflow::Stretch;
using Label = View::Label;
using Common::AudioSubject;
using Common::EditConfig;
using Common::Planar;
using Common::RenderFile;

namespace detail {

    constexpr float k_column_pixels = 560.0F;

    constexpr float k_column_least = 240.0F;

    constexpr size_t k_plots = 3;

    using EditOffers = std::pair<std::vector<std::pair<std::string, std::string>>, std::vector<std::pair<uint8_t, uint8_t>>>;

    template <typename E>
    inline void offer(EditOffers& into, uint8_t kind, std::string_view of)
    {
        static constexpr auto choices = Reflect::enum_choices<E>();
        for (size_t i = 0; i < choices.second; ++i) {
            into.first.emplace_back(std::string(of), std::string(Reflect::enum_to_string(choices.first[i])));
            into.second.emplace_back(kind, static_cast<uint8_t>(choices.first[i]));
        }
    }

    /**
     * Every operation of every transformer, from the enums that name them: each as its class and its name, and as
     * the index of its class among the alternatives of EditConfig and its value.
     */
    inline const EditOffers& edit_offers()
    {
        static const EditOffers offers = [] {
            EditOffers out;
            offer<SpectralOperation>(out, 0, "SpectralTransformer");
            offer<TemporalOperation>(out, 1, "TemporalTransformer");
            offer<MathematicalOperation>(out, 2, "MathematicalTransformer");
            offer<ConvolutionOperation>(out, 3, "ConvolutionTransformer");
            return out;
        }();
        return offers;
    }

    constexpr std::array<std::string_view, k_plots> k_plot_names { "waveform", "spectrogram", "pitch" };

}

using detail::k_column_pixels;
using detail::k_column_least;
using detail::k_plots;
using detail::EditOffers;
using detail::offer;
using detail::edit_offers;
using detail::k_plot_names;

struct VoicedWorkflow::State {
    std::weak_ptr<Vruta::TaskScheduler> scheduler;
    std::weak_ptr<Buffers::BufferManager> buffers;
    std::optional<Forma::Surface> surface; ///< Of the view, once one is shown
    VoicedOptions options;
    std::weak_ptr<State> self;
    AudioSubject subject; ///< The streams held, and what is done to them
    std::vector<std::shared_ptr<AudioPlayer>> views;
    std::vector<uint32_t> fixed;
    std::vector<uint32_t> toolbar_ids; ///< The toolbar's buttons and status, made again alone when only what it shows changes
    Label status;
    size_t first_shown { 0 };
    size_t last_start { 0 };
    uint32_t anchor {};
    glm::uvec2 built_extent {};
    std::array<bool, k_plots> plots { true, true, true };
    bool rechrome { false };
    bool rearrange { false };
    bool built { false };
    bool closed { false };
    bool editor_tools { false }; ///< The toolbar was made for an active editor
    View::Metrics metrics;
    float status_left { 0.0F };
    float edge { 0.97F }; ///< Where the views end, short of the operation's controls
    float panel_pixels { k_column_pixels }; ///< Width of the column beside the views, set by dragging its edge
    std::optional<uint32_t> panel_divider; ///< The strip between the views and that column, kept while the window is
    std::unique_ptr<Common::OperationsWindow> operations_window;
    std::shared_ptr<Common::OperationsView> column; ///< The operations on a surface with no window
    bool column_shown { false };
    std::shared_ptr<Common::StackView> stack_view; ///< The rows of the active source's stack, in the column
    bool stack_shown { false };
    /** Each with the source it was opened to capture again, if any. */
    std::vector<std::pair<std::weak_ptr<AudioSource>, std::unique_ptr<Common::CaptureWindow>>> captures;
    std::vector<std::shared_ptr<AudioSource>> removed; ///< Released once no view draws them
    std::vector<std::unique_ptr<VoicedWorkflow>> spawned; ///< Made by "new Voiced"
    std::unique_ptr<Common::TreeWindow> records_window; ///< Of the region pressed last
    /** The toolbar menus that open into rows below their button. */
    enum class Menu : uint8_t {
        None,
        Plots,
        Actions
    };
    /** One row of a menu: its caption, whether it shows a check, what it does and whether choosing it closes the menu. */
    struct MenuRow {
        std::string label;
        std::optional<bool> checked;
        std::function<void(State&)> act;
        bool closes {};
    };
    Menu menu_open { Menu::None };
    std::vector<uint32_t> menu_ids; ///< The open menu's elements
    std::array<float, 2> menu_left {}; ///< Where the Plots and Actions buttons start
    bool unmarking { false }; ///< The mark button reads "Unmark", a mark being taken
    bool editable { false }; ///< The edit button is shown, something being selected
    bool actionable { false }; ///< The Actions button is shown, as has_actions() says
    bool focusable { false }; ///< The Focus button is shown, as zoomed() says
    bool marking { false }; ///< The Mark button is shown, as markable() says
    bool previewing { false }; ///< Each run of operations replaces the lane the run before made
    std::weak_ptr<AudioSource> preview_lane; ///< The lane the last run made while previewing
    Forma::Located<std::string> toolbar_parts;
    Forma::Located<std::string> menu_parts;
    std::shared_ptr<Common::AnalysisView> analysis_view; ///< The methods that can be drawn, in the column
    bool analysis_shown { false };
    std::shared_ptr<Common::AnalysisView> edit_view; ///< The operations an edit can be made of
    std::shared_ptr<Common::SoundRenderConfig> render_settings { std::make_shared<Common::SoundRenderConfig>() }; ///< What the render pane edits
    std::shared_ptr<Common::ConfigView> render_view; ///< Those settings, with the buttons that render by them
    bool render_shown { false };
    std::unique_ptr<Common::ConfigWindow> render_window; ///< The render view, in a window of its own
    std::optional<uint32_t> recording; ///< The IOManager's id of the capture of the engine output, while there is one
    std::chrono::steady_clock::time_point recording_since;
    double recording_seconds { 0.0 }; ///< How long that capture is to last, 0 until stopped
    std::string recording_path;
    std::string note; ///< What the last render or recording said, shown beside the toolbar
    std::string render_laid; ///< What the render pane was made for
    bool edit_shown { false };
    std::vector<size_t> edit_picks; ///< Offers picked for the next edit row, in the order picked
    std::optional<size_t> new_row; ///< A row of the stack to select when it is next laid out
    std::shared_ptr<Common::ConfigView> regions_view; ///< Which regions the picked operations run on and how the answer is placed
    bool regions_shown { false };
    std::string regions_laid; ///< What regions_view was made for
    std::unique_ptr<Common::OperationsWindow> regions_operations_window; ///< The picker of the regions pane, in a window of its own
    std::shared_ptr<Common::OperationsView> regions_operations; ///< Its picker on a surface with no window, in the pane
    bool regions_operations_shown { false };
    bool run_each { true }; ///< Run on each region, else on all joined
    bool run_in_place { false }; ///< Write the answers over their regions
    bool run_overlap_add { false }; ///< Sum the answers where their regions lie, when not in place. Otherwise they are joined
    uint32_t run_crossfade { 0 }; ///< Frames of blend at each end of a stretch written in place

    // ---- operations ----
    [[nodiscard]] std::vector<Common::ConfigAction> operation_actions() const;

    /** The view holding what was picked, open or not, or null before one was asked for. */
    [[nodiscard]] std::shared_ptr<Common::OperationsView> picks() const;

    /** What the lane's operations run on: all of the active source, or the selection of it. */
    [[nodiscard]] Common::OperationsView::Scope lane_scope() const;

    /** A window of its own, or a column where there is no window. A closed one hands over its picks. */
    std::shared_ptr<Common::OperationsView> open_operations();

    void close_operations();

    void open_records();

    // ---- capture ----
    std::shared_ptr<Common::CaptureSubject> capture(const std::shared_ptr<AudioSource>& old);

    void add_takes(const Common::CaptureSubject::Streams& taken, size_t from, const std::string& name,
        const std::optional<Common::CaptureRecipe>& made);

    void spawn(const Common::CaptureSubject::Streams& taken, const std::optional<Common::CaptureRecipe>& made);

    /** The first piece takes the place of a stream, with its taps, and the rest are added. */
    void replace(const std::shared_ptr<AudioSource>& old, const Common::CaptureSubject::Streams& taken,
        const std::optional<Common::CaptureRecipe>& made);

    [[nodiscard]] std::shared_ptr<AudioPlayer> view_of(const std::shared_ptr<AudioSource>& source) const;

    [[nodiscard]] bool editing_active() const;

    /**
     * Stop a source and drop it. Its resources are let go of at once with no view,
     * otherwise after the views have been made again without it.
     */
    bool remove(const std::shared_ptr<AudioSource>& source);

    void release_removed();

    // ---- toolbar and layout ----
    [[nodiscard]] Kinesis::AABB2D toolbar_box(float from, float to) const;

    void button(const Kinesis::AABB2D& box, const std::string& name, std::function<void(State&)> act,
        const glm::vec4& color = Common::palette().control);

    void show_plot(size_t plot, bool shown_now);

    void chrome();

    /** Make the toolbar again: its buttons, which follow the selection, curves, stack and groups, and the status text. Views are left as they are. */
    void build_toolbar();

    [[nodiscard]] std::vector<MenuRow> menu_rows(Menu which) const;

    void drop_menu();

    void close_menu();

    /** Whether the active source has a time or a band of the spectrum selected, which is what an edit is made of. */
    [[nodiscard]] bool selection_editable() const;

    /** Whether the Actions menu is offered: a time or a band selected, a curve drawn, or a region marked. */
    [[nodiscard]] bool has_actions() const;

    /** Whether the active source is zoomed in time, so Focus has a stretch narrower than the whole to analyse. */
    [[nodiscard]] bool zoomed() const;

    /** Whether the selection is exactly the region taken, which is what "Unmark" would remove. */
    [[nodiscard]] bool marked_now() const;

    /** Whether the active source has a time selected, which is what Mark marks. */
    [[nodiscard]] bool markable() const;

    /** The open menu, in rows under its button, over everything else. */
    void build_menu();

    [[nodiscard]] std::shared_ptr<Common::AnalysisView> make_analysis_view();

    void show_stack(bool shown);

    void show_analysis(bool shown);

    void say(std::string message);

    /**
     * The render pane's "regions": the chosen group, by the render pane's own choices, a file for each region with
     * "separate", else one file laid as a new lane is made from them, with "overlap_add" and "crossfade".
     */
    void render_chosen();

    /** The render pane's lanes: those ticked there, in the order held. */
    std::vector<std::string> render_picked_lanes();

    /** The render pane's record: stops a recording, else starts one by the pane's path. */
    void record_now();

    /** Record what the engine is playing to the config's path, until stopped or its seconds have gone. */
    bool start_recording(const Common::SoundRenderConfig& config);

    void stop_recording();

    [[nodiscard]] std::string render_signature() const;

    /** The render pane: the file and whether it is one or several, then the lanes to render and a recording. */
    [[nodiscard]] AccessorTree render_tree();

    [[nodiscard]] std::shared_ptr<Common::ConfigView> make_render_view();

    /** The render view's buttons, for the window it is shown in. */
    [[nodiscard]] std::vector<Common::ConfigAction> render_actions();

    [[nodiscard]] bool render_open() const;

    void show_render(bool shown);

    /**
     * Draw the ground of a pane in a box, its title, a button for each of @p buttons from the right, and a close
     * icon. Gives where the pane's contents may begin, the height of the heading below the top.
     */
    float pane_heading(const Kinesis::AABB2D& box, const std::string& title,
        const std::vector<std::pair<std::string, void (*)(State&)>>& buttons, void (*close)(State&));

    /** Move the edge between the views and the column to where the pointer is, within what the window can hold. */
    void resize_panel(float x);

    void show_edit(bool shown);

    [[nodiscard]] std::shared_ptr<Common::AnalysisView> make_edit_view();

    void toggle_pick(size_t index);

    /** The picked operations, in the order picked, as one row of the stack, which is then shown selected. */
    bool add_picked();

    void show_regions(bool shown);

    /** The groups the picked operations can run on: those of the active source, but for the queued edits. */
    [[nodiscard]] std::vector<std::shared_ptr<Kakshya::RegionGroup>> runnable() const;

    [[nodiscard]] std::string regions_signature() const;
    /** What the choice of a group is made of: the names are held for as long as the accessor is. */
    struct Choices {
        std::vector<std::shared_ptr<Kakshya::RegionGroup>> groups;
        std::vector<std::shared_ptr<std::vector<Kakshya::RegionSegment>>> grain_lists;
        std::vector<std::string> grain_names;
        std::vector<std::string> names;
        std::vector<std::string_view> views;
        std::vector<double> values;
    };

    /**
     * A choice among "none", the groups of the active source and then its lists of grains, which is what its operations
     * run on; a render runs on a group only.
     */
    [[nodiscard]] Accessor choose_group(std::string name);

    [[nodiscard]] std::shared_ptr<Common::ConfigView> make_regions_view();

    [[nodiscard]] std::vector<Common::ConfigAction> region_actions();

    /** The operations view that runs on regions: its own window, else the one in the pane. Null before it was opened. */
    [[nodiscard]] std::shared_ptr<Common::OperationsView> regions_picks() const;

    /**
     * The operations view for the regions of the chosen group, apart from the one for the lane: a window of its own,
     * or on a surface with no window a picker folded in under the pane's values. A closed window hands over its picks.
     */
    std::shared_ptr<Common::OperationsView> open_regions_operations();

    void show_regions_operations(bool shown);

    /** What the regions pane's apply does: its picked operations on the regions of the chosen group of the active source. */
    std::shared_ptr<AudioSource> apply_regions(bool pressed = false);

    [[nodiscard]] std::shared_ptr<Common::StackView> make_stack_view();

    [[nodiscard]] std::shared_ptr<AudioPlayer> make_view(const std::shared_ptr<AudioSource>& source);

    /** Make the views of the sources that fit, from first_shown. */
    void arrange();

    void bind(const AudioPlayer& view);

    void describe();

    void start();

    void tick();

    // ---- what can be asked ----
    void scroll(int by);

    void activate(const std::shared_ptr<AudioSource>& source);

    void set_editing(const std::shared_ptr<AudioSource>& source, bool editing);

    void redraw_active();

    void zoom_to_selection();

    void show_all();

    /** Move an edge of the selection to the pointer, of its time or of its band. */
    bool select_edge(bool end, bool band);

    /** Whether Shift is held, which turns the bracket keys to the band. */
    [[nodiscard]] bool shifted() const;

    [[nodiscard]] bool focus();

    void set_visible(const std::shared_ptr<AudioSource>& source, size_t plot, bool visible);

    /**
     * Run the picked operations on the active source's selection. @p pressed runs them on another thread and
     * takes the answer on a later frame, returning null; otherwise they run here and what is made is returned.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> apply_operation(bool pressed = false);

    /** What apply_operation() does with an answer, on the frame: regions or grains as a lane, channels spliced in, the rest said. */
    std::shared_ptr<AudioSource> take_answer(const std::shared_ptr<AudioSource>& here,
        const std::shared_ptr<Common::OperationsView>& view, const std::any& answer, Stretch stretch, size_t as_given,
        bool first_only, const std::string& what);

    /**
     * Run the picked operations on the regions of a group of the active source. They are given a RegionGroupIO
     * over the source's own stream, so a class with a form for regions gets them as they are and any other the
     * samples of the regions joined, as in any chain. Channels answered are placed, regions answered become a
     * lane of the source, and anything else is shown where the operations are. @p pressed is as for the other.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> apply_operation(const std::shared_ptr<Kakshya::RegionGroup>& over,
        const std::shared_ptr<Common::OperationsView>& view, bool each, bool in_place, bool overlap_add, uint32_t crossfade,
        bool pressed = false);

    /**
     * As above, on a list of grains of the active source: they are given a SegmentIO over the source's own stream,
     * each keeping its own values, so a class with a form for segments gets them as they are, one with a form for
     * regions the spans they cover, and any other their samples joined.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> apply_operation(const std::shared_ptr<std::vector<Kakshya::RegionSegment>>& over,
        const std::shared_ptr<Common::OperationsView>& view, bool each, bool in_place, bool overlap_add, uint32_t crossfade,
        bool pressed = false);

    /** Run the picked operations of a view on inputs made over stretches of a source, and take what they answer. */
    std::shared_ptr<AudioSource> run_over(const std::shared_ptr<AudioSource>& here, const std::shared_ptr<Common::OperationsView>& view,
        std::vector<std::any> inputs, std::vector<Stretch> stretches, bool each, bool in_place, bool overlap_add,
        uint32_t crossfade, bool pressed);

    /** While previewing, let go of the lane the last run made, so each run leaves one lane; made as it is otherwise. */
    std::shared_ptr<AudioSource> replace_preview(const std::shared_ptr<AudioSource>& made);

    /** Turn previewing on or off in both operations views; turned off, the last preview stays as a lane. */
    void toggle_preview();

    /**
     * Channels that say under laid_from() where each piece came from: placed as one lane with a region over each
     * piece, or each piece put back over or added at its stretch, as in_place and overlap_add say.
     */
    std::shared_ptr<AudioSource> take_laid(const std::shared_ptr<AudioSource>& here, const Planar& channels,
        const std::vector<std::pair<std::pair<size_t, size_t>, std::pair<size_t, size_t>>>& laid, bool in_place,
        bool overlap_add, uint32_t crossfade, const std::string& what);

    /** What the regions form does with the answers, one a run, on the frame: grains answered become a grain lane. */
    std::shared_ptr<AudioSource> take_answers(const std::shared_ptr<AudioSource>& here,
        const std::shared_ptr<Common::OperationsView>& view, const std::vector<std::any>& answers,
        const std::vector<Stretch>& stretches, bool each, bool in_place, bool overlap_add, uint32_t crossfade,
        const std::string& what);

    /** The source and view an answer from another thread is for, while both are there to take it; a gone source is logged. */
    [[nodiscard]] std::optional<std::pair<std::shared_ptr<AudioSource>, std::shared_ptr<Common::OperationsView>>> still_there(
        const std::weak_ptr<AudioSource>& source, const std::weak_ptr<Common::OperationsView>& view, const std::string& what) const;

    void close();

    /**
     * The view's window closed, so its frame no longer runs: wait for what is measured on other threads, hold it,
     * and from then on work in line, as with no view.
     */
    void view_closed();

    State(const std::shared_ptr<Vruta::TaskScheduler>& on_scheduler,
        const std::shared_ptr<Buffers::BufferManager>& manager, VoicedOptions given)
        : scheduler(on_scheduler)
        , buffers(manager)
        , options(std::move(given))
        , subject(on_scheduler, manager, options.io, options.pitch_weights)
    {
        subject.events.redraw = [this] { redraw_active(); };
        subject.events.described = [this] { describe(); };
        subject.events.said = [this](std::string message) { say(std::move(message)); };
        subject.events.added = [this] {
            first_shown = subject.sources.size() - 1;
            rearrange = true;
        };
    }
};

} // namespace MayaFlux::Yantra::Voiced
