#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file PipelineInspect.hpp
 * @brief What a BufferPipeline reads, does and writes.
 */

namespace MayaFlux::Kriya {
class BufferPipeline;
}

namespace MayaFlux::Portal::Forma {

/**
 * @brief The operations of a pipeline between the buffers, containers and images they read and write.
 *
 * An operation is named by its type, with how it captures and how often it runs, and is marked when it ran in the last
 * cycle. A wire between two of them is data that one leaves and the other is given. One that is given nothing, such as
 * a MODIFY, is joined to its buffer alone. Whatever a CONDITION holds back is joined to it, and it is marked while it is open. An audio buffer draws its block. What a function of the program's does is not
 * known. The first 64 operations only, and not those of the branches.
 */
[[nodiscard]] MAYAFLUX_API Diagram pipeline_diagram(const std::shared_ptr<Kriya::BufferPipeline>& pipeline);

/**
 * @brief A pipeline as a tree: whether it runs, its cycle, its strategy, pipeline_diagram(), its buffers and its branches.
 *
 * Each buffer has the action "open", which inspects it in a window of its own. The samples that could not be handed on are there
 * once some were dropped. The pipeline is held weakly and not run for it. The tree goes stale when an operation or a branch is added.
 */
[[nodiscard]] MAYAFLUX_API AccessorTree pipeline_tree(const std::shared_ptr<Kriya::BufferPipeline>& pipeline);

} // namespace MayaFlux::Portal::Forma
