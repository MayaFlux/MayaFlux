#pragma once

#include "InferenceExecutionContext.hpp"
#include "TextureExecutionContext.hpp"

#include "MayaFlux/Yantra/Data/PixelLayout.hpp"

/**
 * @file PixelExchange.hpp
 * @brief Pictures as tensors and tensors as pictures, without leaving the device.
 */

namespace MayaFlux::Yantra {

/** @brief Push constants of pixels_to_planes.comp. */
struct PixelPlanesPC {
    enum Flags : uint32_t {
        AVERAGED = 1, ///< Average over what an output pixel covers, in place of one read between four pixels
        CUBIC = 2, ///< The averaging filter is a cubic
        ENCODED = 4, ///< The sampler decodes sRGB, so encode it again
        GREY = 8, ///< One plane of luminance
        BLACK_OUTSIDE = 16, ///< Outside the picture is black, and not its nearest pixel
        WHOLE = 32 ///< One read by the sampler for each output pixel, the whole picture over the whole plane
    };

    glm::vec2 origin {};
    glm::vec2 pitch { 1.0F };
    glm::vec3 mean {};
    uint32_t width {};
    glm::vec3 inverse_deviation { 1.0F };
    uint32_t height {};
    uint32_t offset {};
    uint32_t flags {};
};

/** @brief One over the deviation of PixelLayout's defaults, each rounded once. */
inline constexpr glm::vec3 imagenet_inverse_deviation { static_cast<float>(1.0 / 0.229), static_cast<float>(1.0 / 0.224), static_cast<float>(1.0 / 0.225) };

/** @brief Binding of pixels_to_planes.comp that the planes are written to. */
inline constexpr uint32_t pixel_planes_binding = 2;

/** @brief A context for pixels_to_planes.comp, whose recording shares resources with graphics. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<TextureExecutionContext> make_pixel_planes_context();

/**
 * @brief Record the reading of one picture into the planes buffer of such a context.
 *
 * The buffer has to be large enough already, see GpuResourceManager::ensure_shared_buffer.
 */
MAYAFLUX_API void record_pixel_planes(TextureExecutionContext& context, const std::shared_ptr<Core::VKImage>& image, const PixelPlanesPC& planes);

/**
 * @class PixelExchange
 * @brief Gives a model the picture it sees, and the picture it makes.
 *
 * tensor() reads an image on the graphics queue, where images are, and hands the values to the compute queue.
 * A model that takes the tensor joins that recording and runs there, so a program goes on drawing while it does.
 * Nothing passes through the host.
 *
 * InferenceOperation does this by itself for a container that holds a picture. Use it directly for a model that is run
 * with an InferenceExecutionContext:
 * @code
 * PixelExchange pixels;
 * context.set(input, { 1, 3, 518, 518 }, pixels.tensor(image, { .width = 518, .height = 518 }));
 * context.record();
 * context.submit();
 *
 * if (context.take()) {
 *     const auto depth = pixels.picture(context, output);
 * }
 * @endcode
 *
 * For one thread at a time.
 */
class MAYAFLUX_API PixelExchange {
public:
    using Tensor = std::shared_ptr<Kakshya::TensorContainer>;

    PixelExchange();
    ~PixelExchange();
    PixelExchange(const PixelExchange&) = delete;
    PixelExchange& operator=(const PixelExchange&) = delete;
    PixelExchange(PixelExchange&&) = delete;
    PixelExchange& operator=(PixelExchange&&) = delete;

    /**
     * @brief The pixels of an image as a tensor [1, channels, height, width] on the device.
     *
     * The image is read as it is when this is called. The tensor is its own: later calls do not write over it
     * as long as it, or a run that was given it, is there.
     *
     * @param image An image a shader may sample.
     * @param layout Size, fit and scale of the values.
     * @param channels 3, or 1 for grey.
     * @throws std::invalid_argument For no image, another number of channels, or a layout pixel_cells refuses.
     */
    [[nodiscard]] Tensor tensor(const std::shared_ptr<Core::VKImage>& image, const PixelLayout& layout, uint32_t channels = 3);

    /**
     * @brief What a model gave, as a picture a shader may sample.
     *
     * A value of [planes, height, width], of one to four planes and with any axes ahead of those 1. One plane is R32F, and more are RGBA32F. The values are as the model gives them.
     *
     * Waits for the run where it has not completed. Ask the context's take() first, as drawing would wait too.
     *
     * @return A container that holds the image. The next call for a value of the same size draws into the same one.
     * @throws std::invalid_argument When the value has another shape or was not recorded.
     */
    [[nodiscard]] std::shared_ptr<Kakshya::TextureContainer> picture(InferenceExecutionContext& context, InferenceGraph::Value value);

private:
    struct Planes;
    struct Drawn;

    [[nodiscard]] Planes& free_planes();

    std::shared_ptr<GpuDispatchRecorder> m_graphics;
    std::shared_ptr<GpuDispatchRecorder> m_compute;
    std::vector<std::unique_ptr<Planes>> m_planes;
    std::unique_ptr<Drawn> m_drawn;
};

} // namespace MayaFlux::Yantra
