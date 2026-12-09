#include "TreeWindow.hpp"

#include "ConfigView.hpp"
#include "View.hpp"

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Shapes.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Grips.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;
namespace Pastelle = Portal::Forma::Pastelle;

struct TreeWindow::State {
    Forma::Surface surface;
    AccessorTree tree;
    std::shared_ptr<Forma::Presented> shown;
    uint32_t anchor {};
    View::Scrollbar bar;

    void tick()
    {
        const auto extent = surface.extent();
        if (shown) {
            follow_bar(extent);
            return;
        }
        if (!surface.is_open() || extent.x == 0 || extent.y == 0) {
            return;
        }
        const auto look = Pastelle::make_palette();
        static_cast<void>(Pastelle::ground(surface, Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));

        Forma::PresentOptions options;
        options.area = { .min = { -0.98F, -1.0F }, .max = { 0.98F, 0.98F } };
        options.look = look;
        options.scrolls = true;
        options.hovered = [tip = std::make_shared<View::Tip>(), surface = surface, within = options.area](
                              const Accessor* value, const Kinesis::AABB2D& row) mutable {
            const auto* note = value ? value->facets.get<ConfigNote>() : nullptr;
            if (note) {
                tip->show(surface, View::Metrics::of(surface), row, within, note->text);
            } else {
                tip->hide(surface);
            }
        };
        options.open = [](const AccessorTree&, uint32_t depth) { return depth < 2; };
        options.drawings = [shape = Forma::shape_grip()](const Accessor&) { return std::vector { shape }; };
        options.table = [](const AccessorTree& of) {
            return of.trees.size() > 4
                && std::ranges::all_of(of.trees, [](const AccessorTree& record) { return record.trees.empty(); });
        };
        shown = Forma::present(tree, surface, std::move(options));
    }

    void follow_bar(glm::uvec2 extent)
    {
        const auto where = shown->scrolled();
        if (!where || extent.x == 0) {
            bar.hide(surface);
            return;
        }
        const float pixel = 2.0F / static_cast<float>(extent.x);
        const float wide = std::min(8.0F * pixel, 0.018F);
        const Kinesis::AABB2D track { .min = { 0.98F + pixel, -1.0F }, .max = { 0.98F + pixel + wide, 0.98F } };
        bar.place(surface, track, *where, [weak = std::weak_ptr<Forma::Presented>(shown)](float at) {
            if (const auto held = weak.lock()) {
                held->scroll_to(at);
            }
        });
    }
};

TreeWindow::TreeWindow(AccessorTree tree, const std::string& title)
{
    static uint64_t next {};
    const uint64_t number = next++;
    auto surface = Forma::create_surface(
        Core::WindowCreateInfo { .title = std::format("{} ({})", title, number + 1), .width = 1100, .height = 900 },
        std::format("tree_window_{}", number));
    m_state = std::make_shared<State>(State { .surface = std::move(surface), .tree = std::move(tree), .shown = {} });
    m_state->anchor = m_state->surface.each_frame("tree_window", [weak = std::weak_ptr<State>(m_state)] {
        if (const auto held = weak.lock()) {
            held->tick();
        }
    });
}

TreeWindow::~TreeWindow()
{
    if (Forma::is_initialized()) {
        m_state->bar.remove(m_state->surface);
        m_state->surface.request_close();
    }
}

} // namespace MayaFlux::Yantra::Common
