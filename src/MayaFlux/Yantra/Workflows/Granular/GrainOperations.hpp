#pragma once

#include "MayaFlux/Yantra/OperationSpec/OperationRegistry.hpp"

/**
 * @file GrainOperations.hpp
 * @brief The call that adds Granular's operations to a registry.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @brief Add the scatter, the contour and the grain sorter, each for a group of regions and for segments.
 *
 * They are not in make_default_registry(), so a program that does not use Granular carries none of them, and
 * nothing adds them unless this is called. Made here, in the library, each operation's settings are described
 * where explain() matches their notes. Adding one with registry.add<>() in your own code works as well, but
 * describes its settings in your module.
 *
 * @code
 * auto registry = make_default_registry();
 * Granular::add_operations(registry);
 * @endcode
 */
MAYAFLUX_API void add_operations(OperationRegistry& registry);

}
