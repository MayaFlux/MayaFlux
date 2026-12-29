#pragma once

#include "Influence.hpp"

#include "MayaFlux/Kakshya/NDData/VertexLayout.hpp"

namespace MayaFlux::Core {
class Window;
}

namespace MayaFlux::Portal::Graphics {
struct RenderConfig;
class ImageTarget;
}

namespace MayaFlux::Buffers {
class Buffer;
class AudioBuffer;
class VKBuffer;
class BufferManager;
class AudioWriteProcessor;
class DataWriteProcessor;
class RenderProcessor;
}

namespace MayaFlux::Nexus {

using RenderFn = std::function<void(const InfluenceContext&)>;

/**
 * @struct AudioSink
 * @brief Holds the plumbing for one audio output registered from a Nexus object.
 *
 * Created by add_audio_sink(). Owns the AudioBuffer and AudioWriteProcessor.
 * The buffer is registered with the supplied BufferManager by add_audio_sink()
 * and stays registered until remove_audio_sink() or release_audio_sinks().
 * A Fabric calls release_audio_sinks() when it removes the entity that owns
 * the sink; an entity outside a Fabric must remove its sinks itself.
 *
 * If @c fn is set, dispatch_audio_sinks() calls it with the current
 * InfluenceContext and forwards the result to the writer. If @c fn is empty,
 * data arrives only via push_audio_data().
 */
struct AudioSink {
    std::shared_ptr<Buffers::AudioBuffer> buf;
    std::shared_ptr<Buffers::AudioWriteProcessor> writer;
    std::function<Kakshya::DataVariant(const InfluenceContext&)> fn;
    std::string fn_name;
    uint32_t channel {};
    std::map<std::string, std::string, std::less<>> arguments {}; ///< Of the call that made fn.
};

/**
 * @struct RenderSink
 * @brief Holds the plumbing for one graphics output registered from a Nexus object.
 *
 * Created by add_render_sink(). Owns the VKBuffer, DataWriteProcessor,
 * and RenderProcessor. The buffer is registered with the supplied BufferManager
 * by add_render_sink() and stays registered until remove_render_sink() or
 * release_render_sinks(). A Fabric calls release_render_sinks() when it removes
 * the entity that owns the sink; an entity outside a Fabric must remove its
 * sinks itself.
 *
 * Default rendering uses POINT_LIST topology with point.vert.spv /
 * point.frag.spv. The object's spatial position is written as a single
 * point when dispatch_render_sinks() fires and no fn is set.
 *
 * If @c fn is set, dispatch_render_sinks() calls it and forwards the result
 * to the writer. If @c fn is empty, data arrives only via push_geometry().
 */
struct RenderSink {
    std::shared_ptr<Buffers::VKBuffer> buf;
    std::shared_ptr<Buffers::DataWriteProcessor> writer;
    std::shared_ptr<Buffers::RenderProcessor> renderer;
    RenderFn fn;
    std::string fn_name;
    std::shared_ptr<Core::Window> window;
    std::vector<std::shared_ptr<Portal::Graphics::ImageTarget>> images;
    std::map<std::string, std::string, std::less<>> arguments {}; ///< Of the call that made fn.
};

// =============================================================================
// Audio sink free functions
// =============================================================================

/**
 * @brief Create and register an audio sink on @p channel.
 * @param sinks   Sink vector owned by the calling Emitter or Agent.
 * @param mgr     BufferManager to register the AudioBuffer with.
 * @param channel Output channel index.
 * @param fn      Optional producer called each dispatch with InfluenceContext.
 *                Leave empty when data is supplied via push_audio_data().
 * @param fn_name  Optional identifier for state encoding, empty if anonymous.
 */
MAYAFLUX_API void add_audio_sink(
    std::vector<AudioSink>& sinks,
    Buffers::BufferManager& mgr,
    uint32_t channel,
    std::function<Kakshya::DataVariant(const InfluenceContext&)> fn = {},
    std::string fn_name = {});

/**
 * @brief Unregister and destroy the audio sink on @p channel.
 * @param sinks   Sink vector owned by the calling Emitter or Agent.
 * @param mgr     BufferManager the AudioBuffer was registered with.
 * @param channel Channel index passed to add_audio_sink().
 */
MAYAFLUX_API void remove_audio_sink(
    std::vector<AudioSink>& sinks,
    Buffers::BufferManager& mgr,
    uint32_t channel);

/**
 * @brief Unregister and destroy every audio sink in @p sinks.
 * @param sinks Sink vector owned by the calling Emitter or Agent.
 * @param mgr   BufferManager the buffers were registered with.
 */
MAYAFLUX_API void release_audio_sinks(
    std::vector<AudioSink>& sinks,
    Buffers::BufferManager& mgr);

/**
 * @brief Push @p samples to every audio sink in @p sinks.
 * @param sinks   Sink vector owned by the calling Emitter or Agent.
 * @param samples Sample data forwarded to AudioWriteProcessor::set_data().
 */
MAYAFLUX_API void push_audio_data(
    std::vector<AudioSink>& sinks,
    std::span<const double> samples);

/**
 * @brief For each sink that has a producer fn, call it and push the result.
 *        Sinks without a fn are untouched.
 * @param sinks Sink vector owned by the calling Emitter or Agent.
 * @param ctx   Current InfluenceContext passed to each fn.
 */
MAYAFLUX_API void dispatch_audio_sinks(
    std::vector<AudioSink>& sinks,
    const InfluenceContext& ctx);

// =============================================================================
// Render sink free functions
// =============================================================================

/**
 * @brief Create and register a render sink targeting @p window.
 *
 * Allocates a VKBuffer (VERTEX, POINT_LIST), attaches a DataWriteProcessor
 * and a RenderProcessor with point.vert.spv / point.frag.spv defaults, and
 * registers the buffer with @p mgr.
 *
 * @param sinks  Sink vector owned by the calling Emitter or Agent.
 * @param mgr    BufferManager to register the VKBuffer with.
 * @param window Target window for presentation.
 * @param fn     Optional producer called each dispatch with InfluenceContext.
 *               Leave empty when geometry is supplied via push_geometry().
 * @param fn_name  Optional identifier for state encoding, empty if anonymous.
 * @param initial_position Optional initial position to write if no producer fn is set.
 */
MAYAFLUX_API void add_render_sink(
    std::vector<RenderSink>& sinks,
    Buffers::BufferManager& mgr,
    const Portal::Graphics::RenderConfig& config,
    RenderFn fn = {},
    std::string fn_name = {},
    const std::optional<glm::vec3>& initial_position = {});

/**
 * @brief Unregister and destroy the render sink targeting @p window.
 * @param sinks  Sink vector owned by the calling Emitter or Agent.
 * @param mgr    BufferManager the VKBuffer was registered with.
 * @param window Window passed to add_render_sink().
 */
MAYAFLUX_API void remove_render_sink(
    std::vector<RenderSink>& sinks,
    Buffers::BufferManager& mgr,
    const std::shared_ptr<Core::Window>& window);

/**
 * @brief Unregister and destroy the render sink that draws into @p image.
 * @param sinks  Sink vector owned by the calling Emitter or Agent.
 * @param mgr    BufferManager the VKBuffer was registered with.
 * @param image  An image target passed in the RenderConfig of add_render_sink().
 */
MAYAFLUX_API void remove_render_sink(
    std::vector<RenderSink>& sinks,
    Buffers::BufferManager& mgr,
    const std::shared_ptr<Portal::Graphics::ImageTarget>& image);

/**
 * @brief Unregister and destroy every render sink in @p sinks.
 * @param sinks Sink vector owned by the calling Emitter or Agent.
 * @param mgr   BufferManager the buffers were registered with.
 */
MAYAFLUX_API void release_render_sinks(
    std::vector<RenderSink>& sinks,
    Buffers::BufferManager& mgr);

/**
 * @brief For each sink that has a producer fn, call it and push the result.
 *        If no fn is set, writes the object position as a single point.
 * @param sinks Sink vector owned by the calling Emitter or Agent.
 * @param ctx   Current InfluenceContext passed to each fn.
 */
MAYAFLUX_API void dispatch_render_sinks(
    std::vector<RenderSink>& sinks,
    const InfluenceContext& ctx);

/**
 * @brief Push packed vertex records to every render sink in @p sinks.
 * @param sinks Sink vector owned by the calling Emitter or Agent.
 * @param bytes Contiguous 72-byte Vertex records.
 */
MAYAFLUX_API void push_vertices(
    std::vector<RenderSink>& sinks,
    std::span<const uint8_t> bytes);

/** @brief The render processor of the sink targeting @p window, or nullptr if there is none. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Buffers::RenderProcessor> find_render_processor(
    const std::vector<RenderSink>& sinks,
    const std::shared_ptr<Core::Window>& window);

/** @brief The render processor of the sink drawing into @p image, or nullptr if there is none. */
[[nodiscard]] MAYAFLUX_API std::shared_ptr<Buffers::RenderProcessor> find_render_processor(
    const std::vector<RenderSink>& sinks,
    const std::shared_ptr<Portal::Graphics::ImageTarget>& image);

/** @brief The buffer of every sink, audio then render. */
[[nodiscard]] MAYAFLUX_API std::vector<std::shared_ptr<Buffers::Buffer>> sink_buffers(
    const std::vector<AudioSink>& audio,
    const std::vector<RenderSink>& render);

} // namespace MayaFlux::Nexus
