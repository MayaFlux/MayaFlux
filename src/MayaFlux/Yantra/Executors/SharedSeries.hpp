#pragma once

#include "GpuResourceManager.hpp"

#include "MayaFlux/Portal/Forma/Plot/SeriesSource.hpp"

namespace MayaFlux::Yantra {

/**
 * @class SharedSeries
 * @brief Follows a shared device buffer so a Forma plot can draw it where it is.
 *
 * Any owner with shared_buffer_info, shared_buffer_address and shared_hold can
 * be followed: a GpuResourceManager, a GpuDispatchCore, and so the context of any
 * analysis or kernel, such as the probabilities of SileroVadModel or any other values a producer leaves on the device. The plot reads the
 * buffer by address as it draws, so the values are never copied or downloaded.
 * The source holds the allocation, so a draw never reads freed memory.
 *
 * The owner replaces its buffer when it grows. changed() reports that, and
 * hands back the source to repoint the plot to.
 *
 * The analysis must have been submitted before the frame that draws it reads,
 * and finished on the queue the draw runs on or waited for.
 *
 * @code
 * Yantra::SharedSeries follow(buffer.set, buffer.binding);
 * spec.format = *follow.format(*buffer.context);
 * auto plot = Plot::DevicePlot::place(surface, *follow.changed(*buffer.context), spec);
 * // each frame:
 * if (auto source = follow.changed(*buffer.context)) {
 *     plot.set_source(std::move(*source));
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
     * @brief The source for the buffer when it is new to this follower or was replaced.
     * @return Nothing when the buffer is unchanged, or does not exist.
     */
    template <typename Owner>
    [[nodiscard]] std::optional<Portal::Forma::Plot::SeriesSource> changed(const Owner& owner)
    {
        const auto info = owner.shared_buffer_info(m_set, m_binding);
        if (!info || info->generation == m_seen) {
            return std::nullopt;
        }
        auto hold = owner.shared_hold(m_set, m_binding);
        const uint64_t address = owner.shared_buffer_address(m_set, m_binding);
        if (!hold || address == 0) {
            return std::nullopt;
        }
        m_seen = info->generation;
        return Portal::Forma::Plot::SeriesSource { .address = address, .hold = std::move(hold) };
    }

    /**
     * @brief The drawable format the owner declared for the buffer.
     *
     * The element type the owner gave ensure_shared_buffer, as the format of a
     * DevicePlotSpec, so a plot reads the buffer the way it was written.
     *
     * @return Nothing when the buffer does not exist or holds something a plot cannot draw.
     */
    template <typename Owner>
    [[nodiscard]] std::optional<Kakshya::GpuDataFormat> format(const Owner& owner) const
    {
        const auto info = owner.shared_buffer_info(m_set, m_binding);
        if (!info) {
            return std::nullopt;
        }
        switch (info->element_type) {
        case GpuBufferBinding::ElementType::FLOAT32:
            return Kakshya::GpuDataFormat::FLOAT32;
        case GpuBufferBinding::ElementType::FLOAT64:
            return Kakshya::GpuDataFormat::FLOAT64;
        case GpuBufferBinding::ElementType::VEC2_U32:
            return Kakshya::GpuDataFormat::VEC2_U32;
        default:
            return std::nullopt;
        }
    }

    /** @brief Forget the buffer seen, so the next changed() reports it again. */
    void reset() noexcept { m_seen = 0; }

private:
    uint32_t m_set;
    size_t m_binding;
    uint64_t m_seen { 0 };
};

} // namespace MayaFlux::Yantra
