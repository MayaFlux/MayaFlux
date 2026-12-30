#pragma once

#include "Present.hpp"

#include "MayaFlux/Portal/Text/InkPress.hpp"

/**
 * @file Grips.hpp
 * @brief The Forma primitives as Grip values for a presented tree.
 *
 * What a hand enters goes through Presented::enter(), in the value's own type,
 * so stages fed to Presented::value() see it.
 */

namespace MayaFlux::Portal::Forma {

/** @brief Geometry::toggle for a bool, flipped by a press. */
[[nodiscard]] MAYAFLUX_API Grip toggle_grip(
    glm::vec3 off = { 0.22F, 0.23F, 0.27F }, glm::vec3 on = { 0.2F, 0.6F, 0.42F });

/**
 * @brief A Dropdown of enumerator names, for an accessor whose facets hold the ControlType of an enum.
 *
 * Chooses by number, so one serves a C++ enum and a control slot holding one.
 * A value that is none of the enumerators is left as it is. Places nothing for
 * an accessor whose names combine, which choice_grip() takes.
 */
[[nodiscard]] MAYAFLUX_API Grip dropdown_grip();

/**
 * @brief Every name pressed on or off by itself, for a flag enum or a vector of an enum.
 *
 * Takes an accessor whose ControlType combines. A vector keeps its order and
 * gains what is chosen at its end.
 *
 * @param per_row Names side by side.
 */
[[nodiscard]] MAYAFLUX_API Grip choice_grip(uint32_t per_row = 4,
    glm::vec3 off = { 0.22F, 0.23F, 0.27F }, glm::vec3 on = { 0.2F, 0.6F, 0.42F });

/**
 * @brief A single line TextField for any accessor that can decode text, taken on Enter.
 *
 * Text the accessor does not decode is dropped and the held value shown again.
 * The field shows the held value whenever it does not have focus.
 */
[[nodiscard]] MAYAFLUX_API Grip text_grip(Portal::Text::PressParams params = {
                                                  .color = { 0.92F, 0.92F, 0.94F, 1.F },
                                                  .background = { 0.1F, 0.1F, 0.12F, 1.F },
                                              });

/**
 * @brief What a value is shown as: a floating number to six significant digits,
 *        anything else its text(). Entering and parsing keep the full text.
 */
[[nodiscard]] MAYAFLUX_API std::string shown_text(const Accessor& accessor);

/**
 * @brief The number a hand scrubbing from @p from by @p pixels means, in the accessor's type.
 *
 * A pixel moves it by a share of what it started at, so large and small values
 * both answer and no range is needed. Whole types move in whole steps and an
 * unsigned one stops at zero.
 *
 * @return Empty when the accessor holds no number that can be written.
 */
[[nodiscard]] MAYAFLUX_API std::any scrub_value(const Accessor& accessor, double from, double pixels);

/** @brief A number in the accessor's type, rounded and held at zero as that type needs. Empty otherwise. */
[[nodiscard]] MAYAFLUX_API std::any whole_aware_number(const Accessor& accessor, double number);

/**
 * @brief The number as text in a box, scrubbed by a left drag across it, for any
 *        writable number. Needs no range.
 * @param rows Height asked for, in rows.
 */
[[nodiscard]] MAYAFLUX_API Grip scrub_grip(float rows = 1.F, glm::vec3 background = { 0.17F, 0.19F, 0.25F });

/**
 * @brief Geometry::horizontal_fader over the accessor's ControlRange facet.
 *        Places nothing without one.
 */
[[nodiscard]] MAYAFLUX_API Grip fader_grip(float rows = 1.F);

/**
 * @brief Geometry::radial over the accessor's ControlRange facet, turned by a
 *        drag round its centre. Places nothing without one.
 */
[[nodiscard]] MAYAFLUX_API Grip radial_grip(float rows = 3.F);

/**
 * @brief The numbers of a listed accessor drawn, small in its row and large when pressed.
 *
 * Read only values are drawn too, so give it through PresentOptions::drawings.
 * Places nothing for an accessor that is not listed(). It writes the row's text:
 * the name and how many numbers there are.
 *
 * A left press opens or closes the large drawing. There the wheel zooms, a
 * middle drag pans and a right drag selects. Up to eight lines are drawn as
 * lines, more as cells coloured by value. A right press on another drawing made
 * by the same call lays its first line over the open one, each scaled to its own
 * range, and pressed again takes it away.
 *
 * Each line is scaled to its own lowest and highest value. An accessor carrying a ControlRange has
 * bars from zero on that range instead, so that its level can be seen. Values beyond it widen the
 * scale, with a line where the range ends.
 *
 * An accessor carrying the positions_along facet is placed along x by the numbers of the one
 * it names, and by index otherwise.
 *
 * @code
 * Forma::PresentOptions options;
 * options.drawings = [shape = Forma::shape_grip()](const Accessor&) { return std::vector { shape }; };
 * auto view = Forma::present(members(record), surface, options);
 * @endcode
 *
 * @param rows Height of the small drawing, in rows.
 * @param open_rows Height of the large one.
 */
[[nodiscard]] MAYAFLUX_API Grip shape_grip(float rows = 1.F, float open_rows = 8.F);

/**
 * @brief Facet of a listed accessor naming the one whose numbers give its positions.
 *
 * The value is that accessor's key, such as FacetMember<&S::positions>::id(),
 * found beside it in the same tree. It describes the values to whatever shows them.
 */
[[nodiscard]] MAYAFLUX_API const Facet<const void*>& positions_along();

} // namespace MayaFlux::Portal::Forma
