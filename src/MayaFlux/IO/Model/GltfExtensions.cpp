#include "GltfExtensions.hpp"

#include "GltfDocument.hpp"

#include "MayaFlux/IO/Image/FFmpegImageWriter.hpp"
#include "MayaFlux/IO/Image/ImageReader.hpp"
#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"

#include "MayaFlux/Journal/Archivist.hpp"


namespace MayaFlux::IO::Detail {

namespace {

    constexpr const char* k_iridescence = "KHR_materials_iridescence";
    constexpr const char* k_dispersion = "KHR_materials_dispersion";
    constexpr const char* k_specular = "KHR_materials_specular";
    constexpr const char* k_transform = "KHR_texture_transform";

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
            uri = data_uri("image/png", png);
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
        const auto [document, binary] = read_gltf_document(file);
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
        auto [document, binary] = read_gltf_document(file);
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
        use_gltf_extensions(document, used);
        return write_gltf_document(file, document, std::move(binary));
    } catch (const nlohmann::json::exception& e) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "write_gltf_extensions: '{}': {}", file, e.what());
        return false;
    }
}

} // namespace MayaFlux::IO::Detail
