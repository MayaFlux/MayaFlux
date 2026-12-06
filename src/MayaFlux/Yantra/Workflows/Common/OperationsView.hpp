#pragma once

#include "View.hpp"
#include "ConfigView.hpp"

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Located.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Yantra/ComputePipeline.hpp"

/**
 * @file OperationsView.hpp
 * @brief Operations picked by name, each with its configs, run as a pipeline, a matrix or a grammar.
 */

namespace MayaFlux::Yantra::Common {

class TreeWindow;

/** @brief What the picked operations are meant as. They run the same way whichever it is. */
enum class OperationsAs : uint8_t {
    Pipeline,
    Matrix,
    Grammar
};

/**
 * @class OperationsView
 * @brief Every operation to pick from, those picked, and the configs of the one chosen.
 *
 * "add operation" turns the left side into every operation there is, under
 * Analyzer, Extractor, Sorter, Transformer and Custom as its OperationType
 * says. A press on a heading opens or folds it, and the wheel moves through what
 * does not fit. A class is listed once for what it gives, whatever the forms of
 * data it takes: those of the registry given, then RegionKeySorter,
 * TensorConverter and those add_model_operations() brings, each of the last
 * saying whether its weights are there. Choosing one adds it and goes back,
 * except that one whose weights are missing is only warned of until "add anyway"
 * is pressed. "close" goes back without one.
 *
 * Where two parts meet, a drag moves the division.
 *
 * The left side otherwise holds the picked operations on one line, in the order
 * they run. "up", "down" and "remove" act on the chosen one, whose configs are
 * beside it in a ConfigView. A narrow box stacks the two.
 *
 * run() gives each the datum the one before gave, whole: data, container and what
 * has been attached. The container travels with the data and is never replaced.
 * A class with a form that takes that datum gets it as it is. Otherwise it gets
 * the material: the input, or what the last extractor, sorter or transformer
 * made of samples or regions. Analyzers and measurements leave the material as
 * it was. A class with no container form reads the container, or the regions
 * of it; rows are taken as channels. Nothing is checked beforehand: an
 * operation that cannot take what it is given fails run(). The configs shown are
 * given to whichever form runs.
 *
 * Numbers a step gives, as a matrix or rows, are drawn under the picked
 * operations, a line for each column of a matrix or each row, until what is
 * picked changes. pipeline(), matrix() and grammar() hand code the instances of
 * each class's first form.
 *
 * "results" opens a window on what the chosen one gave in the last run: its
 * numbers or regions, each record it attached, and the records of a composite
 * answer as a table with its numeric fields plotted, as a tree. The wheel moves through
 * what does not fit. A list is drawn in
 * its row and opens larger when pressed, as Portal::Forma::shape_grip() says.
 *
 * Use it from the graphics thread, hold it by shared_ptr, build() it, call
 * follow() once a frame and clear() it before letting go.
 *
 * @code
 * auto view = std::make_shared<OperationsView>(surface, nullptr);
 * view->build({ .min = { -0.98F, -0.98F }, .max = { 0.98F, 0.98F } });
 * view->add("EnergyAnalyzer");
 * view->add("IntervalExtractor");
 * const auto found = view->run(std::any(ContainerIO { stream, stream }));
 * @endcode
 */
class MAYAFLUX_API OperationsView : public std::enable_shared_from_this<OperationsView> {
public:
    using Data = std::vector<Kakshya::DataVariant>;

    /**
     * @param registry Where operations come from, make_default_registry() when null.
     * @param actions Buttons beside what the operations are run as.
     */
    OperationsView(Portal::Forma::Surface surface, std::shared_ptr<const OperationRegistry> registry,
        std::vector<ConfigAction> actions = {});

    void build(const Kinesis::AABB2D& box);
    void clear();

    /** @brief Draw what changed. Call once a frame. */
    void follow();

    /** @brief The class names offered, in the order listed. A name repeats for each data type. */
    [[nodiscard]] std::vector<std::string> offered() const;

    /** @brief Whether the operation at a place in offered() is backed by a model. */
    [[nodiscard]] bool needs_assets(size_t offer) const;

    /**
     * @brief Make the operation at a place in offered() and pick it.
     * @return False when there is none or it could not be made, which problem() then says.
     */
    bool add(size_t offer);

    /** @brief As above, the first of a name, preferring one that takes channels. */
    bool add(std::string_view name);

    void remove(size_t picked);

    /** @brief Move a picked operation by places, as far as the ends. */
    void move(size_t picked, int by);

    /** @brief Choose the one whose configs are shown. */
    void choose(size_t picked);

    /** @brief Take over what another view picked and what it ran them as, leaving it empty. */
    void take_picks(OperationsView& from);

    /** @brief The names of the picked operations, in order. A repeat is numbered. */
    [[nodiscard]] std::vector<std::string> picked() const;

    /** @brief The configs of a picked operation. Empty for none. */
    [[nodiscard]] AccessorTree controls(size_t picked) const;

    void run_as(OperationsAs as);
    [[nodiscard]] OperationsAs running_as() const { return m_as; }

    /** @brief Whether a picked operation analyses one channel only, as those backed by a model do. */
    [[nodiscard]] bool takes_one_channel() const;

    /**
     * @brief What a picked operation gave in the last run: "output" or "regions",
     *        then a tree for each record, then "records" for a composite answer. Empty before a run and once the picks change.
     */
    [[nodiscard]] AccessorTree results(size_t picked) const;

    /**
     * @brief Show results() of a picked operation in a window, in place of the one before.
     * @return False, with problem() saying why, when there is nothing to show.
     */
    bool show_results(size_t picked);

