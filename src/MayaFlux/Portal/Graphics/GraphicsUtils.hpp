#pragma once

#include "ShaderFile.hpp"

#include "MayaFlux/Kakshya/NDData/ImageData.hpp"
#include "MayaFlux/Kinesis/Viewport/Scissor.hpp"

namespace MayaFlux::Core {
class Window;
class VKImage;
}

namespace MayaFlux::Portal::Graphics {

//============================================================================
// Primitive Topology
//============================================================================

/**
 * @enum PrimitiveTopology
 * @brief Vertex assembly primitive topology
 *
 * Used to configure how vertices are assembled into primitives
 * before rasterization.
 */
enum class PrimitiveTopology : uint8_t {
    POINT_LIST,
    LINE_LIST,
    LINE_STRIP,
    TRIANGLE_LIST,
    TRIANGLE_STRIP,
    TRIANGLE_FAN
};

/**
 * @brief Whether two adjacent spans of this topology can be concatenated
 *        without altering the primitives they assemble.
 *
 * List topologies assemble each primitive from its own fixed-size group of
 * consecutive vertices, so appending one span to another adds primitives and
 * leaves existing ones untouched. Strip and fan topologies assemble each
 * primitive from vertices shared with its predecessor, so concatenation
 * fabricates an extra primitive spanning the join.
 */
[[nodiscard]] constexpr bool is_concatenable_topology(PrimitiveTopology topology) noexcept
{
    return topology == PrimitiveTopology::POINT_LIST
        || topology == PrimitiveTopology::LINE_LIST
        || topology == PrimitiveTopology::TRIANGLE_LIST;
}

//============================================================================
// Rasterization
//============================================================================

/**
 * @enum PolygonMode
 * @brief Rasterization polygon mode
 */
enum class PolygonMode : uint8_t {
    FILL,
    LINE,
    POINT
};

/**
 * @enum CullMode
 * @brief Face culling mode
 */
enum class CullMode : uint8_t {
    NONE,
    FRONT,
    BACK,
    FRONT_AND_BACK
};

//============================================================================
// Depth/Stencil
//============================================================================

/**
 * @enum CompareOp
 * @brief Depth/stencil comparison operation
 */
enum class CompareOp : uint8_t {
    NEVER,
    LESS,
    EQUAL,
    LESS_OR_EQUAL,
    GREATER,
    NOT_EQUAL,
    GREATER_OR_EQUAL,
    ALWAYS
};

//============================================================================
// Blending
//============================================================================

/**
 * @enum BlendFactor
 * @brief Blending factor
 */
enum class BlendFactor : uint8_t {
    ZERO,
    ONE,
    SRC_COLOR,
    ONE_MINUS_SRC_COLOR,
    DST_COLOR,
    ONE_MINUS_DST_COLOR,
    SRC_ALPHA,
    ONE_MINUS_SRC_ALPHA,
    DST_ALPHA,
    ONE_MINUS_DST_ALPHA
};

/**
 * @enum BlendOp
 * @brief Blending operation
 */
enum class BlendOp : uint8_t {
    ADD,
    SUBTRACT,
    REVERSE_SUBTRACT,
    MIN,
    MAX
};

//============================================================================
// GPU Buffer Bindings
//============================================================================

/**
 * @enum BufferUsageHint
 * @brief Semantic usage hint for buffer allocation and memory properties
 *
 * This enum describes the intended usage pattern of a buffer, which informs
 * the graphics backend how to allocate memory and set Vulkan usage flags.
 * It is not a direct mapping to Vulkan flags, but rather a higher-level
 * abstraction for common use cases.
 */
enum class BufferUsageHint : uint8_t {
    STAGING, ///< Host-visible staging buffer (CPU-writable, eTransferSrc|Dst)
    DEVICE, ///< Device-local GPU-only buffer
    COMPUTE, ///< Storage buffer for compute shaders (device-local)
    VERTEX, ///< Vertex buffer
    INDEX, ///< Index buffer
    UNIFORM, ///< Uniform buffer (host-visible)
    UNIFORM_BDA, ///< Uniform buffer with device address query support
    STORAGE_BDA, ///< Storage buffer with device address query support
    INDIRECT, ///< Indirect draw/dispatch buffer (device-local)
    HOST_STORAGE, ///< Host-visible storage buffer (eStorageBuffer + eHostVisible|eHostCoherent)
    COMPUTE_STORAGE, ///< Bare eStorageBuffer, no transfer flags. GpuResourceManager's host-visible/host-coherent compute buffers.
};

/**
 * @struct GpuBufferBinding
 * @brief Declares a single storage buffer or image binding a compute shader expects.
 *
 * Vulkan-agnostic description consumed by ComputePress/ShaderFoundry to
 * derive descriptor types, barrier targets, and staging behavior. Carries
 * no vk:: types itself; translation to vk::DescriptorType happens at the
 * point of use.
 */
struct GpuBufferBinding {
    uint32_t set { 0 }; ///< Descriptor set index.
    uint32_t binding { 0 }; ///< Binding index within the set.
    bool skip_auto_readback { false }; ///< Skip automatic CPU readback after dispatch for this binding.

