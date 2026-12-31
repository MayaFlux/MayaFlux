#pragma once

#include "MayaFlux/Kriya/BufferOperation.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file PipelineRows.hpp
 * @brief How an operation and what it reads or writes are said, for whatever is built on a pipeline.
 */

namespace MayaFlux::Portal::Forma::internal {

/** @brief An operation by its type, with how it captures and how often it runs. */
[[nodiscard]] std::string operation_said(const Kriya::BufferOperation& operation);

/** @brief The box of something read or written. An audio buffer draws the block it holds. */
size_t add_end(Diagram& diagram, const Kriya::PipelineEnd& end);

} // namespace MayaFlux::Portal::Forma::internal
