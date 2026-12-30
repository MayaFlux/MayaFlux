#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Present.hpp"

/**
 * @file NodeInspect.hpp
 * @brief What a node puts out, a node as a tree, and its modulators as a diagram.
 */

namespace MayaFlux::Nodes {
class Node;
struct ModulatorTree;
enum class ModulatorRole : uint8_t;
}

namespace MayaFlux::Portal::Forma {

/**
 * @class NodeTrace
 * @brief The last values a node put out, recorded as it runs.
 *
 * It listens to the node with a hook and never runs it. There is one for each node, shared by all
 * who ask, and it stops listening when the last of them lets go. The output of a ChainNode is that
 * of its last node, so they share one.
 *
 * It records what the node tells its hooks: nothing while the node does not run, nor for the
 * nodes a network runs itself.
 */
class MAYAFLUX_API NodeTrace {
public:
    /** @brief The most values samples() gives. */
    static constexpr size_t k_kept = 2048;

    /** @brief The trace of a node, begun now unless there is one. Null for a null node. */
    [[nodiscard]] static std::shared_ptr<NodeTrace> of(const std::shared_ptr<Nodes::Node>& node);

    ~NodeTrace();

    NodeTrace(const NodeTrace&) = delete;
    NodeTrace& operator=(const NodeTrace&) = delete;
    NodeTrace(NodeTrace&&) = delete;
    NodeTrace& operator=(NodeTrace&&) = delete;

    /** @brief The last values, the newest at the end. Fewer than k_kept until that many were put out. */
    [[nodiscard]] std::vector<double> samples() const;

private:
    struct Ring;

    explicit NodeTrace(const std::shared_ptr<Nodes::Node>& node);

    void listen();

    std::weak_ptr<Nodes::Node> m_node;
    std::shared_ptr<Ring> m_ring;
    uint64_t m_hook {};
};

/** @brief What a node puts out as a value of a tree, marked Live, so that any view that draws lists plots it as it runs. */
[[nodiscard]] MAYAFLUX_API Accessor traced(const std::shared_ptr<Nodes::Node>& node, std::string name = "output");

/** @brief What a modulator does to the node it modulates, in a word. */
[[nodiscard]] MAYAFLUX_API std::string_view modulator_label(Nodes::ModulatorRole role);

/**
 * @brief A node as a tree: its value, its output as NodeTrace records it, where it runs, and a tree for each modulator.
 *
 * A node that writes geometry, a texture or a dispatch for the GPU puts out no value: it has rows for
 * what it holds instead, such as its topology or its size, and is neither run nor uploaded for them.
 * Geometry has its vertex_members() as well.
 *
 * The node is held weakly. The tree goes stale when a modulator is added, replaced or removed. The
 * one accessor of a Nodes::ModulatorTree, there when the node has modulators, is drawn by modulator_grip().
 *
 * @code
 * auto view = present(node_tree(sine), surface, options);
 * @endcode
 */
[[nodiscard]] MAYAFLUX_API AccessorTree node_tree(const std::shared_ptr<Nodes::Node>& node);

/**
 * @brief A node and all that modulates it as a diagram, for an accessor of a Nodes::ModulatorTree.
 *
 * A box for each node with what it puts out drawn in it, the node itself at the right and its
 * modulators left of it, joined by lines that name the role. A node used twice is one box. Give it
 * through PresentOptions::drawings. Places nothing for another accessor.
 */
[[nodiscard]] MAYAFLUX_API Grip modulator_grip();

/** @brief inspect_options(), with numbers that can be set scrubbed by a drag. */
[[nodiscard]] MAYAFLUX_API PresentOptions node_inspect_options();

} // namespace MayaFlux::Portal::Forma
