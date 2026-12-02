#pragma once

#include "GpuDispatchCore.hpp"

#include "MayaFlux/Portal/Forma/Plot/SeriesSource.hpp"

namespace MayaFlux::Yantra {

/**
 * @brief The shared buffer of an owner as a series source of the given shape.
 *
 * Any owner with shared_buffer_info, shared_buffer_address and shared_hold: a
 * GpuResourceManager, a GpuDispatchCore, and so the context of any analysis or kernel.
 * The format is the element type the owner declared for the buffer. The source holds the
 * allocation, so a reader never reads freed memory, and nothing is copied or downloaded.
 *
 * @param records Records of the table, which is contiguous.
 * @param width   Elements a record, 1 for a series.
 * @return An empty source when the buffer does not exist, holds an element type a series
 *         cannot be read in, or is smaller than records * width.
 */
template <typename Owner>
[[nodiscard]] Portal::Forma::Plot::SeriesSource shared_series(
    const Owner& owner, uint32_t set, size_t binding, size_t records, size_t width = 1)
{
    const auto info = owner.shared_buffer_info(set, binding);
    if (!info || records == 0 || width == 0 || records > info->element_count / width) {
        return {};
    }

    Kakshya::GpuDataFormat format {};
    switch (info->element_type) {
    case GpuBufferBinding::ElementType::FLOAT32:
        format = Kakshya::GpuDataFormat::FLOAT32;
        break;
    case GpuBufferBinding::ElementType::FLOAT64:
        format = Kakshya::GpuDataFormat::FLOAT64;
        break;
    case GpuBufferBinding::ElementType::VEC2_U32:
        format = Kakshya::GpuDataFormat::VEC2_U32;
        break;
    default:
        return {};
    }

    auto hold = owner.shared_hold(set, binding);
    const uint64_t address = owner.shared_buffer_address(set, binding);
    if (!hold || address == 0) {
        return {};
    }
    return Portal::Forma::Plot::SeriesSource {
        .address = address,
        .hold = std::move(hold),
        .format = format,
        .records = static_cast<uint32_t>(records),
        .width = static_cast<uint32_t>(width),
        .record_stride = static_cast<uint32_t>(width),
    };
}

/**
 * @brief The descriptors of a spectral record as windows records of values_per_window.
 * @param buffer What SpectralAnalyzer::descriptor_buffer returned after the record.
 * @return Empty before a record.
 */
template <typename Buffer>
[[nodiscard]] Portal::Forma::Plot::SeriesSource spectral_series(const Buffer& buffer)
{
    return buffer.context
        ? shared_series(*buffer.context, buffer.set, buffer.binding, buffer.windows, buffer.values_per_window)
        : Portal::Forma::Plot::SeriesSource {};
}

/**
 * @brief The band powers of a spectral record alone: windows records, one element a band.
 *
 * Leaves out the total power and the first moment that start each window.
 */
template <typename Buffer>
[[nodiscard]] Portal::Forma::Plot::SeriesSource spectral_bands(const Buffer& buffer)
{
    return buffer.values_per_window > 2
        ? spectral_series(buffer).fields(2, static_cast<uint32_t>(buffer.values_per_window - 2))
        : Portal::Forma::Plot::SeriesSource {};
}

/**
 * @brief The first @p count probabilities of a classifier as a series.
 * @param buffer What SileroVadModel::probability_buffer returned.
 * @param count  The model's resident_count, or the number process returned.
 * @return Empty when count is zero or more than the buffer holds.
 */
template <typename Buffer>
[[nodiscard]] Portal::Forma::Plot::SeriesSource probability_series(const Buffer& buffer, size_t count)
{
    return buffer.context
        ? shared_series(*buffer.context, buffer.set, buffer.binding, count)
        : Portal::Forma::Plot::SeriesSource {};
}

/**
 * @class SharedSeries
 * @brief Follows a shared device buffer that its owner replaces or refills with a new shape.
 *
 * shared_series, or spectral_bands and probability_series for the analyses that have one,
 * is enough for a result drawn once. Follow it when it is drawn again and again.
 *
 * What was recorded into the buffer must have been submitted before the frame that draws
 * it reads, and finished on the queue the draw runs on or waited for.
 *
 * @code
 * Yantra::SharedSeries follow(buffer.set, buffer.binding);
 * spec.data = *follow.changed(*buffer.context, count);
 * auto plot = Plot::DevicePlot::place(surface, spec);
 * // each frame:
 * if (auto data = follow.changed(*buffer.context, count)) {
 *     spec.data = std::move(*data);
 *     plot.state()->write(spec);
 * }
 * @endcode
 */
class SharedSeries {
public:
    SharedSeries(uint32_t set, size_t binding)
        : m_set(set)
        , m_binding(binding)
    {
    }

    /**
     * @brief The source when the buffer was replaced or the shape asked for is new.
     * @return Nothing when neither changed, or when shared_series would give an empty source.
     */
    template <typename Owner>
    [[nodiscard]] std::optional<Portal::Forma::Plot::SeriesSource> changed(const Owner& owner, size_t records, size_t width = 1)
    {
        const auto info = owner.shared_buffer_info(m_set, m_binding);
        if (!info || (info->generation == m_seen && records == m_records && width == m_width)) {
            return std::nullopt;
        }
        auto source = shared_series(owner, m_set, m_binding, records, width);
        if (!source) {
            return std::nullopt;
        }
        m_seen = info->generation;
        m_records = records;
        m_width = width;
        return source;
    }

    /** @brief Forget what was seen, so the next changed() reports the buffer again. */
    void reset() noexcept { m_seen = 0; }

private:
    uint32_t m_set;
    size_t m_binding;
    uint64_t m_seen { 0 };
    size_t m_records { 0 };
    size_t m_width { 0 };
};

} // namespace MayaFlux::Yantra
