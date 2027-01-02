#pragma once

#include "MayaFlux/Kinesis/Spatial/Lattice.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"

/**
 * @file PixelLayout.hpp
 * @brief How the pixels of a picture lie in a tensor.
 */

namespace MayaFlux::Yantra {

/**
 * @struct PixelLayout
 * @brief What a model expects of a picture: its size, how another shape is fitted into that, and the scale of its values.
 *
 * The tensor is [1, channels, height, width] of float32. Its values are those an image file holds, from 0 to 1,
 * less the mean and over the deviation. The page of a model says which numbers it was trained with, and with others
 * it answers worse without an error.
 */
struct PixelLayout {
    /** Size in pixels. 0 takes the model's own where that is fixed, and otherwise follows the picture, or the other side and the picture's shape. */
    uint32_t width { 0 };
    uint32_t height { 0 };
    /** A side that is not given is a multiple of this, such as the 14 pixels of a patch. */
    uint32_t multiple { 1 };
    /** How a picture of another shape goes in. What CONTAIN and CENTER leave uncovered is black. TILE is refused. */
    Portal::Graphics::FitMode fit { Portal::Graphics::FitMode::STRETCH };
    /** Read between pixels by a cubic and not a straight line. Either averages over what an output pixel covers. */
    bool cubic { false };
    /** Mean and deviation of red, green and blue. A model of one channel takes the first of each, over grey. These are ImageNet's. */
    glm::vec3 mean { 0.485F, 0.456F, 0.406F };
    glm::vec3 deviation { 0.229F, 0.224F, 0.225F };

    bool operator==(const PixelLayout&) const = default;
};

MF_DESCRIBE(PixelLayout)

/**
 * @brief Which part of a picture each element of a plane stands for.
 *
 * One cell for each element, over the picture in pixels: the plane reads at cell_center() and covers cell_size().
 * Cells past the picture are the margins of a fit that leaves some. The fit is SamplerForge::plan_fit's.
 *
 * @param layout The layout. Sides of 0 are worked out.
 * @param width Width of the picture.
 * @param height Height of it.
 * @throws std::invalid_argument For a picture or a deviation of nothing, a multiple of 0, or tiles.
 */
[[nodiscard]] MAYAFLUX_API Kinesis::Lattice2D pixel_cells(const PixelLayout& layout, uint32_t width, uint32_t height);

} // namespace MayaFlux::Yantra
#include "PixelLayout.describe.hpp"
