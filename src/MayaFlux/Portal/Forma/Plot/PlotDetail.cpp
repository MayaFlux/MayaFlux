#include "PlotDetail.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

namespace MayaFlux::Portal::Forma::Plot {

struct Detail::State {
    State(Surface on, DevicePlot under, Navigator following, DetailSupplier asked)
        : surface(std::move(on))
        , whole(std::move(under))
        , navigator(std::move(following))
        , supplier(std::move(asked))
    {
    }

    Surface surface;
    DevicePlot whole;
    Navigator navigator;
    DetailSupplier supplier;

    DevicePlot drawn;
    std::optional<DetailPatch> held;
    uint64_t asked { 0 };
    bool pending { false };

    /** Place or move the patch to where its coverage shows, or hide it where none does. */
    void follow()
    {
        if (!held) {
            return;
        }
        auto& layer = surface.layer();
        const auto across = navigator.across();
        const auto up = navigator.up();
        const auto seen_across = across.visible.intersection(held->across);
        const auto seen_up = up.visible.intersection(held->up);

        if (!navigator || !seen_across || !seen_up || seen_across->width() <= 0.0 || seen_up->width() <= 0.0) {
            if (drawn) {
                layer.set_visible(drawn.id(), false);
            }
            return;
        }

        const auto share = [](double value, const Kinesis::AABB1D& covered) {
            return static_cast<float>((value - covered.min) / covered.width());
        };

        DevicePlotSpec spec = whole.spec();
        auto look = std::get<PlotRaster>(spec.look);
        look.window = {
            .min = { share(seen_across->min, held->across), share(seen_up->min, held->up) },
            .max = { share(seen_across->max, held->across), share(seen_up->max, held->up) },
        };
        spec.look = look;
        spec.data = held->data;
        spec.range = held->range.value_or(spec.range);
        spec.bounds = Kinesis::area_of(*across.area(*seen_across), *up.area(*seen_up));
        spec.name.clear();

        if (!drawn) {
            drawn = DevicePlot::place(surface, std::move(spec), whole.id());
            layer.bring_to_front(navigator.overlay_id());
            return;
        }
        layer.set_visible(drawn.id(), true);
        drawn.sync(std::move(spec));
    }

    void drop()
    {
        ++asked;
        pending = false;
        held.reset();
        drawn.remove();
        drawn = DevicePlot {};
    }
};

Detail Detail::attach(Surface& surface, DevicePlot whole, Navigator navigator, DetailSupplier supplier)
{
    if (!whole || !std::holds_alternative<PlotRaster>(whole.spec().look) || !navigator || !supplier) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Plot::Detail: needs a placed raster, its attached navigator and a supplier");
    }

    auto state = std::make_shared<State>(surface, std::move(whole), navigator, std::move(supplier));
    const std::weak_ptr<State> weak = state;
    navigator.on_view([weak](const Kinesis::ViewAxis&, const Kinesis::ViewAxis&) {
        if (const auto self = weak.lock()) {
            self->follow();
        }
    });
    navigator.on_detach([weak] {
        if (const auto self = weak.lock()) {
            self->drop();
        }
    });

    Detail out;
    out.m_state = std::move(state);
    return out;
}

bool Detail::request()
{
    if (!m_state || m_state->pending || !m_state->navigator) {
        return false;
    }
    auto& self = *m_state;

    const auto bounds = self.whole.spec().bounds;
    const auto extent = self.surface.extent();
    const auto pixels = [](float span, uint32_t size) {
        return static_cast<uint32_t>(std::max<float>(std::round(std::abs(span) * 0.5F * static_cast<float>(size)), 1.F));
    };
    const DetailRequest wanted {
        .across = self.navigator.across().visible,
        .up = self.navigator.up().visible,
        .pixels = { pixels(bounds.width(), extent.x), pixels(bounds.height(), extent.y) },
    };

    self.pending = true;
    const uint64_t number = ++self.asked;
    const std::function<void(DetailPatch)> deliver = [weak = std::weak_ptr<State>(m_state), number](DetailPatch patch) {
        const auto state = weak.lock();
        if (!state || number != state->asked || !state->pending) {
            return;
        }
        state->pending = false;
        if (!patch.data || !(patch.across.width() > 0.0) || !(patch.up.width() > 0.0)) {
            return;
        }
        state->held = std::move(patch);
        state->follow();
    };

    try {
        self.supplier(wanted, deliver);
    } catch (...) {
        self.pending = false;
        throw;
    }
    return true;
}

bool Detail::pending() const noexcept
{
    return m_state && m_state->pending;
}

void Detail::clear()
{
    if (m_state) {
        m_state->drop();
    }
}

DevicePlot Detail::patch() const
{
    return m_state ? m_state->drawn : DevicePlot {};
}

} // namespace MayaFlux::Portal::Forma::Plot
