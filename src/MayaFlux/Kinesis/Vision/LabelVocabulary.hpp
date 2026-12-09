#pragma once

/**
 * @file LabelVocabulary.hpp
 * @brief The sets of class labels a learned Vision step can name.
 */

namespace MayaFlux::Kinesis::Vision {

/**
 * @enum LabelVocabulary
 * @brief Which fixed set of class labels a classification or class map uses.
 *
 * The enumerator is the identity of the set. Its class names are data read where the weights are, not a part of the value.
 */
enum class LabelVocabulary : uint8_t {
    ImageNet1k,
    Ade20k,
    Voc2012,
};

/**
 * @brief How many classes a vocabulary holds.
 */
[[nodiscard]] constexpr uint32_t label_count(LabelVocabulary vocabulary) noexcept
{
    switch (vocabulary) {
    case LabelVocabulary::ImageNet1k:
        return 1000;
    case LabelVocabulary::Ade20k:
        return 150;
    case LabelVocabulary::Voc2012:
        return 21;
    }
    return 0;
}

} // namespace MayaFlux::Kinesis::Vision
