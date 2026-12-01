#include "GltfMotion.hpp"

#include "GltfDocument.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"

#include <charconv>
#include <fstream>

namespace MayaFlux::IO::Detail {

namespace {

    using Kakshya::MeshAssemblyTarget;
    using Kakshya::MeshAssemblyValue;
    using Json = nlohmann::json;

    constexpr const char* k_pointer = "KHR_animation_pointer";
    constexpr const char* k_visibility = "KHR_node_visibility";
    constexpr const char* k_lights = "KHR_lights_punctual";
    constexpr const char* k_uv = "KHR_texture_transform";
    constexpr int k_float = 5126;
    constexpr int k_unsigned_byte = 5121;

    /** @brief A value and where it sits below its material, camera or light. */
    struct Path {
        MeshAssemblyValue value;
        std::string_view below;
        uint32_t components;
    };

    constexpr std::array<Path, 26> k_material_paths { {
        { MeshAssemblyValue::BaseColor, "pbrMetallicRoughness/baseColorFactor", 4 },
        { MeshAssemblyValue::Emissive, "emissiveFactor", 3 },
        { MeshAssemblyValue::Metallic, "pbrMetallicRoughness/metallicFactor", 1 },
        { MeshAssemblyValue::Roughness, "pbrMetallicRoughness/roughnessFactor", 1 },
        { MeshAssemblyValue::AlphaCutoff, "alphaCutoff", 1 },
        { MeshAssemblyValue::NormalScale, "normalTexture/scale", 1 },
        { MeshAssemblyValue::OcclusionStrength, "occlusionTexture/strength", 1 },
        { MeshAssemblyValue::Ior, "extensions/KHR_materials_ior/ior", 1 },
        { MeshAssemblyValue::Transmission, "extensions/KHR_materials_transmission/transmissionFactor", 1 },
        { MeshAssemblyValue::Thickness, "extensions/KHR_materials_volume/thicknessFactor", 1 },
        { MeshAssemblyValue::AttenuationDistance, "extensions/KHR_materials_volume/attenuationDistance", 1 },
        { MeshAssemblyValue::AttenuationColor, "extensions/KHR_materials_volume/attenuationColor", 3 },
        { MeshAssemblyValue::Specular, "extensions/KHR_materials_specular/specularFactor", 1 },
        { MeshAssemblyValue::SpecularColor, "extensions/KHR_materials_specular/specularColorFactor", 3 },
        { MeshAssemblyValue::Clearcoat, "extensions/KHR_materials_clearcoat/clearcoatFactor", 1 },
        { MeshAssemblyValue::ClearcoatRoughness, "extensions/KHR_materials_clearcoat/clearcoatRoughnessFactor", 1 },
        { MeshAssemblyValue::ClearcoatNormalScale, "extensions/KHR_materials_clearcoat/clearcoatNormalTexture/scale", 1 },
        { MeshAssemblyValue::SheenColor, "extensions/KHR_materials_sheen/sheenColorFactor", 3 },
        { MeshAssemblyValue::SheenRoughness, "extensions/KHR_materials_sheen/sheenRoughnessFactor", 1 },
        { MeshAssemblyValue::Anisotropy, "extensions/KHR_materials_anisotropy/anisotropyStrength", 1 },
        { MeshAssemblyValue::AnisotropyRotation, "extensions/KHR_materials_anisotropy/anisotropyRotation", 1 },
        { MeshAssemblyValue::Iridescence, "extensions/KHR_materials_iridescence/iridescenceFactor", 1 },
        { MeshAssemblyValue::IridescenceIor, "extensions/KHR_materials_iridescence/iridescenceIor", 1 },
        { MeshAssemblyValue::IridescenceThicknessMin, "extensions/KHR_materials_iridescence/iridescenceThicknessMinimum", 1 },
        { MeshAssemblyValue::IridescenceThicknessMax, "extensions/KHR_materials_iridescence/iridescenceThicknessMaximum", 1 },
        { MeshAssemblyValue::Dispersion, "extensions/KHR_materials_dispersion/dispersion", 1 },
    } };

    /** @brief The texture references below a material, with the map position each feeds. */
    constexpr std::array<std::pair<std::string_view, uint32_t>, 19> k_texture_paths { {
        { "pbrMetallicRoughness/baseColorTexture", 0 },
        { "normalTexture", 1 },
        { "pbrMetallicRoughness/metallicRoughnessTexture", 2 },
        { "pbrMetallicRoughness/metallicRoughnessTexture", 3 },
        { "emissiveTexture", 4 },
        { "occlusionTexture", 5 },
        { "extensions/KHR_materials_transmission/transmissionTexture", 7 },
        { "extensions/KHR_materials_volume/thicknessTexture", 8 },
        { "extensions/KHR_materials_specular/specularTexture", 9 },
        { "extensions/KHR_materials_specular/specularColorTexture", 10 },
        { "extensions/KHR_materials_clearcoat/clearcoatTexture", 11 },
        { "extensions/KHR_materials_clearcoat/clearcoatRoughnessTexture", 12 },
        { "extensions/KHR_materials_clearcoat/clearcoatNormalTexture", 13 },
        { "extensions/KHR_materials_sheen/sheenColorTexture", 14 },
        { "extensions/KHR_materials_sheen/sheenRoughnessTexture", 15 },
        { "extensions/KHR_materials_anisotropy/anisotropyTexture", 16 },
        { "extensions/KHR_materials_iridescence/iridescenceTexture", 17 },
        { "extensions/KHR_materials_iridescence/iridescenceThicknessTexture", 18 },
        { "extensions/KHR_materials_diffuse_transmission/diffuseTransmissionTexture", Kakshya::k_assembly_maps },
    } };

