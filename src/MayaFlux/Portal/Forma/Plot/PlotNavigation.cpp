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

    options.smallest_across = 1.0;
    options.grid_across = 1.0;
    options.smallest_up = raster ? 1.0 : (high - low) * 1.0e-6;
    options.grid_up = raster ? 1.0 : 0.0;

    auto navigator = Navigator::attach(surface, plot.id(), across, up, options);

    navigator.on_view([plot, whole, raster, falling](const Kinesis::ViewAxis& x, const Kinesis::ViewAxis& y) mutable {
        if (!plot) {
            return;
        }
        DevicePlotSpec next = plot.spec();
        next.data = whole.data.slice(
            static_cast<uint32_t>(std::llround(x.visible.min)),
            static_cast<uint32_t>(std::llround(x.visible.width())) + (raster ? 0U : 1U));
        if (raster) {
            next.data = next.data.fields(
                static_cast<uint32_t>(std::llround(y.visible.min)),
                static_cast<uint32_t>(std::llround(y.visible.width())));
        } else {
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
        plot.sync(std::move(next));
    });

    return navigator;
}

} // namespace MayaFlux::Portal::Forma::Plot
