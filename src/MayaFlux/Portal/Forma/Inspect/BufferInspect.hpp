#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file BufferInspect.hpp
 * @brief What a buffer holds, and what processes it as a diagram.
 */

namespace MayaFlux::Buffers {
class AudioBuffer;
class VKBuffer;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief The default processor of a buffer and those of its chain, in the order they run, down to the buffer.
 *
 * Each is a box by its type. A RootAudioBuffer runs no pre and no post processor, so it has none here.
 */
[[nodiscard]] MAYAFLUX_API Diagram buffer_diagram(const std::shared_ptr<Buffers::AudioBuffer>& buffer);

/**
 * @brief An audio buffer as a tree: the block it holds as bars from -1 to 1, and buffer_diagram().
 *
 * The buffer is not processed for it and is held weakly.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree buffer_tree(const std::shared_ptr<Buffers::AudioBuffer>& buffer);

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

} // namespace MayaFlux::Portal::Forma
