#include "AudioSourceUtils.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/GlobalGraphicsInfo.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"
#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
#include "MayaFlux/Transitive/Memory/PendingQueue.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"
#include "MayaFlux/Yantra/Analyzers/EnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PhonemeAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/SpectralAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/StatisticalAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/WaveformAnalyzer.hpp"
#include "MayaFlux/Yantra/Extractors/SpeechSegmenter.hpp"
#include "MayaFlux/Yantra/Transformers/SpectralTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/TemporalTransformer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include <filesystem>

namespace MayaFlux::Yantra::Common {

const Facet<std::pair<uint64_t, uint64_t>>& replaces()
{
    static const Facet<std::pair<uint64_t, uint64_t>> key;
    return key;
}

namespace {

    template <typename Config>
    struct TransformerOf;
    template <>
    struct TransformerOf<SpectralTransformerConfig> {
        using type = SpectralTransformer<>;
    };
    template <>
    struct TransformerOf<TemporalTransformerConfig> {
        using type = TemporalTransformer<>;
    };
    template <>
    struct TransformerOf<MathematicalTransformerConfig> {
        using type = MathematicalTransformer<>;
    };
    template <>
    struct TransformerOf<ConvolutionTransformerConfig> {
        using type = ConvolutionTransformer<>;
    };

    template <typename Transformer, typename Config>
    Planar transformed(const Config& config, const Planar& given,
        const std::shared_ptr<Kakshya::DynamicSoundStream>& stream)
{
        Transformer transformer(config);
        const auto done = transformer.apply_operation(DataIO {
            std::vector<Kakshya::DataVariant>(given.begin(), given.end()), stream });
        Planar result;
        for (const auto& variant : done.data) {
            result.push_back(std::get<std::vector<double>>(variant));
        }
        return result;
    }