    constexpr std::array<std::pair<MeshAssemblyValue, std::string_view>, 3> k_uv_parts { {
        { MeshAssemblyValue::UvOffset, "offset" },
        { MeshAssemblyValue::UvRotation, "rotation" },
        { MeshAssemblyValue::UvScale, "scale" },
    } };

    constexpr std::array<Path, 6> k_camera_paths { {
        { MeshAssemblyValue::LensVerticalAngle, "perspective/yfov", 1 },
        { MeshAssemblyValue::LensNear, "perspective/znear", 1 },
        { MeshAssemblyValue::LensFar, "perspective/zfar", 1 },
        { MeshAssemblyValue::LensWidth, "orthographic/xmag", 1 },
        { MeshAssemblyValue::LensNear, "orthographic/znear", 1 },
        { MeshAssemblyValue::LensFar, "orthographic/zfar", 1 },
    } };

    constexpr std::array<Path, 3> k_light_paths { {
        { MeshAssemblyValue::LightColor, "color", 3 },
        { MeshAssemblyValue::LightInnerCone, "spot/innerConeAngle", 1 },
        { MeshAssemblyValue::LightOuterCone, "spot/outerConeAngle", 1 },
    } };

    /** @brief The keys of one sampler, each value widened to four components. */
    struct Keyed {
        std::vector<double> times;
        std::vector<glm::vec4> values;
        std::vector<glm::vec4> in;
        std::vector<glm::vec4> out;
        Kinesis::KeyInterpolation mode { Kinesis::KeyInterpolation::Linear };
    };

    /** @brief The numbers of an accessor, normalised ones as the fractions they stand for. */
    std::optional<std::vector<float>> numbers_of(const Json& document, const std::vector<uint8_t>& binary,
        const std::filesystem::path& directory, size_t index)
    {
        const auto& accessor = document.at("accessors").at(index);
        if (accessor.contains("sparse") || !accessor.contains("bufferView")) {
            return std::nullopt;
        }
        const std::string type = accessor.at("type").get<std::string>();
        const size_t width = type == "SCALAR" ? 1 : type == "VEC2" ? 2
            : type == "VEC3"                                       ? 3
            : type == "VEC4"                                       ? 4
                                                                   : 0;
        const int component = accessor.at("componentType").get<int>();
        const size_t bytes = component == k_float || component == 5125 ? 4 : component == 5122 || component == 5123 ? 2
                                                                                                                    : 1;
        const auto& view = document.at("bufferViews").at(accessor.at("bufferView").get<size_t>());
        const auto& buffer = document.at("buffers").at(view.at("buffer").get<size_t>());

        std::vector<uint8_t> loaded;
        const std::vector<uint8_t>* held = &binary;
        if (const auto uri = buffer.value("uri", std::string {}); !uri.empty()) {
            if (uri.starts_with("data:")) {
                loaded = data_uri_bytes(uri);
            } else {
                std::ifstream stream(directory / uri, std::ios::binary);
                loaded.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
            }
            held = &loaded;
        }

        const size_t count = accessor.at("count").get<size_t>();
        const size_t stride = view.value("byteStride", width * bytes);
        const size_t start = view.value("byteOffset", size_t { 0 }) + accessor.value("byteOffset", size_t { 0 });
        if (width == 0 || count == 0 || start + (count - 1) * stride + width * bytes > held->size()) {
            return std::nullopt;
        }

        const bool normalised = accessor.value("normalized", false);
        std::vector<float> numbers;
        numbers.reserve(count * width);
        for (size_t element = 0; element < count; ++element) {
            for (size_t part = 0; part < width; ++part) {
                const uint8_t* at = held->data() + start + element * stride + part * bytes;
                const auto read = [at]<typename T>() {
                    T value {};
                    std::memcpy(&value, at, sizeof(T));
                    return value;
                };
                float number = 0.0F;
                switch (component) {
                case k_float:
                    number = read.template operator()<float>();
                    break;
                case 5120:
                    number = static_cast<float>(read.template operator()<int8_t>());
                    number = normalised ? std::max(number / 127.0F, -1.0F) : number;
                    break;
                case k_unsigned_byte:
                    number = static_cast<float>(read.template operator()<uint8_t>());
                    number = normalised ? number / 255.0F : number;
                    break;
                case 5122:
                    number = static_cast<float>(read.template operator()<int16_t>());
                    number = normalised ? std::max(number / 32767.0F, -1.0F) : number;
                    break;
                case 5123:
                    number = static_cast<float>(read.template operator()<uint16_t>());
                    number = normalised ? number / 65535.0F : number;
                    break;
                default:
                    number = static_cast<float>(read.template operator()<uint32_t>());
                    break;
                }
                numbers.push_back(number);
            }
        }
        return numbers;
    }

