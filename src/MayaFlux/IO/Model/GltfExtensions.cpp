#include "GltfExtensions.hpp"

#include "MayaFlux/IO/Image/FFmpegImageWriter.hpp"
#include "MayaFlux/IO/Image/ImageReader.hpp"
#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace MayaFlux::IO::Detail {

namespace {

    constexpr uint32_t k_glb_magic = 0x46546C67;
    constexpr uint32_t k_json_chunk = 0x4E4F534A;
    constexpr uint32_t k_binary_chunk = 0x004E4942;
    constexpr const char* k_iridescence = "KHR_materials_iridescence";
    constexpr const char* k_dispersion = "KHR_materials_dispersion";
    constexpr const char* k_specular = "KHR_materials_specular";
    constexpr const char* k_transform = "KHR_texture_transform";
    constexpr std::string_view k_digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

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

    std::string png_data_uri(std::span<const uint8_t> bytes)
    {
        std::string uri = "data:image/png;base64,";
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
    std::pair<nlohmann::json, std::vector<uint8_t>> read_document(const std::string& file)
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

    std::optional<Kakshya::MeshAssemblyTexture> texture_of(const nlohmann::json& document,
        const std::vector<uint8_t>& binary, const nlohmann::json& info)
    {
        const auto& texture = document.at("textures").at(info.at("index").get<size_t>());
        const auto& image = document.at("images").at(texture.at("source").get<size_t>());

        Kakshya::MeshAssemblyTexture out;
        const std::string uri = image.value("uri", std::string {});
        if (!uri.empty() && !uri.starts_with("data:")) {
            out.path = uri;
        } else if (!uri.empty()) {
            const auto bytes = data_uri_bytes(uri);
            auto pixels = bytes.empty() ? std::nullopt : ImageReader::load_from_memory(bytes.data(), bytes.size());
            if (!pixels) {
                return std::nullopt;
            }
            out.path = "iridescence_data" + std::to_string(texture.at("source").get<size_t>());
            out.image = std::make_shared<const Kakshya::ImageData>(std::move(*pixels));
        } else if (image.contains("bufferView")) {
            const auto& view = document.at("bufferViews").at(image.at("bufferView").get<size_t>());
            const size_t offset = view.value("byteOffset", size_t { 0 });
            const size_t length = view.at("byteLength").get<size_t>();
            if (offset > binary.size() || length > binary.size() - offset) {
                return std::nullopt;
            }
            auto pixels = ImageReader::load_from_memory(binary.data() + offset, length);
            if (!pixels) {
                return std::nullopt;
            }
            out.path = "iridescence" + std::to_string(image.at("bufferView").get<size_t>());
            out.image = std::make_shared<const Kakshya::ImageData>(std::move(*pixels));
        } else {
            return std::nullopt;
        }

        if (texture.contains("sampler")) {
            const auto& sampler = document.at("samplers").at(texture.at("sampler").get<size_t>());
            const auto wrap = [&sampler](const char* key) {
                const int mode = sampler.value(key, 10497);
                if (mode == 33071) {
                    return Kakshya::MeshAssemblyWrap::Clamp;
                }
                return mode == 33648 ? Kakshya::MeshAssemblyWrap::Mirror : Kakshya::MeshAssemblyWrap::Repeat;
            };
            out.wrap_u = wrap("wrapS");
            out.wrap_v = wrap("wrapT");
        }

        out.uv_set = info.value("texCoord", 0U);
        const auto extensions = info.value("extensions", nlohmann::json::object());
        if (extensions.contains("KHR_texture_transform")) {
            const auto& placed = extensions.at("KHR_texture_transform");
            const auto offset = placed.value("offset", std::array<float, 2> { 0.0F, 0.0F });
            const auto scale = placed.value("scale", std::array<float, 2> { 1.0F, 1.0F });
            const float turn = placed.value("rotation", 0.0F);
            const float c = std::cos(turn);
            const float s = std::sin(turn);
            out.transform = Kakshya::MeshAssemblyUvTransform {
                .linear = glm::mat2(c, s, -s, c) * glm::mat2(scale[0], 0.0F, 0.0F, scale[1]),
                .offset = { offset[0], offset[1] }
            };
            out.uv_set = placed.value("texCoord", out.uv_set);
        }
        return out;
    }

    /**
     * @brief The texture reference of a map added to a document, null when the map
     *        holds nothing that can be written.
     */
    nlohmann::json add_map(nlohmann::json& document, const Kakshya::MeshAssemblyTexture& texture,
        const std::string& material)
    {
        std::string uri = texture.path;
        if (texture.image) {
            const auto png = FFmpegImageWriter::encode_png(*texture.image);
            if (png.empty()) {
                MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                    "write_gltf_extensions: a map of '{}' holds pixels that cannot be written as PNG", material);
                return nullptr;
            }
            uri = png_data_uri(png);
        }
        if (uri.empty()) {
            return nullptr;
        }

        const auto append = [&document](const char* list, nlohmann::json value) {
            auto& held = document[list];
            held.push_back(std::move(value));
            return held.size() - 1;
        };
        const auto wrap = [](Kakshya::MeshAssemblyWrap mode) {
            if (mode == Kakshya::MeshAssemblyWrap::Repeat) {
                return 10497;
            }
            return mode == Kakshya::MeshAssemblyWrap::Mirror ? 33648 : 33071;
        };
        const size_t image = append("images", { { "uri", std::move(uri) } });
        const size_t sampler = append("samplers",
            { { "wrapS", wrap(texture.wrap_u) }, { "wrapT", wrap(texture.wrap_v) } });
        nlohmann::json info { { "index", append("textures", { { "source", image }, { "sampler", sampler } }) } };

        if (texture.uv_set > 0) {
            info["texCoord"] = texture.uv_set;
        }
        if (texture.transform) {
            const glm::mat2& linear = texture.transform->linear;
            const float turn = std::atan2(linear[0].y, linear[0].x);
            const glm::vec2 across(-std::sin(turn), std::cos(turn));
            if (std::abs(glm::dot(linear[0], linear[1])) > 1e-4F * glm::length(linear[0]) * glm::length(linear[1])) {
                MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                    "write_gltf_extensions: the UV transform of a map of '{}' shears, which glTF cannot state", material);
            } else {
                info["extensions"][k_transform] = {
                    { "offset", { texture.transform->offset.x, texture.transform->offset.y } },
                    { "rotation", turn },
                    { "scale", { glm::length(linear[0]), glm::dot(linear[1], across) } }
                };
            }
        }
        return info;
    }

    /** @brief Add to a document what its materials leave out, returning the extensions named. */
    std::set<std::string> state_materials(nlohmann::json& document,
        const std::vector<Kakshya::MeshAssemblyMaterial>& materials)
    {
        std::set<std::string> used;
        auto& stated = document.at("materials");
        for (size_t index = 0; index < std::min(stated.size(), materials.size()); ++index) {
            const auto* surface = materials[index].facets.get<Kakshya::MeshAssemblySurface>();
            if (!surface) {
                continue;
            }
            const auto* held = materials[index].facets.get<Kakshya::MeshAssemblyMaps>();
            const auto maps = held ? *held : Kakshya::MeshAssemblyMaps {};
            auto& material = stated.at(index);
            const auto extension = [&](const char* name) -> nlohmann::json& {
                used.emplace(name);
                return material["extensions"][name];
            };

            if (surface->iridescence > 0.0F) {
                auto& film = extension(k_iridescence);
                film["iridescenceFactor"] = surface->iridescence;
                film["iridescenceIor"] = surface->iridescence_ior;
                film["iridescenceThicknessMinimum"] = surface->iridescence_thickness_min;
                film["iridescenceThicknessMaximum"] = surface->iridescence_thickness_max;
                const std::array<std::pair<const char*, const std::optional<Kakshya::MeshAssemblyTexture>*>, 2> films { {
                    { "iridescenceTexture", &maps.iridescence },
                    { "iridescenceThicknessTexture", &maps.iridescence_thickness },
                } };
                for (const auto& [key, map] : films) {
                    if (!*map) {
                        continue;
                    }
                    if (auto info = add_map(document, **map, materials[index].name); !info.is_null()) {
                        if (info.contains("extensions")) {
                            used.emplace(k_transform);
                        }
                        film[key] = std::move(info);
                    }
                }
            }
            if (surface->dispersion > 0.0F) {
                extension(k_dispersion)["dispersion"] = surface->dispersion;
            }
            if (surface->specular != 1.0F) {
                extension(k_specular)["specularFactor"] = surface->specular;
            }
        }
        return used;
    }

}

