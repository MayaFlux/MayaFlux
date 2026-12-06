#include "Icons.hpp"

#include "FontFace.hpp"
#include "TypeFaceFoundry.hpp"
#include "TypeSetter.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <filesystem>

namespace MayaFlux::Portal::Text {

namespace {

    constexpr size_t k_icons = 5;

    /** A set of icons by the family that holds it, and where each of Icon lies in it. */
    struct IconSet {
        std::string_view family;
        std::array<uint32_t, k_icons> codepoints;
    };

    /** In order of preference. Codepoints are those of the fonts' own lists. */
    constexpr std::array<IconSet, 2> k_sets { {
        { "Material Design Icons", { 0xF040A, 0xF04DB, 0xF0143, 0xF0140, 0xF0156 } },
        { "Material Symbols", { 0xE037, 0xE047, 0xE5CE, 0xE5CF, 0xE5CD } },
    } };

    const IconSet* g_set {};
    std::string g_looked;

    /** Which of the sets a font file is, by family name, or k_sets.size(). */
    size_t set_of(const std::filesystem::path& file)
    {
        FontFace face;
        if (!face.load(file.string()) || !face.get_face()->family_name) {
            return k_sets.size();
        }
        const std::string_view family = face.get_face()->family_name;
        for (size_t i = 0; i < k_sets.size(); ++i) {
            if (family.starts_with(k_sets[i].family)) {
                return i;
            }
        }
        return k_sets.size();
    }

}

bool load_icon_font(const std::string& directory)
{
    if (g_looked == directory) {
        return g_set != nullptr;
    }
    if (!TypeFaceFoundry::instance().get_default_glyph_atlas()) {
        return false;
    }
    g_looked = directory;
    g_set = nullptr;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error)) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Icons: no directory '{}' (looked for in '{}'), views show words", directory,
            std::filesystem::absolute(directory, error).string());
        return false;
    }

    size_t best = k_sets.size();
    std::string chosen;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(directory, error)) {
        const auto extension = entry.path().extension().string();
        if (!entry.is_regular_file() || (extension != ".ttf" && extension != ".otf")) {
            continue;
        }
        if (const size_t found = set_of(entry.path()); found < best) {
            best = found;
            chosen = entry.path().string();
        }
    }
    if (best == k_sets.size() || !TypeFaceFoundry::instance().add_fallback_font(chosen)) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Icons: no known icon font in '{}', views show words", directory);
        return false;
    }
    g_set = &k_sets[best];
    MF_INFO(Journal::Component::Portal, Journal::Context::API,
        "Icons from '{}' ({})", chosen, g_set->family);
    return true;
}

std::optional<std::string> icon(Icon which)
{
    if (!g_set) {
        return std::nullopt;
    }
    return encode_utf8(g_set->codepoints[static_cast<size_t>(which)]);
}

std::string icon_or(Icon which, std::string_view word)
{
    auto text = icon(which);
    return text ? std::move(*text) : std::string(word);
}

} // namespace MayaFlux::Portal::Text
