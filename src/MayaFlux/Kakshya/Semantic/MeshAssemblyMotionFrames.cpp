#include "MeshAssemblyMotionFrames.hpp"

namespace MayaFlux::Kakshya {

namespace {

    /** Widen to a held sequence, whose last state lasts as long as the one before it. */
    void widen_held(const Kinesis::TimeSampling& times, size_t count, double& first, double& last, bool& any)
    {
        const auto from = times.time(0);
        const auto to = count > 1 ? times.time(count - 1) : std::nullopt;
        if (!from || !to) {
            return;
        }
        const double end = *to + (*to - times.time(count - 2).value_or(*to));
        first = any ? std::min(first, *from) : *from;
        last = any ? std::max(last, end) : end;
        any = true;
    }

    /** The rotation and the signed scales of a UV transform that does not shear. */
    std::pair<float, glm::vec2> uv_turn_and_scale(const MeshAssemblyUvTransform& transform)
    {
        const glm::mat2& linear = transform.linear;
        const float turn = std::atan2(linear[0].y, linear[0].x);
        const glm::vec2 across(-std::sin(turn), std::cos(turn));
        return { turn, { glm::length(linear[0]), glm::dot(linear[1], across) } };
    }

    /** A material takes a Uv value only for a map it holds. */
    void apply_track(MeshAssemblyMaterial& material, const MeshAssemblyTrack& track, const glm::vec4& value)
    {
        if (target_of(track.value) != MeshAssemblyTarget::Material) {
            return;
        }

        if (track.value >= MeshAssemblyValue::UvOffset) {
            const auto* held = material.facets.get<MeshAssemblyMaps>();
            if (!held) {
                return;
            }
            MeshAssemblyMaps maps = *held;
            auto* map = map_at(maps, track.map);
            if (!map || !*map) {
                return;
            }
            auto transform = (*map)->transform.value_or(MeshAssemblyUvTransform {});
            if (track.value == MeshAssemblyValue::UvOffset) {
                transform.offset = glm::vec2(value);
            } else {
                auto [turn, scale] = uv_turn_and_scale(transform);
                if (track.value == MeshAssemblyValue::UvRotation) {
                    turn = value.x;
                } else {
                    scale = glm::vec2(value);
                }
                const float c = std::cos(turn);
                const float s = std::sin(turn);
                transform.linear = glm::mat2(c, s, -s, c) * glm::mat2(scale.x, 0.0F, 0.0F, scale.y);
            }
            (*map)->transform = transform;
            material.facets.set(std::move(maps));
            return;
        }

        const auto* held = material.facets.get<MeshAssemblySurface>();
        MeshAssemblySurface surface = held ? *held : MeshAssemblySurface {};
        switch (track.value) {
        case MeshAssemblyValue::BaseColor:
            surface.base_color = value;
            break;
        case MeshAssemblyValue::Emissive:
            surface.emissive = glm::vec3(value);
            break;
        case MeshAssemblyValue::Metallic:
            surface.metallic = value.x;
            break;
        case MeshAssemblyValue::Roughness:
            surface.roughness = value.x;
            break;
        case MeshAssemblyValue::AlphaCutoff:
            surface.alpha_cutoff = value.x;
            break;
        case MeshAssemblyValue::NormalScale:
            surface.normal_scale = value.x;
            break;
        case MeshAssemblyValue::OcclusionStrength:
            surface.occlusion_strength = value.x;
            break;
        case MeshAssemblyValue::Ior:
            surface.ior = value.x;
            break;
        case MeshAssemblyValue::Transmission:
            surface.transmission = value.x;
            break;
        case MeshAssemblyValue::Thickness:
            surface.thickness = value.x;
            break;
        case MeshAssemblyValue::AttenuationDistance:
            surface.attenuation_distance = value.x;
            break;
        case MeshAssemblyValue::AttenuationColor:
            surface.attenuation_color = glm::vec3(value);
            break;
        case MeshAssemblyValue::Specular:
            surface.specular = value.x;
            break;
        case MeshAssemblyValue::SpecularColor:
            surface.specular_color = glm::vec3(value);
            break;
        case MeshAssemblyValue::Clearcoat:
            surface.clearcoat = value.x;
            break;
        case MeshAssemblyValue::ClearcoatRoughness:
            surface.clearcoat_roughness = value.x;
            break;
        case MeshAssemblyValue::ClearcoatNormalScale:
            surface.clearcoat_normal_scale = value.x;
            break;
        case MeshAssemblyValue::SheenColor:
            surface.sheen_color = glm::vec3(value);
            break;
        case MeshAssemblyValue::SheenRoughness:
            surface.sheen_roughness = value.x;
            break;
        case MeshAssemblyValue::Anisotropy:
            surface.anisotropy = value.x;
            break;
        case MeshAssemblyValue::AnisotropyRotation:
            surface.anisotropy_rotation = value.x;
            break;
        case MeshAssemblyValue::Iridescence:
            surface.iridescence = value.x;
            break;
        case MeshAssemblyValue::IridescenceIor:
            surface.iridescence_ior = value.x;
            break;
        case MeshAssemblyValue::IridescenceThicknessMin:
            surface.iridescence_thickness_min = value.x;
            break;
        case MeshAssemblyValue::IridescenceThicknessMax:
            surface.iridescence_thickness_max = value.x;
            break;
        case MeshAssemblyValue::Dispersion:
            surface.dispersion = value.x;
            break;
        default:
            break;
        }
        material.facets.set(surface);
    }

