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
    if (const auto* visibility = assembly->get_data().facets.get<MeshAssemblyVisibility>()) {
        for (const auto& entry : visibility->entries) {
            if (entry.keys) {
                widen_held(entry.keys->sampling(), entry.keys->size(), first, last, any);
            }
        }
    }
    std::vector<std::pair<uint64_t, std::shared_ptr<const FrameSource<MeshAssemblyLens>>>> lensed;
    for (uint64_t row = 0; row < assembly->get_total_elements(); ++row) {
        const auto placement = assembly->placement(row);
        if (!placement || !placement->source) {
            continue;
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
    frame.hidden = m_assembly->hidden_rows(time);
    for (const auto& [row, lenses] : m_lensed) {
        const auto at = lenses->locate(time);
        if (const auto lens = at ? lenses->read(at->lower) : nullptr) {
            frame.lenses.emplace_back(row, *lens);
        }
    }
    if (!moving) {
        return std::make_shared<const MeshAssemblyLocals>(std::move(frame));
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
