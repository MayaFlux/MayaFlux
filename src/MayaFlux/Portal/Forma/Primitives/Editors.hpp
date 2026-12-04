#pragma once

#include "Present.hpp"

#include "MayaFlux/Portal/Text/InkPress.hpp"

/**
 * @file Editors.hpp
 * @brief The Forma primitives as Editor values for a presented tree.
 *
 * What a hand enters goes through Presented::enter(), in the value's own type,
 * so stages fed to Presented::value() see it.
 */

namespace MayaFlux::Portal::Forma {

/** @brief Geometry::toggle for a bool, flipped by a press. */
[[nodiscard]] MAYAFLUX_API Editor toggle_editor(
    glm::vec3 off = { 0.22F, 0.23F, 0.27F }, glm::vec3 on = { 0.2F, 0.6F, 0.42F });

/**
 * @brief A Dropdown of enumerator names, for an accessor whose facets hold the ControlType of an enum.
 *
 * Chooses by number, so one serves a C++ enum and a control slot holding one.
 * A value that is none of the enumerators is left as it is.
 */
[[nodiscard]] MAYAFLUX_API Editor dropdown_editor();

/**
 * @brief A single line TextField for any accessor that can decode text, taken on Enter.
 *
 * Text the accessor does not decode is dropped and the held value shown again.
 * The field shows the held value whenever it does not have focus.
 */
[[nodiscard]] MAYAFLUX_API Editor text_editor(Portal::Text::PressParams params = {
                                                  .color = { 0.92F, 0.92F, 0.94F, 1.F },
                                                  .background = { 0.1F, 0.1F, 0.12F, 1.F },
                                              });

} // namespace MayaFlux::Portal::Forma