    /** @brief A sampler as keys of @p components numbers each. */
    std::optional<Keyed> keys_of(const Json& document, const std::vector<uint8_t>& binary,
        const std::filesystem::path& directory, const Json& sampler, uint32_t components)
    {
        const auto times = numbers_of(document, binary, directory, sampler.at("input").get<size_t>());
        const auto values = numbers_of(document, binary, directory, sampler.at("output").get<size_t>());
        const std::string mode = sampler.value("interpolation", std::string { "LINEAR" });
        const size_t per_key = mode == "CUBICSPLINE" ? 3 : 1;
        if (!times || !values || values->size() != times->size() * per_key * components) {
            return std::nullopt;
        }

        Keyed out;
        out.mode = mode == "STEP" ? Kinesis::KeyInterpolation::Step
            : mode == "CUBICSPLINE" ? Kinesis::KeyInterpolation::CubicSpline
                                    : Kinesis::KeyInterpolation::Linear;
        out.times.assign(times->begin(), times->end());
        for (size_t key = 0; key < times->size(); ++key) {
            for (size_t slot = 0; slot < per_key; ++slot) {
                glm::vec4 value(0.0F);
                for (uint32_t c = 0; c < components; ++c) {
                    value[static_cast<glm::length_t>(c)] = (*values)[(key * per_key + slot) * components + c];
                }
                if (per_key == 1 || slot == 1) {
                    out.values.push_back(value);
                } else {
                    (slot == 0 ? out.in : out.out).push_back(value);
                }
            }
        }
        return out;
    }

    template <typename T>
    std::optional<Kinesis::TimedValues<T>> timed(const Keyed& keyed, Kinesis::ValueKind kind = Kinesis::ValueKind::Plain)
    {
        auto sampling = Kinesis::TimeSampling::acyclic(keyed.times);
        if (!sampling) {
            return std::nullopt;
        }
        const auto narrowed = [](const std::vector<glm::vec4>& from) {
            std::vector<T> out;
            out.reserve(from.size());
            for (const auto& value : from) {
                out.push_back(T(value));
            }
            return out;
        };
        return Kinesis::TimedValues<T>::create({ .times = std::move(*sampling),
            .values = narrowed(keyed.values),
            .in_tangents = narrowed(keyed.in),
            .out_tangents = narrowed(keyed.out),
            .default_mode = keyed.mode,
            .kind = kind });
    }

    /**
     * @brief The product of a value and a factor, either of which may be keyed.
     *
     * One keyed alone keeps its keys as written. Both keyed are read together at the times of
     * either, linearly between them.
     */
    std::optional<Keyed> product(const std::optional<Keyed>& value, const glm::vec4& rest,
        const std::optional<Keyed>& factor, float rest_factor)
    {
        if (!factor) {
            if (!value) {
                return std::nullopt;
            }
            Keyed out = *value;
            for (auto* list : { &out.values, &out.in, &out.out }) {
                for (auto& held : *list) {
                    held *= rest_factor;
                }
            }
            return out;
        }
        if (!value) {
            Keyed out = *factor;
            for (auto* list : { &out.values, &out.in, &out.out }) {
                for (auto& held : *list) {
                    held = rest * held.x;
                }
            }
            return out;
        }

        const auto first = timed<glm::vec4>(*value);
        const auto second = timed<glm::vec4>(*factor);
        if (!first || !second) {
            return std::nullopt;
        }
        std::set<double> times(value->times.begin(), value->times.end());
        times.insert(factor->times.begin(), factor->times.end());

        Keyed out;
        for (const double time : times) {
            const auto a = first->sample(time, Kinesis::OutOfRange::Hold);
            const auto b = second->sample(time, Kinesis::OutOfRange::Hold);
            if (a && b) {
                out.times.push_back(time);
                out.values.push_back(*a * b->x);
            }
        }
        return out;
    }

    void add_track(Kakshya::MeshAssemblyMotion& motion, MeshAssemblyValue value, uint64_t index,
        uint32_t map, const Keyed& keyed)
    {
        if (auto keys = timed<glm::vec4>(keyed)) {
            motion.tracks.push_back({ .value = value, .index = index, .map = map, .keys = std::move(*keys) });
        }
    }

    /** @brief The weights a pointer keys for one row, by target. */
    using Weighted = std::map<size_t, Kinesis::TimedValues<float>>;

    /**
     * @brief The keys of @p count targets from one sampler, its numbers key by key and target by
     *        target within each, as glTF lays out weights.
     */
    std::vector<Kinesis::TimedValues<float>> weight_keys(const Json& document, const std::vector<uint8_t>& binary,
        const std::filesystem::path& directory, const Json& sampler, size_t count)
    {
        const auto times = numbers_of(document, binary, directory, sampler.at("input").get<size_t>());
        const auto values = numbers_of(document, binary, directory, sampler.at("output").get<size_t>());
        const std::string mode = sampler.value("interpolation", std::string { "LINEAR" });
        const size_t per_key = mode == "CUBICSPLINE" ? 3 : 1;
        std::vector<Kinesis::TimedValues<float>> out;
        if (!times || !values || count == 0 || values->size() != times->size() * per_key * count) {
            return out;
        }

        for (size_t target = 0; target < count; ++target) {
            std::array<std::vector<float>, 3> slots;
            for (size_t key = 0; key < times->size(); ++key) {
                for (size_t slot = 0; slot < per_key; ++slot) {
                    slots[per_key == 1 ? 1 : slot].push_back((*values)[(key * per_key + slot) * count + target]);
                }
            }
            auto sampling = Kinesis::TimeSampling::acyclic(std::vector<double>(times->begin(), times->end()));
            if (!sampling) {
                return {};
            }
            auto keys = Kinesis::TimedValues<float>::create({ .times = std::move(*sampling),
                .values = std::move(slots[1]),
                .in_tangents = std::move(slots[0]),
                .out_tangents = std::move(slots[2]),
                .default_mode = mode == "STEP" ? Kinesis::KeyInterpolation::Step
                    : per_key == 3             ? Kinesis::KeyInterpolation::CubicSpline
                                               : Kinesis::KeyInterpolation::Linear });
            if (!keys) {
                return {};
            }
            out.push_back(std::move(*keys));
        }
        return out;
    }

