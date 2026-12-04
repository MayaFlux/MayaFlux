#pragma once

#include "MayaFlux/Kakshya/NDData/GpuDataFormat.hpp"

namespace MayaFlux::Buffers {
class VKBuffer;
}

namespace MayaFlux::Portal::Forma::Plot {

/**
 * @struct SeriesSource
 * @brief Values in device memory, how they are laid out, and what keeps them alive.
 *
 * records of width elements each: a series has width 1, a table of windows has one record
 * per window. Element e of record r is the element at
 * offset + r * record_stride + e * element_stride, counted in elements of the format.
 * The views select from that layout and copy nothing. A view that reaches outside it is
 * empty.
 *
 * Where the values came from does not matter to a reader: a host array written by
 * SeriesStorage, an analysis buffer a kernel fills, or any buffer with a device address.
 */
struct SeriesSource {
    /** Device address of element zero. */
    uint64_t address { 0 };
    /** Whatever must stay alive while the address is read. */
    std::shared_ptr<const void> hold;
    /** How the elements are stored: FLOAT32, or FLOAT64 and VEC2_U32 which are the same eight bytes of a double. */
    Kakshya::GpuDataFormat format { Kakshya::GpuDataFormat::FLOAT32 };

    uint32_t records { 0 };
    uint32_t width { 1 };
    uint32_t record_stride { 1 };
    uint32_t element_stride { 1 };
    uint32_t offset { 0 };

    /**
     * @brief A contiguous table in a buffer made with a device address (BufferUsage UNIFORM_BDA or STORAGE_BDA).
     * @return An empty source when @p buffer is null or has no address.
     */
    [[nodiscard]] static MAYAFLUX_API SeriesSource of(
        const std::shared_ptr<Buffers::VKBuffer>& buffer,
        Kakshya::GpuDataFormat format,
        uint32_t records,
        uint32_t width = 1);

    /** @brief True when there is an address and at least one element. */
    [[nodiscard]] explicit operator bool() const noexcept { return address != 0 && records > 0 && width > 0; }

    /** @brief Element @p index of every record: a series of records values. */
    [[nodiscard]] SeriesSource field(uint32_t index) const { return fields(index, 1); }

    /** @brief Elements [first, first + count) of every record. */
    [[nodiscard]] SeriesSource fields(uint32_t first, uint32_t count) const
    {
        if (count == 0 || first >= width || count > width - first) {
            return {};
        }
        SeriesSource out = *this;
        out.offset += first * element_stride;
        out.width = count;
        return out;
    }

    /** @brief Record @p index as a series of width values. */
    [[nodiscard]] SeriesSource record(uint32_t index) const
    {
        if (index >= records) {
            return {};
        }
        SeriesSource out = *this;
        out.offset += index * record_stride;
        out.records = width;
        out.record_stride = element_stride;
        out.width = 1;
        out.element_stride = 1;
        return out;
    }

    /** @brief Records [first, first + count). */
    [[nodiscard]] SeriesSource slice(uint32_t first, uint32_t count) const
    {
        if (count == 0 || first >= records || count > records - first) {
            return {};
        }
        SeriesSource out = *this;
        out.offset += first * record_stride;
        out.records = count;
        return out;
    }

    /**
     * @brief A series read as a table of @p size elements a record. Elements past the last whole record are left out.
     * @return Empty unless this is a series and @p size fits in it at least once.
     */
    [[nodiscard]] SeriesSource grouped(uint32_t size) const
    {
        if (width != 1 || size == 0 || records < size) {
            return {};
        }
        SeriesSource out = *this;
        out.records = records / size;
        out.width = size;
        out.record_stride = record_stride * size;
        out.element_stride = record_stride;
        return out;
    }
};

/**
 * @class SeriesStorage
 * @brief Host written values in memory a draw reads directly.
 *
 * The host side of a series: write() stores values in the encoding chosen, with
 * no vertex built and nothing uploaded per frame, and whatever reads source() sees
 * them exactly as it sees values a kernel wrote.
 */
class MAYAFLUX_API SeriesStorage {
public:
    /**
     * @param elements Capacity in elements.
     * @param format   How elements are stored: FLOAT32, FLOAT64 or VEC2_U32. write() narrows
     *                 to float for FLOAT32.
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

    /** @brief The storage as a series of size() values. It keeps this object alive. */
    [[nodiscard]] SeriesSource source() const;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

namespace detail {

    /** @brief True for the two formats that store a double as eight bytes. */
    [[nodiscard]] inline bool series_is_double(Kakshya::GpuDataFormat format) noexcept
    {
        return format == Kakshya::GpuDataFormat::FLOAT64 || format == Kakshya::GpuDataFormat::VEC2_U32;
    }

    /** @brief True for a format a series can be read in. */
    [[nodiscard]] inline bool series_readable(Kakshya::GpuDataFormat format) noexcept
    {
        return format == Kakshya::GpuDataFormat::FLOAT32 || series_is_double(format);
    }

} // namespace detail

} // namespace MayaFlux::Portal::Forma::Plot
