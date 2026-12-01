#pragma once

#include "MayaFlux/Kakshya/NDData/VolumeData.hpp"
#include "MayaFlux/Kriya/Reflow.hpp"

namespace MayaFlux::Buffers {
class VolumeGridBuffer;
}

namespace MayaFlux::Kriya {

/** @brief A reflow of volume frames, such as the files of a VolumeFileSequence. */
using VolumeReflow = Reflow<Kakshya::VolumeData>;

/** @brief Describes a VolumeReflow. */
using VolumeReflowBuilder = ReflowBuilder<Kakshya::VolumeData>;

/**
 * @brief A sink that replaces the fields of a VolumeGridBuffer with each frame it is given.
 *
 * Every field of the frame the buffer declares is written together through
 * VolumeGridBuffer::write_fields, in single precision, a vector field padded from vec3 to the
 * vec4 the buffer stores. Each goes into the field's write slot and becomes the one read, so a
 * surface, a raymarch or a simulation chain on the buffer sees the new frame whole. The frame's
 * volume_placement, identity where it has none, is given to VolumeGridBuffer::set_placement.
 *
 * What the sink needs of the frame is checked, and each failure is logged once until it
 * clears: the frame's lattice must equal the buffer's, and a field the buffer does not
 * declare, or declares with the other kind of stride, is left out. A frame that leaves
 * nothing to write writes nothing. The scratch for padding is kept between frames.
 *
 * The buffer is held weakly, so a reflow never keeps it alive, and a buffer that is gone
 * ends the writes quietly.
 *
 * write_fields records transfers that the next one resolves, so call from the thread that
 * runs the graphics frame clock, which is where a started reflow runs.
 *
 * @param volume The buffer to write. Made over the lattice of the frames, with the fields
 * IO::volume_field_decls gives for the first of them.
 */
[[nodiscard]] MAYAFLUX_API VolumeReflow::Sink volume_sink(const std::shared_ptr<Buffers::VolumeGridBuffer>& volume);

} // namespace MayaFlux::Kriya