    /** @brief The morph targets of a row's source, or null. */
    const Kakshya::MeshMorphTargets* targets_of(const Kakshya::MeshAssemblyContainer& assembly, uint64_t row)
    {
        const auto placed = assembly.placement(row);
        return placed && placed->source
            ? assembly.get_data().sources[*placed->source].facets.get<Kakshya::MeshMorphTargets>()
            : nullptr;
    }

    /**
     * @brief Give a motion's rows the weights pointers keyed. A target none of them names keeps
     *        the keys the row had, or else holds the weight its shape rests at.
     */
    void add_weights(Kakshya::MeshAssemblyMotion& motion, const Kakshya::MeshAssemblyContainer& assembly,
        const std::map<uint64_t, Weighted>& keyed)
    {
        for (const auto& [row, by_target] : keyed) {
            const auto* targets = targets_of(assembly, row);
            if (!targets || by_target.empty()) {
                continue;
            }
            auto held = std::ranges::find(motion.weights, row, &Kakshya::MeshAssemblyWeights::row);
            if (held == motion.weights.end()) {
                motion.weights.push_back({ .row = row, .targets = {} });
                held = std::prev(motion.weights.end());
            }
            std::vector<Kinesis::TimedValues<float>> all;
            for (size_t t = 0; t < targets->size(); ++t) {
                if (const auto found = by_target.find(t); found != by_target.end()) {
                    all.push_back(found->second);
                } else if (t < held->targets.size()) {
                    all.push_back(held->targets[t]);
                } else {
                    const auto& shape = (*targets)[t].second;
                    auto still = Kinesis::TimedValues<float>::create(
                        { .times = Kinesis::TimeSampling::acyclic({ 0.0 }).value(),
                            .values = { shape.empty() ? 0.0F : shape.front().weight } });
                    all.push_back(std::move(*still));
                }
            }
            held->targets = std::move(all);
        }
    }

    /** @brief The node holding a camera or a light of the file. */
    std::string node_showing(const Json& document, size_t index, bool light)
    {
        for (const auto& node : document.value("nodes", Json::array())) {
            const auto extensions = node.value("extensions", Json::object());
            const bool shows = light
                ? extensions.contains(k_lights) && extensions.at(k_lights).value("light", size_t { 0 }) == index
                : node.contains("camera") && node.at("camera").get<size_t>() == index;
            if (shows) {
                return node.value("name", std::string {});
            }
        }
        return {};
    }

    /** @brief Give each node that shows a camera or a light the one the exporter left out. */
    bool state_views(Json& document, const Kakshya::MeshAssemblyContainer& assembly,
        std::span<const std::string> names, std::set<std::string>& used)
    {
        bool changed = false;
        for (uint64_t row = 0; row < std::min<uint64_t>(assembly.get_total_elements(), names.size()); ++row) {
            const auto source = assembly.placement(row)->source;
            const auto* lens = source ? assembly.lens(*source) : nullptr;
            const auto* light = source ? assembly.light(*source) : nullptr;
            if (!lens && !light) {
                continue;
            }
            for (auto& node : document.at("nodes")) {
                if (node.value("name", std::string {}) != names[row]) {
                    continue;
                }
                if (lens && !node.contains("camera")) {
                    Json camera;
                    const double aspect = static_cast<double>(lens->window.max.x - lens->window.min.x)
                        / static_cast<double>(lens->window.max.y - lens->window.min.y);
                    if (lens->orthographic_width > 0.0) {
                        camera["type"] = "orthographic";
                        camera["orthographic"] = { { "xmag", 0.5 * lens->orthographic_width },
                            { "ymag", 0.5 * lens->orthographic_width / aspect },
                            { "znear", lens->near }, { "zfar", lens->far } };
                    } else {
                        camera["type"] = "perspective";
                        camera["perspective"] = {
                            { "yfov", 2.0 * std::atan(lens->vertical_aperture * 10.0 / (2.0 * lens->focal_length)) },
                            { "aspectRatio", aspect }, { "znear", lens->near }, { "zfar", lens->far }
                        };
                    }
                    auto& cameras = document["cameras"];
                    cameras.push_back(std::move(camera));
                    node["camera"] = cameras.size() - 1;
                    changed = true;
                }
                const auto stated = node.value("extensions", Json::object());
                if (light && !stated.contains(k_lights)) {
                    using Kind = Kakshya::MeshAssemblyLightKind;
                    if (light->kind != Kind::Directional && light->kind != Kind::Point && light->kind != Kind::Spot) {
                        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                            "write_gltf_motions: the light '{}' is not written, as glTF has no kind for it", names[row]);
                        continue;
                    }
                    const float peak = std::max({ light->color.x, light->color.y, light->color.z });
                    const glm::vec3 color = peak > 0.0F ? light->color / peak : glm::vec3(1.0F);
                    Json held { { "type", light->kind == Kind::Directional ? "directional"
                                          : light->kind == Kind::Spot      ? "spot"
                                                                           : "point" },
                        { "color", { color.x, color.y, color.z } }, { "intensity", peak } };
                    if (light->kind == Kind::Spot && light->outer_cone > 0.0F) {
                        held["spot"] = { { "innerConeAngle", light->inner_cone }, { "outerConeAngle", light->outer_cone } };
                    }
                    auto& lights = document["extensions"][k_lights]["lights"];
                    lights.push_back(std::move(held));
                    node["extensions"][k_lights]["light"] = lights.size() - 1;
                    used.emplace(k_lights);
                    changed = true;
                }
            }
        }
        return changed;
    }