    void follow_pitch(TemporalTransformerConfig& config, const AudioSource& here, size_t first, size_t end)
{
        config.sample_rate = here.rate;
        for (size_t i = 0; i < here.pitch_at.size(); ++i) {
            if (here.pitch_at[i] >= first && here.pitch_at[i] < end) {
                config.contour_positions.push_back(here.pitch_at[i] - first);
                config.contour_frequencies.push_back(here.pitch_hz[i]);
                config.contour_confidence.push_back(here.pitch_sure[i]);
            }
        }
    }

}

std::vector<double> samples_of(const AudioSource& source, uint32_t channel)
{
    std::vector<double> samples(source.length, 0.0);
    source.stream->get_channel_frames(std::span<double>(samples), channel, 0);
    return samples;
}

std::pair<Planar, std::vector<uint64_t>> overlapped(
    const std::vector<std::pair<Stretch, const Planar*>>& parts, size_t channels, uint32_t crossfade)
{
    Planar mixed(channels);
    std::vector<uint64_t> offsets;
    bool open = false;
    uint64_t base = 0;
    uint64_t used = 0;
    uint64_t cluster_first = 0;
    uint64_t cluster_last = 0;
    for (const auto& [over, piece] : parts) {
        if (!open || over.first >= cluster_last) {
            base += used;
            used = 0;
            cluster_first = over.first;
            cluster_last = over.second;
            open = true;
        } else {
            cluster_last = std::max(cluster_last, over.second);
        }
        const uint64_t length = piece->empty() ? 0 : piece->front().size();
        const uint64_t at = base + (over.first - cluster_first);
        used = std::max(used, at + length - base);
        const auto weight = crossfade > 0 ? Kinesis::Discrete::trapezoid(length, crossfade) : std::vector<double> {};
        for (size_t channel = 0; channel < channels && channel < piece->size(); ++channel) {
            mixed[channel].resize(std::max<size_t>(mixed[channel].size(), at + length), 0.0);
            for (uint64_t k = 0; k < length; ++k) {
                mixed[channel][at + k] += (*piece)[channel][k] * (weight.empty() ? 1.0 : weight[k]);
            }
        }
        offsets.push_back(at);
    }
    return { std::move(mixed), std::move(offsets) };
}

std::vector<RenderFile> region_files(const AudioSource& source, const Kakshya::RegionGroup& group,
    const Common::SoundRenderConfig& config)
{
    std::vector<std::pair<Stretch, Planar>> given;
    std::vector<std::string> labels;
    for (const auto& region : group.regions) {
        if (const auto stretch = stretch_of(region, source.length)) {
            given.emplace_back(*stretch, read_frames(*source.stream, *stretch));
            labels.push_back(region.label.value_or(""));
        }
    }
    std::vector<RenderFile> out;
    if (given.empty()) {
        return out;
    }
    if (config.separate) {
        for (size_t i = 0; i < given.size(); ++i) {
            out.emplace_back(Common::render_name(config.path, labels[i], i), std::move(given[i].second), source.rate);
        }
    } else if (config.overlap_add) {
        std::vector<size_t> order(given.size());
        std::iota(order.begin(), order.end(), size_t { 0 });
        std::ranges::sort(order, {}, [&given](size_t i) { return given[i].first.first; });
        std::vector<std::pair<Stretch, const Planar*>> parts;
        for (const size_t i : order) {
            parts.emplace_back(given[i].first, &given[i].second);
        }
        out.emplace_back(config.path, overlapped(parts, given.front().second.size(), config.crossfade).first, source.rate);
    } else {
        out.emplace_back(config.path, joined(given), source.rate);
    }
    return out;
}

std::optional<std::vector<RenderFile>> lane_files(
    const std::vector<std::shared_ptr<AudioSource>>& lanes, const Common::SoundRenderConfig& config, std::string& why)
{
    std::vector<RenderFile> out;
    if (lanes.empty()) {
        why = "there is no lane to render";
        return std::nullopt;
    }
    if (config.separate || lanes.size() == 1) {
        for (size_t i = 0; i < lanes.size(); ++i) {
            out.emplace_back(lanes.size() == 1 ? config.path : Common::render_name(config.path, lanes[i]->name, i),
                read_frames(*lanes[i]->stream, { 0, lanes[i]->length }), lanes[i]->rate);
        }
        return out;
    }
    Planar whole;
    for (const auto& lane : lanes) {
        auto all = read_frames(*lane->stream, { 0, lane->length });
        if (whole.empty()) {
            whole = std::move(all);
        } else if (all.size() != whole.size() || lane->rate != lanes.front()->rate) {
            why = "lanes of other channel counts or rates cannot be joined into one file";
            return std::nullopt;
        } else {
            for (size_t channel = 0; channel < whole.size(); ++channel) {
                whole[channel].insert(whole[channel].end(), all[channel].begin(), all[channel].end());
            }
        }
    }
    out.emplace_back(config.path, std::move(whole), lanes.front()->rate);
    return out;
}

std::vector<std::vector<double>> pitch_moved(std::vector<std::vector<double>> out, const AudioSource& here)
{
    if (!here.target.drawn || here.pitch_at.empty()) {
        return out;
    }
    TemporalTransformerConfig config;
    config.operation = TemporalOperation::PITCH_SYNCHRONOUS;
    config.sample_rate = here.rate;
    for (size_t i = 0; i < here.pitch_at.size(); ++i) {
        config.contour_positions.push_back(here.pitch_at[i]);
        config.contour_frequencies.push_back(here.pitch_hz[i]);
        config.contour_confidence.push_back(here.pitch_sure[i]);
        const auto wanted = here.target.at(here.pitch_at[i]);
        config.contour_targets.push_back(wanted ? std::exp2(*wanted) : 0.0);
    }
    TemporalTransformer<> shift(config);
    const auto moved = shift.apply_operation(DataIO {
        std::vector<Kakshya::DataVariant>(out.begin(), out.end()), here.stream });
    for (size_t channel = 0; channel < out.size() && channel < moved.data.size(); ++channel) {
        out[channel] = std::get<std::vector<double>>(moved.data[channel]);
    }
    return out;
}

std::vector<std::vector<double>> level_applied(std::vector<std::vector<double>> out, const AudioSource& here)
{
    for (auto& channel : out) {
        for (size_t i = 0; i < channel.size(); ++i) {
            if (const auto gain = here.level.at(i)) {
                channel[i] *= *gain;
            }
        }
    }
    return out;
}

Planar edited(Planar out, const AudioSource& here, std::span<const Kakshya::Region> edits)
{
    for (const auto& region : edits) {
        const auto* configs = region.get<std::vector<Common::EditConfig>>();
        const auto stretch = stretch_of(region, out.empty() ? 0 : out.front().size());
        if (!configs || !stretch) {
            continue;
        }
        for (const auto& one : *configs) {
            std::visit([&](const auto& pointer) {
                if (!pointer) {
                    return;
                }
                using Config = std::decay_t<decltype(*pointer)>;
                Config config = *pointer;
                bool whole = false;
                size_t first = stretch->first;
                size_t end = stretch->second;
                if constexpr (std::is_same_v<Config, SpectralTransformerConfig>) {
                    whole = static_cast<SpectralOperation>(config.operation) == SpectralOperation::SELECTION_GAIN;
                    first = static_cast<size_t>(std::max(config.selection_first, 0.0));
                    end = static_cast<size_t>(std::max(config.selection_end, 0.0)) + 1;
                }
                if constexpr (std::is_same_v<Config, TemporalTransformerConfig>) {
                    if (static_cast<TemporalOperation>(config.operation) == TemporalOperation::PITCH_SYNCHRONOUS
                        && config.contour_positions.empty()) {
                        follow_pitch(config, here, first, end);
                    }
                }

                Planar given;
                for (const auto& channel : out) {
                    if (whole) {
                        given.push_back(channel);
                    } else {
                        const size_t from = std::min(first, channel.size());
                        given.emplace_back(channel.begin() + static_cast<std::ptrdiff_t>(from),
                            channel.begin() + static_cast<std::ptrdiff_t>(std::min(std::max(end, from), channel.size())));
                    }
                }
                const auto result = transformed<typename TransformerOf<Config>::type>(config, given, here.stream);
                for (size_t channel = 0; channel < out.size() && channel < result.size(); ++channel) {
                    if (whole) {
                        out[channel] = result[channel];
                    } else {
                        const size_t from = std::min(first, out[channel].size());
                        const size_t to = std::min(std::max(end, from), out[channel].size());
                        out[channel].erase(out[channel].begin() + static_cast<std::ptrdiff_t>(from),
                            out[channel].begin() + static_cast<std::ptrdiff_t>(to));
                        out[channel].insert(out[channel].begin() + static_cast<std::ptrdiff_t>(from),
                            result[channel].begin(), result[channel].end());
                    }
                }
            },
                one);
        }
    }
    return out;
}

Common::EditConfig default_config(const std::pair<uint8_t, uint8_t>& code, const AudioSource& here,
    const Kakshya::Region& region)
{
    switch (code.first) {
    case 0: {
        const double bin_hz = here.rate / Common::k_audio_window;
        auto config = std::make_shared<SpectralTransformerConfig>();
        config->window_size = Common::k_audio_window;
        config->hop_size = Common::k_audio_window / 4;
        config->sample_rate = here.rate;
        config->feather_samples = Common::k_audio_window / 2.0;
        config->feather_hz = 4.0 * bin_hz;
        *config = with_selection(*config, region);
        config->operation = static_cast<SpectralOperation>(code.second);
        return config;
    }
    case 1: {
        auto config = std::make_shared<TemporalTransformerConfig>();
        config->operation = static_cast<TemporalOperation>(code.second);
        config->sample_rate = here.rate;
        return config;
    }
    case 2: {
        auto config = std::make_shared<MathematicalTransformerConfig>();
        config->operation = static_cast<MathematicalOperation>(code.second);
        return config;
    }
    default: {
        auto config = std::make_shared<ConvolutionTransformerConfig>();
        config->operation = static_cast<ConvolutionOperation>(code.second);
        return config;
    }
    }
}

std::vector<std::vector<double>> channels_of(const AudioSource& source, const Stretch& stretch)
{
    const uint32_t channels = std::max(source.stream->get_num_channels(), 1U);
    std::vector<std::vector<double>> out;
    for (uint32_t channel = 0; channel < channels; ++channel) {
        const auto whole = samples_of(source, channel);
        out.emplace_back(whole.begin() + static_cast<std::ptrdiff_t>(stretch.first),
            whole.begin() + static_cast<std::ptrdiff_t>(stretch.second));
    }
    return out;
}

void hand_over(const AudioSource& from, AudioSource& to, std::optional<uint64_t> cut)
{
    for (const auto& group : from.groups) {
        if (group == from.queued) {
            continue;
        }
        auto copy = std::make_shared<Kakshya::RegionGroup>(*group);
        if (cut) {
            std::erase_if(copy->regions, [&](const Kakshya::Region& region) {
                return region.end_coordinates[0] >= *cut;
            });
        }
        if (group == from.chosen) {
            to.chosen = copy;
        }
        if (group == from.marked) {
            to.marked = copy;
        } else if (copy->regions.empty()) {
            continue;
        }
        to.groups.push_back(std::move(copy));
    }
    for (const auto& [name, grains] : from.grains) {
        if (!grains) {
            continue;
        }
        auto copy = std::make_shared<std::vector<Kakshya::RegionSegment>>(*grains);
        std::erase_if(*copy, [&](const Kakshya::RegionSegment& segment) {
            const auto covered = segment.covered();
            return covered.end_coordinates.empty() || (cut && covered.end_coordinates[0] >= *cut);
        });
        for (auto& segment : *copy) {
            segment.clear_cache();
        }
        if (!copy->empty()) {
            if (grains == from.chosen_grains) {
                to.chosen_grains = copy;
            }
            to.grains.emplace_back(name, std::move(copy));
        }
    }
}

glm::vec3 tint_of(const AudioSource& source, uint64_t from, uint64_t to)
{
    constexpr double k_low_hz = 250.0;
    constexpr double k_high_hz = 4000.0;
    if (source.windows.empty() || source.spectrum.empty()) {
        return { 0.55F, 0.75F, 0.9F };
    }
    auto first = static_cast<size_t>(std::ranges::lower_bound(source.windows, from) - source.windows.begin());
    auto end = static_cast<size_t>(std::ranges::lower_bound(source.windows, to) - source.windows.begin());
    first = std::min(first, source.windows.size() - 1);
    end = std::clamp(end, first + 1, source.windows.size());

    glm::dvec3 energy { 0.0 };
    for (uint32_t band = 0; band < k_audio_bands; ++band) {
        const double middle = static_cast<double>(band_bins()[band] + band_bins()[band + 1]) * 0.5;
        const double hz = middle / static_cast<double>(k_audio_bins) * source.rate * 0.5;
        const int part = hz < k_low_hz ? 0 : (hz < k_high_hz ? 1 : 2);
        for (size_t w = first; w < end; ++w) {
            energy[part] += source.spectrum[w * k_audio_bands + band];
        }
    }
    const glm::dvec3 amplitude = glm::sqrt(energy);
    const double most = std::max({ amplitude.x, amplitude.y, amplitude.z });
    if (!(most > 0.0)) {
        return { 0.35F, 0.4F, 0.5F };
    }
    return glm::vec3(0.18) + 0.82F * glm::vec3(amplitude / most);
}

std::optional<Stretch> stretch_of(const Kakshya::Region& region, uint64_t length)
{
    if (region.start_coordinates.empty() || region.end_coordinates.empty()) {
        return std::nullopt;
    }
    const uint64_t first = region.start_coordinates[0];
    const uint64_t end = std::min(region.end_coordinates[0] + 1, length);
    return first < end ? std::optional<Stretch> { Stretch { first, end } } : std::nullopt;
}

uint64_t frames_in(const Kakshya::DynamicSoundStream& stream)
{
    const uint64_t written = stream.is_circular() ? 0 : stream.get_write_head(0);
    return written > 0 ? written : stream.get_num_frames();
}

Planar read_frames(const Kakshya::DynamicSoundStream& stream, const Stretch& stretch)
{
    Planar out(std::max(stream.get_num_channels(), 1U), std::vector<double>(stretch.second - stretch.first, 0.0));
    for (uint32_t channel = 0; channel < out.size(); ++channel) {
        stream.get_channel_frames(std::span<double>(out[channel]), channel, stretch.first);
    }
    return out;
}

std::vector<std::pair<Stretch, Planar>> given_of(const AudioSource& source, const Kakshya::RegionGroup& group)
{
    std::vector<std::pair<Stretch, Planar>> out;
    for (const auto& region : group.regions) {
        if (const auto stretch = stretch_of(region, source.length)) {
            out.emplace_back(*stretch, read_frames(*source.stream, *stretch));
        }
    }
    return out;
}

Planar joined(const std::vector<std::pair<Stretch, Planar>>& pieces)
{
    Planar out(pieces.empty() ? 0 : pieces.front().second.size());
    for (const auto& [stretch, piece] : pieces) {
        for (size_t channel = 0; channel < out.size() && channel < piece.size(); ++channel) {
            out[channel].insert(out[channel].end(), piece[channel].begin(), piece[channel].end());
        }
    }
    return out;
}

std::shared_ptr<Kakshya::DynamicSoundStream> stream_of(const Planar& channels, double rate)
{
    auto made = std::make_shared<Kakshya::DynamicSoundStream>(
        static_cast<uint32_t>(rate), static_cast<uint32_t>(channels.size()));
    made->write_frames(std::vector<std::span<const double>>(channels.begin(), channels.end()), 0);
    return made;
}

Planar planar_of(const DataIO& answer)
{
    Planar out;
    for (const auto& variant : answer.data) {
        const auto values = Kakshya::convert_variant<double>(variant);
        out.emplace_back(values.begin(), values.end());
    }
    return out;
}

RegionGroupIO answered(const AudioSource& from, const std::vector<Stretch>& over,
    const std::vector<Planar>& answers, bool each, const std::string& name)
{
    std::vector<std::pair<std::optional<Stretch>, Planar>> parts;
    if (each) {
        if (answers.size() != over.size()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
                std::source_location::current(), "VoicedWorkflow: {} answers for {} regions", answers.size(), over.size());
        }
        for (size_t i = 0; i < over.size(); ++i) {
            parts.emplace_back(over[i], answers[i]);
        }
    } else {
        if (answers.size() != 1) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
                std::source_location::current(), "VoicedWorkflow: {} answers for regions that were joined", answers.size());
        }
        const Planar& all = answers.front();
        uint64_t wanted = 0;
        for (const auto& stretch : over) {
            wanted += stretch.second - stretch.first;
        }
        if (!all.empty() && all.size() == std::max(from.stream->get_num_channels(), 1U) && all.front().size() == wanted) {
            uint64_t at = 0;
            for (const auto& stretch : over) {
                const uint64_t length = stretch.second - stretch.first;
                Planar part(all.size());
                for (size_t channel = 0; channel < all.size(); ++channel) {
                    part[channel].assign(all[channel].begin() + static_cast<std::ptrdiff_t>(at),
                        all[channel].begin() + static_cast<std::ptrdiff_t>(at + length));
                }
                parts.emplace_back(stretch, std::move(part));
                at += length;
            }
        } else {
            parts.emplace_back(std::nullopt, all);
        }
    }

    size_t channels = 0;
    for (const auto& [stretch, piece] : parts) {
        const bool empty = std::ranges::all_of(piece, [](const auto& channel) { return channel.empty(); });
        if (empty) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
                std::source_location::current(), "VoicedWorkflow: an answer for a region holds nothing");
        }
        channels = std::max(channels, piece.size());
    }

    Planar whole(channels);
    Kakshya::RegionGroup group(name);
    uint64_t at = 0;
    for (const auto& [stretch, piece] : parts) {
        size_t length = 0;
        for (const auto& channel : piece) {
            length = std::max(length, channel.size());
        }
        for (size_t channel = 0; channel < channels; ++channel) {
            if (channel < piece.size()) {
                whole[channel].insert(whole[channel].end(), piece[channel].begin(), piece[channel].end());
            }
            whole[channel].resize(at + length, 0.0);
        }
        auto region = Kakshya::Region::audio_span(at, at + length - 1, 0, static_cast<uint32_t>(channels - 1));
        if (stretch) {
            region.set(replaces(), *stretch);
        }
        group.add_region(std::move(region));
        at += length;
    }
    const std::shared_ptr<Kakshya::SignalSourceContainer> held = stream_of(whole, from.rate);
    return RegionGroupIO { std::move(group), held };
}

