#pragma once

#include "MayaFlux/Portal/Forma/Primitives/Editors.hpp"

/**
 * @file DefaultEditors.hpp
 * @brief The editors a workflow shows for a value when nothing else was said.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @brief A toggle for a bool, a dropdown for an enum, choices for flags, otherwise
 *        a text field. None for a value that cannot be written.
 */
[[nodiscard]] MAYAFLUX_API std::vector<Portal::Forma::Editor> default_editors(const Accessor& accessor);

} // namespace MayaFlux::Yantra::Common
