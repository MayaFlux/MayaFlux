#pragma once

#include "MayaFlux/Yantra/Workflows/Common/View/View.hpp"
#include "CaptureSubject.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/ConfigView.hpp"

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Palette.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Located.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

/**
 * @file CaptureView.hpp
 * @brief A CaptureSubject drawn: its sources as a graph of buffers and processors, and its settings.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @class CaptureView
 * @brief A CaptureSubject in a box, on a Pastelle ground, another each time one is made.
 *
 * On the left the sources. Each buffer is a node with its default processor
 * below it on the same line, and its preprocessor, chain, postprocessor and
 * final processor on a branch. A press anywhere on one chooses it. "refresh"
 * lists them again and "open file" asks for a file, as often as wanted. The
 * wheel moves through a list that does not fit.
 *
 * Along the bottom the take: record and stop, one take or a piece for each
 * delivery, and its length. Once stopped the destinations given are offered
 * beside "discard"; each reads the take from the subject.
 *
 * On the right, first, how much of a file "open file" loads: seconds of it or times
 * its length, and whether a longer one is cut or refused, the reason for a refusal
 * being shown with the take. Then the settings of the chosen source, which every source keeps for
 * itself and shows beside its name once they differ from a fresh one. A number
 * halves, doubles or steps and the wheel steps it. It and the tag are typed in
 * place: Enter or leaving the field takes the text, Escape drops it.
 *
 * A chosen stream can be sent to a destination as it is, without recording.
 *
 * Use it from the graphics thread, hold it by shared_ptr, build() it, call
 * follow() once a frame and clear() it before letting go.
 */
class MAYAFLUX_API CaptureView : public std::enable_shared_from_this<CaptureView> {
public:
    CaptureView(Portal::Forma::Surface surface, std::shared_ptr<CaptureSubject> subject,
        std::vector<ConfigAction> destinations = {});

    void build(const Kinesis::AABB2D& box);
    void clear();

    /** @brief Take a file that arrived and draw what changed. Call once a frame. */
    void follow();

    /** @brief List the sources again on the next follow(). */
    void refresh() { m_dirty = true; }

    /**
     * @brief Where a part is: "refresh", "open file", "source N" from 0, "file seconds",
     *        "file length", "file cut", "file refuse", "mode N", "processing N", "tag",
     *        "record", "take whole", "take each", "discard" or a destination by its name.
     *        Nothing for what is not shown.
     */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(std::string_view part) const;

private:
    /** One line of the source list. */
    struct Line {
        std::optional<size_t> source; ///< Nothing for a heading
        bool head {}; ///< The node of its source
        bool branch {}; ///< Off the line of its default processor
        std::string role;
        std::string name;
        std::string set {}; ///< How a source is set, on its node
    };

    void wipe();
    void list_sources();
    void draw_sources(const Kinesis::AABB2D& box);
    void draw_settings(const Kinesis::AABB2D& box);
    void draw_take(const Kinesis::AABB2D& box);
    [[nodiscard]] std::string take_status() const;
    [[nodiscard]] std::string source_name(const CaptureSource& source) const;
    void press(const Kinesis::AABB2D& box, const std::string& content, const std::string& part,
        bool lit, std::function<void(CaptureView&)> act);
    void number(Kinesis::AABB2D box, const std::string& name, double value, double step, bool scales,
        std::function<void(CaptureSubject&, double)> set);
    void scroll(int by);

    /** A value typed where it stands: Enter or leaving it gives it, Escape puts it back. */
    uint32_t enter(const Kinesis::AABB2D& well, const std::string& text,
        std::function<void(const std::string&)> done);

    Portal::Forma::Surface m_surface;
    std::shared_ptr<CaptureSubject> m_subject;
    std::vector<ConfigAction> m_destinations;
    View::Label m_status;
    Kinesis::AABB2D m_status_box {};
    std::string m_said;
    Kinesis::AABB2D m_box {};
    Portal::Forma::Pastelle::Palette m_look { Portal::Forma::Pastelle::make_palette() };
    std::optional<uint32_t> m_ground;

    std::vector<CaptureSource> m_sources;
    std::vector<Line> m_lines;
    std::vector<uint32_t> m_elements;
    View::Scrollbar m_scrollbar;
    Portal::Forma::Located<std::string> m_parts;
    Portal::Forma::Mapped<std::vector<float>> m_trunk;
    Portal::Forma::Mapped<std::vector<float>> m_branches;
    size_t m_first { 0 };
    size_t m_fit { 0 };
    bool m_dirty { false };
    bool m_built { false };
};

/**
 * @class CaptureWindow
 * @brief A CaptureView in a window of its own, which follows itself every frame.
 *
 * Letting go of this closes it. Needs Portal::Forma running.
 *
 * @code
 * auto capture = std::make_shared<CaptureWindow>(get_scheduler(), get_buffer_manager(), get_io_manager());
 * auto subject = capture->subject();
 * subject->use(0U);
 * @endcode
 */
class MAYAFLUX_API CaptureWindow {
public:
    /** @param destinations Where a take can be sent, offered once one is stopped. */
    CaptureWindow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<IO::IOManager>& io_manager,
        std::vector<ConfigAction> destinations = {},
        const std::string& title = "Capture");
    ~CaptureWindow();

    CaptureWindow(const CaptureWindow&) = delete;
    CaptureWindow& operator=(const CaptureWindow&) = delete;
    CaptureWindow(CaptureWindow&&) = delete;
    CaptureWindow& operator=(CaptureWindow&&) = delete;

    [[nodiscard]] const std::shared_ptr<CaptureSubject>& subject() const;

    [[nodiscard]] bool open() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Yantra::Common
