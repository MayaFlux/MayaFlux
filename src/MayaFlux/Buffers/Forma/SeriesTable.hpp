#pragma once

#include "MayaFlux/Buffers/VKBuffer.hpp"

namespace MayaFlux::Buffers {

/**
 * @struct SeriesRow
 * @brief One series or raster a Forma batch draws by reading its values from device memory.
 *
 * The layout is that of SeriesRow in data/shaders/include/series_pull.glsl, 112 bytes.
 * A series reads element i at first + i * stride, counted in elements of the encoding,
 * and maps the value range to the height of bounds, clamping values outside it. Its x
 * is i spread across bounds, or, when x_source is set, the element x_first + i * x_stride
 * of that source mapped through x_min and x_max. The kind says what is drawn at each
 * point: 0 a line, 2 a square, 3 a bar from a baseline level to the value.
 * A raster (kind 1) is count columns by rows rows: the element of column c and row r is
 * at first + c * stride + r * row_stride, and its value is mapped through the range to a
 * colour. What of the table is drawn runs from x_min to x_max across its columns and from
 * look.z to look.w up its rows, as fractions.
 */
struct SeriesRow {
    /** Device address of element zero of the buffer holding the values. */
    uint64_t source { 0 };
    /** Points drawn. */
    uint32_t count { 0 };
    /** Elements between neighbouring points. */
    uint32_t stride { 1 };
    /** Elements before the first point. */
    uint32_t first { 0 };
    /** 0 for float32 elements, 1 for a double stored as two uint32 words, low word first. */
    uint32_t encoding { 0 };
    float range_min { 0.F };
    float range_max { 1.F };
    /** x0, y0, x1, y1 of the plot area in the space of the batch. */
    glm::vec4 bounds { -1.F, -1.F, 1.F, 1.F };
    /**
     * x is half the ribbon width, the half size of a square or the half width of a bar, in units of the
     * vertical axis, y the aspect ratio of the surface, z the level of a bar's baseline from 0 at the
     * bottom of bounds to 1 at the top. A raster reads z and w as the bottom and top of what it draws.
     */
    glm::vec4 look { 0.005F, 1.F, 0.F, 1.F };
    /** Rows of a raster. */
    uint32_t rows { 1 };
    /** Elements between neighbouring rows of a raster. */
    uint32_t row_stride { 0 };
    /** 0 a line, 1 a raster, 2 squares, 3 bars. */
    uint32_t kind { 0 };
    /** 0 maps values linearly, 1 maps their natural logarithm, with the range given in logarithms. */
    uint32_t scale { 0 };
    /** Device address of the x values, 0 to spread the points evenly. */
    uint64_t x_source { 0 };
    uint32_t x_first { 0 };
    uint32_t x_stride { 1 };
    uint32_t x_encoding { 0 };
    /** Values mapped to the left and right of bounds. A raster reads them as the left and right of what it draws. */
    float x_min { 0.F };
    float x_max { 1.F };
};

static_assert(sizeof(SeriesRow) == 112, "SeriesRow layout changed: update series_pull.glsl");

/**
 * @class SeriesTable
 * @brief Device memory holding the SeriesRow of every series a batch draws.
 *
 * A batch owns one, made by FormaBuffer::series_table(), and the batch's vertex
 * shader reads rows from it by address. Rows are written in place, so changing a
 * series is a write of one row and never a vertex upload. Add, set and release
 * are for one thread at a time. The draw may read a row while it is written, and
 * then shows the old or the new row for that frame.
 */
class MAYAFLUX_API SeriesTable {
public:
    /** @brief Rows a table holds. */
    static constexpr uint32_t k_capacity = 256;

    SeriesTable();
    ~SeriesTable();

    SeriesTable(const SeriesTable&) = delete;
    SeriesTable& operator=(const SeriesTable&) = delete;
    SeriesTable(SeriesTable&&) = delete;
    SeriesTable& operator=(SeriesTable&&) = delete;

    /** @brief False when the device memory could not be allocated. */
    [[nodiscard]] bool valid() const noexcept { return m_address != 0; }

    /** @brief Device address of row zero, 0 when not valid. */
    [[nodiscard]] uint64_t address() const noexcept { return m_address; }

    /** @brief Rows in use. */
    [[nodiscard]] uint32_t size() const noexcept { return m_live; }

    /**
     * @brief Take a free row and write @p row to it.
     * @return Its index, or nullopt when the table is full or not valid.
     */
    [[nodiscard]] std::optional<uint32_t> add(const SeriesRow& row);

    /**
     * @brief Overwrite a row in use.
     * @return False when @p index is not a row in use.
     */
    bool set(uint32_t index, const SeriesRow& row);

    /** @brief The row at @p index, or nullopt when it is not in use. */
    [[nodiscard]] std::optional<SeriesRow> get(uint32_t index) const;

    /** @brief Free a row. Releasing a row not in use does nothing. */
    void release(uint32_t index);

private:
    VKBufferResources::GenerationSlot m_slot;
    uint64_t m_address { 0 };
    uint32_t m_live { 0 };
    std::vector<uint8_t> m_used;
    std::vector<uint32_t> m_free;
};

} // namespace MayaFlux::Buffers
