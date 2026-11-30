#include "GltfIridescence.hpp"

#include "MayaFlux/IO/Image/ImageReader.hpp"
#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace MayaFlux::IO::Detail {

namespace {

    constexpr uint32_t k_glb_magic = 0x46546C67;
    constexpr uint32_t k_json_chunk = 0x4E4F534A;
    constexpr const char* k_extension = "KHR_materials_iridescence";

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

}

void read_gltf_iridescence(const std::string& file,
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
            if (!material || !extensions.contains(k_extension)) {
                continue;
            }
            const auto& held = extensions.at(k_extension);

            const auto* had = material->facets.get<Kakshya::MeshAssemblySurface>();
            auto surface = had ? *had : Kakshya::MeshAssemblySurface {};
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
            "read_gltf_iridescence: '{}': {}", file, e.what());
    }
}

} // namespace MayaFlux::IO::Detail
