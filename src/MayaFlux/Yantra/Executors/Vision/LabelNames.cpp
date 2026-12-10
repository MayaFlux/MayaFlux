#include "LabelNames.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/IO/JSONSerializer.hpp"
#include "MayaFlux/Transitive/Reflect/TextCodec.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Kinesis::Vision::label_count;
    using Kinesis::Vision::LabelVocabulary;

    constexpr std::array<std::string_view, 21> k_voc2012 {
        "background", "aeroplane", "bicycle", "bird", "boat", "bottle", "bus", "car", "cat", "chair", "cow",
        "diningtable", "dog", "horse", "motorbike", "person", "pottedplant", "sheep", "sofa", "train", "tvmonitor"
    };

    static_assert(k_voc2012.size() == label_count(LabelVocabulary::Voc2012));

    std::string_view trimmed(std::string_view text)
    {
        constexpr std::string_view blanks = " \t\r\n";
        const auto first = text.find_first_not_of(blanks);
        if (first == std::string_view::npos) {
            return {};
        }
        return text.substr(first, text.find_last_not_of(blanks) - first + 1);
    }

    [[noreturn]] void fail(const std::string& path, const std::string& reason)
    {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::FileIO,
            std::source_location::current(), "read_label_names: the names at '{}' {}", path, reason);
    }

}

std::string default_label_path(LabelVocabulary vocabulary)
{
    switch (vocabulary) {
    case LabelVocabulary::ImageNet1k:
        return "data/tensors/dinov2_vits14/imagenet1k_labels.json";
    case LabelVocabulary::Ade20k:
        return "data/tensors/ade20k_labels/ade20k_labels.json";
    case LabelVocabulary::Voc2012:
        break;
    }
    return {};
}

std::vector<std::string> read_label_names(LabelVocabulary vocabulary, const std::string& path)
{
    if (vocabulary == LabelVocabulary::Voc2012) {
        return { k_voc2012.begin(), k_voc2012.end() };
    }

    const std::string file = path.empty() ? default_label_path(vocabulary) : path;
    IO::JSONSerializer serializer;
    const auto parsed = serializer.read<LabelNamesFile>(file);
    if (!parsed) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::FileIO,
            std::source_location::current(),
            "read_label_names: the names at '{}' cannot be read: {}. Fetch them with scripts/fetch_assets.py, or give the path of the file",
            file, serializer.last_error());
    }

    const uint32_t count = label_count(vocabulary);
    if (parsed->id2label.size() != count) {
        fail(file, std::format("name {} classes, and a vocabulary of this kind has {}", parsed->id2label.size(), count));
    }
    std::vector<std::string> names(count);
    std::vector<bool> named(count, false);
    for (const auto& [key, name] : parsed->id2label) {
        const auto index = Reflect::parse_numbers<uint32_t>(key);
        if (!index || index->size() != 1 || index->front() >= count || named[index->front()]) {
            fail(file, std::format("name a class '{}', which is not one class of {} once", key, count));
        }
        names[index->front()] = std::string(trimmed(name));
        named[index->front()] = true;
    }
    return names;
}

std::optional<uint32_t> find_label(const std::vector<std::string>& names, std::string_view name)
{
    const std::string wanted = Reflect::to_lowercase(trimmed(name));
    if (wanted.empty()) {
        return std::nullopt;
    }
    for (size_t index = 0; index < names.size(); ++index) {
        const std::string whole = Reflect::to_lowercase(trimmed(names[index]));
        if (whole == wanted) {
            return static_cast<uint32_t>(index);
        }
        std::string_view rest = whole;
        for (size_t comma = rest.find(','); comma != std::string_view::npos; comma = rest.find(',')) {
            if (trimmed(rest.substr(0, comma)) == wanted) {
                return static_cast<uint32_t>(index);
            }
            rest.remove_prefix(comma + 1);
        }
        if (trimmed(rest) == wanted) {
            return static_cast<uint32_t>(index);
        }
    }
    return std::nullopt;
}

} // namespace MayaFlux::Yantra
