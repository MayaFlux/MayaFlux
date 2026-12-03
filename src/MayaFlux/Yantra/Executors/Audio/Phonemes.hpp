#pragma once

#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"

#include <bit>

/**
 * @file Phonemes.hpp
 * @brief The ARPABET phonemes of English and the families they are articulated in.
 */

namespace MayaFlux::Yantra {

/**
 * @enum Phoneme
 * @brief The 39 ARPABET phonemes, named as written and in alphabetical order.
 *
 * The value is the class index a phoneme network gives that phoneme, and the
 * name is its spelling, so Reflect::enum_to_string and
 * Reflect::string_to_enum convert both ways.
 */
enum class Phoneme : uint8_t {
    AA,
    AE,
    AH,
    AO,
    AW,
    AY,
    B,
    CH,
    D,
    DH,
    EH,
    ER,
    EY,
    F,
    G,
    HH,
    IH,
    IY,
    JH,
    K,
    L,
    M,
    N,
    NG,
    OW,
    OY,
    P,
    R,
    S,
    SH,
    T,
    TH,
    UH,
    UW,
    V,
    W,
    Y,
    Z,
    ZH
};

/**
 * @enum PhonemeFamily
 * @brief How a phoneme is articulated, as the CMU pronouncing dictionary classes the ARPABET phonemes.
 *
 * Flags, so several combine with |. A family is read off the recognised
 * phoneme. It is not a separate prediction of a network.
 */
enum class PhonemeFamily : uint8_t {
    NONE = 0, ///< No family: a class that is not a phoneme
    VOWEL = 1 << 0, ///< AA AE AH AO AW AY EH ER EY IH IY OW OY UH UW
    STOP = 1 << 1, ///< B D G K P T
    AFFRICATE = 1 << 2, ///< CH JH
    FRICATIVE = 1 << 3, ///< DH F S SH TH V Z ZH
    ASPIRATE = 1 << 4, ///< HH
    NASAL = 1 << 5, ///< M N NG
    LIQUID = 1 << 6, ///< L R
    SEMIVOWEL = 1 << 7 ///< W Y
};

MF_BITMASK_OPERATORS(PhonemeFamily)

/** @brief Columns of a per family table: one for each family and a last one for NONE. */
inline constexpr size_t phoneme_family_columns { 9 };

/** @brief Column of a single family, in the order the families are declared, NONE last. */
[[nodiscard]] constexpr size_t family_column(PhonemeFamily family) noexcept
{
    return family == PhonemeFamily::NONE
        ? phoneme_family_columns - 1
        : static_cast<size_t>(std::countr_zero(static_cast<uint8_t>(family)));
}

/** @brief The family a phoneme belongs to. */
[[nodiscard]] constexpr PhonemeFamily family_of(Phoneme phoneme) noexcept
{
    using enum Phoneme;
    switch (phoneme) {
    case AA:
    case AE:
    case AH:
    case AO:
    case AW:
    case AY:
    case EH:
    case ER:
    case EY:
    case IH:
    case IY:
    case OW:
    case OY:
    case UH:
    case UW:
        return PhonemeFamily::VOWEL;
    case B:
    case D:
    case G:
    case K:
    case P:
    case T:
        return PhonemeFamily::STOP;
    case CH:
    case JH:
        return PhonemeFamily::AFFRICATE;
    case DH:
    case F:
    case S:
    case SH:
    case TH:
    case V:
    case Z:
    case ZH:
        return PhonemeFamily::FRICATIVE;
    case HH:
        return PhonemeFamily::ASPIRATE;
    case M:
    case N:
    case NG:
        return PhonemeFamily::NASAL;
    case L:
    case R:
        return PhonemeFamily::LIQUID;
    case W:
    case Y:
        return PhonemeFamily::SEMIVOWEL;
    }
    return PhonemeFamily::NONE;
}

}

template <>
struct magic_enum::customize::enum_range<MayaFlux::Yantra::PhonemeFamily> {
    static constexpr bool is_flags = true;
};

namespace MayaFlux::Yantra {

/**
 * @brief Phonemes written as text, the way a transcription is written.
 *
 * Words are separated by white space. A phoneme is its ARPABET symbol in
 * capitals, "HH AH L OW". A family name, in any case, stands for all of its
 * phonemes, "S SH nasal".
 *
 * @return The phonemes in the order written, or nothing when a word is neither.
 */
[[nodiscard]] inline std::optional<std::vector<Phoneme>> phonemes_from_text(std::string_view text)
{
    constexpr std::string_view space = " \t\r\n";
    std::vector<Phoneme> out;
    for (size_t at = text.find_first_not_of(space); at != std::string_view::npos; at = text.find_first_not_of(space, at)) {
        const size_t end = std::min<size_t>(text.find_first_of(space, at), text.size());
        const auto word = text.substr(at, end - at);
        at = end;

        if (const auto phoneme = Reflect::string_to_enum<Phoneme>(word)) {
            out.push_back(*phoneme);
            continue;
        }
        const auto family = Reflect::string_to_enum_case_insensitive<PhonemeFamily>(word);
        const size_t before = out.size();
        for (const auto member : Reflect::get_enum_values<Phoneme>()) {
            if (family && family_of(member) == *family) {
                out.push_back(member);
            }
        }
        if (out.size() == before) {
            return std::nullopt;
        }
    }
    return out;
}

}