    void apply_track(MeshAssemblyLens& lens, const MeshAssemblyTrack& track, const glm::vec4& value)
    {
        switch (track.value) {
        case MeshAssemblyValue::LensVerticalAngle: {
            const double reach = std::tan(static_cast<double>(value.x) * 0.5);
            if (reach > 0.0) {
                lens.focal_length = lens.vertical_aperture * 10.0 / (2.0 * reach);
            }
            break;
        }
        case MeshAssemblyValue::LensWidth:
            lens.orthographic_width = value.x;
            break;
        case MeshAssemblyValue::LensNear:
            lens.near = value.x;
            break;
        case MeshAssemblyValue::LensFar:
            lens.far = value.x;
            break;
        default:
            break;
        }
    }

    void apply_track(MeshAssemblyLight& light, const MeshAssemblyTrack& track, const glm::vec4& value)
    {
        switch (track.value) {
        case MeshAssemblyValue::LightColor:
            light.color = glm::vec3(value);
            light.specular = glm::vec3(value);
            break;
        case MeshAssemblyValue::LightInnerCone:
            light.inner_cone = value.x;
            break;
        case MeshAssemblyValue::LightOuterCone:
            light.outer_cone = value.x;
            break;
        default:
            break;
        }
    }

    template <class Keyed>
    void widen(const std::optional<Keyed>& keys, double& first, double& last, bool& any)
    {
        if (!keys) {
            return;
        }
        first = any ? std::min(first, keys->first_time()) : keys->first_time();
        last = any ? std::max(last, keys->last_time()) : keys->last_time();
        any = true;
    }

}

std::shared_ptr<const MeshAssemblyMotionFrames> MeshAssemblyMotionFrames::create(
    const std::shared_ptr<const MeshAssemblyContainer>& assembly, size_t motion, Kinesis::OutOfRange policy)
{
    if (!assembly) {
        return nullptr;
    }
    const auto& motions = assembly->get_data().motions;
    if (motion >= motions.size() && !(motions.empty() && motion == 0)) {
        return nullptr;
    }

    double first = 0.0;
    double last = 0.0;
    bool any = false;
    if (motion < motions.size()) {
        for (const auto& channel : motions[motion].channels) {
            widen(channel.translation, first, last, any);
            widen(channel.rotation, first, last, any);
            widen(channel.scale, first, last, any);
        }
        for (const auto& weights : motions[motion].weights) {
            for (const auto& keys : weights.targets) {
                widen(std::optional<Kinesis::TimedValues<float>> { keys }, first, last, any);
            }
        }
    }
    std::unordered_set<uint64_t> keyed_sources;
    if (motion < motions.size()) {
        for (const auto& track : motions[motion].tracks) {
            if (track.value == MeshAssemblyValue::NodeVisible) {
                widen_held(track.keys.sampling(), track.keys.size(), first, last, any);
            }
            widen(std::optional { track.keys }, first, last, any);
        }
    }
    for (const auto& held : motions) {
        for (const auto& track : held.tracks) {
            const auto target = target_of(track.value);
            if (target == MeshAssemblyTarget::CameraSource || target == MeshAssemblyTarget::LightSource) {
                keyed_sources.insert(track.index);
            }
        }
    }
    if (const auto* visibility = assembly->get_data().facets.get<MeshAssemblyVisibility>()) {
        for (const auto& entry : visibility->entries) {
            if (entry.keys) {
                widen_held(entry.keys->sampling(), entry.keys->size(), first, last, any);
            }
        }
    }
    std::vector<std::pair<uint64_t, std::shared_ptr<const FrameSource<MeshAssemblyLens>>>> lensed;
    std::vector<std::pair<uint64_t, uint64_t>> shown;
    for (uint64_t row = 0; row < assembly->get_total_elements(); ++row) {
        const auto placement = assembly->placement(row);
        if (!placement || !placement->source) {
            continue;
        }
        if (keyed_sources.contains(*placement->source)) {
            shown.emplace_back(row, *placement->source);
        }
        if (auto frames = assembly->lens_frames(*placement->source)) {
            widen_held(frames->time_sampling(), frames->count(), first, last, any);
            lensed.emplace_back(row, std::move(frames));
        }
    }
    if (!any) {
        return nullptr;
    }

    auto made = std::shared_ptr<MeshAssemblyMotionFrames>(
        new MeshAssemblyMotionFrames(assembly, motion, policy, first, last));
    made->m_lensed = std::move(lensed);
    made->m_shown = std::move(shown);
    return made;
}

std::shared_ptr<const MeshAssemblyLocals> MeshAssemblyMotionFrames::sample(double time) const
{
    const auto& data = m_assembly->get_data();
    const bool moving = m_motion < data.motions.size();
    auto matrices = moving ? m_assembly->sample(m_motion, time, m_policy)
                           : std::optional { m_assembly->local_transforms() };
    if (!matrices) {
        return nullptr;
    }

    auto frame = resolve_world(*m_assembly, std::move(*matrices));
    std::vector<std::pair<uint64_t, bool>> visibility;
    if (moving) {
        for (const auto& track : data.motions[m_motion].tracks) {
            if (track.value != MeshAssemblyValue::NodeVisible) {
                continue;
            }
            if (const auto value = track.keys.sample(time, m_policy)) {
                visibility.emplace_back(track.index, value->x > 0.5F);
            }
        }
    }
    frame.hidden = m_assembly->hidden_rows(time, visibility);
    for (const auto& [row, lenses] : m_lensed) {
        const auto at = lenses->locate(time);
        if (const auto lens = at ? lenses->read(at->lower) : nullptr) {
            frame.lenses.emplace_back(row, *lens);
        }
    }
    if (!moving) {
        return std::make_shared<const MeshAssemblyLocals>(std::move(frame));
    }

    /** The entry of a list of (key, value) pairs for a key, added from @p rest when it has none. */
    const auto entry_of = [](auto& list, uint64_t key, const auto& rest) -> auto& {
        for (auto& entry : list) {
            if (entry.first == key) {
                return entry.second;
            }
        }
        return list.emplace_back(key, rest).second;
    };

    /** Every motion's tracks first, so what only another motion keys goes back to rest. */
    const auto visit = [&](const MeshAssemblyTrack& track, const std::optional<glm::vec4>& value) {
        const auto target = target_of(track.value);
        if (target == MeshAssemblyTarget::Material) {
            auto& material = entry_of(frame.materials, track.index, data.materials[track.index]);
            if (value) {
                apply_track(material, track, *value);
            }
            return;
        }
        for (const auto& [row, source] : m_shown) {
            if (source != track.index) {
                continue;
            }
            if (target == MeshAssemblyTarget::CameraSource) {
                auto& lens = entry_of(frame.lenses, row, *m_assembly->lens(source));
                if (value) {
                    apply_track(lens, track, *value);
                }
            } else if (target == MeshAssemblyTarget::LightSource) {
                auto& light = entry_of(frame.lights, row, *m_assembly->light(source));
                if (value) {
                    apply_track(light, track, *value);
                }
            }
        }
    };
    for (const auto& held : data.motions) {
        for (const auto& track : held.tracks) {
            visit(track, std::nullopt);
        }
    }
    for (const auto& track : data.motions[m_motion].tracks) {
        visit(track, track.keys.sample(time, m_policy));
    }
    for (const auto& weights : data.motions[m_motion].weights) {
        const auto placement = m_assembly->placement(weights.row);
        const auto* morphs = placement && placement->source
            ? data.sources[*placement->source].facets.get<MeshMorphTargets>()
            : nullptr;
        if (!morphs) {
            continue;
        }
        frame.weights.resize(m_assembly->get_total_elements());
        auto& row = frame.weights[weights.row];
        row.reserve(morphs->size());
        for (size_t t = 0; t < morphs->size(); ++t) {
            const auto value = t < weights.targets.size() ? weights.targets[t].sample(time, m_policy) : std::nullopt;
            row.push_back(value.value_or((*morphs)[t].second.front().weight));
        }
    }
    return std::make_shared<const MeshAssemblyLocals>(std::move(frame));
}

std::shared_ptr<const MeshAssemblyRestFrames> MeshAssemblyRestFrames::create(
    const std::shared_ptr<const MeshAssemblyContainer>& assembly)
{
    if (!assembly || assembly->get_total_elements() == 0) {
        return nullptr;
    }
    auto frame = resolve_world(*assembly, assembly->local_transforms());
    frame.hidden = assembly->hidden_rows();
    return std::shared_ptr<const MeshAssemblyRestFrames>(new MeshAssemblyRestFrames(
        std::make_shared<const MeshAssemblyLocals>(std::move(frame))));
}

} // namespace MayaFlux::Kakshya
