#include "ContourTransformer.hpp"

#include "MayaFlux/Kakshya/Source/SoundStreamContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"
#include "MayaFlux/Yantra/Transformers/TemporalTransformer.hpp"

namespace MayaFlux::Yantra::Granular {

namespace {

    namespace D = Kinesis::Discrete;

    using Spans = std::vector<std::pair<size_t, size_t>>;

    /** Every channel of a container, an interleaved one split apart. */
    std::vector<std::vector<double>> channels_of(const std::shared_ptr<Kakshya::SignalSourceContainer>& container)
    {
        Datum<std::shared_ptr<Kakshya::SignalSourceContainer>> whole { container };
        auto [read, info] = OperationHelper::extract_structured_double(whole);
        const auto& structure = container->get_structure();
        const auto count = static_cast<size_t>(structure.get_channel_count());
        if (structure.organization == Kakshya::OrganizationStrategy::INTERLEAVED && count > 1 && read.size() == 1) {
            return Kakshya::deinterleave_channels(std::span<const double>(read.front().data(), read.front().size()), count);
        }
        std::vector<std::vector<double>> out;
        for (const auto& channel : read) {
            out.emplace_back(channel.begin(), channel.end());
        }
        return out;
    }

    /** The grains' stretches in their order, those with no place left out. */
    Spans stretches_of(const Kakshya::RegionGroup& group)
    {
        Spans out;
        for (const auto& region : group.regions) {
            if (!region.start_coordinates.empty() && !region.end_coordinates.empty()) {
                out.emplace_back(region.start_coordinates[0], region.end_coordinates[0] + 1);
            }
        }
        return out;
    }

    /** The gathered value standing at or before a position, nothing before the first or past the length. */
    std::optional<size_t> gathered_at(const std::vector<size_t>& positions, size_t position, size_t length)
    {
        if (position >= length) {
            return std::nullopt;
        }
        const auto after = std::ranges::upper_bound(positions, position);
        if (after == positions.begin()) {
            return std::nullopt;
        }
        return static_cast<size_t>(after - positions.begin()) - 1;
    }

    size_t length_of(const Spans& spans)
    {
        size_t total = 0;
        for (const auto& [start, end] : spans) {
            total += end > start ? end - start : 0;
        }
        return total;
    }

