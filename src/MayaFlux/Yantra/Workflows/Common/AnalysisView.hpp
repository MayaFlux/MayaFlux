#pragma once

#include "AudioPlayer.hpp"

/**
 * @file AnalysisView.hpp
 * @brief The analyzers and their methods, each of which can be drawn under a source's plots.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @class AnalysisView
 * @brief Every method of every audio analyzer, under its analyzer's name, in columns.
 *
 * A method that is drawn for the source shown is lit. Pressing a method asks for it to be drawn,
 * or taken away if it is. It stays open until closed and does not take what it asks.
 *
 * It shows the source the given function returns, and is made again when the methods drawn for it
 * change. Use it from the graphics thread, hold it by shared_ptr, build() it, call follow() once a
 * frame and clear() it before letting go.
 */
class MAYAFLUX_API AnalysisView : public std::enable_shared_from_this<AnalysisView> {
public:
    /** @brief What the view asks of whoever holds it. */
    struct Events {
        std::function<void(size_t)> toggle; ///< Draw the method at an index of the list, or stop drawing it
        std::function<void()> close; ///< The panel's own close button was pressed
    };

    /**
     * @param offered An analyzer and one of its methods for each, those of an analyzer together.
     *                A curve drawn from one is named "analyzer method".
     */
    AnalysisView(Portal::Forma::Surface surface, std::vector<std::pair<std::string, std::string>> offered,
        std::function<std::shared_ptr<AudioSource>()> source, Events events);

    void build(const Kinesis::AABB2D& box);
    void clear();

    /** @brief Lay out again when the methods drawn have changed. Call once a frame. */
    void follow();

    /** @brief Where the close button is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> close_area() const { return m_close; }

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
    Kinesis::AABB2D m_box {};
    bool m_built { false };
    std::string m_laid;
    std::vector<uint32_t> m_elements;
    std::vector<std::pair<size_t, Kinesis::AABB2D>> m_methods;
    std::vector<std::pair<std::string, Kinesis::AABB2D>> m_analyzers;
    std::optional<Kinesis::AABB2D> m_close;
};

} // namespace MayaFlux::Yantra::Common