    /** @brief How many results are drawn. */
    [[nodiscard]] size_t drawn() const { return m_results.size(); }

    /**
     * @brief Run the picked operations in order on a Datum held in an any.
     * @return The Datum the last one gave.
     * @throws std::runtime_error When nothing is picked, or one of them fails,
     *         naming it. What was drawn of the ones before it stays.
     */
    std::any run(const std::any& input);

    /** @brief The picked operations that take and give channels, in order. */
    [[nodiscard]] ComputationPipeline<Data> pipeline() const;

    /** @brief The picked operations under their picked() names. */
    [[nodiscard]] std::shared_ptr<ComputeMatrix> matrix() const;

    /** @brief A rule for each picked operation under its picked() name, highest priority first. */
    [[nodiscard]] std::shared_ptr<ComputationGrammar> grammar() const;

    /** @brief Show a line beside the buttons, until the picks change. */
    void say(std::string message);

    /** @brief The line shown beside the buttons: a warning, a failure or what was said. */
    [[nodiscard]] const std::string& problem() const { return m_said; }

    /**
     * @brief Where a part is: "results", "add", "close", "category " and its name such as
     *        "category Analyzer", "offer N", "add anyway", "picked N", "up",
     *        "down", "remove", "pipeline", "matrix", "grammar" or an action by
     *        its name. Nothing for what is not shown.
     */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(std::string_view part) const;

private:
    /** A form of a picked class, made when it is first needed. */
    struct Form {
        OperationRegistry::Entry entry;
        std::optional<std::pair<OperationRegistry::Binding, AccessorTree>> made;
    };

    /** A picked class. The first form is made when picked and shows the configs. */
    struct Picked {
        std::string name;
        std::vector<Form> forms;
        bool assets {};
    };

    /** Numbers a run gave, thinned to what can be seen. */
    struct Series {
        std::string name;
        std::vector<std::vector<float>> lines;
        std::string says;
        float low {};
        float high {};
    };


    void gather();
    void keep_results(const std::string& name, const std::any& answer);
    void wipe();
    void drop_config();
    void draw_offers(const Kinesis::AABB2D& box);
    void scroll(int by);
    void draw_picked(const Kinesis::AABB2D& box);
    void draw_results(const Kinesis::AABB2D& box);
    void keep_numbers(const std::string& name, const std::any& answer);
    void changed();
    void draw_bar(const Kinesis::AABB2D& box);
    void draw_config(const Kinesis::AABB2D& box);
    void press(const Kinesis::AABB2D& box, const std::string& content, const std::string& part,
        bool lit, std::function<void(OperationsView&)> act);
    void pick_offer(size_t offer);

    [[nodiscard]] std::any step(Picked& one, const std::any& previous, const std::any& material);

    Portal::Forma::Surface m_surface;
    std::shared_ptr<const OperationRegistry> m_registry;
    std::vector<ConfigAction> m_actions;

    std::vector<std::vector<OperationRegistry::Entry>> m_offers; ///< The forms of each
    std::vector<Picked> m_picked;
    std::vector<Series> m_results;
    std::vector<AccessorTree> m_trees; ///< What each step gave, in order
    AccessorTree m_records; ///< Of the step run last
    std::shared_ptr<TreeWindow> m_result_window;
    std::vector<Portal::Forma::Mapped<std::vector<float>>> m_curves;
    size_t m_chosen { 0 };
    OperationsAs m_as { OperationsAs::Pipeline };
    std::optional<size_t> m_warned;
    std::string m_said;

    std::shared_ptr<ConfigView> m_config;
    std::string m_config_of;
    Kinesis::AABB2D m_config_box {};

    Kinesis::AABB2D m_box {};
    Portal::Forma::Pastelle::Palette m_look { Portal::Forma::Pastelle::make_palette() };
    std::optional<uint32_t> m_ground;
    std::vector<uint32_t> m_elements;
    View::Scrollbar m_scrollbar;
    Portal::Forma::Located<std::string> m_parts;
    Portal::Forma::Mapped<std::vector<float>> m_lines;
    std::vector<OperationType> m_opened; ///< Headings that are open while adding
    bool m_adding { false };
    size_t m_first { 0 };
    size_t m_fit { 0 };
    size_t m_rows { 0 };
    bool m_dirty { false };
    std::optional<uint32_t> m_strip_across; ///< Dividers, kept while the layout is made again
    std::optional<uint32_t> m_strip_down;
    std::optional<uint32_t> m_strip_stacked;
    float m_across { 0.55F }; ///< Share of the width left of the configs
    float m_down { 0.5F }; ///< Share of the left side under the picked, below them their numbers
    float m_stacked { 0.5F }; ///< Share of the height the configs take when stacked
    bool m_built { false };
};

/**
 * @class OperationsWindow
 * @brief An OperationsView in a window of its own, which follows itself every frame.
 *
 * Letting go of this closes it. Needs Portal::Forma running.
 *
 * @code
 * auto window = std::make_unique<OperationsWindow>(nullptr);
 * window->view()->add("SpectralTransformer");
 * @endcode
 */
class MAYAFLUX_API OperationsWindow {
public:
    OperationsWindow(std::shared_ptr<const OperationRegistry> registry,
        std::vector<ConfigAction> actions = {}, const std::string& title = "Operations");
    ~OperationsWindow();

    OperationsWindow(const OperationsWindow&) = delete;
    OperationsWindow& operator=(const OperationsWindow&) = delete;
    OperationsWindow(OperationsWindow&&) = delete;
    OperationsWindow& operator=(OperationsWindow&&) = delete;

    [[nodiscard]] const std::shared_ptr<OperationsView>& view() const;

    [[nodiscard]] bool open() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Yantra::Common
