#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Kinesis/Tendency/TimeMap.hpp"
#include "MayaFlux/Transitive/Reflect/FunctionCall.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Located.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

/**
 * @file TimeMapEditor.hpp
 * @brief A time map as a curve to see, choose, shape and draw.
 */

namespace MayaFlux::Yantra::Common {

/** @brief What a curve is made from. */
enum class TimeShape : uint8_t {
    Freeze, ///< TimeMaps constant: one height
    Linear, ///< TimeMaps::linear: two ends
    Exponential, ///< TimeMaps::exponential: two ends, by ratio
    Quadratic, ///< TimeMaps::quadratic: start, middle and end
    PingPong, ///< TimeMaps::triangle: two turning points and the time between them
    Points, ///< Points joined straight or smoothly
    Drawn, ///< Drawn freehand
    Function ///< A map from a function, read as it is
};

/**
 * @struct TimeCurve
 * @brief A time map held as what it was made from, so it can be shown and edited again.
 *
 * It lives in the unit square: across is time over seconds, up is the place
 * within whatever range it is read over. A diagonal from corner to corner covers
 * the range once in seconds.
 *
 * @code
 * auto curve = TimeCurve::of(TimeShape::PingPong, 2.0);
 * slice.with_time_map(curve.over(range));
 * @endcode
 */
struct MAYAFLUX_API TimeCurve {
    /** @brief Values a drawn curve holds, and points are sampled into. */
    static constexpr size_t k_samples = 512;

    TimeShape shape { TimeShape::Linear };
    std::vector<glm::vec2> points { { 0.0F, 0.0F }, { 1.0F, 1.0F } }; ///< The shape's handles, or the points
    std::vector<float> drawn; ///< k_samples values, for Drawn
    double seconds { 1.0 };
    bool cycle { true }; ///< Start again every seconds, else go on as the shape does
    bool smooth { false }; ///< Points joined by a Catmull-Rom spline
    std::shared_ptr<const Kinesis::TimeMap> map; ///< For Function: seconds to [0, 1], clamped where it leaves them
    Reflect::FunctionCall call; ///< For Function: the described function it was made by, no name for a lambda

    /** @brief A shape with its handles at their usual places. */
    [[nodiscard]] static TimeCurve of(TimeShape shape, double seconds);

    /**
     * @brief A map from a function of seconds to [0, 1] across the range it is read over.
     *
     * It has no handles. Taking another shape keeps its outline, as from any other,
     * and lets the function go.
     *
     * @code
     * source->set_tap_curve(0, TimeCurve::of(Kinesis::TimeMaps::triangle(0.2, 0.8, 0.5, 0.2), 4.0));
     * source->set_tap_curve(0, TimeCurve::of([](double t) { return 0.5 + 0.4 * std::sin(t); }, 6.28));
     * @endcode
     *
     * @param fn      Read from 0 seconds on.
     * @param seconds How long one pass lasts, and when a cycling one starts again.
     * @param cycle   Start again every @p seconds, else go on as the map does.
     * @param call    The described function @p fn was made by, so a Reflect::FunctionTable can make it
     *                again. Empty for a lambda.
     */
    [[nodiscard]] static TimeCurve of(Kinesis::TimeMap fn, double seconds, bool cycle = true,
        Reflect::FunctionCall call = {});

    /** @brief A map from any callable taking seconds, as of(Kinesis::TimeMap, ...). */
    template <typename F>
        requires(!std::same_as<std::remove_cvref_t<F>, Kinesis::TimeMap>
            && std::is_invocable_r_v<double, F&, const double&>)
    [[nodiscard]] static TimeCurve of(F&& fn, double seconds, bool cycle = true, Reflect::FunctionCall call = {})
    {
        return of(Kinesis::TimeMap { .fn = std::forward<F>(fn) }, seconds, cycle, std::move(call));
    }

    /** @brief Take another shape. Points and Drawn keep the outline of the one before. */
    void become(TimeShape next);

    /** @brief The curve as a map from seconds to a value in [0, 1]. */
    [[nodiscard]] Kinesis::TimeMap unit() const;

    /**
     * @brief The curve as a map from seconds to a position in a range.
     * @param range Its two ends, read at every evaluation, so a range written
     *              while the map plays moves it without a new map.
     */
    [[nodiscard]] Kinesis::TimeMap over(std::shared_ptr<const glm::dvec2> range) const;

