#pragma once

#include "DevicePlot.hpp"

#include "MayaFlux/Portal/Forma/Primitives/Navigator.hpp"

namespace MayaFlux::Portal::Forma::Plot {

/**
 * @brief Select, zoom and pan a DevicePlot.
 *
 * Content across is record numbers: 0 to records for a raster and 0 to
 * records - 1 for a series, whose points sit on its edges. Content up is rows
 * for a raster and values for a series. A raster zooms and pans smoothly, down
 * to a fraction of a cell, by narrowing PlotRaster::window. A series shows a
 * slice of whole records, which copies nothing, and narrows its value range.
 * The grid and the smallest extents of @p options are set here.
 *
 * The data the plot has now is the whole: after giving it other data, detach
 * and navigate again. Detaching restores that data and range. Tick labels do
 * not follow the view.
 *
 * @param surface Surface the plot is on.
 * @param plot    A placed plot without an x source.
 * @param options Zoom step and outline.
 * @throws std::invalid_argument When the plot is empty or takes its x from a source.
 */
[[nodiscard]] MAYAFLUX_API Navigator navigate(
    Surface& surface, DevicePlot plot, NavigatorOptions options = {});

} // namespace MayaFlux::Portal::Forma::Plot
