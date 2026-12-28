#pragma once

#include "MayaFlux/Nexus/Expanse.hpp"
#include "MayaFlux/Nexus/Pheme/Attachment.hpp"
#include "MayaFlux/Nexus/Pheme/Survey.hpp"

#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

namespace MayaFlux::Nexus {

class StateDecoder;
class StateEncoder;

/**
 * @class Mantle
 * @brief An Expanse that is a box with a buffer that already exists as its visible body.
 *
 * The box is the authority. The buffer's geometry is read when the Mantle
 * is built and on refit(), once or at an interval, and the buffer is placed so that geometry fills the
 * box according to the fit mode. The placement is a geometry transform source on
 * every render processor the buffer has, so it follows the `bounds` control, and
 * with it bind_bounds, without being pushed. A change of the box, of the geometry
 * (`local`) or of the fit mode (`fit`, in MantleControls) is applied to the buffer
 * at the next evaluation of the Expanse, so the look moves on the thread that
 * commits. It is the reverse of Hull, where the buffer is the authority and the
 * region follows it.
 *
 * The fit modes are Portal::Graphics::FitMode read for a box. STRETCH scales each
 * axis independently. CONTAIN scales uniformly until the geometry fits inside
 * the box, COVER until it covers the box, and CENTER does not scale. Tiling has
 * no meaning for geometry and is treated as STRETCH.
 *
 * What fills the box is the geometry as the buffer's own transform and any earlier
 * placement leave it, turn included, so the box holds while those move.
 *
 * The buffer is neither registered nor written to. Releasing the Mantle gives
 * each processor back the transform it had. Two placements on one buffer stack,
 * as two attachments do. Only the box is encoded, so a decoded Mantle is a plain
 * boxed Expanse and the look must be made again.
 */
class MAYAFLUX_API Mantle : public Expanse {
public:
    /**
     * @brief Build from a box and a buffer. Blocks for a ComputeMeshBuffer.
     * @param bounds   World-space box.
     * @param buf      Buffer to place. Must not be null.
     * @param fit      How the buffer's geometry fills the box.
     * @param on_enter Fired with the entity id when it enters. May be empty.
     * @param on_exit  Fired with the entity id when it leaves. May be empty.
     */
    Mantle(const Kinesis::AABB3D& bounds,
        std::shared_ptr<Buffers::VKBuffer> buf,
        Portal::Graphics::FitMode fit = Portal::Graphics::FitMode::STRETCH,
        CrossingFn on_enter = {},
        CrossingFn on_exit = {});

    ~Mantle() override;

    Mantle(const Mantle&) = delete;
    Mantle& operator=(const Mantle&) = delete;
    Mantle(Mantle&&) = delete;
    Mantle& operator=(Mantle&&) = delete;

    /**
     * @brief Read the buffer's geometry again and take its bounds, placing it to match
     *        at the next evaluation.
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

protected:
    void begin_evaluate() override;

private:
    friend class StateDecoder;
    friend class StateEncoder;

    void refresh();

    Attachment m_look;
    BoundsReader m_reader;
    glm::mat4 m_inner { 1.0F };
    MantleControls& m_mantle { extend<MantleControls>() };
};

} // namespace MayaFlux::Nexus