    /**
     * @enum Direction
     * @brief Data flow direction for this binding.
     *
     * Controls host staging and automatic readback. ComputePress records a
     * memory barrier after every stage regardless of binding direction.
     */
    enum class Direction : uint8_t {
        INPUT,
        OUTPUT,
        INPUT_OUTPUT
    } direction { Direction::INPUT };

    /**
     * @enum ElementType
     * @brief Element type the shader expects in this binding.
     *
     * FLOAT32: cast double channels to float (default).
     * UINT32: reinterpret variant bytes as uint32_t.
     * INT32: reinterpret variant bytes as int32_t.
     * VEC2_U32: two uint32_t words per element, low word then high word
     * (a uvec2). Accepts only native VEC2_U32 input or binding data.
     * FLOAT64: one IEEE 754 double per element (eight bytes). Accepts only
     * native FLOAT64 input or binding data.
     * PASSTHROUGH: upload raw variant bytes with no cast. INPUT and
     * INPUT_OUTPUT callers must pre-stage.
     * IMAGE_STORAGE: writeonly/readonly image2D, storage image descriptor.
     * IMAGE_SAMPLED: sampler2D, combined image sampler descriptor.
     */
    enum class ElementType : uint8_t {
        FLOAT32,
        UINT32,
        INT32,
        PASSTHROUGH,
        IMAGE_STORAGE,
        IMAGE_SAMPLED,
        VEC2_U32,
        FLOAT64
    } element_type { ElementType::FLOAT32 };

    BufferUsageHint usage_hint { BufferUsageHint::COMPUTE_STORAGE }; ///< Hint for buffer allocation and memory properties.

