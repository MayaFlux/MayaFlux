#pragma once

#include "Present.hpp"

/**
 * @file Diagram.hpp
 * @brief Things and how they are joined, drawn as boxes and lines.
 */

namespace MayaFlux::Portal::Forma {

/**
 * @struct Diagram
 * @brief Boxes and the wires between them, as a value of a tree.
 *
 * A wire goes from what gives to what takes. A box stands right of those that give to it, so
 * whatever gives to nothing is at the right. Wires may go round in a loop.
 *
 * @code
 * tree.add(accessor<Diagram>([chain] {
 *     Diagram out;
 *     const size_t source = out.box({ .of = chain.get(), .name = "source" });
 *     out.join(source, out.box({ .of = chain.get(), .at = 1, .name = "gain" }), "in");
 *     return std::optional(out);
 * }, {}, "chain"));
 * @endcode
 */
struct Diagram {
    struct Box {
        /** @brief What the box stands for, by identity only. With at, for one of several things in it. */
        const void* of {};
        size_t at {};

        std::string name;

        /** @brief Read again and again and drawn under the name as a plot. Empty for a box that is a name alone. */
        std::function<std::vector<double>()> values;

        /** @brief Asked again and again, and the box is outlined while it says so, as for the one that runs now. */
        std::function<bool()> marked;
    };

    struct Wire {
        size_t from {};
        size_t to {};
        std::string name; ///< May be empty

        bool operator==(const Wire&) const = default;
    };

    std::vector<Box> boxes;
    std::vector<Wire> wires;

    /** @brief From the top down and not across, as for a long row of long names. */
    bool down {};

    /** @brief Add a box unless there is one for the same thing. @return The index of the one there is. */
    MAYAFLUX_API size_t box(Box added);

    /** @brief Add a wire unless there is the same one. */
    MAYAFLUX_API void join(size_t from, size_t to, std::string name = {});

    /** @brief Whether both have the same boxes, by what they stand for and their names, and the same wires. */
    [[nodiscard]] MAYAFLUX_API bool same_shape(const Diagram& other) const;
};

/**
 * @brief Draws an accessor of a Diagram and follows it when its boxes or wires change.
 *
 * Give it through PresentOptions::drawings, as inspect_options() does. Places nothing for another accessor.
 */
[[nodiscard]] MAYAFLUX_API Grip diagram_grip();

} // namespace MayaFlux::Portal::Forma
