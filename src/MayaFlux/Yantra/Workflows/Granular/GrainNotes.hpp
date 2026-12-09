#pragma once

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

/**
 * @file GrainNotes.hpp
 * @brief What the settings of Granular's operations, and the records they leave, mean, for a view to say.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @brief Give every value of a tree, and of the trees below it, a Common::ConfigNote when it is a setting of one of
 *        Granular's operations or of the selector and sorter they use, or a column of the records they leave.
 *
 * Each value is found by the member it reads, not by its name or by the operation holding it, so any tree made of
 * those configs or records is explained wherever it is shown. A value that is none of these is left as it is. For
 * OperationsView::Explain and VoicedOptions::explain.
 *
 * @code
 * Voiced::VoicedOptions options;
 * options.explain = Granular::explain;
 * @endcode
 */
MAYAFLUX_API void explain(AccessorTree& tree);

} // namespace MayaFlux::Yantra::Granular
