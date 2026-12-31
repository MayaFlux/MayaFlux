#pragma once

#include "Rows.hpp"

#include "MayaFlux/Portal/Forma/Primitives/Diagram.hpp"

/**
 * @file Listed.hpp
 * @brief An object as one of a list, and as a box, for whatever shows several of them.
 */

namespace MayaFlux::Buffers {
class AudioBuffer;
class VKBuffer;
}

namespace MayaFlux::Portal::Forma::internal {

/** @brief A node in a list: its value, how many modulate it, its channels, and "open". Not null, as for the others here. */
[[nodiscard]] AccessorTree listed(const std::shared_ptr<Nodes::Node>& node);

/** @brief A network in a list: its elements, its output mode, whether it is enabled, its channels, and "open". */
[[nodiscard]] AccessorTree listed(const std::shared_ptr<Nodes::Network::NodeNetwork>& network);

/** @brief A graphics buffer in a list: its usage, its bytes, its vertices, and "open". */
[[nodiscard]] AccessorTree listed(const std::shared_ptr<Buffers::VKBuffer>& buffer);

/** @brief routine_tree() with "open". Empty for a null routine. */
[[nodiscard]] AccessorTree listed(const std::shared_ptr<Vruta::Routine>& task);

/** @brief Those of @p tasks that keep something and are not the lane of another. The first 64. */
[[nodiscard]] std::vector<std::shared_ptr<Vruta::Routine>> worth_listing(std::vector<std::shared_ptr<Vruta::Routine>> tasks);

/** @brief A tree for each window and source that @p events listen to, with a row for each of them, as events_tree() has it. */
void add_events(AccessorTree& tree, const std::vector<std::shared_ptr<Vruta::Event>>& events);

/** @brief Every event with what it keeps, a change of which makes another tree. */
[[nodiscard]] std::vector<std::pair<const void*, size_t>> shape_of_events(const std::vector<std::shared_ptr<Vruta::Event>>& events);

/** @brief The weight a buffer has on a channel while it is routed. Empty while it is not. */
[[nodiscard]] std::string weight_said(const Buffers::AudioBuffer& buffer, uint32_t channel);

/**
 * @brief The box of a buffer, joined to what fills it, and for a graphics buffer to the windows and images it is drawn into.
 *
 * An audio buffer draws the block it holds.
 */
size_t add_filled(Diagram& diagram, const std::shared_ptr<Buffers::Buffer>& buffer);

/** @brief A tree of the first 256 of @p sources, each as @p make gives it and numbered where several have one name. Nothing for none. */
template <typename Source, typename Make>
void add_list(AccessorTree& tree, std::string_view name, const std::vector<std::shared_ptr<Source>>& sources, const Make& make)
{
    if (sources.empty())
        return;
    AccessorTree all { .name = std::string(name) };
    std::map<std::string, size_t> seen;
    for (const auto& source : sources | std::views::take(256)) {
        AccessorTree one = make(source);
        one.name = numbered(seen, one.name);
        all.trees.push_back(std::move(one));
    }
    tree.trees.push_back(std::move(all));
}

} // namespace MayaFlux::Portal::Forma::internal
