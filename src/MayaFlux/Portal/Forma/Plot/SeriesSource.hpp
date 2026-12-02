#pragma once

#include "MayaFlux/Kakshya/NDData/GpuDataFormat.hpp"

namespace MayaFlux::Buffers {
class VKBuffer;
}

namespace MayaFlux::Portal::Forma::Plot {

/**
 * @struct SeriesSource
 * @brief Values a DevicePlot reads from device memory, and what keeps that memory alive.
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
 * no vertex built and nothing uploaded per frame, and a DevicePlot over source() draws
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

namespace detail {

    /** @brief True for the two formats that store a double as eight bytes. */
    [[nodiscard]] bool series_is_double(Kakshya::GpuDataFormat format) noexcept;

    /**
     * @brief Refuse a format a series cannot be read in.
     * @throws std::invalid_argument When @p format is not FLOAT32, FLOAT64 or VEC2_U32.
     */
    void require_series_format(Kakshya::GpuDataFormat format, const char* who);

} // namespace detail

} // namespace MayaFlux::Portal::Forma::Plot
