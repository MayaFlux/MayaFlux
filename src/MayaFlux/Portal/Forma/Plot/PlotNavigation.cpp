#include "PlotNavigation.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

namespace MayaFlux::Portal::Forma::Plot {

Navigator navigate(Surface& surface, DevicePlot plot, NavigatorOptions options)
{
    if (!plot || plot.spec().x) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(),
            "Plot::navigate: needs a placed plot whose points are spread evenly across");
    }

    const DevicePlotSpec whole = plot.spec();
    const bool raster = std::holds_alternative<PlotRaster>(whole.look);
    const bool falling = !raster && whole.range.min > whole.range.max;

    const auto records = static_cast<double>(whole.data.records);
    const auto across = Kinesis::ViewAxis::over(
        { .min = whole.bounds.min.x, .max = whole.bounds.max.x },
        { .min = 0.0, .max = raster ? records : std::max<double>(records - 1.0, 0.0) });

    const Kinesis::AABB1D height { .min = whole.bounds.min.y, .max = whole.bounds.max.y };
    const double low = std::min<double>(whole.range.min, whole.range.max);
    const double high = std::max<double>(whole.range.min, whole.range.max);
    const auto up = raster
        ? Kinesis::ViewAxis::over(height, { .min = 0.0, .max = static_cast<double>(whole.data.width) })
        : Kinesis::ViewAxis::over(
              falling ? Kinesis::AABB1D { .min = height.max, .max = height.min } : height,
              { .min = low, .max = high });

    constexpr double finest_cell = 1.0 / 64.0;
    options.smallest_across = raster ? std::max<double>(finest_cell, records * 1.0e-6) : 1.0;
    options.grid_across = raster ? 0.0 : 1.0;
    options.smallest_up = raster ? std::max<double>(finest_cell, static_cast<double>(whole.data.width) * 1.0e-6) : (high - low) * 1.0e-6;
    options.grid_up = 0.0;

    auto navigator = Navigator::attach(surface, plot.id(), across, up, options);

    navigator.on_view([plot, whole, raster, falling](const Kinesis::ViewAxis& x, const Kinesis::ViewAxis& y) mutable {
        if (!plot) {
            return;
        }
        DevicePlotSpec next = plot.spec();
        if (raster) {
            const auto share = [](double value, const Kinesis::AABB1D& full) {
                return full.width() > 0.0 ? static_cast<float>((value - full.min) / full.width()) : 0.F;
            };
            auto look = std::get<PlotRaster>(next.look);
            look.window = {
                .min = { share(x.visible.min, x.full), share(y.visible.min, y.full) },
                .max = { share(x.visible.max, x.full), share(y.visible.max, y.full) },
            };
            next.look = look;
        } else {
            next.data = whole.data.slice(
                static_cast<uint32_t>(std::llround(x.visible.min)),
                static_cast<uint32_t>(std::llround(x.visible.width())) + 1U);
            next.range.min = static_cast<float>(falling ? y.visible.max : y.visible.min);
            next.range.max = static_cast<float>(falling ? y.visible.min : y.visible.max);
        }
        if (next.data) {
            plot.sync(std::move(next));
        }
    });

    navigator.on_detach([plot, whole]() mutable {
        if (!plot) {
            return;
        }
        DevicePlotSpec next = plot.spec();
        next.data = whole.data;
        next.range = whole.range;
        next.look = whole.look;
        plot.sync(std::move(next));
    });

    return navigator;
}

} // namespace MayaFlux::Portal::Forma::Plot