    std::vector<std::vector<double>> moved_pitch(std::vector<std::vector<double>> channels, uint32_t measured,
        double rate, const Spans& grains, const ContourTransformerConfig& cfg,
        const std::shared_ptr<Kakshya::SignalSourceContainer>& container)
    {
        constexpr uint32_t k_network_rate = 16000;
        PitchAnalyzerConfig heard_with;
        heard_with.weights_path = cfg.pitch_weights;
        heard_with.flush_tail = true;
        PitchAnalysis found;
        try {
            PitchAnalyzer<> network(heard_with);
            const auto heard = D::resample(channels[measured], static_cast<uint32_t>(rate), k_network_rate);
            found = network.analyze_pitch(std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { heard } });
        } catch (const std::exception& e) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "ContourTransformer: the pitch was not heard: {}", e.what());
        }

        const size_t count = std::min({ found.positions.size(), found.frequencies.size(), found.confidence.size() });
        TemporalTransformerConfig move;
        move.operation = TemporalOperation::PITCH_SYNCHRONOUS;
        move.sample_rate = rate;
        move.confidence_threshold = cfg.confidence_threshold;
        std::vector<double> sure;
        for (size_t i = 0; i < count; ++i) {
            const auto frame = static_cast<size_t>(static_cast<double>(found.positions[i]) * rate / k_network_rate);
            if (frame >= channels[measured].size()) {
                break;
            }
            move.contour_positions.push_back(frame);
            move.contour_frequencies.push_back(found.frequencies[i]);
            sure.push_back(found.confidence[i]);
        }
        move.contour_confidence = sure;

        const auto [at, wanted] = D::gather_intervals(move.contour_frequencies, move.contour_positions, grains);
        const auto how_sure = D::gather_intervals(sure, move.contour_positions, grains).second;
        const size_t length = length_of(grains);
        for (const size_t position : move.contour_positions) {
            const auto from = gathered_at(at, position, length);
            const bool heard_there = from && *from < how_sure.size() && how_sure[*from] >= cfg.confidence_threshold;
            move.contour_targets.push_back(heard_there ? wanted[*from] : 0.0);
        }

        TemporalTransformer<> shift(move);
        const auto answer = shift.apply_operation(DataIO { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()), container });
        for (size_t c = 0; c < channels.size() && c < answer.data.size(); ++c) {
            channels[c] = std::get<std::vector<double>>(answer.data[c]);
        }
        return channels;
    }

    std::vector<std::vector<double>> moved_level(std::vector<std::vector<double>> channels, uint32_t measured,
        const Spans& grains, const ContourTransformerConfig& cfg)
    {
        const auto& source = channels[measured];
        const uint32_t window = std::min(cfg.window_size, static_cast<uint32_t>(source.size()));
        const uint32_t hop = std::max(1U, std::min(cfg.hop_size, window));
        const auto levels = D::rms(source, D::num_windows(source.size(), window, hop), hop, window);
        if (levels.empty()) {
            return channels;
        }
        std::vector<size_t> starts(levels.size());
        for (size_t i = 0; i < starts.size(); ++i) {
            starts[i] = i * hop;
        }

        const auto [at, wanted] = D::gather_intervals(levels, starts, grains);
        const size_t length = length_of(grains);
        constexpr double k_floor = 1.0e-9;
        std::vector<double> gains(levels.size(), 1.0);
        for (size_t i = 0; i < levels.size(); ++i) {
            if (const auto from = gathered_at(at, starts[i], length)) {
                gains[i] = std::clamp(wanted[*from] / std::max(levels[i], k_floor), 0.0, cfg.most_gain);
            }
        }

        const double half = static_cast<double>(window) / 2.0;
        for (auto& channel : channels) {
            for (size_t s = 0; s < channel.size(); ++s) {
                const double place = (static_cast<double>(s) - half) / static_cast<double>(hop);
                double gain = gains.front();
                if (place >= static_cast<double>(gains.size() - 1)) {
                    gain = gains.back();
                } else if (place > 0.0) {
                    const auto lower = static_cast<size_t>(place);
                    const double along = place - static_cast<double>(lower);
                    gain = gains[lower] + (gains[lower + 1] - gains[lower]) * along;
                }
                channel[s] *= gain;
            }
        }
        return channels;
    }

}

ContourTransformer::ContourTransformer(ContourTransformerConfig config)
{
    if (static_cast<ContourQuantity>(config.quantity) == ContourQuantity::LEVEL
        && (config.hop_size == 0 || config.hop_size > config.window_size || config.window_size == 0)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "ContourTransformer: the level hop must be above 0 and at most the window");
    }
    if (!(config.most_gain > 0.0)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "ContourTransformer: the most gain must be above 0");
    }
    set_config(std::move(config));
}

ContourTransformer::output_type ContourTransformer::transform_implementation(input_type& input)
{
    const auto& cfg = config<ContourTransformerConfig>();
    const auto container = input.get_container();
    const auto sound = std::dynamic_pointer_cast<Kakshya::SoundStreamContainer>(container);
    if (!sound) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "ContourTransformer: the grains come without the sound they lie in");
    }
    auto channels = channels_of(container);
    if (cfg.channel >= channels.size() || channels[cfg.channel].empty()) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "ContourTransformer: channel {} is not in a sound of {}", cfg.channel, channels.size());
    }

    const auto grains = stretches_of(input.data);
    const double rate = std::max<double>(sound->get_sample_rate(), 1.0);
    channels = static_cast<ContourQuantity>(cfg.quantity) == ContourQuantity::PITCH
        ? moved_pitch(std::move(channels), cfg.channel, rate, grains, cfg, container)
        : moved_level(std::move(channels), cfg.channel, grains, cfg);

    return output_type { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()) };
}

} // namespace MayaFlux::Yantra::Granular
