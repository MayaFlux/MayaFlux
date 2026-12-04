#pragma once

#include "Bounds.hpp"

/**
 * @file Partition.hpp
 * @brief Partitions of a box into one box for each of a sequence of extents.
 *
 * A BoxPartition is any pair of functions that says what a sequence of extents
 * measures together and writes the box of each. The ones here are ordinary
 * values with no standing a caller's own does not have.
 */

namespace MayaFlux::Kinesis {

/**
 * @struct Extent
 * @brief What one part of a partition measures, per axis.
 */
struct Extent {
    /** @brief Length in the units of the box. */
    glm::vec2 length { 0.F };

    /** @brief Weight in dividing whatever length is left over. */
    glm::vec2 weight { 0.F };
};

/**
 * @struct BoxPartition
 * @brief How a box is divided into parts.
 */
struct BoxPartition {
    /** @brief What the parts measure together. */
    std::function<Extent(std::span<const Extent>)> measure;

    /** @brief Write one box for each extent. boxes is as long as parts. */
    std::function<void(const AABB2D& box, std::span<const Extent> parts, std::span<AABB2D> boxes)> divide;
};

/**
 * @brief Parts end to end along one axis.
 *
 * Along the axis each part gets its length and a part of what is left by
 * weight. Across it a part spans the box unless it has a length and no weight.
 * Parts keep their lengths when the box is too small and run past its end.
 *
 * @param axis 0 for x, otherwise y.
 * @param gap Length left between neighbours.
 * @param descending Start from the maximum of the axis and go towards the
 *        minimum. A part narrower than the box sits at the minimum of x, or at
 *        the maximum of y.
 */
[[nodiscard]] inline BoxPartition axis_partition(int axis, float gap = 0.F, bool descending = false)
{
    const int along = axis == 0 ? 0 : 1;
    const int across = 1 - along;
    return {
        .measure = [along, across, gap](std::span<const Extent> parts) {
            Extent total;
            for (const Extent& part : parts) {
                total.length[along] += part.length[along];
                total.weight[along] += part.weight[along];
                total.length[across] = std::max(total.length[across], part.length[across]);
                total.weight[across] = std::max(total.weight[across], part.weight[across]);
            }
            if (!parts.empty()) {
                total.length[along] += gap * static_cast<float>(parts.size() - 1);
            }
            return total; },
        .divide = [along, across, gap, descending](const AABB2D& box, std::span<const Extent> parts, std::span<AABB2D> boxes) {
            float fixed = 0.F;
            float weights = 0.F;
            for (const Extent& part : parts) {
                fixed += part.length[along];
                weights += part.weight[along];
            }
            if (!parts.empty()) {
                fixed += gap * static_cast<float>(parts.size() - 1);
            }
            const float left = std::max(0.F, box.max[along] - box.min[along] - fixed);
            const float room = box.max[across] - box.min[across];

            float at = descending ? box.max[along] : box.min[along];
            for (size_t i = 0; i < parts.size() && i < boxes.size(); ++i) {
                const Extent& part = parts[i];
                const float length = part.length[along] + (weights > 0.F ? left * part.weight[along] / weights : 0.F);
                const float breadth = part.length[across] > 0.F && part.weight[across] <= 0.F ? part.length[across] : room;

                AABB2D& out = boxes[i];
                out.min[along] = descending ? at - length : at;
                out.max[along] = out.min[along] + length;
                out.min[across] = across == 1 ? box.max.y - breadth : box.min.x;
                out.max[across] = out.min[across] + breadth;
                at += descending ? -(length + gap) : length + gap;
            } },
    };
}

/**
 * @brief Parts in cells of equal width, row major from the minimum x and maximum y.
 *
 * A row is as tall as the greatest height in it. Rows with none divide the
 * remaining height equally.
 *
 * @param columns Cells in a row, at least 1.
 */
[[nodiscard]] inline BoxPartition grid_partition(uint32_t columns, float gap = 0.F)
{
    const size_t across = std::max<uint32_t>(columns, 1);
    const auto heights = [across](std::span<const Extent> parts) {
        std::vector<float> out((parts.size() + across - 1) / across, 0.F);
        for (size_t i = 0; i < parts.size(); ++i) {
            out[i / across] = std::max(out[i / across], parts[i].length.y);
        }
        return out;
    };
    return {
        .measure = [across, gap, heights](std::span<const Extent> parts) {
            Extent total;
            for (const Extent& part : parts) {
                total.length.x = std::max(total.length.x, part.length.x);
            }
            total.length.x = total.length.x * static_cast<float>(across) + gap * static_cast<float>(across - 1);
            const auto rows = heights(parts);
            for (const float height : rows) {
                total.length.y += height;
            }
            if (!rows.empty()) {
                total.length.y += gap * static_cast<float>(rows.size() - 1);
            }
            return total; },
        .divide = [across, gap, heights](const AABB2D& box, std::span<const Extent> parts, std::span<AABB2D> boxes) {
            const auto rows = heights(parts);
            if (rows.empty()) {
                return;
            }
            float fixed = gap * static_cast<float>(rows.size() - 1);
            size_t open = 0;
            for (const float height : rows) {
                fixed += height;
                open += height <= 0.F ? 1 : 0;
            }
            const float each = open > 0 ? std::max(0.F, box.height() - fixed) / static_cast<float>(open) : 0.F;
            const float width = (box.width() - gap * static_cast<float>(across - 1)) / static_cast<float>(across);

            float top = box.max.y;
            for (size_t row = 0; row < rows.size(); ++row) {
                const float height = rows[row] > 0.F ? rows[row] : each;
                for (size_t cell = 0; cell < across; ++cell) {
                    const size_t i = row * across + cell;
                    if (i >= parts.size() || i >= boxes.size()) {
                        break;
                    }
                    const float x = box.min.x + static_cast<float>(cell) * (width + gap);
                    boxes[i] = { .min = { x, top - height }, .max = { x + width, top } };
                }
                top -= height + gap;
            } },
    };
}

/**
 * @brief Parts of their own lengths, centred at equal angles on an ellipse inside the box.
 *
 * @param reach Fraction of the half extents the centres sit at.
 * @param start Angle of the first part in radians from +X, the rest following counterclockwise.
 */
[[nodiscard]] inline BoxPartition elliptic_partition(float reach = 0.75F, float start = 0.F)
{
    return {
        .measure = [](std::span<const Extent>) { return Extent { .weight = glm::vec2(1.F) }; },
        .divide = [reach, start](const AABB2D& box, std::span<const Extent> parts, std::span<AABB2D> boxes) {
            const glm::vec2 centre = box.center();
            const glm::vec2 radius = glm::vec2(box.width(), box.height()) * 0.5F * reach;
            for (size_t i = 0; i < parts.size() && i < boxes.size(); ++i) {
                const float angle = start + glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(parts.size());
                const glm::vec2 at = centre + radius * glm::vec2(std::cos(angle), std::sin(angle));
                boxes[i] = AABB2D::from_ndc(at, parts[i].length * 0.5F);
            } },
    };
}

/** @brief Every part is the whole box. */
[[nodiscard]] inline BoxPartition coincident_partition()
{
    return {
        .measure = [](std::span<const Extent> parts) {
            Extent total;
            for (const Extent& part : parts) {
                total.length = glm::max(total.length, part.length);
                total.weight = glm::max(total.weight, part.weight);
            }
            return total; },
        .divide = [](const AABB2D& box, std::span<const Extent>, std::span<AABB2D> boxes) { std::ranges::fill(boxes, box); },
    };
}

/** @brief Another partition of the box shrunk by a margin on all four sides. */
[[nodiscard]] inline BoxPartition shrunk_partition(const BoxPartition& inner, glm::vec2 margin)
{
    return {
        .measure = [measure = inner.measure, margin](std::span<const Extent> parts) {
            Extent total = measure ? measure(parts) : Extent {};
            total.length += margin * 2.0F;
            return total; },
        .divide = [divide = inner.divide, margin](const AABB2D& box, std::span<const Extent> parts, std::span<AABB2D> boxes) {
            if (divide) {
                divide({ .min = box.min + margin, .max = glm::max(box.min + margin, box.max - margin) }, parts, boxes);
            } },
    };
}

} // namespace MayaFlux::Kinesis