namespace {

    /** Where the frames [first, end) lie after edits, as carry_groups() moves them; nothing when one overlaps them otherwise. */
    std::optional<Stretch> moved_through(uint64_t first, uint64_t end, const std::vector<std::pair<Stretch, uint64_t>>& edits)
    {
        int64_t shift = 0;
        for (const auto& [over, length] : edits) {
            if (over.second <= first) {
                shift += static_cast<int64_t>(length) - static_cast<int64_t>(over.second - over.first);
                continue;
            }
            if (over.first >= end) {
                break;
            }
            if (over.first == first && over.second == end) {
                const auto moved = static_cast<uint64_t>(static_cast<int64_t>(first) + shift);
                return Stretch { moved, moved + length };
            }
            return std::nullopt;
        }
        return Stretch { static_cast<uint64_t>(static_cast<int64_t>(first) + shift), static_cast<uint64_t>(static_cast<int64_t>(end) + shift) };
    }

}

void carry_groups(const AudioSource& from, AudioSource& to, const std::vector<std::pair<Stretch, uint64_t>>& edits)
{
    for (const auto& group : from.groups) {
        if (group == from.queued) {
            continue;
        }
        auto copy = std::make_shared<Kakshya::RegionGroup>(*group);
        std::vector<Kakshya::Region> kept;
        for (auto region : copy->regions) {
            if (!region.start_coordinates.empty() && !region.end_coordinates.empty()) {
                const auto moved = moved_through(region.start_coordinates[0], region.end_coordinates[0] + 1, edits);
                if (!moved) {
                    continue;
                }
                region.start_coordinates[0] = moved->first;
                region.end_coordinates[0] = moved->second - 1;
            }
            kept.push_back(std::move(region));
        }
        copy->regions = std::move(kept);
        if (group == from.chosen) {
            to.chosen = copy;
        }
        if (group == from.marked) {
            to.marked = copy;
        } else if (copy->regions.empty()) {
            continue;
        }
        to.groups.push_back(std::move(copy));
    }

    const uint64_t frames = to.stream ? frames_in(*to.stream) : 0;
    const uint32_t channels = to.stream ? std::max(to.stream->get_num_channels(), 1U) : 1U;
    if (frames == 0) {
        return;
    }
    const auto whole = Kakshya::Region::audio_span(0, frames - 1, 0, channels - 1);
    for (const auto& [name, grains] : from.grains) {
        if (!grains) {
            continue;
        }
        auto copy = std::make_shared<std::vector<Kakshya::RegionSegment>>();
        for (auto segment : *grains) {
            const auto covered = segment.covered();
            if (covered.start_coordinates.empty() || covered.end_coordinates.empty()) {
                continue;
            }
            const auto moved = moved_through(covered.start_coordinates[0], covered.end_coordinates[0] + 1, edits);
            if (!moved || moved->second > frames) {
                continue;
            }
            segment.source_region = whole;
            segment.offset_in_region = { moved->first, 0 };
            segment.segment_size = { moved->second - moved->first, 0 };
            segment.clear_cache();
            copy->push_back(std::move(segment));
        }
        if (!copy->empty()) {
            if (grains == from.chosen_grains) {
                to.chosen_grains = copy;
            }
            to.grains.emplace_back(name, std::move(copy));
        }
    }
}