    bool operator==(const TimeCurve&) const = default;
};

/**
 * @struct TimeMapSubject
 * @brief What a TimeMapEditor edits, asked for as it is needed.
 */
struct TimeMapSubject {
    std::function<std::optional<TimeCurve>()> read;
    std::function<void(std::optional<TimeCurve>)> write; ///< Nothing turns the map off
    /** @brief The positions [first, end) the curve covers, or nothing once it is gone. */
    std::function<std::optional<std::pair<uint64_t, uint64_t>>()> range;
    /** @brief Seconds the map has reached, or nothing while it is not read. */
    std::function<std::optional<double>()> elapsed;
    /** @brief Low and high of a stretch of positions, -1 to 1, drawn up the side. Optional. */
    std::function<std::pair<float, float>(uint64_t first, uint64_t end)> side;
    double per_second { 1.0 }; ///< Positions covered a second at normal speed
    glm::vec3 color { 1.0F, 0.8F, 0.4F };
};

/** @brief A part of a TimeMapEditor other than the buttons that pick a TimeShape. */
enum class TimeMapPart : uint8_t {
    Graph,
    Off,
    Window,
    Close,
    Shorter,
    Longer,
    Natural,
    After,
    Smooth
};

/**
 * @class TimeMapEditor
 * @brief A TimeMapSubject drawn in a box: shapes to choose, and the curve to shape.
 *
 * Across is seconds, up is the range, with what lies there drawn up the side. The
 * faint line is normal speed. A left drag moves a handle, or draws when the shape
 * is Drawn; a left press away from every point of Points adds one and a right
 * press removes the nearest. A change is written when the button is released.
 * Use it from the graphics thread, hold it by shared_ptr, build() it, call
 * follow() once a frame and clear() it before letting go.
 */
class MAYAFLUX_API TimeMapEditor : public std::enable_shared_from_this<TimeMapEditor> {
public:
    /** @brief What the editor asks of whoever holds it. An empty one has no button. */
    struct Events {
        std::function<void()> window; ///< Move into a window of its own
        std::function<void()> close;
    };

    TimeMapEditor(Portal::Forma::Surface surface, TimeMapSubject subject, Events events);

    void build(const Kinesis::AABB2D& box);
    void clear();

    /** @brief Take what the subject now holds and move the dot. Call once a frame. */
    void follow();

    /** @brief Where a part is. Nothing for what is not shown. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(TimeMapPart part) const;

    /** @brief Where the button that picks a shape is. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(TimeShape shape) const;

private:
    void listen();
    void press(glm::vec2 at);
    void move(glm::vec2 at);
    void release();
    void remove_point(glm::vec2 at);
    void write(std::optional<TimeCurve> curve);
    void draw_curve();
    void draw_side();
    [[nodiscard]] glm::vec2 unit_of(glm::vec2 at) const;
    [[nodiscard]] glm::vec2 place_of(glm::vec2 unit) const;
    [[nodiscard]] double natural() const;
    [[nodiscard]] std::optional<size_t> nearest(glm::vec2 at) const;
    [[nodiscard]] TimeCurve current() const;

    Portal::Forma::Surface m_surface;
    TimeMapSubject m_subject;
    Events m_events;
    Kinesis::AABB2D m_box {};
    Kinesis::AABB2D m_graph {};
    Kinesis::AABB2D m_side {};
    glm::vec2 m_pixel { 0.0F };

    std::optional<TimeCurve> m_curve;
    std::optional<std::pair<uint64_t, uint64_t>> m_range;
    std::optional<size_t> m_held;
    std::optional<glm::vec2> m_stroke;
    bool m_dirty { false };

    Portal::Forma::Located<TimeMapPart> m_parts;
    Portal::Forma::Located<TimeShape> m_shapes;
    std::vector<uint32_t> m_elements;
    uint32_t m_surface_graph { 0 };
    Portal::Forma::Mapped<std::vector<float>> m_wave;
    Portal::Forma::Mapped<std::vector<float>> m_lines;
    Portal::Forma::Mapped<std::vector<float>> m_marks;
    Portal::Forma::Mapped<std::vector<float>> m_dot;
    bool m_dotted { false };
};

/**
 * @class TimeMapWindow
 * @brief A TimeMapEditor in a window of its own, which follows itself every frame.
 *
 * Closing the window leaves the map as it is. Letting go of this closes it.
 * Needs Portal::Forma running.
 */
class MAYAFLUX_API TimeMapWindow {
public:
    TimeMapWindow(TimeMapSubject subject, const std::string& title);
    ~TimeMapWindow();

    TimeMapWindow(const TimeMapWindow&) = delete;
    TimeMapWindow& operator=(const TimeMapWindow&) = delete;
    TimeMapWindow(TimeMapWindow&&) = delete;
    TimeMapWindow& operator=(TimeMapWindow&&) = delete;

    [[nodiscard]] bool open() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Yantra::Common
