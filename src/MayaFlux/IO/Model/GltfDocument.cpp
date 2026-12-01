#include "GltfDocument.hpp"

#include <fstream>

namespace MayaFlux::IO::Detail {

namespace {

    constexpr uint32_t k_glb_magic = 0x46546C67;
    constexpr uint32_t k_json_chunk = 0x4E4F534A;
    constexpr uint32_t k_binary_chunk = 0x004E4942;
    constexpr std::string_view k_digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

}

/** @brief The bytes a base64 data URI holds, empty for any other URI. */
std::vector<uint8_t> data_uri_bytes(std::string_view uri)
{
    const size_t comma = uri.find(',');
    if (!uri.starts_with("data:") || comma == std::string_view::npos
        || !uri.substr(0, comma).ends_with(";base64")) {
        return {};
    }

    std::vector<uint8_t> bytes;
    bytes.reserve((uri.size() - comma) / 4 * 3);
    uint32_t held = 0;
    uint32_t bits = 0;
    for (const char digit : uri.substr(comma + 1)) {
        if (digit == '=') {
            break;
        }
        const size_t value = k_digits.find(digit);
        if (value == std::string_view::npos) {
            return {};
        }
        held = (held << 6U) | static_cast<uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes.push_back(static_cast<uint8_t>(held >> bits));
        }
    }
    return bytes;
}

std::string data_uri(std::string_view media_type, std::span<const uint8_t> bytes)
{
    std::string uri = "data:" + std::string(media_type) + ";base64,";
    uri.reserve(uri.size() + (bytes.size() + 2) / 3 * 4);
    for (size_t at = 0; at < bytes.size(); at += 3) {
        const size_t left = bytes.size() - at;
        const uint32_t group = (static_cast<uint32_t>(bytes[at]) << 16U)
            | (left > 1 ? static_cast<uint32_t>(bytes[at + 1]) << 8U : 0U)
            | (left > 2 ? static_cast<uint32_t>(bytes[at + 2]) : 0U);
        uri += k_digits[(group >> 18U) & 63U];
        uri += k_digits[(group >> 12U) & 63U];
        uri += left > 1 ? k_digits[(group >> 6U) & 63U] : '=';
        uri += left > 2 ? k_digits[group & 63U] : '=';
    }
    return uri;
}

/** @brief The JSON of a glTF file and the binary chunk of a binary one. */
std::pair<nlohmann::json, std::vector<uint8_t>> read_gltf_document(const std::string& file)
{
    std::ifstream stream(file, std::ios::binary);
    std::vector<uint8_t> bytes { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };

    const auto word = [&bytes](size_t at) {
        uint32_t value {};
        std::memcpy(&value, bytes.data() + at, sizeof(value));
        return value;
    };
    if (bytes.size() < 20 || word(0) != k_glb_magic) {
        return { nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false), {} };
    }

    nlohmann::json json;
    std::vector<uint8_t> binary;
    for (size_t at = 12; at + 8 <= bytes.size();) {
        const size_t length = word(at);
        const uint32_t kind = word(at + 4);
        if (length > bytes.size() - at - 8) {
            break;
        }
        const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(at + 8);
        const auto end = begin + static_cast<std::ptrdiff_t>(length);
        if (kind == k_json_chunk) {
            json = nlohmann::json::parse(begin, end, nullptr, false);
        } else {
            binary.assign(begin, end);
        }
        at += 8 + length;
    }
    return { std::move(json), std::move(binary) };
}

bool write_gltf_document(const std::string& file, const nlohmann::json& document, std::vector<uint8_t> binary)
{
    std::array<char, 4> start {};
    std::ifstream(file, std::ios::binary).read(start.data(), start.size());
    const bool packed = std::string_view(start.data(), start.size()) == "glTF";

    std::string text = document.dump();
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    if (packed) {
        const auto word = [&stream](uint32_t value) {
            stream.write(reinterpret_cast<const char*>(&value), sizeof(value));
        };
        text.resize((text.size() + 3) / 4 * 4, ' ');
        binary.resize((binary.size() + 3) / 4 * 4, 0);
        const size_t chunk = binary.empty() ? 0 : 8 + binary.size();
        word(k_glb_magic);
        word(2);
        word(static_cast<uint32_t>(12 + 8 + text.size() + chunk));
        word(static_cast<uint32_t>(text.size()));
        word(k_json_chunk);
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!binary.empty()) {
            word(static_cast<uint32_t>(binary.size()));
            word(k_binary_chunk);
            stream.write(reinterpret_cast<const char*>(binary.data()), static_cast<std::streamsize>(binary.size()));
        }
    } else {
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    return stream.good();
}

void use_gltf_extensions(nlohmann::json& document, const std::set<std::string>& names)
{
    auto& listed = document["extensionsUsed"];
    for (const auto& name : names) {
        if (std::find(listed.begin(), listed.end(), name) == listed.end()) {
            listed.push_back(name);
        }
    }
}

} // namespace MayaFlux::IO::Detail
