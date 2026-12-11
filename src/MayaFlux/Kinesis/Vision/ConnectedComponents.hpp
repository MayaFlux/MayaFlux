#pragma once

#include "Features.hpp"

/**
 * @file ConnectedComponents.hpp
 * @brief Connected component labelling on normalised float masks.
 *
 * Pure functions.
 *
 * ## Conventions
 * - Input masks are single-channel float where >= 0.5f is foreground
 * - Label 0 is background; component labels start at 1
 * - Box coordinates are normalised to [0, 1]
 * - 8-connectivity is used throughout
 */

namespace MayaFlux::Kinesis::Vision {

/**
 * @brief Result of connected component labelling.
 */
struct ComponentResult {
    std::vector<uint32_t> label_map; ///< Per-pixel labels; CPU executor output is empty unless export_labels is set.
    std::vector<AABB2D> boxes; ///< One rectangle per component in normalised image coordinates, component i being label i + 1.
    uint32_t count; ///< Number of components found.
    bool truncated { false };
};

/**
 * @brief Label connected foreground components in a binary mask.
 *
 * Uses a two-pass union-find algorithm. First pass assigns provisional
 * labels and records equivalences. Second pass resolves equivalences and
 * relabels to a compact 1..count range.
 *
 * One rectangle per component is computed during the second pass.
 * Coordinates are normalised by w and h to [0, 1].
 *
 * @param mask Single-channel float span, size must be w * h.
 * @param w    Image width in pixels.
 * @param h    Image height in pixels.
 * @return     ComponentResult with label_map, boxes, and count.
 */
[[nodiscard]] MAYAFLUX_API ComponentResult connected_components(
    std::span<const float> mask, uint32_t w, uint32_t h);

} // namespace MayaFlux::Kinesis::Vision
