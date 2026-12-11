#pragma once

#include "MayaFlux/Kinesis/Vision/LabelVocabulary.hpp"
#include "MayaFlux/Transitive/Reflect/Describe.hpp"

/**
 * @file LabelNames.hpp
 * @brief The names of the classes a learned Vision step can name.
 *
 * A result carries class indices. These turn an index into a name and a name into an
 * index, from the files fetch_assets.py places beside the weights.
 */

namespace MayaFlux::Yantra {

/**
 * @struct LabelNamesFile
 * @brief The part of a label file that is read: the id2label object a Hugging Face config holds.
 *
 * Its member name is the key of the file, read by IO::JSONSerializer, which leaves every other key of the
 * file alone. The object maps a class index written as a decimal string to the class's name.
 */
struct LabelNamesFile {
    std::map<std::string, std::string> id2label;
};

MF_DESCRIBE(LabelNamesFile)

/**
 * @brief Where the names of a vocabulary are read from when no path is given.
 *
 * ImageNet1k and Ade20k are JSON files in the layout of a Hugging Face config, an
 * id2label object from the class index written as a decimal string to its name,
 * under data/tensors. Voc2012 has no file: its 21 names are part of the library.
 *
 * @return The path, empty for Voc2012.
 */
[[nodiscard]] MAYAFLUX_API std::string default_label_path(Kinesis::Vision::LabelVocabulary vocabulary);

/**
 * @brief The name of every class of a vocabulary, in the order its heads score them.
 *
 * Names are as the source writes them with the surrounding whitespace removed. A class
 * known by several names has them in one string, joined by a comma and a space, as
 * the ImageNet file writes "tabby, tabby cat".
 *
 * @param vocabulary Which names.
 * @param path A JSON file as default_label_path describes, found as IO::JSONSerializer finds a path: as given, from
 *        the working directory or from the project root. Empty reads the default. Ignored for Voc2012.
 * @return label_count(vocabulary) names, the name of class k at index k.
 * @throws std::runtime_error When the file cannot be read or is not valid JSON, or its id2label does not name every class once.
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::string> read_label_names(
    Kinesis::Vision::LabelVocabulary vocabulary, const std::string& path = {});

/**
 * @brief The index of the class a name belongs to.
 *
 * A name matches a class when it equals the whole name of the class or one of the names
 * joined in it, ignoring case and surrounding whitespace. The first class that matches wins.
 *
 * @param names As read_label_names returns them.
 * @param name What to look for.
 * @return The class index, or nothing when no class has that name.
 */
[[nodiscard]] MAYAFLUX_API std::optional<uint32_t> find_label(const std::vector<std::string>& names, std::string_view name);

} // namespace MayaFlux::Yantra

#include "LabelNames.describe.hpp"
