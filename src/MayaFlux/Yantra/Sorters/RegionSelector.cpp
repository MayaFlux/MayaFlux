#include "RegionSelector.hpp"

#include "MayaFlux/Kakshya/Source/SoundStreamContainer.hpp"
#include "MayaFlux/Yantra/Analyzers/GpuEnergyAnalyzer.hpp"

#include "MayaFlux/Kinesis/FeatureExtent.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"

namespace MayaFlux::Yantra {

namespace {

    /** The values of one analyzer method per window of the samples, from its record. */
    template <typename Analyzer, typename Config, typename Method, typename Record, typename Channel>
    std::vector<double> windowed(const std::vector<double>& samples, Method method, uint32_t window, uint32_t hop,
        double sample_rate, std::vector<Channel> Record::*channels, std::vector<double> Channel::*values)
    {
        Config config;
        config.method = method;
        config.window_size = window;
        config.hop_size = hop;
        if constexpr (std::is_same_v<Config, WaveformAnalyzerConfig>) {
            if (sample_rate > 0.0) {
                config.sample_rate = sample_rate;
            }
        }
        Analyzer analyzer(config);
        const auto answer = analyzer.apply_operation(DataIO { std::vector<Kakshya::DataVariant> { samples } });
        const Record* record = answer.facets.template get<Record>();
        if (!record || (record->*channels).empty()) {
            return {};
        }
        return (record->*channels).front().*values;
    }

    /** Ascending, values that are not numbers last, equal ones in their order. */
    std::vector<size_t> ascending(const std::vector<double>& values)
    {
        std::vector<size_t> order(values.size());
        std::iota(order.begin(), order.end(), size_t { 0 });
        std::ranges::stable_sort(order, [&values](size_t a, size_t b) {
            if (std::isnan(values[a])) {
                return false;
            }
            return std::isnan(values[b]) || values[a] < values[b];
        });
        return order;
    }

}

std::vector<double> measure_windows(const RegionMeasure& measure, const std::vector<double>& samples, uint32_t window, uint32_t hop,
    double sample_rate)
{
    switch (static_cast<MeasuredBy>(measure.by)) {
    case MeasuredBy::ENERGY: {
        const auto method = static_cast<EnergyMethod>(measure.energy);
        EnergyAnalyzerConfig settings;
        settings.method = method;
        settings.window_size = window;
        settings.hop_size = hop;
        if (StandardGpuEnergyAnalyzer::runs_on_device(settings)
            && StandardGpuEnergyAnalyzer::fitness(DataIO { std::vector<Kakshya::DataVariant> { samples } }) > 1.0F) {
            return windowed<StandardGpuEnergyAnalyzer, EnergyAnalyzerConfig>(samples, method,
                window, hop, sample_rate, &EnergyAnalysis::channels, &ChannelEnergy::energy_values);
        }
        return windowed<StandardEnergyAnalyzer, EnergyAnalyzerConfig>(samples, method,
            window, hop, sample_rate, &EnergyAnalysis::channels, &ChannelEnergy::energy_values);
    }
    case MeasuredBy::STATISTICS:
        return windowed<StandardStatisticalAnalyzer, StatisticalAnalyzerConfig>(samples,
            static_cast<StatisticalMethod>(measure.statistics), window, hop, sample_rate,
            &StatisticalAnalysis::channel_statistics, &ChannelStatistics::statistical_values);
    case MeasuredBy::SPECTRAL:
        return windowed<StandardSpectralAnalyzer, SpectralAnalyzerConfig>(samples, static_cast<SpectralMethod>(measure.spectral),
            window, hop, sample_rate, &SpectralAnalysis::channels, &ChannelSpectrum::values);
    case MeasuredBy::WAVEFORM:
        return windowed<StandardWaveformAnalyzer, WaveformAnalyzerConfig>(samples, static_cast<WaveformMethod>(measure.waveform),
            window, hop, sample_rate, &WaveformAnalysis::channels, &ChannelWaveform::values);
    }
    return {};
}

RegionSelector::RegionSelector(RegionSelectorConfig config)
{
    const auto refuse = [](std::string_view why) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "RegionSelector: {}", why);
    };
    if (config.measures.empty()) {
        refuse("there is no measure");
    }
    if (config.hop_size == 0 || config.hop_size > config.window_size) {
        refuse("the hop must be above 0 and at most the window");
    }
    for (const auto& measure : config.measures) {
        if (!(measure.weight > 0.0) || !std::isfinite(measure.weight)) {
            refuse("a measure's weight must be a positive number");
        }
        if (static_cast<MeasuredBy>(measure.by) == MeasuredBy::SPECTRAL
            && (config.window_size < 2 || config.window_size > 2048 || !std::has_single_bit(config.window_size))) {
            refuse("a spectral measure needs a window that is a power of two up to 2048");
        }
    }
    set_config(std::move(config));
}