std::vector<Kakshya::RegionSegment> readable(const AudioSource& source, const std::vector<Kakshya::RegionSegment>& grains, uint32_t channels)
{
    std::vector<Kakshya::RegionSegment> out;
    for (auto segment : grains) {
        const auto covered = segment.covered();
        const auto stretch = stretch_of(covered, source.length);
        auto& region = segment.source_region;
        if (!stretch || stretch->second != covered.end_coordinates[0] + 1 || region.end_coordinates.empty()) {
            continue;
        }
        region.start_coordinates = { region.start_coordinates[0], 0 };
        region.end_coordinates = { std::min<uint64_t>(region.end_coordinates[0], source.length - 1), channels - 1 };
        region.modality = Kakshya::DataModality::AUDIO_MULTICHANNEL;
        const uint64_t offset = segment.offset_in_region.empty() ? 0 : segment.offset_in_region[0];
        const uint64_t size = segment.segment_size.empty() ? 0 : segment.segment_size[0];
        segment.offset_in_region = { offset, 0 };
        segment.segment_size = { size, 0 };
        out.push_back(std::move(segment));
    }
    return out;
}

std::vector<Kakshya::Region> readable(const AudioSource& source, const Kakshya::RegionGroup& group, uint32_t channels)
{
    std::vector<Kakshya::Region> out;
    for (auto region : group.regions) {
        if (const auto stretch = stretch_of(region, source.length)) {
            region.start_coordinates = { stretch->first, 0 };
            region.end_coordinates = { stretch->second - 1, channels - 1 };
            region.modality = Kakshya::DataModality::AUDIO_MULTICHANNEL;
            out.push_back(std::move(region));
        }
    }
    return out;
}

} // namespace MayaFlux::Yantra::Common