    uint32_t record_bytes { 0 }; ///< Bytes of one record where the shader reads an array of structs, otherwise 0. A dispatch over the buffer then has one invocation a record.
};

/**
 * @brief Byte width of one GpuBufferBinding::ElementType element.
 *
 * Bridges to Kakshya::gpu_data_format_bytes for FLOAT32/UINT32/INT32,
 * the single authoritative sizing source. Returns 0 for PASSTHROUGH,
 * IMAGE_STORAGE, and IMAGE_SAMPLED, which carry no fixed element width.
 *
 * @param et ElementType to size.
 * @return Byte width, or 0 if unsized.
 */
[[nodiscard]] MAYAFLUX_API size_t element_type_bytes(GpuBufferBinding::ElementType et) noexcept;

//============================================================================
// Shader Types
//============================================================================

/**
 * @enum ShaderStage
 * @brief User-friendly shader stage enum
 *
 * Abstracts vk::ShaderStageFlagBits for Portal API convenience.
 * Maps directly to Vulkan stages internally.
 */
enum class ShaderStage : uint8_t {
    COMPUTE,
    VERTEX,
    FRAGMENT,
    GEOMETRY,
    TESS_CONTROL,
    TESS_EVALUATION,
    MESH,
    TASK
};

//============================================================================
// Image Helpers
//============================================================================

/**
 * @brief Portal name for Kakshya::ImageFormat, which maps to vk::Format in TextureLoom.
 */
using ImageFormat = Kakshya::ImageFormat;

/**
 * @enum FilterMode
 * @brief Texture filtering mode
 */
enum class FilterMode : uint8_t {
    NEAREST, ///< Nearest neighbor (pixelated)
    LINEAR, ///< Bilinear filtering (smooth)
    CUBIC ///< Bicubic filtering (high quality, slower)
};

/**
 * @enum AddressMode
 * @brief Texture addressing mode (wrapping)
 */
enum class AddressMode : uint8_t {
    REPEAT, ///< Repeat texture
    MIRRORED_REPEAT, ///< Mirror and repeat
    CLAMP_TO_EDGE, ///< Clamp to edge color
    CLAMP_TO_BORDER ///< Clamp to border color
};

/**
 * @enum BorderColor
 * @brief Color read outside the texture when an address mode is CLAMP_TO_BORDER
 */
enum class BorderColor : uint8_t {
    DEFAULT, ///< The sampler's historical border, opaque black
    TRANSPARENT_BLACK, ///< Zero in every channel
    OPAQUE_BLACK, ///< Black with full alpha
    OPAQUE_WHITE ///< White with full alpha
};

/**
 * @struct SamplerConfig
 * @brief Sampler configuration
 */
struct SamplerConfig {
    FilterMode mag_filter = FilterMode::LINEAR;
    FilterMode min_filter = FilterMode::LINEAR;
    AddressMode address_mode_u = AddressMode::REPEAT;
    AddressMode address_mode_v = AddressMode::REPEAT;
    AddressMode address_mode_w = AddressMode::REPEAT;
    float max_anisotropy = 1.0F; // 1.0 = disabled, 16.0 = max quality
    bool enable_mipmaps = false;
    std::optional<FilterMode> mip_filter; ///< Between mip levels. Unset follows min_filter
    BorderColor border_color = BorderColor::DEFAULT;
    float lod_bias = 0.0F; ///< Added to the computed level; positive blurs, negative sharpens
    float min_lod = 0.0F; ///< Lowest level the sampler reads
    float max_lod = 1000.0F; ///< Highest level it reads; 1000 or more leaves it unclamped

    bool operator==(const SamplerConfig& other) const = default;
};

/**
 * @enum FitMode
 * @brief How a source extent is mapped onto a destination extent
 */
enum class FitMode : uint8_t {
    STRETCH, ///< Whole source onto whole destination, aspect ignored
    CONTAIN, ///< Whole source, aspect kept, centered, the rest left uncovered
    COVER, ///< Aspect kept, destination filled, source cropped
    CENTER, ///< No scaling, centered, clipped to the destination
    TILE, ///< Source repeated at its own size
    TILE_MIRRORED ///< Source repeated, every other tile mirrored
};

class ImageTarget;

/**
 * @struct SampledTexture
 * @brief A texture and where it is bound, with an optional sampler.
 *
 * `{ "text", nullptr }`, `{ .name = "map", .image = image, .sampler = SamplerConfig { ... } }`
 * and `{ .binding = 2, .target = target }` all work. Without a sampler the
 * binding keeps the one it has, or the render processor's default.
 *
 * Where: @c binding when set, otherwise @c name, which must be one the
 * processor's configuration lists.
 *
 * What: @c target when set, and the binding then follows it when it is
 * resized, otherwise @c image. Setting both is refused.
 */
struct SampledTexture {
    std::string name;
    std::shared_ptr<Core::VKImage> image;
    std::optional<SamplerConfig> sampler;
    std::optional<uint32_t> binding;
    std::shared_ptr<ImageTarget> target;

