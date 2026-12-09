#pragma once

#include "View.hpp"

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Mirrored.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Located.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Present.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Transitive/Facet/ControlValue.hpp"

/**
 * @file ConfigView.hpp
 * @brief The values of any AccessorTree: a scrolling list, and a stage for the one selected.
 */

namespace MayaFlux::Yantra::Common {

/** @brief Something to do, shown as a button above the list. Buttons that do not fit across the pane go on rows below it. */
struct ConfigAction {
    std::string name;
    std::function<void()> run;
    bool on {}; ///< Drawn lit, as a switch that is on
};

/**
 * @struct ConfigNote
 * @brief What a value does and where its effect shows, kept in an accessor's facets and shown on the stage under its name.
 */
struct ConfigNote {
    std::string text;
};

/**
 * @class ConfigView
 * @brief An AccessorTree in a box, such as config() gives of any operation.
 *
 * On the left a row for each value with what it holds, and a header for each
 * subtree that folds it. A subtree's actions are rows after it that run when
 * pressed, so a list of structs shows "add" and each of its elements "remove";
 * such a row is found as "row" and its path, ending in "do " and its name. Only the rows that fit are made; the wheel and the
 * arrows move through the rest. The first subtree of the root starts open.
 *
 * On the right the stage shows the selected value large. A number is held by a
 * Portal::Forma::Grip: scrubbed in steps that follow its size, which needs no
 * range, or by a fader or a radial once it has one. "min" and "max" take what the
 * number holds now as that end of its range, kept by this view; a ControlRange
 * facet the value already carries is used until then. A number is also scrubbed
 * on its row. An enum shows every name, a bool a tick box here and on its row,
 * and anything else its text. "type" asks for the text in a window of its own. A value whose accessor carries a
 * ConfigNote has it under its name, broken into lines that fit the stage, and in a box beside its row while the
 * pointer is over it.
 *
 * Values go in through Portal::Forma::Mirrored, so Bridge::feed and deliver apply
 * to them. Use it from the graphics thread, hold it by shared_ptr, build() it,
 * call follow() once a frame and clear() it before letting go.
 *
 * @code
 * auto view = std::make_shared<ConfigView>(surface, config(operation));
 * view->build({ .min = { -0.98F, -0.98F }, .max = { 0.98F, 0.98F } });
 * @endcode
 */
class MAYAFLUX_API ConfigView : public std::enable_shared_from_this<ConfigView> {
public:
    ConfigView(Portal::Forma::Surface surface, AccessorTree tree, std::vector<ConfigAction> actions = {});

    void build(const Kinesis::AABB2D& box);
    void clear();

    /** @brief Show what the values now hold. Call once a frame. */
    void follow();

    /** @brief Select a value by its name, or by "subtree/name". Nothing happens for none. */
    void select(std::string_view value);

    /** @brief The selected value as "subtree/name", empty for none. */
    [[nodiscard]] const std::string& selected() const { return m_selected; }

    /**
     * @brief Where a part is: "row " and a value's or subtree's name, "up",
     *        "down", "action " and its name, or on the stage "stage grip",
     *        "stage scrub", "stage fader", "stage radial", "stage min", "stage max",
     *        "stage clear", "stage half", "stage double", "stage reset",
     *        "stage type", "stage tick" and "stage " with an enumerator. Nothing
     *        for what is not shown.
     */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(std::string_view part) const;

    [[nodiscard]] AccessorTree& tree() { return m_values->tree(); }

    /**
     * @brief Give the buttons under the stage new names and acts, such as a "record" that reads "stop" once
     *        recording. They are laid out again on the next follow().
     */
    void set_actions(std::vector<ConfigAction> actions);

private:
    /** Which grip holds a number on the stage. */
    enum class Held : uint8_t {
        Scrub,
        Fader,
        Radial
    };

    /** The ends a hand has given a number, either of which may be missing. */
    struct Ends {
        std::optional<double> low;
        std::optional<double> high;
    };

