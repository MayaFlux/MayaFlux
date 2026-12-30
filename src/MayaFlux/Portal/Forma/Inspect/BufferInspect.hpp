#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file BufferInspect.hpp
 * @brief An audio buffer as a plot, and what processes it as a diagram.
 */

namespace MayaFlux::Buffers {
class AudioBuffer;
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

} // namespace MayaFlux::Portal::Forma