Eigen::MatrixXd RegionSelector::measure(const Kakshya::RegionGroup& group,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const RegionSelectorConfig& config)
{
    if (!container) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "RegionSelector: there is no container to measure");
    }
    Datum<std::shared_ptr<Kakshya::SignalSourceContainer>> whole { container };
    auto [read, info] = OperationHelper::extract_structured_double(whole);
    std::vector<std::vector<double>> channels;
    const auto& structure = container->get_structure();
    const auto count = static_cast<size_t>(structure.get_channel_count());
    if (structure.organization == Kakshya::OrganizationStrategy::INTERLEAVED && count > 1 && read.size() == 1) {
        channels = Kakshya::deinterleave_channels(std::span<const double>(read.front().data(), read.front().size()), count);
    } else {
        for (const auto& channel : read) {
            channels.emplace_back(channel.begin(), channel.end());
        }
    }
    if (config.channel >= channels.size()) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "RegionSelector: channel {} is not in a container of {}", config.channel, channels.size());
    }
    const std::vector<double>& samples = channels[config.channel];
    if (samples.size() < config.window_size) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "RegionSelector: {} samples are fewer than the window of {}", samples.size(), config.window_size);
    }

    const auto sound = std::dynamic_pointer_cast<Kakshya::SoundStreamContainer>(container);
    const double rate = sound ? static_cast<double>(sound->get_sample_rate()) : 0.0;

    const auto& regions = group.regions;
    std::vector<std::pair<size_t, size_t>> spans;
    spans.reserve(regions.size());
    for (const auto& region : regions) {
        const bool placed = !region.start_coordinates.empty() && !region.end_coordinates.empty();
        spans.emplace_back(placed ? region.start_coordinates[0] : 0, placed ? region.end_coordinates[0] + 1 : 0);
    }

    Eigen::MatrixXd values(static_cast<Eigen::Index>(regions.size()), static_cast<Eigen::Index>(config.measures.size()));
    for (size_t m = 0; m < config.measures.size(); ++m) {
        const auto per_window = measure_windows(config.measures[m], samples, config.window_size, config.hop_size, rate);
        const auto means = Kinesis::Discrete::interval_weighted_mean(per_window, config.hop_size, spans);
        for (size_t r = 0; r < regions.size(); ++r) {
            const bool empty = spans[r].second <= spans[r].first;
            values(static_cast<Eigen::Index>(r), static_cast<Eigen::Index>(m))
                = empty || r >= means.size() ? std::numeric_limits<double>::quiet_NaN() : means[r];
        }
    }
    return values;
}

