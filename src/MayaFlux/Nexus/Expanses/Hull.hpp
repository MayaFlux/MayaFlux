#pragma once

#include "MayaFlux/Nexus/Expanse.hpp"
#include "MayaFlux/Nexus/Pheme/Survey.hpp"

namespace MayaFlux::Buffers {
class VKBuffer;
}

namespace MayaFlux::Nexus {

class StateDecoder;
class StateEncoder;

/**
 * @class Hull
 * @brief An Expanse whose region is the bounds of a buffer that already exists.
 *
 * The buffer's geometry is read when the Hull is built and on refit(), once or at an interval,
 * and the box is kept in the buffer's stored coordinates, as the `local` control
 * of HullControls. Containment takes a
 * world position back through the transform the buffer is drawn with, so the
 * region follows the buffer wherever it is placed, for example by an Agent
 * attached to it, and stays an exact box under rotation and scale. A Hull around
 * one slot of a mesh or instance network keeps the box in the slot's coordinates
 * and follows the slot as it moves too. The buffer is neither registered nor
 * written to, and nothing is encoded for a Hull.
 *
 * Of the render processors only the buffer's primary one is read. A buffer whose geometry
 * cannot be read contains nothing. Building one waits for what only the device holds; refit() does not.
 */
class MAYAFLUX_API Hull : public Expanse {
public:
    /**
     * @brief Build from a buffer. Blocks for a ComputeMeshBuffer.
     * @param buf        Buffer to wrap. Must not be null.
     * @param on_enter   Fired with the entity id when it enters. May be empty.
     * @param on_exit    Fired with the entity id when it leaves. May be empty.
     * @param collection One collection of a NetworkGeometryBuffer, or one slot of a
     *                   mesh or instance network, to wrap, for a buffer that holds
     *                   several bodies. Unset wraps all of it.
     */
    explicit Hull(std::shared_ptr<Buffers::VKBuffer> buf,
        CrossingFn on_enter = {},
        CrossingFn on_exit = {},
        std::optional<uint32_t> collection = std::nullopt);

    /** @brief Test whether a world position lies within the buffer's bounds as drawn. */
    [[nodiscard]] bool contains(const glm::vec3& p) const override;

    /** @brief Where a ray first lies within the buffer's bounds as drawn. */
    [[nodiscard]] std::optional<float> intersect(const Kinesis::Ray& ray) const override;

    /**
     * @brief Read the buffer's geometry again and take its bounds.
     *
     * For a deforming mesh or a drifting cloud. Never waits for the device: what only the
     * device holds, as after a GpuFieldOperator or in a ComputeMeshBuffer, is copied in the
     * background and taken at the first evaluation after it has arrived. The previous bounds
     * are kept until then, and if nothing can be read. Safe from any thread.
     */
    void refit();

    /**
     * @brief refit() at an interval, as the Fabric commits.
     * @param interval_seconds Seconds between readings, zero for one at every evaluation.
     *
     * Sets the `interval` control. Unset that to stop.
     */
    void refit(double interval_seconds);

    /** @brief The centre of the bounds as drawn, and the distance to their farthest corner. */
    [[nodiscard]] std::pair<glm::vec3, float> reach() const override;

protected:
    void begin_evaluate() override;

private:
    friend class StateDecoder;
    friend class StateEncoder;

    std::shared_ptr<Buffers::VKBuffer> m_buf;
    std::optional<uint32_t> m_collection;
    BoundsReader m_reader;
    HullControls& m_hull { extend<HullControls>() };
};

} // namespace MayaFlux::Nexus