    std::optional<uint64_t> source_named(const Kakshya::MeshAssemblyContainer& assembly,
        const std::string& name, bool light)
    {
        const auto& sources = assembly.get_data().sources;
        for (size_t i = 0; !name.empty() && i < sources.size(); ++i) {
            if (sources[i].name == name && (light ? assembly.light(i) != nullptr : assembly.lens(i) != nullptr)) {
                return i;
            }
        }
        return std::nullopt;
    }

    /** @brief A pointer split into its collection, its index and what follows. */
    struct Pointer {
        std::string collection;
        size_t index {};
        std::string below;
    };

    std::optional<Pointer> split(std::string_view pointer)
    {
        constexpr std::string_view lights = "/extensions/KHR_lights_punctual/lights/";
        std::string collection;
        if (pointer.starts_with(lights)) {
            collection = "lights";
            pointer.remove_prefix(lights.size());
        } else {
            const size_t end = pointer.find('/', 1);
            if (!pointer.starts_with('/') || end == std::string_view::npos) {
                return std::nullopt;
            }
            collection = pointer.substr(1, end - 1);
            pointer.remove_prefix(end + 1);
        }
        const size_t slash = pointer.find('/');
        size_t index = 0;
        const auto read = std::from_chars(pointer.data(), pointer.data() + pointer.size(), index);
        if (slash == std::string_view::npos || read.ec != std::errc {} || read.ptr != pointer.data() + slash) {
            return std::nullopt;
        }
        return Pointer { std::move(collection), index, std::string(pointer.substr(slash + 1)) };
    }

}