Datum<Kakshya::RegionGroup> RegionSelector::sort_implementation(const Datum<Kakshya::RegionGroup>& input)
{
    const auto& cfg = config<RegionSelectorConfig>();
    const auto container = input.get_container();
    if (!container) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "RegionSelector: the regions come without the container they lie in");
    }

    Datum<Kakshya::RegionGroup> out = input;
    RegionSelection record { .config = cfg };
    const size_t n = input.data.regions.size();
    if (n == 0) {
        out.facets.set(record);
        return out;
    }

    const Eigen::MatrixXd values = measure(input.data, container, cfg);
    const size_t count = cfg.measures.size();
    std::vector<double> mean(count, 0.0);
    std::vector<double> deviation(count, 0.0);
    for (size_t m = 0; m < count; ++m) {
        double sum = 0.0;
        double squares = 0.0;
        size_t finite = 0;
        for (size_t r = 0; r < n; ++r) {
            const double v = values(static_cast<Eigen::Index>(r), static_cast<Eigen::Index>(m));
            if (std::isfinite(v)) {
                sum += v;
                squares += v * v;
                ++finite;
            }
        }
        if (finite > 0) {
            mean[m] = sum / static_cast<double>(finite);
            deviation[m] = std::sqrt(std::max(squares / static_cast<double>(finite) - mean[m] * mean[m], 0.0));
        }
    }
    const auto scored = [&](double value, size_t m) {
        return deviation[m] > 0.0 ? (value - mean[m]) / deviation[m] : 0.0;
    };
    const auto at = [&](size_t r, size_t m) { return values(static_cast<Eigen::Index>(r), static_cast<Eigen::Index>(m)); };

    std::vector<size_t> order;
    std::vector<double> scores;
    std::vector<uint32_t> clusters;
    switch (static_cast<SelectionMethod>(cfg.method)) {
    case SelectionMethod::ORDER:
    case SelectionMethod::NEAREST: {
        const bool nearest = static_cast<SelectionMethod>(cfg.method) == SelectionMethod::NEAREST;
        scores.assign(n, 0.0);
        for (size_t r = 0; r < n; ++r) {
            for (size_t m = 0; m < count; ++m) {
                const auto& measure = cfg.measures[m];
                const double z = scored(at(r, m), m);
                if (nearest) {
                    const double apart = z - scored(measure.target, m);
                    scores[r] += measure.weight * apart * apart;
                } else {
                    scores[r] += (measure.direction == SortingDirection::ASCENDING ? 1.0 : -1.0) * measure.weight * z;
                }
            }
            if (nearest) {
                scores[r] = std::sqrt(scores[r]);
            }
        }
        order = ascending(scores);
        break;
    }
    case SelectionMethod::WITHIN:
        for (size_t r = 0; r < n; ++r) {
            const bool inside = std::ranges::all_of(std::views::iota(size_t { 0 }, count), [&](size_t m) {
                const double v = at(r, m);
                return std::isfinite(v) && v >= cfg.measures[m].low && v <= cfg.measures[m].high;
            });
            if (inside) {
                order.push_back(r);
            }
        }
        break;
    case SelectionMethod::CLUSTER: {
        Eigen::MatrixXd points(static_cast<Eigen::Index>(n), static_cast<Eigen::Index>(count));
        for (size_t r = 0; r < n; ++r) {
            for (size_t m = 0; m < count; ++m) {
                const double z = std::isfinite(at(r, m)) ? scored(at(r, m), m) : 0.0;
                points(static_cast<Eigen::Index>(r), static_cast<Eigen::Index>(m)) = std::sqrt(cfg.measures[m].weight) * z;
            }
        }
        const auto labels = Kinesis::k_means(points, cfg.clusters);
        order.resize(n);
        std::iota(order.begin(), order.end(), size_t { 0 });
        std::ranges::stable_sort(order, {}, [&labels](size_t r) { return labels[r]; });
        for (const size_t r : order) {
            clusters.push_back(labels[r]);
        }
        break;
    }
    }

    std::vector<Kakshya::Region> chosen;
    chosen.reserve(order.size());
    for (const size_t r : order) {
        chosen.push_back(input.data.regions[r]);
        if (!scores.empty()) {
            record.score.push_back(scores[r]);
        }
    }
    record.cluster = std::move(clusters);
    out.data.regions = std::move(chosen);
    out.data.current_region_index = 0;
    out.data.active_indices.clear();
    out.facets.set(record);
    return out;
}

} // namespace MayaFlux::Yantra
