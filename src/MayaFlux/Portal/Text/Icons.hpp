#pragma once

#include "GlyphBitmap.hpp"

namespace MayaFlux::Portal::Text {

/**
 * @brief The icons that the text of a view may show in place of a word.
 */
enum class Icon : uint8_t {
    Play,
    Stop,
    ChevronUp,
    ChevronDown,
    Close,
    Pencil,
    Crosshair,
    Hand,
    Move,
    Beam,
    Marquee,
};

/**
 * @brief Look in a directory for a font of icons that is known, and register it as a fallback of the default font.
 *
 * Every TTF and OTF below the directory is read for its family name. Material Design Icons is taken
 * when there is one, else Material Symbols. Nothing is shipped with the library: a directory with no
 * known font leaves icon() empty, and a view shows its word. Fonts are put there by
 * scripts/fetch_assets.py from the entries of data/assets.json, or by the user.
 *
 * @param directory Where to look.
 * @return true when a font was registered, or one already had been. A directory already looked in is not looked in again; another one replaces the choice.
 * @pre set_default_font() has succeeded.
 */
MAYAFLUX_API bool load_icon_font(const std::string& directory = "data/fonts");

/**
 * @brief Let go of the icon font before the FreeType that holds it is shut down. Called by TypeFaceFoundry.
 */
MAYAFLUX_API void forget_icon_font();

/**
 * @brief The text that shows an icon, in UTF-8, once load_icon_font() has registered a font that has it.
 */
MAYAFLUX_API std::optional<std::string> icon(Icon which);

/**
 * @brief An icon rendered alone as coverage, centred in a square, for pictures that are not text.
 *
 * Empty where there is no icon font, as icon() is.
 *
 * @param size Side of the square in pixels, 8 to 256.
 */
MAYAFLUX_API std::optional<GlyphBitmap> icon_bitmap(Icon which, uint32_t size);

/**
 * @brief The text that shows an icon, or the word where there is no icon font.
 */
MAYAFLUX_API std::string icon_or(Icon which, std::string_view word);

} // namespace MayaFlux::Portal::Text
