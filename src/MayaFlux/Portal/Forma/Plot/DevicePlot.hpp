#pragma once

#include "PlotSpec.hpp"
#include "SeriesSource.hpp"

namespace MayaFlux::Buffers {
class FormaBuffer;
}

namespace MayaFlux::Portal::Forma {
class Surface;
}

namespace MayaFlux::Portal::Forma::Plot {

struct SeriesSpec;

/** @brief A line through the points. */
struct PlotLine {
    /** Full width, in units of the vertical axis. */
    float thickness { 0.01F };
};

/** @brief A square at each point. */
struct PlotPoints {
    /** Full size, in units of the vertical axis. */
    float size { 0.01F };
};

/** @brief A bar from the baseline to the value at each point. */
struct PlotBars {
    /** Full width, in units of the vertical axis. */
    float width { 0.01F };
    /** Value a bar starts from, mapped through the range. */
    float baseline { 0.F };
};

/**
 * @brief Two dimensional cells: a column per record of the source, a row per element of a record.
 *
 * A table of windows (a spectrogram, one window after another) is drawn as it is: time
 * across, bins up. Row 0 is drawn at the bottom. The value of a cell is mapped through the
 * range to a colour.
 */
struct PlotRaster {
    /**
     * Map the logarithm of a value instead of the value. The range is given in values: its
     * minimum is raised to 1e-30 and values below it take the first colour. Use it for data
     * that spans orders of magnitude, such as energies.
     */
    bool logarithmic { false };
    /**
     * The part of the table drawn across bounds, as fractions of its columns and rows
     * from the bottom left, 0 to 1. A window narrower than a cell shows part of that cell.
     */
    Kinesis::AABB2D window { .min = { 0.F, 0.F }, .max = { 1.F, 1.F } };
};

/** @brief What a DevicePlot draws with its values. */
using PlotLook = std::variant<PlotLine, PlotPoints, PlotBars, PlotRaster>;

/**
 * @struct SeriesAxis
 * @brief Values that place the points along x instead of spreading them evenly.
 *
 * A series with at least as many records as the data, mapped through range to the left and
 * right of the plot area.
 */
struct SeriesAxis {
    SeriesSource data;
    AxisRange range {};
};

/**
 * @struct DevicePlotSpec
 * @brief What a DevicePlot draws and where.
 *
 * data says where the values are and how they are laid out, so the values and their shape
 * change together. A line, points and bars take a series (width 1): record i is placed at
 * i / (records - 1) of the way across bounds and its value is mapped through range to the
 * height. PlotRaster takes a table. The range is used as given: values on the device cannot
 * be scanned, so AxisRange::auto_scaling has no effect here.
 */
struct DevicePlotSpec {
    /** The values. A line needs two records, anything else one. */
    SeriesSource data;
    /** Plot area in the space of the surface. */
    Kinesis::AABB2D bounds { .min = { -1.F, -1.F }, .max = { 1.F, 1.F } };
    /** Values mapped to the bottom and top of bounds, or to the first and last colour of a raster. */
    AxisRange range {};
    /** Colour of lines, points and bars. A raster takes its colours from the values. */
    glm::vec4 color { 1.F };
    /** What is drawn. */
    PlotLook look { PlotLine {} };
    /** Where the points are along x. Unset spreads them evenly. A raster takes none. */
    std::optional<SeriesAxis> x;
    std::string name { "series" };
};

/**
 * @class DevicePlot
 * @brief Values drawn from device memory as a line, points, bars or a raster.
 *
 * The element is a slice of a surface's shared batch, so it orders, hides, relates and
 * removes like the axes and labels around it. Its values are read from the spec's
 * SeriesSource as it draws, through a row of the batch's SeriesTable, so changing
 * the values changes the plot with no work on the host. Work that writes them must be visible to the draw,
 * which work recorded earlier on the graphics queue is.
 *
 * The element is a Mapped<DevicePlotSpec> registered with the Bridge when placed: write
 * its state() and the next graphics frame draws it, or call sync() to draw it now. The
 * Bridge holds the element and its source until remove() or until the surface's window
 * closes, so dropping the handle leaves it drawn.
 */
class MAYAFLUX_API DevicePlot {
public:
    DevicePlot() = default;

    /**
     * @brief Place a plot on a surface.
     * @param surface   Surface to draw on.
     * @param batch     Batch of the surface the plot takes a triangle list slice of.
     * @param spec      What to draw.
     * @param relate_to If non-zero, the element is related to this id.
     * @throws std::invalid_argument When the spec is not drawable or the batch is null.
     * @throws std::runtime_error When the batch's table of series is full or cannot be made,
     *         or Portal::Forma is not initialized.
     */
    [[nodiscard]] static DevicePlot place(
        Surface& surface,
        const std::shared_ptr<Buffers::FormaBuffer>& batch,
        DevicePlotSpec spec,
        uint32_t relate_to = 0);

    /**
     * @brief Place a plot in the surface's own shared batch.
     * @throws As the overload taking a batch.
     */
    [[nodiscard]] static DevicePlot place(
        Surface& surface,
        DevicePlotSpec spec,
        uint32_t relate_to = 0);

    /**
     * @brief Draw what the state now holds, if its version has advanced since the last sync.
     *
     * A spec that is not drawable is logged and not drawn: the plot keeps what it last drew
     * until a valid one is written. An empty or removed plot does nothing.
     */
    void sync();

    /**
     * @brief Write @p spec to the state and draw it now.
     * @throws std::invalid_argument When the spec is not drawable. Nothing is written then.
     */
    void sync(DevicePlotSpec spec);

    /** @brief The spec carrier. Null for an empty plot. */
    [[nodiscard]] std::shared_ptr<MappedState<DevicePlotSpec>> state() const noexcept;

    /** @brief The spec in the state now, which may not be drawn yet. */
    [[nodiscard]] const DevicePlotSpec& spec() const;

    /**
     * @brief Place the background, labels, tick labels and legend declared in @p frame around the plot.
     *
     * @p frame is a SeriesSpec from the Series builder used for what it declares around
     * data: background, bounds, ticks, labels, legend. Its geometry function is not
     * used. Give its bounds and axis ranges the same values as the plot so the ticks
     * agree with what is drawn. Frame elements are related to the plot, and a plot
     * removed leaves them in place.
     *
     * @throws std::invalid_argument When the plot is empty or removed.
     */
    void frame(const SeriesSpec& frame);

    /** @brief Take the plot off the surface and free its row. Removing twice does nothing. */
    void remove();

    /** @brief Id of the element in the surface's layer, 0 when empty. */
    [[nodiscard]] uint32_t id() const noexcept;

    /** @brief True once placed. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_placed != nullptr; }

private:
    struct Drawing;
    struct Placed;
    std::shared_ptr<Placed> m_placed;
};

} // namespace MayaFlux::Portal::Forma::Plot