    bool operator==(const SampledTexture& other) const = default;
};

/**
 * @enum DrawBand
 * @brief Coarse draw order. Every buffer of a lower band draws before any of a
 *        higher one.
 */
enum class DrawBand : uint8_t {
    BACKDROP = 16, ///< Behind everything else.
    BASE = 32, ///< Where a buffer draws unless it says otherwise.
    TRANSLUCENT = 48, ///< Blended over BASE, usually testing depth without writing it.
    OVERLAY = 64, ///< Over what is drawn in space. Flat Forma buffers draw here.
    FOREMOST = 80 ///< Over overlays.
};

/**
 * @struct RenderConfig
 * @brief Unified rendering configuration for graphics buffers
 *
 * This is the persistent state that processors query and react to.
 * All rendering parameters in one place, independent of buffer type.
 * Child buffer classes populate it with context-specific defaults
 * during construction, then expose it to their processors.
 *
 * Design:
 * - Owned by VKBuffer as persistent state
 * - Processors query and react to changes
 * - Child classes have their own convenience RenderConfig with defaults
 *   that bridge to this Portal-level config
 */
struct RenderConfig {
    std::shared_ptr<Core::Window> target_window;

    /**
     * @brief Images to draw into instead of, or besides, a window.
     *
     * The window and every image are destinations of the buffer's primary render
     * processor, each with its own pipeline. The same image listed twice is one
     * destination.
     */
    std::vector<std::shared_ptr<ImageTarget>> target_images;
    ShaderFile vertex_shader;
    ShaderFile fragment_shader;
    ShaderFile geometry_shader;
    std::string default_texture_binding;
    PrimitiveTopology topology { PrimitiveTopology::POINT_LIST };
    PolygonMode polygon_mode { PolygonMode::FILL };
    CullMode cull_mode { CullMode::NONE };

    /**
     * @brief Depth comparison to draw with. Unset leaves it to the render
     *        processor, which tests once it is given a view.
     */
    std::optional<CompareOp> depth_test;

    /** @brief With depth_test set, whether passing fragments write their depth. */
    bool depth_write { true };

    /** @brief Window-wide viewport binding passes over this buffer's view. */
    bool view_pinned { false };

    /**
     * @brief Mill draw runs into triangles before rendering.
     *
     * Set this for mixed topologies, diverging draw or slice runs, or an
     * explicit triangulation request. Buffer setup also enables it when
     * needs_triangulation() requires the mill for the selected device and
     * polygon mode. The mill retains each run's source topology and the
     * rendering pipeline draws its triangle output without a geometry stage.
     *
     * The pipeline specializes MILL_ACTIVE from this value. Fragment shaders
     * can include "include/mill_shape.glsl" and use its callables to handle
     * milled wire and point fragments while retaining native behavior.
     */
    bool triangulate { false };

    /**
     * @brief Take each vertex's scalar as the full width of its point or ribbon in
     *        the geometry's own units, which draws through the mill.
     *
     * Unset leaves it to the buffer, which takes it from what it draws.
     */
    std::optional<bool> unit_extents;

    /**
     * @brief Textures bound besides the default one, each under its shader binding name.
     *
     * An entry may carry its own sampler. A null image reserves the binding for a
     * texture bound later.
     */
    std::vector<SampledTexture> additional_textures;

    /**
     * @brief Clip this buffer's draws to an NDC region.
     *
     * Unset means the full framebuffer, matching the behavior before this
     * field existed. Set via Kinesis::Scissor::from(bounds), from(anchor)
     * for anything exposing bounds(), or from(aabb3d, view_transform) to
     * project a world-space box.
     */
    std::optional<Kinesis::Scissor> scissor;

    ///< For child-specific fields
    std::unordered_map<std::string, std::string> extra_string_params;

    /// @brief Draw band. Unset takes the buffer class's own: OVERLAY for Forma, else BASE.
    std::optional<DrawBand> draw_band;

