#pragma once

#include "PlotSpec.hpp"

#include "MayaFlux/Kakshya/NDData/GpuDataFormat.hpp"

namespace MayaFlux::Buffers {
class VKBuffer;
class FormaBuffer;
}

namespace MayaFlux::Portal::Forma {
class Surface;
}

namespace MayaFlux::Portal::Forma::Plot {

struct SeriesSpec;

/**
 * @struct SeriesSource
 * @brief Values a trace reads from device memory, and what keeps that memory alive.
 *
 * Where the values came from does not matter to the draw: a host array written
 * by SeriesStorage, an analysis buffer a kernel fills, or any buffer with a
 * device address.
 */
struct SeriesSource {
    /** Device address of element zero. */
    uint64_t address { 0 };
    /** Whatever must stay alive while the address is read. */
    std::shared_ptr<const void> hold;

    /**
     * @brief The memory of a buffer made with a device address (BufferUsage UNIFORM_BDA or STORAGE_BDA).
     * @return A source whose address is 0 when @p buffer is null or has none.
     */
    [[nodiscard]] static MAYAFLUX_API SeriesSource of(const std::shared_ptr<Buffers::VKBuffer>& buffer);
};

/**
 * @class SeriesStorage
 * @brief Host written values in memory the draw reads directly.
 *
 * The host side of a series: write() stores values in the encoding chosen, with
 * no vertex built and nothing uploaded per frame, and a Trace over source() draws
 * them exactly as it draws values a kernel wrote.
 */
class MAYAFLUX_API SeriesStorage {
public:
    /**
     * @param elements Capacity in elements.
     * @param format   How elements are stored: FLOAT32, or FLOAT64 and VEC2_U32 which are the same
     *                 eight bytes of a double. write() narrows to float for FLOAT32.
     * @throws std::invalid_argument When @p elements is zero or @p format is not one of those.
     * @throws std::runtime_error When the memory cannot be allocated.
     */
    SeriesStorage(size_t elements, Kakshya::GpuDataFormat format);
    ~SeriesStorage();

    SeriesStorage(const SeriesStorage&) = delete;
    SeriesStorage& operator=(const SeriesStorage&) = delete;
    SeriesStorage(SeriesStorage&&) = delete;
    SeriesStorage& operator=(SeriesStorage&&) = delete;

    /**
     * @brief Store @p values from element @p first. Values past the capacity are dropped.
     * @return Elements stored.
     */
    size_t write(std::span<const double> values, size_t first = 0);

    /** @brief Capacity in elements. */
    [[nodiscard]] size_t size() const noexcept;

    /** @brief The storage as a source. It keeps this object alive. */
    [[nodiscard]] SeriesSource source() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

/**
 * @struct TraceSpec
 * @brief What a Trace draws and where.
 *
 * Element i is read at offset + i * stride, counted in elements of the format,
 * so one column of a table stored by rows or one row of a table stored by columns
 * is a series. Point i is placed at i / (count - 1) of the way across bounds and
 * its value is mapped through range to the height. The data may be of any origin:
 * the draw knows an address, a format, a count and a stride, nothing more. The range
 * is used as given: values on the device cannot be scanned, so
 * AxisRange::auto_scaling has no effect here.
 */
struct TraceSpec {
    /** Plot area in the space of the surface. */
    Kinesis::AABB2D bounds { .min = { -1.F, -1.F }, .max = { 1.F, 1.F } };
    /** Values mapped to the bottom and top of bounds. */
    AxisRange range {};
    glm::vec4 color { 1.F };
    /** Full width in units of the vertical axis. */
    float thickness { 0.01F };
    /** Points drawn, at least two. */
    uint32_t count { 0 };
    uint32_t stride { 1 };
    uint32_t offset { 0 };
    /** How the elements are stored: FLOAT32, FLOAT64 or VEC2_U32. */
    Kakshya::GpuDataFormat format { Kakshya::GpuDataFormat::FLOAT32 };
    std::string name { "trace" };
};

/**
 * @class Trace
 * @brief A line plot whose values are read from device memory as it draws.
 *
 * It occupies a TRIANGLE_LIST slice of a batch like any element, so it orders,
 * hides, relates and removes like the axes and labels around it, and it shares the
 * batch's pipeline and draw. Its vertices are written once and carry only which
 * point and which side of the line they are. Changing the spec writes a 64 byte
 * row, and changing the values changes the plot with no work on the host at all.
 *
 * The source must outlive the trace. Work that writes it must be visible to the
 * draw, which work recorded earlier on the graphics queue is.
 */
class MAYAFLUX_API Trace {
public:
    Trace() = default;

    /**
     * @brief Place a trace on a surface.
     * @param surface   Surface to draw on.
     * @param batch     Batch of the surface the trace takes a triangle list slice of.
     * @param source    Values to draw.
     * @param spec      What to draw. count must be at least two.
     * @param relate_to If non-zero, the element is related to this id.
     * @throws std::invalid_argument When the source has no address, the spec has fewer than
     *         two points, or the batch is null.
     * @throws std::runtime_error When the batch's table of series is full or cannot be made.
     */
    [[nodiscard]] static Trace place(
        Surface& surface,
        const std::shared_ptr<Buffers::FormaBuffer>& batch,
        SeriesSource source,
        TraceSpec spec,
        uint32_t relate_to = 0);

    /**
     * @brief Place a trace in the surface's own shared batch.
     * @throws As the overload taking a batch.
     */
    [[nodiscard]] static Trace place(
        Surface& surface,
        SeriesSource source,
        TraceSpec spec,
        uint32_t relate_to = 0);

    /**
     * @brief Change what is drawn. A new point count rewrites the slice.
     * @throws std::invalid_argument When the spec has fewer than two points. Nothing changes then.
     */
    void update(TraceSpec spec);

    /**
     * @brief Place the background, labels, tick labels and legend declared in @p frame around the trace.
     *
     * @p frame is a SeriesSpec from the Series builder used for what it declares around
     * data: background, bounds, ticks, labels, legend. Its geometry function is not
     * used. Give its bounds and axis ranges the same values as the trace so the ticks
     * agree with what is drawn. Frame elements are related to the trace element, and a
     * trace replaced or removed leaves them in place.
     *
     * @throws std::invalid_argument When the trace is empty or removed.
     */
    void frame(const SeriesSpec& frame);

    /** @brief Draw values from another source. */
    void set_source(SeriesSource source);

    /** @brief Take the trace off the surface and free its row. */
    void remove();

    [[nodiscard]] const TraceSpec& spec() const;

    /** @brief Id of the element in the surface's layer, 0 when empty. */
    [[nodiscard]] uint32_t id() const noexcept;

    [[nodiscard]] explicit operator bool() const noexcept { return m_state != nullptr; }

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Portal::Forma::Plot
