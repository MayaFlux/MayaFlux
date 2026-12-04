#pragma once

#include "PlotNavigation.hpp"

namespace MayaFlux::Portal::Forma::Plot {

/**
 * @struct DetailRequest
 * @brief What a navigated plot asks its data's supplier to provide again.
 */
struct DetailRequest {
    /** The columns of the whole plot's data now shown. Fractional. */
    Kinesis::AABB1D across;
    /** The rows now shown. */
    Kinesis::AABB1D up;
    /** Pixels the plot area covers, across and up. */
    glm::uvec2 pixels;
};

/**
 * @struct DetailPatch
 * @brief A supplier's answer: a table, and which part of the whole it covers.
 */
struct DetailPatch {
    /** A table as a raster takes it. An empty source answers that there is nothing. */
    SeriesSource data;
    /** Columns of the whole plot's data that the table spans. */
    Kinesis::AABB1D across;
    /** Rows of the whole plot's data that the table spans. */
    Kinesis::AABB1D up;
    /** Values mapped to the first and last colour, the whole plot's range when absent. */
    std::optional<AxisRange> range;
};

/**
 * @brief Whoever can provide a stretch of a plot's data again, however it sees fit.
 *
 * Call @p deliver once, at once or later, from the graphics thread. The plot
 * knows nothing about what happens in between.
 */
using DetailSupplier = std::function<void(const DetailRequest&, const std::function<void(DetailPatch)>& deliver)>;

/**
 * @class Detail
 * @brief A finer patch over part of a navigated raster, provided on request.
 *
 * Nothing is asked for until request() is called, so zooming and panning cost
 * no work beyond drawing. The patch is drawn over the part of the plot it
 * covers and follows the view, with the plot's own cells around it. A new patch
 * replaces the one before. Detaching the navigator removes it.
 *
 * Keep the handle: when the last copy goes, a delivery is ignored and the patch
 * stops following the view.
 *
 * @code
 * auto navigator = Plot::navigate(surface, raster);
 * auto detail = Plot::Detail::attach(surface, raster, navigator,
 *     [](const Plot::DetailRequest& wanted, const auto& deliver) {
 *         deliver({ .data = finer(wanted), .across = wanted.across, .up = wanted.up });
 *     });
 * on_key_pressed(window, IO::Keys::F, [detail]() mutable { detail.request(); });
 * @endcode
 */
class MAYAFLUX_API Detail {
public:
    Detail() = default;

    /**
     * @brief Offer finer data for a raster being navigated.
     * @param surface   Surface the plot is on.
     * @param whole     The raster @p navigator was made for by Plot::navigate.
     * @param navigator Its navigator.
     * @param supplier  Asked by request().
     * @throws std::invalid_argument When the plot is empty or not a raster, the navigator
     *         is not attached or the supplier is empty.
     */
    [[nodiscard]] static Detail attach(Surface& surface, DevicePlot whole, Navigator navigator, DetailSupplier supplier);

    /**
     * @brief Ask the supplier for what is shown now.
     * @return False, asking nothing, while an earlier request is unanswered or after the navigator detached.
     */
    bool request();

    /** @brief True from a request until its delivery. */
    [[nodiscard]] bool pending() const noexcept;

    /** @brief Remove the patch and ignore any delivery still to come. */
    void clear();

    /** @brief The plot drawing the patch, empty before the first delivery and after clear(). */
    [[nodiscard]] DevicePlot patch() const;

    /** @brief True once attached. */
    [[nodiscard]] explicit operator bool() const noexcept { return m_state != nullptr; }

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Portal::Forma::Plot