    /// @brief Draw-order priority within a band. Higher sorts later (drawn on top). Default 0.
    int64_t draw_priority {};

    /**
     * @brief Sampler for the default texture, used by TextureBuffer and NodeTextureBuffer.
     *
     * Unset uses the render processor's default sampler.
     */
    std::optional<SamplerConfig> default_sampler;

    bool operator==(const RenderConfig& other) const = default;
};

/**
 * @struct DrawRun
 * @brief One contiguous span of vertices sharing a primitive topology.
 *
 * The topology declares how this span's vertices are ordered, not which
 * pipeline draws it. A consumer configured to triangulate reduces every span to
 * triangles and draws them all with one call, turning points into quads and
 * line segments into ribbons, so a set of spans of differing topology still
 * resolves to a single draw.
 *
 * Carries no knowledge of what produced it: an operator's collections, an
 * arena's per-element sub-ranges, or anything else. Producers build these; the
 * consumer shapes and draws them.
 */
struct DrawRun {
    PrimitiveTopology topology {};
    uint32_t vertex_offset {};
    uint32_t vertex_count {};

    /**
     * @brief Fill mode the mill emulates for a triangle span.
     *
     * LINE keeps the triangles and marks their corners so the fragment shader
     * draws edges; POINT draws every vertex of the span as a point quad.
     */
    PolygonMode fill { PolygonMode::FILL };
};

/**
 * @brief Vertices a span of @p n at @p topology yields once reduced to a
 *        TRIANGLE_LIST, with points becoming quads and line segments ribbons.
 *
 * Closed form, so a caller can size a destination or budget a dispatch without
 * inspecting vertex data. Spans too short to assemble a primitive yield zero
 * rather than underflowing, and list topologies floor to whole primitives, so
 * an odd LINE_LIST count drops its dangling vertex instead of reading past the
 * span.
 */
[[nodiscard]] constexpr uint32_t triangle_vertex_count(
    PrimitiveTopology topology,
    uint32_t n,
    PolygonMode fill = PolygonMode::FILL) noexcept
{
    if (fill == PolygonMode::POINT) {
        if (topology == PrimitiveTopology::LINE_LIST
            || topology == PrimitiveTopology::LINE_STRIP) {
            return 6U * n;
        }
        if (topology == PrimitiveTopology::TRIANGLE_LIST) {
            return 6U * 3U * (n / 3U);
        }
        if (topology == PrimitiveTopology::TRIANGLE_STRIP
            || topology == PrimitiveTopology::TRIANGLE_FAN) {
            return n < 3U ? 0U : 6U * n;
        }
    }

    switch (topology) {
    case PrimitiveTopology::POINT_LIST:
        return 6U * n;
    case PrimitiveTopology::LINE_LIST:
        return 6U * (n / 2U);
    case PrimitiveTopology::LINE_STRIP:
        return n < 2U ? 0U : 6U * (n - 1U);
    case PrimitiveTopology::TRIANGLE_LIST:
        return 3U * (n / 3U);
    case PrimitiveTopology::TRIANGLE_STRIP:
    case PrimitiveTopology::TRIANGLE_FAN:
        return n < 3U ? 0U : 3U * (n - 2U);
    }
    return 0U;
}

/**
 * @brief Whether this device cannot draw @p topology in @p mode natively, so
 *        the span has to be triangulated by the mill instead.
 *
 * Line topologies need it without geometry shader support, in POINT mode,
 * or in a non-FILL mode without fillModeNonSolid. Triangle topologies need
 * it in a non-FILL mode without fillModeNonSolid. POINT_LIST does not need
 * it. Explicit triangulation for mixed or diverging runs is configured by
 * the caller. Answers false before Portal::Graphics is initialized.
 */
[[nodiscard]] MAYAFLUX_API bool needs_triangulation(
    PrimitiveTopology topology,
    PolygonMode mode = PolygonMode::FILL);

}