void read_gltf_extensions(const std::string& file,
    const std::vector<Kakshya::MeshAssemblyMaterial*>& materials)
{
    try {
        const auto [document, binary] = read_document(file);
        if (!document.is_object() || !document.contains("materials")) {
            return;
        }
        const auto& stated = document.at("materials");
        for (size_t index = 0; index < std::min(stated.size(), materials.size()); ++index) {
            auto* material = materials[index];
            const auto extensions = stated.at(index).value("extensions", nlohmann::json::object());
            const bool film = extensions.contains(k_iridescence);
            if (!material || (!film && !extensions.contains(k_dispersion))) {
                continue;
            }

            const auto* had = material->facets.get<Kakshya::MeshAssemblySurface>();
            auto surface = had ? *had : Kakshya::MeshAssemblySurface {};
            if (extensions.contains(k_dispersion)) {
                surface.dispersion = extensions.at(k_dispersion).value("dispersion", 0.0F);
            }
            if (!film) {
                material->facets.set(surface);
                continue;
            }

            const auto& held = extensions.at(k_iridescence);
            surface.iridescence = held.value("iridescenceFactor", 0.0F);
            surface.iridescence_ior = held.value("iridescenceIor", surface.iridescence_ior);
            surface.iridescence_thickness_min = held.value("iridescenceThicknessMinimum", surface.iridescence_thickness_min);
            surface.iridescence_thickness_max = held.value("iridescenceThicknessMaximum", surface.iridescence_thickness_max);
            material->facets.set(surface);

            const auto* held_maps = material->facets.get<Kakshya::MeshAssemblyMaps>();
            auto maps = held_maps ? *held_maps : Kakshya::MeshAssemblyMaps {};
            if (held.contains("iridescenceTexture")) {
                maps.iridescence = texture_of(document, binary, held.at("iridescenceTexture"));
            }
            if (held.contains("iridescenceThicknessTexture")) {
                maps.iridescence_thickness = texture_of(document, binary, held.at("iridescenceThicknessTexture"));
            }
            if (maps.iridescence || maps.iridescence_thickness) {
                material->facets.set(std::move(maps));
            }
        }
    } catch (const nlohmann::json::exception& e) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "read_gltf_extensions: '{}': {}", file, e.what());
    }
}

bool write_gltf_extensions(const std::string& file,
    const std::vector<Kakshya::MeshAssemblyMaterial>& materials)
{
    try {
        auto [document, binary] = read_document(file);
        if (!document.is_object()) {
            return false;
        }
        if (!document.contains("materials")) {
            return true;
        }
        const auto used = state_materials(document, materials);
        if (used.empty()) {
            return true;
        }

        auto& listed = document["extensionsUsed"];
        for (const auto& name : used) {
            if (std::find(listed.begin(), listed.end(), name) == listed.end()) {
                listed.push_back(name);
            }
        }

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
    } catch (const nlohmann::json::exception& e) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "write_gltf_extensions: '{}': {}", file, e.what());
        return false;
    }
}

} // namespace MayaFlux::IO::Detail