    /** One line of the list: a value, or the header of a subtree. */
    struct Line {
        std::string path;
        std::string name;
        const Accessor* value {};
        const AccessorAction* action {};
        uint32_t depth {};
        bool open {};
    };

    struct Row {
        std::string path;
        uint32_t highlight {};
        uint32_t text {};
        Portal::Forma::Element element;
        std::optional<Portal::Forma::Mapped<bool>> tick;
        Kinesis::AABB2D box {};
        std::string shown;
    };

    struct Scrub {
        std::string path;
        double from {};
        float x {};
    };

    [[nodiscard]] std::vector<Line> lines() const;
    [[nodiscard]] const Accessor* find(std::string_view path) const;
    [[nodiscard]] const AccessorTree* tree_of(std::string_view path) const;
    [[nodiscard]] std::optional<ControlRange> range_of(const std::string& path) const;
    /** Take off everything but the dividers. */
    void wipe();
    void build_list();
    void build_stage();
    void press_row(const std::string& path, bool header, glm::vec2 at);
    void begin_scrub(const std::string& path, glm::vec2 at);
    void scrub(glm::vec2 at);
    void enter_number(const std::string& path, double value);
    void ask_text(const std::string& path);
    void scroll(int by);

    Portal::Forma::Surface m_surface;
    Portal::Forma::Pastelle::Palette m_look { Portal::Forma::Pastelle::make_palette() };
    std::shared_ptr<Portal::Forma::Mirrored> m_values;
    std::optional<uint32_t> m_strip_list; ///< Dividers, kept while the layout is made again
    std::optional<uint32_t> m_strip_names;
    float m_list_share { 0.55F }; ///< Of the width, the list against the stage
    float m_names_share { 0.56F }; ///< Of the list's width, names against values
    bool m_reflow { false }; ///< Lay everything out again
    std::vector<ConfigAction> m_actions;

    Kinesis::AABB2D m_box {};
    Kinesis::AABB2D m_list {};
    Kinesis::AABB2D m_stage {};

    std::vector<uint32_t> m_frame;
    std::vector<uint32_t> m_list_elements;
    View::Scrollbar m_scrollbar;
    View::Tip m_tip; ///< The note of the row the pointer is over
    std::vector<uint32_t> m_stage_elements;
    std::vector<Row> m_rows;
    Portal::Forma::Located<std::string> m_stage_parts;
    Portal::Forma::Located<std::string> m_frame_parts;

    std::vector<std::string> m_folded;
    std::vector<std::string> m_unfolded;
    std::vector<std::string> m_laid; ///< Paths of every line, for noticing a change of shape
    std::string m_selected;
    std::string m_first_text; ///< What the selected value held when it was selected
    std::string m_staged_text; ///< What the stage shows
    Portal::Forma::Element m_big;
    Kinesis::AABB2D m_big_box {};
    std::optional<Scrub> m_scrub;
    Held m_held { Held::Scrub };
    std::vector<std::pair<std::string, Ends>> m_ends;
    std::shared_ptr<Portal::Forma::Presented> m_grip;
    size_t m_first { 0 };
    size_t m_fit { 0 };
    bool m_relist { false };
    bool m_restage { false };
};

/**
 * @class ConfigWindow
 * @brief A ConfigView in a window of its own, which follows itself every frame.
 *
 * Letting go of this closes it. Needs Portal::Forma running.
 */
class MAYAFLUX_API ConfigWindow {
public:
    ConfigWindow(AccessorTree tree, std::vector<ConfigAction> actions, const std::string& title);
    ~ConfigWindow();

    ConfigWindow(const ConfigWindow&) = delete;
    ConfigWindow& operator=(const ConfigWindow&) = delete;
    ConfigWindow(ConfigWindow&&) = delete;
    ConfigWindow& operator=(ConfigWindow&&) = delete;

    [[nodiscard]] bool open() const;

    /** @brief As ConfigView::set_actions, for the view in the window. */
    void set_actions(std::vector<ConfigAction> actions);

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Yantra::Common
