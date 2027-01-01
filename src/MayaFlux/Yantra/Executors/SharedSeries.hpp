#pragma once

#include "GpuDispatchCore.hpp"

#include "MayaFlux/Kakshya/Semantic/TensorContainer.hpp"
#include "MayaFlux/Portal/Forma/Plot/SeriesSource.hpp"

namespace MayaFlux::Yantra {

/**
 * @brief A shared buffer as a series source of the given shape.
 *
 * The format is the element type the owner declared for the buffer. The source holds the
 * allocation, so a reader never reads freed memory, and nothing is copied or downloaded.
 *
 * @param records Records of the table, which is contiguous.
 * @param width   Elements a record, 1 for a series.
 * @return An empty source when the slot is empty, holds an element type a series
 *         cannot be read in, or is smaller than records * width.
 */
[[nodiscard]] inline Portal::Forma::Plot::SeriesSource shared_series(const SharedSlot& slot, size_t records, size_t width = 1)
{
    const auto info = slot.info();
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

    auto hold = slot.hold();
    const uint64_t address = slot.address();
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
 * @brief The shared buffer of an owner as a series source of the given shape.
 *
 * Any owner with shared_slot: a GpuResourceManager, a GpuDispatchCore, and so the
 * context of any analysis or kernel.
 */
template <typename Owner>
    requires requires(const Owner& owner) { owner.shared_slot(0U, size_t {}); }
[[nodiscard]] Portal::Forma::Plot::SeriesSource shared_series(
    const Owner& owner, uint32_t set, size_t binding, size_t records, size_t width = 1)
{
    return shared_series(owner.shared_slot(set, binding), records, width);
}

/**
 * @class RecordedWork
 * @brief A piece of a recording as the work a held tensor waits for.
 */
class RecordedWork final : public Kakshya::DeviceWork {
public:
    /**
     * @param recorder Where the piece was pushed.
     * @param open_to_others True when what reads the result may record behind the piece without being told to: nobody
     *        outside the library holds the recorder, and only pieces are pushed to it.
     */
    RecordedWork(std::shared_ptr<GpuDispatchRecorder> recorder, std::shared_ptr<GpuDispatchRecorder::Piece> piece, bool open_to_others = false)
        : m_recorder(std::move(recorder))
        , m_piece(std::move(piece))
        , m_open_to_others(open_to_others)
    {
    }

    [[nodiscard]] bool is_complete() override
    {
        return !start() || m_recorder->is_complete(*m_piece);
    }

    [[nodiscard]] bool wait() override { return m_recorder->wait(*m_piece); }

    /** @brief Put it on the queue without waiting for it. False when that failed. */
    [[nodiscard]] bool start() { return m_piece->is_submitted() || m_recorder->start(*m_piece); }

    [[nodiscard]] const std::shared_ptr<GpuDispatchRecorder>& recorder() const noexcept { return m_recorder; }

    /** @brief True when its submission failed, so nothing was written. */
    [[nodiscard]] bool has_failed() const noexcept { return m_piece->has_failed(); }

    /** @brief True when what reads the result may record behind it on recorder(), from any thread. */
    [[nodiscard]] bool is_open_to_others() const noexcept { return m_open_to_others; }

private:
    std::shared_ptr<GpuDispatchRecorder> m_recorder;
    std::shared_ptr<GpuDispatchRecorder::Piece> m_piece;
    bool m_open_to_others;
};

/**
 * @brief A shared buffer as a tensor container of the given shape, held on the device.
 *
 * The element type is the one the owner declared for the buffer, VEC2_U32 being the eight
 * bytes of a double. Nothing is copied: the container reads the buffer when the host asks
 * for values, and holds the allocation.
 *
 * @param slot  The buffer.
 * @param shape Sizes of the axes, contiguous. Empty for one axis of every element after @p first.
 * @param name  Optional tensor name.
 * @param first Elements of the buffer to skip, for a tensor that is one part of it.
 * @return Null when the slot is empty, holds a type with no tensor element, or is smaller
 *         than @p first and the shape.
 */
[[nodiscard]] inline std::shared_ptr<Kakshya::TensorContainer> shared_tensor(
    const SharedSlot& slot, std::vector<uint64_t> shape = {}, std::string name = {}, size_t first = 0)
{
    const auto info = slot.info();
    if (!info) {
        return nullptr;
    }

    Kakshya::TensorDType dtype;
    size_t bytes = 4;
    if (first > info->element_count) {
        return nullptr;
    }
    size_t count = info->element_count - first;
    switch (info->element_type) {
    case GpuBufferBinding::ElementType::FLOAT32:
        dtype = Kakshya::TensorDType::of<float>();
        break;
    case GpuBufferBinding::ElementType::FLOAT64:
        dtype = Kakshya::TensorDType::of<double>();
        bytes = 8;
        break;
    case GpuBufferBinding::ElementType::VEC2_U32:
        dtype = Kakshya::TensorDType::of<double>();
        bytes = 8;
        break;
    case GpuBufferBinding::ElementType::UINT32:
        dtype = Kakshya::TensorDType::of<uint32_t>();
        break;
    case GpuBufferBinding::ElementType::INT32:
        dtype = Kakshya::TensorDType::of<int32_t>();
        break;
    default:
        return nullptr;
    }

    if (shape.empty()) {
        shape.push_back(count);
    }
    auto spec = Kakshya::TensorSpec::contiguous(dtype, std::move(shape), std::move(name));
    const auto wanted = spec.element_count();
    auto read = slot.reader(first * bytes);
    if (!wanted || *wanted > count || !read) {
        return nullptr;
    }

    return Kakshya::TensorContainer::holding(std::move(spec),
        { .address = slot.address() + first * bytes, .keep = slot.hold(), .read = std::move(read) });
}

/**
 * @brief The shared buffer of an owner as a held tensor container, as shared_tensor.
 */
template <typename Owner>
    requires requires(const Owner& owner) { owner.shared_slot(0U, size_t {}); }
[[nodiscard]] std::shared_ptr<Kakshya::TensorContainer> shared_tensor(
    const Owner& owner, uint32_t set, size_t binding, std::vector<uint64_t> shape = {}, std::string name = {}, size_t first = 0)
{
    return shared_tensor(owner.shared_slot(set, binding), std::move(shape), std::move(name), first);
}

/**
 * @brief The descriptors of a spectral record as windows records of values_per_window.
 * @param buffer What SpectralAnalyzer::descriptor_buffer returned after the record.
 * @return Empty before a record.
 */
template <typename Buffer>
[[nodiscard]] Portal::Forma::Plot::SeriesSource spectral_series(const Buffer& buffer)
{
    return shared_series(buffer.slot, buffer.windows, buffer.values_per_window);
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
[[nodiscard]] inline Portal::Forma::Plot::SeriesSource probability_series(const SharedSlot& buffer, size_t count)
{
    return shared_series(buffer, count);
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
 * Yantra::SharedSeries follow(analyzer.probability_buffer());
 * spec.data = *follow.changed(count);
 * auto plot = Plot::DevicePlot::place(surface, spec);
 * // each frame:
 * if (auto data = follow.changed(count)) {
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

    /** @brief Follow a slot already in hand. */
    explicit SharedSeries(SharedSlot slot)
        : m_slot(std::move(slot))
    {
    }

    /**
     * @brief The source when the buffer was replaced or the shape asked for is new.
     * @return Nothing when neither changed, or when shared_series would give an empty source.
     */
    template <typename Owner>
        requires requires(const Owner& owner) { owner.shared_slot(0U, size_t {}); }
    [[nodiscard]] std::optional<Portal::Forma::Plot::SeriesSource> changed(const Owner& owner, size_t records, size_t width = 1)
    {
        return changed_in(owner.shared_slot(m_set, m_binding), records, width);
    }

    /** @brief As above, for a SharedSeries made from a slot. */
    [[nodiscard]] std::optional<Portal::Forma::Plot::SeriesSource> changed(size_t records, size_t width = 1)
    {
        return changed_in(m_slot, records, width);
    }

    /** @brief Forget what was seen, so the next changed() reports the buffer again. */
    void reset() noexcept { m_seen = 0; }

private:
    [[nodiscard]] std::optional<Portal::Forma::Plot::SeriesSource> changed_in(const SharedSlot& slot, size_t records, size_t width)
    {
        const auto info = slot.info();
        if (!info || (info->generation == m_seen && records == m_records && width == m_width)) {
            return std::nullopt;
        }
        auto source = shared_series(slot, records, width);
        if (!source) {
            return std::nullopt;
        }
        m_seen = info->generation;
        m_records = records;
        m_width = width;
        return source;
    }

    SharedSlot m_slot;
    uint32_t m_set { 0 };
    size_t m_binding { 0 };
    uint64_t m_seen { 0 };
    size_t m_records { 0 };
    size_t m_width { 0 };
};

} // namespace MayaFlux::Yantra