Kakshya::MeshAssemblyVisibility read_gltf_motions(const std::string& file,
    const Kakshya::MeshAssemblyContainer& assembly,
    std::span<const std::optional<uint64_t>> materials,
    const std::unordered_map<std::string, std::vector<uint64_t>>& rows,
    std::vector<Kakshya::MeshAssemblyMotion>& motions)
{
    Kakshya::MeshAssemblyVisibility visibility;
    try {
        const auto [document, binary] = read_gltf_document(file);
        if (!document.is_object()) {
            return visibility;
        }
        const auto directory = std::filesystem::path(file).parent_path();
        const auto nodes = document.value("nodes", Json::array());

        const auto row_of = [&](size_t node) -> std::optional<uint64_t> {
            if (node >= nodes.size()) {
                return std::nullopt;
            }
            const auto found = rows.find(nodes[node].value("name", std::string {}));
            return found == rows.end() ? std::nullopt : std::optional<uint64_t> { found->second.front() };
        };

        for (size_t node = 0; node < nodes.size(); ++node) {
            const auto extensions = nodes[node].value("extensions", Json::object());
            if (!extensions.contains(k_visibility) || extensions.at(k_visibility).value("visible", true)) {
                continue;
            }
            if (const auto row = row_of(node)) {
                visibility.entries.push_back({ .row = *row, .visible = false, .keys = {} });
            }
        }

        const auto animations = document.value("animations", Json::array());
        for (size_t a = 0; a < animations.size(); ++a) {
            const auto& animation = animations[a];
            std::string name = animation.value("name", std::string {});
            if (name.empty()) {
                name = "animation_" + std::to_string(a);
            }

            Kakshya::MeshAssemblyMotion added { .name = name, .channels = {} };
            const auto existing = std::ranges::find(motions, name, &Kakshya::MeshAssemblyMotion::name);
            auto& motion = existing != motions.end() ? *existing : added;

            /** The value and factor of each emissive material and light, by index. */
            std::map<size_t, std::pair<std::optional<Keyed>, std::optional<Keyed>>> emissive;
            std::map<size_t, std::pair<std::optional<Keyed>, std::optional<Keyed>>> shining;
            std::map<uint64_t, Weighted> weighted;
            size_t unread = 0;

            /**
             * Read "weights" or "weights/N" for every row of each node in @p pointed,
             * whether the pointer named the node or its mesh.
             */
            const auto take_weights = [&](std::span<const size_t> pointed, std::string_view below, const Json& sampler) {
                constexpr std::string_view whole = "weights";
                std::optional<size_t> one;
                if (below != whole) {
                    size_t target = 0;
                    const auto digits = below.substr(std::min(below.size(), whole.size() + 1));
                    const auto read = std::from_chars(digits.data(), digits.data() + digits.size(), target);
                    if (!below.starts_with("weights/") || read.ec != std::errc {} || read.ptr != digits.data() + digits.size()) {
                        return false;
                    }
                    one = target;
                }

                bool taken = false;
                for (const size_t node : pointed) {
                    const auto found = node < nodes.size()
                        ? rows.find(nodes[node].value("name", std::string {}))
                        : rows.end();
                    if (found == rows.end()) {
                        continue;
                    }
                    for (const uint64_t row : found->second) {
                        const auto* targets = targets_of(assembly, row);
                        if (!targets || (one && *one >= targets->size())) {
                            continue;
                        }
                        auto keys = weight_keys(document, binary, directory, sampler, one ? 1 : targets->size());
                        for (size_t t = 0; t < keys.size(); ++t) {
                            weighted[row].insert_or_assign(one ? *one : t, std::move(keys[t]));
                            taken = true;
                        }
                    }
                }
                return taken;
            };

            for (const auto& channel : animation.at("channels")) {
                const auto target = channel.at("target");
                const auto extensions = target.value("extensions", Json::object());
                if (!extensions.contains(k_pointer)) {
                    continue;
                }
                const std::string stated = extensions.at(k_pointer).value("pointer", std::string {});
                const auto pointer = split(stated);
                const auto& sampler = animation.at("samplers").at(channel.at("sampler").get<size_t>());
                const auto keys = [&](uint32_t components) {
                    return keys_of(document, binary, directory, sampler, components);
                };
                bool taken = false;

                if (pointer && pointer->collection == "materials") {
                    const auto material = pointer->index < materials.size() ? materials[pointer->index] : std::nullopt;
                    if (!material) {
                        continue;
                    }
                    if (pointer->below == "extensions/KHR_materials_emissive_strength/emissiveStrength") {
                        emissive[pointer->index].second = keys(1);
                        taken = emissive[pointer->index].second.has_value();
                    } else if (pointer->below == "emissiveFactor") {
                        emissive[pointer->index].first = keys(3);
                        taken = emissive[pointer->index].first.has_value();
                    } else if (const auto path = std::ranges::find(k_material_paths, std::string_view(pointer->below), &Path::below);
                        path != k_material_paths.end()) {
                        if (const auto read = keys(path->components)) {
                            add_track(motion, path->value, *material, 0, *read);
                            taken = true;
                        }
                    } else {
                        for (const auto& [texture, map] : k_texture_paths) {
                            const std::string prefix = std::string(texture) + "/extensions/" + k_uv + "/";
                            if (map >= Kakshya::k_assembly_maps || !pointer->below.starts_with(prefix)) {
                                continue;
                            }
                            const auto part = pointer->below.substr(prefix.size());
                            for (const auto& [value, key] : k_uv_parts) {
                                if (part != key) {
                                    continue;
                                }
                                if (const auto read = keys(value == MeshAssemblyValue::UvRotation ? 1 : 2)) {
                                    add_track(motion, value, *material, map, *read);
                                    taken = true;
                                }
                            }
                        }
                    }
                } else if (pointer && pointer->collection == "cameras") {
                    const auto source = source_named(assembly, node_showing(document, pointer->index, false), false);
                    const auto path = std::ranges::find(k_camera_paths, std::string_view(pointer->below), &Path::below);
                    if (source && path != k_camera_paths.end()) {
                        if (auto read = keys(1)) {
                            if (path->value == MeshAssemblyValue::LensWidth) {
                                for (auto* list : { &read->values, &read->in, &read->out }) {
                                    for (auto& held : *list) {
                                        held *= 2.0F;
                                    }
                                }
                            }
                            add_track(motion, path->value, *source, 0, *read);
                            taken = true;
                        }
                    }
                } else if (pointer && pointer->collection == "lights") {
                    const auto source = source_named(assembly, node_showing(document, pointer->index, true), true);
                    if (!source) {
                    } else if (pointer->below == "intensity") {
                        shining[pointer->index].second = keys(1);
                        taken = shining[pointer->index].second.has_value();
                    } else if (pointer->below == "color") {
                        shining[pointer->index].first = keys(3);
                        taken = shining[pointer->index].first.has_value();
                    } else if (const auto path = std::ranges::find(k_light_paths, std::string_view(pointer->below), &Path::below);
                        path != k_light_paths.end()) {
                        if (const auto read = keys(1)) {
                            add_track(motion, path->value, *source, 0, *read);
                            taken = true;
                        }
                    }
                } else if (pointer && pointer->collection == "meshes") {
                    /** A mesh's weights are those of each node showing it that states none of its own. */
                    std::vector<size_t> showing;
                    for (size_t node = 0; node < nodes.size(); ++node) {
                        if (nodes[node].contains("mesh") && nodes[node].at("mesh").get<size_t>() == pointer->index
                            && !nodes[node].contains("weights")) {
                            showing.push_back(node);
                        }
                    }
                    taken = take_weights(showing, pointer->below, sampler);
                } else if (pointer && pointer->collection == "nodes" && pointer->below.starts_with("weights")) {
                    const std::array<size_t, 1> node { pointer->index };
                    taken = take_weights(node, pointer->below, sampler);
                } else if (pointer && pointer->collection == "nodes") {
                    const auto row = row_of(pointer->index);
                    if (!row) {
                    } else if (pointer->below == "extensions/KHR_node_visibility/visible") {
                        if (const auto read = keys(1)) {
                            add_track(motion, MeshAssemblyValue::NodeVisible, *row, 0, *read);
                            taken = true;
                        }
                    } else if (pointer->below == "translation" || pointer->below == "rotation" || pointer->below == "scale") {
                        auto held = std::ranges::find(motion.channels, *row, &Kakshya::MeshAssemblyChannel::row);
                        if (held == motion.channels.end()) {
                            motion.channels.push_back({ .row = *row });
                            held = std::prev(motion.channels.end());
                        }
                        const bool turning = pointer->below == "rotation";
                        if (const auto read = keys(turning ? 4 : 3)) {
                            if (turning) {
                                held->rotation = timed<glm::vec4>(*read, Kinesis::ValueKind::Rotation);
                            } else {
                                (pointer->below == "scale" ? held->scale : held->translation) = timed<glm::vec3>(*read);
                            }
                            taken = true;
                        }
                    }
                }
                if (!taken) {
                    ++unread;
                    MF_DEBUG(Journal::Component::IO, Journal::Context::FileIO,
                        "read_gltf_motions: '{}' of animation '{}' is not read", stated, name);
                }
            }

            for (const auto& [index, held] : emissive) {
                const auto& material = document.at("materials").at(index);
                const auto rest = material.value("emissiveFactor", std::array<float, 3> { 0.0F, 0.0F, 0.0F });
                const float strength = material.value("extensions", Json::object())
                                           .value("KHR_materials_emissive_strength", Json::object())
                                           .value("emissiveStrength", 1.0F);
                if (const auto both = product(held.first, { rest[0], rest[1], rest[2], 0.0F }, held.second, strength)) {
                    add_track(motion, MeshAssemblyValue::Emissive, *materials[index], 0, *both);
                }
            }
            for (const auto& [index, held] : shining) {
                const auto& light = document.at("extensions").at(k_lights).at("lights").at(index);
                const auto rest = light.value("color", std::array<float, 3> { 1.0F, 1.0F, 1.0F });
                const auto source = source_named(assembly, node_showing(document, index, true), true);
                if (const auto both = product(held.first, { rest[0], rest[1], rest[2], 0.0F }, held.second,
                        light.value("intensity", 1.0F))) {
                    add_track(motion, MeshAssemblyValue::LightColor, *source, 0, *both);
                }
            }

            add_weights(motion, assembly, weighted);

            if (unread > 0) {
                MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                    "read_gltf_motions: {} pointers of animation '{}' in '{}' are not read", unread, name, file);
            }
            if (existing == motions.end() && (!added.channels.empty() || !added.weights.empty() || !added.tracks.empty())) {
                motions.push_back(std::move(added));
            }
        }
    } catch (const nlohmann::json::exception& e) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "read_gltf_motions: '{}': {}", file, e.what());
    }
    return visibility;
}

