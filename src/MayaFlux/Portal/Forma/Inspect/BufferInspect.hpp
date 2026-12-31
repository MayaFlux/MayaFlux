#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file BufferInspect.hpp
 * @brief What a buffer holds, what processes it as a diagram, and all the buffers of a manager.
 */

namespace MayaFlux::Buffers {
class AudioBuffer;
class BufferManager;
class VKBuffer;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief The default processor of a buffer and those of its chain, in the order they run, down to the buffer.
 *
 * Each is a box by its type. A RootAudioBuffer runs no pre and no post processor, so it has none here.
 *
 * @param manager The manager whose channel the buffer is, if it is one: what was added to a channel, supplied to it or
 *                added to all of them is on a chain the manager keeps.
 */
[[nodiscard]] MAYAFLUX_API Diagram buffer_diagram(
    const std::shared_ptr<Buffers::AudioBuffer>& buffer, const std::shared_ptr<Buffers::BufferManager>& manager = nullptr);

/**
 * @brief An audio buffer as a tree: the block it holds as bars from -1 to 1, and buffer_diagram().
 *
 * Where a StreamSliceProcessor fills it, as for a sampler, each voice is there with where it reads its stream, and how far along all
 * of them are as bars. The tree goes stale when a voice is added.
 *
 * The node of a NodeBuffer and the network of a NetworkAudioBuffer can be opened. The buffer is not processed for it and is held weakly.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree buffer_tree(
    const std::shared_ptr<Buffers::AudioBuffer>& buffer, const std::shared_ptr<Buffers::BufferManager>& manager = nullptr);

/**
 * @brief What fills a graphics buffer, its processors in the order they run, down to the buffer.
 *
 * The nodes or networks it is filled from come first, a box each. Each render processor is joined to the
 * windows and image targets it draws the buffer into. A RootGraphicsBuffer runs no pre and no post processor.
 */
[[nodiscard]] MAYAFLUX_API Diagram buffer_diagram(const std::shared_ptr<Buffers::VKBuffer>& buffer);

/**
 * @brief A graphics buffer as a tree: what it holds, buffer_diagram(), its RenderConfig, and the shaders that run on it.
 *
 * What fills it can be opened. The RenderConfig is there where the buffer keeps one. Its render processor is among
 * the shaders in either case. Nothing here can be set.
 *
 * Its vertices are here where nothing that fills it shows them as they are: when a compute processor works on them,
 * when nothing fills it, and for a MeshNetwork or an InstanceNetwork. They are read from the device, only those shown
 * and without waiting, so they appear a little after they are asked for.
 *
 * The buffer is not processed for it and is held weakly.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree buffer_tree(const std::shared_ptr<Buffers::VKBuffer>& buffer);

/**
 * @brief Every buffer with what fills it, up to the channels it is sent to or the windows and images it is drawn into.
 *
 * A wire to a channel has the weight of the buffer there while it is routed, and says "not sent" for one that is left out of the
 * sum. A buffer supplied to a channel is joined to it as well. The first 64 buffers only, and none of Forma's own.
 */
[[nodiscard]] MAYAFLUX_API Diagram buffers_diagram(const std::shared_ptr<Buffers::BufferManager>& manager);

/**
 * @brief A BufferManager as a tree: buffers_diagram(), the channels of each audio token with their buffers, the graphics buffers, and the inputs.
 *
 * Each has the action "open", which inspects it in a window of its own. The manager and its buffers are held weakly. The tree goes
 * stale when a buffer is added, removed or supplied to a channel. The buffers of Forma are left out.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree buffers_tree(const std::shared_ptr<Buffers::BufferManager>& manager);

} // namespace MayaFlux::Portal::Forma
