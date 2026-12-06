#pragma once

#include "AudioSource.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/View.hpp"

#include "MayaFlux/Portal/Forma/Primitives/Located.hpp"

/**
 * @file AnalysisView.hpp
 * @brief A list of items under group names, each of which can be lit, such as the analyzers and their methods.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @class AnalysisView
 * @brief Every method of every audio analyzer, under its analyzer's name, in columns.
 *
 * Each name is a button that opens or closes the methods under it, all closed to begin with. A closed
 * name is plain, an open one is warm, and a closed one is lit while any of its methods is, which tells
 * of what is picked under it.
 *
 * A method that is drawn for the source shown is lit. Pressing a method asks for it to be drawn,
 * or taken away if it is. It stays open until closed and does not take what it asks.
 *
 * It shows the source the given function returns, and is made again when the methods drawn for it
 * change, or when @p lit says another item is lit. With @p lit given, an item is lit as it says and not by
 * the curves of the source, and @p heading is written above the list. Use it from the graphics thread, hold it by shared_ptr, build() it, call follow() once a
 * frame and clear() it before letting go.
 */
class MAYAFLUX_API AnalysisView : public std::enable_shared_from_this<AnalysisView> {
public:
    /** @brief What the view asks of whoever holds it. */
    struct Events {
        std::function<void(size_t)> toggle; ///< Draw the method at an index of the list, or stop drawing it
        std::function<void()> close; ///< The panel's own close button was pressed
        std::function<void()> add; ///< The panel's own add button, shown only when this is set
        std::function<void()> clear; ///< The panel's own clear button, which drops what is lit without closing, shown only when this is set
    };

    /**
     * @param offered An analyzer and one of its methods for each, those of an analyzer together.
     *                A curve drawn from one is named "analyzer method".
     */
    AnalysisView(Portal::Forma::Surface surface, std::vector<std::pair<std::string, std::string>> offered,
        std::function<std::shared_ptr<AudioSource>()> source, Events events,
        std::string heading = "analysis", std::function<bool(size_t)> lit = {});

    void build(const Kinesis::AABB2D& box);
    void clear();

    /** @brief Lay out again when the methods drawn have changed. Call once a frame. */
    void follow();

    /** @brief Where the close button is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> close_area() const { return m_close; }

    /** @brief Where the clear button is, when there is one. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> clear_area() const { return m_clear; }

    /** @brief Where the add button is, when there is one. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> add_area() const { return m_add; }

    /** @brief Whether the methods under a name are shown. */
    [[nodiscard]] bool opened(std::string_view analyzer) const;

    /** @brief Where a method is, by its index in the list, or an analyzer by its name. Nothing for what is not shown. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(size_t method) const;
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(std::string_view analyzer) const;

private:
    [[nodiscard]] std::string signature() const;
    void layout();

    Portal::Forma::Surface m_surface;
    std::vector<std::pair<std::string, std::string>> m_offered;
    std::function<std::shared_ptr<AudioSource>()> m_source;
    Events m_events;
    std::string m_heading;
    std::function<bool(size_t)> m_lit;
    std::vector<std::string> m_open; ///< The names whose methods are shown
    bool m_dirty { false }; ///< A name was pressed, so lay out again from the next frame
    Kinesis::AABB2D m_box {};
    bool m_built { false };
    std::string m_laid;
    std::vector<uint32_t> m_elements;
    Portal::Forma::Located<size_t> m_methods;
    Portal::Forma::Located<std::string> m_analyzers;
    std::optional<Kinesis::AABB2D> m_close;
    std::optional<Kinesis::AABB2D> m_add;
    std::optional<Kinesis::AABB2D> m_clear;
};

} // namespace MayaFlux::Yantra::Common