bool write_gltf_motions(const std::string& file,
    const Kakshya::MeshAssemblyContainer& assembly, std::span<const std::string> names)
{
    try {
        auto [document, binary] = read_gltf_document(file);
        if (!document.is_object()) {
            return false;
        }
        const auto& data = assembly.get_data();
        std::set<std::string> used;
        bool changed = state_views(document, assembly, names, used);

        const auto node_of = [&](uint64_t row) -> std::optional<size_t> {
            const auto& nodes = document.at("nodes");
            for (size_t i = 0; row < names.size() && i < nodes.size(); ++i) {
                if (nodes[i].value("name", std::string {}) == names[row]) {
                    return i;
                }
            }
            return std::nullopt;
        };

        if (const auto* hidden = data.facets.get<Kakshya::MeshAssemblyVisibility>()) {
            for (const auto& entry : hidden->entries) {
                if (entry.visible) {
                    continue;
                }
                if (const auto node = node_of(entry.row)) {
                    document["nodes"][*node]["extensions"][k_visibility]["visible"] = false;
                    used.emplace(k_visibility);
                    changed = true;
                }
            }
        }

        /** Append numbers as their own buffer and answer the accessor reading them. */
        const auto accessor = [&document](std::span<const float> numbers, size_t width, int component) {
            std::vector<uint8_t> bytes;
            if (component == k_unsigned_byte) {
                for (const float number : numbers) {
                    bytes.push_back(number > 0.5F ? 1 : 0);
                }
            } else {
                bytes.resize(numbers.size_bytes());
                std::memcpy(bytes.data(), numbers.data(), bytes.size());
            }
            const auto append = [&document](const char* list, Json value) {
                auto& held = document[list];
                held.push_back(std::move(value));
                return held.size() - 1;
            };
            const size_t buffer = append("buffers",
                { { "byteLength", bytes.size() }, { "uri", data_uri("application/octet-stream", bytes) } });
            const size_t view = append("bufferViews",
                { { "buffer", buffer }, { "byteLength", bytes.size() } });
            const std::array<const char*, 4> types { "SCALAR", "VEC2", "VEC3", "VEC4" };
            Json made { { "bufferView", view }, { "componentType", component },
                { "count", numbers.size() / width }, { "type", types[width - 1] } };
            if (width == 1 && component == k_float) {
                const auto [low, high] = std::ranges::minmax(numbers);
                made["min"] = { low };
                made["max"] = { high };
            }
            return append("accessors", std::move(made));
        };

        for (size_t m = 0; m < data.motions.size(); ++m) {
            const auto& motion = data.motions[m];
            for (const auto& track : motion.tracks) {
                std::string pointer;
                uint32_t width = 1;
                float divisor = 1.0F;
                int component = k_float;
                const auto target = Kakshya::target_of(track.value);

                if (target == MeshAssemblyTarget::Material && track.index < document.value("materials", Json::array()).size()) {
                    auto& material = document["materials"][track.index];
                    const std::string base = "/materials/" + std::to_string(track.index) + "/";
                    if (track.value >= MeshAssemblyValue::UvOffset) {
                        const auto texture = std::ranges::find(k_texture_paths, track.map,
                            &std::pair<std::string_view, uint32_t>::second);
                        const auto part = std::ranges::find(k_uv_parts, track.value,
                            &std::pair<MeshAssemblyValue, std::string_view>::first);
                        if (texture != k_texture_paths.end()) {
                            const Json::json_pointer reference("/" + std::string(texture->first));
                            if (material.contains(reference)) {
                                auto& placed = material[reference]["extensions"][k_uv];
                                if (placed.is_null()) {
                                    placed = Json::object();
                                }
                                width = track.value == MeshAssemblyValue::UvRotation ? 1 : 2;
                                pointer = base + std::string(texture->first) + "/extensions/" + k_uv + "/"
                                    + std::string(part->second);
                                used.emplace(k_uv);
                            }
                        }
                    } else if (const auto path = std::ranges::find(k_material_paths, track.value, &Path::value);
                        path != k_material_paths.end()) {
                        const std::string below(path->below);
                        const size_t reference = below.find("Texture/");
                        if (reference == std::string::npos
                            || material.contains(Json::json_pointer("/" + below.substr(0, reference + 7)))) {
                            width = path->components;
                            pointer = base + below;
                            if (below.starts_with("extensions/")) {
                                used.emplace(below.substr(11, below.find('/', 11) - 11));
                            }
                        }
                        if (track.value == MeshAssemblyValue::Emissive) {
                            divisor = material.value("extensions", Json::object())
                                          .value("KHR_materials_emissive_strength", Json::object())
                                          .value("emissiveStrength", 1.0F);
                        }
                    }
                } else if (target == MeshAssemblyTarget::CameraSource || target == MeshAssemblyTarget::LightSource) {
                    const bool light = target == MeshAssemblyTarget::LightSource;
                    std::optional<size_t> node;
                    for (uint64_t row = 0; !node && row < assembly.get_total_elements(); ++row) {
                        if (assembly.placement(row)->source == track.index) {
                            node = node_of(row);
                        }
                    }
                    const auto held = node ? document.at("nodes").at(*node) : Json::object();
                    if (!light && held.contains("camera")) {
                        const size_t camera = held.at("camera").get<size_t>();
                        const bool flat = document.at("cameras").at(camera).contains("orthographic");
                        for (const auto& path : k_camera_paths) {
                            if (path.value == track.value && path.below.starts_with(flat ? "orthographic" : "perspective")) {
                                pointer = "/cameras/" + std::to_string(camera) + "/" + std::string(path.below);
                            }
                        }
                        divisor = track.value == MeshAssemblyValue::LensWidth ? 2.0F : 1.0F;
                    } else if (light && held.value("extensions", Json::object()).contains(k_lights)) {
                        const size_t index = held.at("extensions").at(k_lights).value("light", size_t { 0 });
                        if (const auto path = std::ranges::find(k_light_paths, track.value, &Path::value);
                            path != k_light_paths.end()) {
                            width = path->components;
                            pointer = "/extensions/" + std::string(k_lights) + "/lights/" + std::to_string(index)
                                + "/" + std::string(path->below);
                            if (track.value == MeshAssemblyValue::LightColor) {
                                divisor = document.at("extensions").at(k_lights).at("lights").at(index).value("intensity", 1.0F);
                            }
                        }
                    }
                } else if (target == MeshAssemblyTarget::Row) {
                    if (const auto node = node_of(track.index)) {
                        auto& stated = document["nodes"][*node]["extensions"][k_visibility];
                        if (stated.is_null()) {
                            stated = { { "visible", true } };
                        }
                        pointer = "/nodes/" + std::to_string(*node) + "/extensions/" + k_visibility + "/visible";
                        component = k_unsigned_byte;
                        used.emplace(k_visibility);
                    }
                }

                if (pointer.empty()) {
                    MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                        "write_gltf_motions: a track of motion '{}' has nowhere in '{}' to point, so it is left out",
                        motion.name, file);
                    continue;
                }

                const bool cubic = track.keys.in_tangents().size() == track.keys.size();
                const float over = divisor != 0.0F ? 1.0F / divisor : 1.0F;
                std::vector<float> times;
                std::vector<float> values;
                for (size_t key = 0; key < track.keys.size(); ++key) {
                    times.push_back(static_cast<float>(track.keys.sampling().time(key).value_or(0.0)));
                    const auto put = [&](const glm::vec4& value) {
                        for (uint32_t c = 0; c < width; ++c) {
                            values.push_back(value[static_cast<glm::length_t>(c)] * over);
                        }
                    };
                    if (cubic) {
                        put(track.keys.in_tangents()[key]);
                    }
                    put(track.keys.values()[key]);
                    if (cubic) {
                        put(track.keys.out_tangents()[key]);
                    }
                }

                const Json::json_pointer at(pointer);
                if (!document.contains(at) && !values.empty()) {
                    const size_t first = cubic ? width : 0;
                    if (width == 1) {
                        document[at] = values[first];
                    } else {
                        document[at] = std::vector<float>(values.begin() + static_cast<std::ptrdiff_t>(first),
                            values.begin() + static_cast<std::ptrdiff_t>(first + width));
                    }
                }

                const auto mode = track.keys.default_mode();
                const Json sampler {
                    { "input", accessor(times, 1, k_float) },
                    { "output", accessor(values, width, component) },
                    { "interpolation", mode == Kinesis::KeyInterpolation::Step ? "STEP" : cubic ? "CUBICSPLINE"
                                                                                                : "LINEAR" }
                };

                auto& animations = document["animations"];
                auto found = std::find_if(animations.begin(), animations.end(), [&motion](const Json& held) {
                    return held.value("name", std::string {}) == motion.name;
                });
                if (found == animations.end()) {
                    animations.push_back({ { "name", motion.name }, { "channels", Json::array() }, { "samplers", Json::array() } });
                    found = std::prev(animations.end());
                }
                (*found)["samplers"].push_back(sampler);
                (*found)["channels"].push_back({ { "sampler", (*found)["samplers"].size() - 1 },
                    { "target", { { "path", "pointer" }, { "extensions", { { k_pointer, { { "pointer", pointer } } } } } } } });
                used.emplace(k_pointer);
                changed = true;
            }
        }

        if (!changed) {
            return true;
        }
        use_gltf_extensions(document, used);
        return write_gltf_document(file, document, std::move(binary));
    } catch (const nlohmann::json::exception& e) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "write_gltf_motions: '{}': {}", file, e.what());
        return false;
    }
}

} // namespace MayaFlux::IO::Detail
