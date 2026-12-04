#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Containment.hpp"
#include "MayaFlux/Transitive/Memory/NameTable.hpp"

namespace MayaFlux::Portal::Forma {

/**
 * @struct ContainmentSource
 * @brief What a hit region provider may use: the placed geometry and, when the
 *        placement has one, its bounds.
 */
struct ContainmentSource {
    std::span<const glm::vec2> positions;
    Graphics::PrimitiveTopology topology { Graphics::PrimitiveTopology::TRIANGLE_LIST };
    std::optional<Kinesis::AABB2D> placement;
};

/**
 * @brief Produces a hit region from placed geometry, or nullopt with an error.
 *
 * Any callable qualifies: a circle, a polygon, a union, a host function. The
 * provider must return bounds that circumscribe its containment test.
 */
using ContainmentProvider = std::function<std::optional<Containment>(const ContainmentSource&, std::string&)>;

/**
 * @class ContainmentTable
 * @brief Hit region providers by name.
 *
 * A plain value like every table here: nothing is registered until its
 * builder adds it, and a host, a library or a user each build their own.
 * A factory that lets a document choose its hit region declares a name
 * among its described inputs and resolves it here.
 */
class ContainmentTable {
public:
    /** @brief Register a provider, replacing any of the same name. */
    void expose(std::string name, ContainmentProvider provider)
    {
        m_providers.insert_or_assign(name, std::move(provider));
    }

    /** @brief Add another table under a prefix, as FlatMap::merge_prefixed. */
    bool merge(const ContainmentTable& other, std::string_view prefix,
        std::string& error, bool replace = false)
    {
        return m_providers.merge(other.m_providers, prefix, error, replace);
    }

    [[nodiscard]] bool contains(std::string_view name) const
    {
        return m_providers.contains(name);
    }

    /** @brief Registered names in sorted order. */
    [[nodiscard]] std::vector<std::string> names() const
    {
        return m_providers.names();
    }

    /** @brief Run the provider of this name on a source. */
    [[nodiscard]] std::optional<Containment> resolve(
        std::string_view name, const ContainmentSource& source, std::string& error) const
    {
        const auto* provider = m_providers.find(name);
        if (!provider) {
            error = "no registered hit region " + std::string(name);
            return std::nullopt;
        }
        return std::invoke(*provider, source, error);
    }

    /**
     * @brief The named containment, or the fallback when the name is empty.
     *
     * A factory derives its own containment from its geometry and lets an
     * input name replace it, so the fallback is that derived value.
     *
     * @param error Receives the reason when nullopt is returned.
     */
    [[nodiscard]] std::optional<Containment> resolve_or(std::string_view name,
        const ContainmentSource& source, Containment fallback, std::string& error) const
    {
        if (name.empty())
            return fallback;
        return resolve(name, source, error);
    }

private:
    Memory::NameTable<ContainmentProvider> m_providers;
};

}
