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
 * @brief Two dimensional cells, count columns by rows.
 *
 * The cell of column c and row r is the element at offset + c * stride + r * row_stride,
 * so a table stored by windows (a spectrogram, one window after another) is stride = bins
 * and row_stride = 1, and the same table stored by bins is the reverse. Row 0 is drawn at
 * the bottom. The value of a cell is mapped through the range to a colour.
 */
struct PlotRaster {
    /** Rows, at least one. */
    uint32_t rows { 0 };
    /** Elements between neighbouring rows. */
    uint32_t row_stride { 0 };
    /**
     * Map the logarithm of a value instead of the value. The range is given in values: its
     * minimum is raised to 1e-30 and values below it take the first colour. Use it for data
     * that spans orders of magnitude, such as energies.
     */
    bool logarithmic { false };
};

/** @brief What a DevicePlot draws with its values. */
using PlotLook = std::variant<PlotLine, PlotPoints, PlotBars, PlotRaster>;

/**
 * @struct SeriesAxis
 * @brief Values that place the points along x instead of spreading them evenly.
 *
 * Element i of the source is read at offset + i * stride, in the format given, and mapped through
 * range to the left and right of the plot area. Its length must be at least the point count.
 */
struct SeriesAxis {
    SeriesSource source;
    Kakshya::GpuDataFormat format { Kakshya::GpuDataFormat::FLOAT32 };
    uint32_t stride { 1 };
    uint32_t offset { 0 };
    AxisRange range {};
};

/**
 * @struct DevicePlotSpec
 * @brief What a DevicePlot draws and where.
 *
 * Element i is read at offset + i * stride, counted in elements of the format,
 * so one column of a table stored by rows or one row of a table stored by columns
 * is a series. Point i is placed at i / (count - 1) of the way across bounds and
 * its value is mapped through range to the height. PlotRaster reads the same
 * fields as columns and adds the rows. The data may be of any origin: the draw
 * knows an address, a format, a count and a stride, nothing more. The range is
 * used as given: values on the device cannot be scanned, so
 * AxisRange::auto_scaling has no effect here.
 */
struct DevicePlotSpec {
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
    /** Points, or the columns of a raster. A line needs two, anything else one. */
    uint32_t count { 0 };
    /** Elements between neighbouring points or columns. */
    uint32_t stride { 1 };
    /** Elements before the first point or cell. */
    uint32_t offset { 0 };
    /** How the elements are stored: FLOAT32, FLOAT64 or VEC2_U32. */
    Kakshya::GpuDataFormat format { Kakshya::GpuDataFormat::FLOAT32 };
    std::string name { "series" };
};

/**
 * @class DevicePlot
 * @brief Values drawn from device memory as a line, points, bars or a raster.
 *
 * The element is a slice of a surface's shared batch, so it orders, hides, relates and
 * removes like the axes and labels around it. Its values are read from a SeriesSource as
 * it draws, through a row of the batch's SeriesTable, so changing the values changes the
 * plot with no work on the host. Work that writes the source must be visible to the draw,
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
     * @param source    Values to draw.
     * @param spec      What to draw.
     * @param relate_to If non-zero, the element is related to this id.
     * @throws std::invalid_argument When the source has no address, the spec is not drawable,
     *         or the batch is null.
     * @throws std::runtime_error When the batch's table of series is full or cannot be made,
     *         or Portal::Forma is not initialized.
     */
    [[nodiscard]] static DevicePlot place(
        Surface& surface,
        const std::shared_ptr<Buffers::FormaBuffer>& batch,
        SeriesSource source,
        DevicePlotSpec spec,
        uint32_t relate_to = 0);

    /**
     * @brief Place a plot in the surface's own shared batch.
     * @throws As the overload taking a batch.
     */
    [[nodiscard]] static DevicePlot place(
        Surface& surface,
        SeriesSource source,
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

    /** @brief Draw values from another source. An empty source, or an empty or removed plot, changes nothing. */
    void set_source(SeriesSource source);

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
