#include "GrainSorter.hpp"

#include "MayaFlux/Kakshya/Region/RegionSequencer.hpp"
#include "MayaFlux/Kakshya/Source/SoundStreamContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

namespace MayaFlux::Yantra::Granular {

namespace {

    namespace D = Kinesis::Discrete;

    using Spans = std::vector<std::pair<size_t, size_t>>;

    void refuse(std::string_view why)
    {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "GrainSorter: {}", why);
    }

    /** Each grain's span, empty for one with no place. */
    Spans spans_of(std::span<const Kakshya::Region> regions)
    {
        Spans out;
        out.reserve(regions.size());
        for (const auto& region : regions) {
            const bool placed = !region.start_coordinates.empty() && !region.end_coordinates.empty();
            out.emplace_back(placed ? region.start_coordinates[0] : 0, placed ? region.end_coordinates[0] + 1 : 0);
        }
        return out;
    }

    /** One channel of a container, an interleaved one split apart. */
    std::vector<double> channel_of(const std::shared_ptr<Kakshya::SignalSourceContainer>& container, uint32_t channel)
    {
        Datum<std::shared_ptr<Kakshya::SignalSourceContainer>> whole { container };
        auto [read, info] = OperationHelper::extract_structured_double(whole);
        const auto& structure = container->get_structure();
        const auto count = static_cast<size_t>(structure.get_channel_count());
        if (structure.organization == Kakshya::OrganizationStrategy::INTERLEAVED && count > 1 && read.size() == 1) {
            auto split = Kakshya::deinterleave_channels(std::span<const double>(read.front().data(), read.front().size()), count);
            if (channel < split.size()) {
                return std::move(split[channel]);
            }
        } else if (channel < read.size()) {
            return { read[channel].begin(), read[channel].end() };
        }
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "GrainSorter: channel {} is not in the container", channel);
    }

    /** The measures per window of the sound, and per grain over its span, with each measure's mean and spread over the grains. */
    struct Measured {
        std::vector<std::vector<double>> windows;
        std::vector<std::vector<double>> grains;
        std::vector<double> mean;
        std::vector<double> spread;

        [[nodiscard]] double score(double value, size_t m) const
        {
            return std::isfinite(value) && spread[m] > 0.0 ? (value - mean[m]) / spread[m] : 0.0;
        }
    };

    /** The grains as they are read: the regions they cover and the container they lie in. */
    struct Read {
        std::span<const Kakshya::Region> regions;
        std::shared_ptr<Kakshya::SignalSourceContainer> container;
        const RegionSelection* selection;
    };

    Measured measured(const Read& input, const GrainSorterConfig& cfg)
    {
        const auto& container = input.container;
        if (!container) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "GrainSorter: the grains come without the container they lie in");
        }
        const auto samples = channel_of(container, cfg.channel);
        const auto sound = std::dynamic_pointer_cast<Kakshya::SoundStreamContainer>(container);
        const double rate = sound ? static_cast<double>(sound->get_sample_rate()) : 0.0;
        const auto spans = spans_of(input.regions);

        Measured out;
        for (const auto& measure : cfg.measures) {
            auto per_window = measure_windows(measure, samples, cfg.window_size, cfg.hop_size, rate);
            auto per_grain = D::interval_weighted_mean(per_window, cfg.hop_size, spans);
            for (size_t r = 0; r < per_grain.size(); ++r) {
                if (spans[r].second <= spans[r].first) {
                    per_grain[r] = std::numeric_limits<double>::quiet_NaN();
                }
            }
            double sum = 0.0;
            double squares = 0.0;
            size_t finite = 0;
            for (const double v : per_grain) {
                if (std::isfinite(v)) {
                    sum += v;
                    squares += v * v;
                    ++finite;
                }
            }
            const double mean = finite > 0 ? sum / static_cast<double>(finite) : 0.0;
            out.mean.push_back(mean);
            out.spread.push_back(finite > 0 ? std::sqrt(std::max(squares / static_cast<double>(finite) - mean * mean, 0.0)) : 0.0);
            out.windows.push_back(std::move(per_window));
            out.grains.push_back(std::move(per_grain));
        }
        return out;
    }

    /** Each grain's weighted sum of scores, a DESCENDING measure counting against. */
    std::vector<double> scores_of(const Measured& m, const GrainSorterConfig& cfg, size_t grains)
    {
        std::vector<double> out(grains, 0.0);
        for (size_t r = 0; r < grains; ++r) {
            for (size_t k = 0; k < cfg.measures.size(); ++k) {
                const double sign = cfg.measures[k].direction == SortingDirection::ASCENDING ? 1.0 : -1.0;
                out[r] += sign * cfg.measures[k].weight * m.score(r < m.grains[k].size() ? m.grains[k][r] : 0.0, k);
            }
        }
        return out;
    }

    /** Weighted squared distance between two sets of values of the measures, as scores. */
    double apart(const Measured& m, const GrainSorterConfig& cfg, const std::vector<double>& a, const std::vector<double>& b)
    {
        double sum = 0.0;
        for (size_t k = 0; k < cfg.measures.size(); ++k) {
            const double d = m.score(a[k], k) - m.score(b[k], k);
            sum += cfg.measures[k].weight * d * d;
        }
        return sum;
    }

    std::vector<double> values_of(const Measured& m, size_t grain)
    {
        std::vector<double> out;
        out.reserve(m.grains.size());
        for (const auto& per_grain : m.grains) {
            out.push_back(grain < per_grain.size() ? per_grain[grain] : std::numeric_limits<double>::quiet_NaN());
        }
        return out;
    }

    std::vector<size_t> walked(const Read& input, const GrainSorterConfig& cfg)
    {
        Kakshya::RegionGroup group;
        group.regions.assign(input.regions.begin(), input.regions.end());
        group.region_selection_pattern = static_cast<Kakshya::RegionSelectionPattern>(cfg.pattern);
        const Facet<double> weight;
        const bool weighted = group.region_selection_pattern == Kakshya::RegionSelectionPattern::WEIGHTED;
        if (weighted) {
            const auto scores = scores_of(measured(input, cfg), cfg, group.regions.size());
            for (size_t r = 0; r < group.regions.size(); ++r) {
                group.regions[r].set(weight, std::exp(std::clamp(scores[r], -50.0, 50.0)));
            }
        }
        Kakshya::RegionSequencer sequencer(std::move(group), cfg.seed);
        if (weighted) {
            sequencer.set_weight_key(weight);
        }
        const size_t count = cfg.count > 0 ? cfg.count : input.regions.size();
        std::vector<size_t> out;
        out.reserve(count);
        while (out.size() < count) {
            const auto next = sequencer.next();
            if (!next) {
                break;
            }
            out.push_back(*next);
        }
        return out;
    }

    std::vector<size_t> by_likeness(const Read& input, const GrainSorterConfig& cfg)
    {
        const size_t n = input.regions.size();
        const auto m = measured(input, cfg);
        const size_t count = cfg.count > 0 ? cfg.count : n;
        std::vector<bool> used(n, false);
        std::vector<size_t> out { 0 };
        used[0] = true;
        while (out.size() < count) {
            const auto here = values_of(m, out.back());
            std::optional<size_t> nearest;
            double least = std::numeric_limits<double>::infinity();
            for (size_t r = 0; r < n; ++r) {
                if (r == out.back() || (used[r] && !cfg.revisit)) {
                    continue;
                }
                const double d = apart(m, cfg, here, values_of(m, r));
                if (d < least) {
                    least = d;
                    nearest = r;
                }
            }
            if (!nearest) {
                break;
            }
            used[*nearest] = true;
            out.push_back(*nearest);
        }
        return out;
    }

    /**
     * Values held over spans of value_span samples, integrated once so the mean over any stretch is two lookups,
     * as Kinesis::Discrete::interval_weighted_mean gives it.
     */
    class HeldValues {
    public:
        HeldValues(const std::vector<double>& values, size_t value_span)
            : m_values(values)
            , m_span(static_cast<double>(value_span))
            , m_integral(values.size() + 1, 0.0)
        {
            for (size_t i = 0; i < values.size(); ++i) {
                m_integral[i + 1] = m_integral[i] + values[i] * m_span;
            }
        }

        [[nodiscard]] double mean(size_t start, size_t end) const
        {
            const double reach = static_cast<double>(m_values.size()) * m_span;
            const double from = static_cast<double>(start);
            const double to = std::min(static_cast<double>(end), reach);
            return to > from ? (integral(to) - integral(from)) / (to - from) : 0.0;
        }

    private:
        [[nodiscard]] double integral(double at) const
        {
            const auto i = std::min(static_cast<size_t>(at / m_span), m_values.size());
            const double rest = i < m_values.size() ? m_values[i] * (at - static_cast<double>(i) * m_span) : 0.0;
            return m_integral[i] + rest;
        }

        const std::vector<double>& m_values;
        double m_span;
        std::vector<double> m_integral;
    };

    std::vector<size_t> following(const Read& input, const GrainSorterConfig& cfg)
    {
        const auto m = measured(input, cfg);
        const auto spans = spans_of(input.regions);
        size_t length = 0;
        for (const auto& per_window : m.windows) {
            length = std::max(length, per_window.empty() ? 0 : (per_window.size() - 1) * cfg.hop_size + cfg.window_size);
        }

        std::vector<HeldValues> held;
        held.reserve(m.windows.size());
        for (const auto& per_window : m.windows) {
            held.emplace_back(per_window, cfg.hop_size);
        }
        std::vector<std::vector<double>> grain_values(spans.size());
        for (size_t r = 0; r < spans.size(); ++r) {
            grain_values[r] = values_of(m, r);
        }

        std::vector<size_t> out;
        std::vector<double> there(m.windows.size());
        size_t at = 0;
        while (at < length) {
            std::optional<size_t> nearest;
            double least = std::numeric_limits<double>::infinity();
            for (size_t r = 0; r < spans.size(); ++r) {
                const size_t span = spans[r].second > spans[r].first ? spans[r].second - spans[r].first : 0;
                if (span == 0) {
                    continue;
                }
                for (size_t k = 0; k < held.size(); ++k) {
                    there[k] = held[k].mean(at, at + span);
                }
                const double d = apart(m, cfg, there, grain_values[r]);
                if (d < least) {
                    least = d;
                    nearest = r;
                }
            }
            if (!nearest) {
                break;
            }
            out.push_back(*nearest);
            at += spans[*nearest].second - spans[*nearest].first;
        }
        return out;
    }

    std::vector<size_t> interleaved(const Read& input)
    {
        const auto* selection = input.selection;
        const size_t n = input.regions.size();
        if (!selection || selection->cluster.size() != n) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "GrainSorter: INTERLEAVE takes the clusters RegionSelector CLUSTER gives, one for every grain");
        }
        std::vector<std::vector<size_t>> clusters;
        for (size_t r = 0; r < n; ++r) {
            const auto label = static_cast<size_t>(selection->cluster[r]);
            if (label >= clusters.size()) {
                clusters.resize(label + 1);
            }
            clusters[label].push_back(r);
        }
        std::vector<size_t> out;
        out.reserve(n);
        for (size_t turn = 0; out.size() < n; ++turn) {
            for (const auto& cluster : clusters) {
                if (turn < cluster.size()) {
                    out.push_back(cluster[turn]);
                }
            }
        }
        return out;
    }

    std::vector<size_t> repeated(const Read& input, const GrainSorterConfig& cfg)
    {
        const size_t n = input.regions.size();
        std::vector<uint32_t> times(n, cfg.repeats);
        if (!cfg.measures.empty()) {
            const auto scores = scores_of(measured(input, cfg), cfg, n);
            const auto [low, high] = std::ranges::minmax(scores);
            for (size_t r = 0; r < n; ++r) {
                const double along = high > low ? (scores[r] - low) / (high - low) : 1.0;
                times[r] = 1 + static_cast<uint32_t>(std::lround(along * static_cast<double>(cfg.repeats - 1)));
            }
        }
        std::vector<size_t> out;
        for (size_t r = 0; r < n; ++r) {
            out.insert(out.end(), times[r], r);
        }
        return out;
    }

    std::vector<size_t> mirrored(size_t n)
    {
        std::vector<size_t> out(n);
        std::iota(out.begin(), out.end(), size_t { 0 });
        for (size_t r = n > 1 ? n - 1 : 0; r-- > 0;) {
            out.push_back(r);
        }
        return out;
    }

    std::vector<size_t> shuffled(size_t n, const GrainSorterConfig& cfg)
    {
        std::vector<size_t> out(n);
        std::iota(out.begin(), out.end(), size_t { 0 });
        Kinesis::Stochastic::Stochastic draw(Kinesis::Stochastic::Algorithm::UNIFORM, cfg.seed);
        draw.shuffle(std::span<size_t>(out));
        return out;
    }

    std::vector<size_t> linked(const Read& input, const GrainSorterConfig& cfg)
    {
        const auto adjacent = grain_connections(input.regions);
        Kinesis::Stochastic::Stochastic draw(Kinesis::Stochastic::Algorithm::UNIFORM, cfg.seed);
        const size_t count = cfg.count > 0 ? cfg.count : input.regions.size();
        std::vector<size_t> out { 0 };
        while (out.size() < count) {
            const auto& next = adjacent[out.back()];
            if (next.empty()) {
                break;
            }
            out.push_back(next[std::min(static_cast<size_t>(draw.unit() * static_cast<double>(next.size())), next.size() - 1)]);
        }
        return out;
    }

    std::vector<size_t> thinned(size_t n, const GrainSorterConfig& cfg)
    {
        Kinesis::Stochastic::Stochastic draw(Kinesis::Stochastic::Algorithm::UNIFORM, cfg.seed);
        std::vector<size_t> out;
        for (size_t r = 0; r < n; r += cfg.stride) {
            if (cfg.keep >= 1.0 || draw.unit() < cfg.keep) {
                out.push_back(r);
            }
        }
        return out;
    }

}

void detail::check_sequence(const GrainSorterConfig& config)
{
    const auto order = static_cast<GrainOrder>(config.method);
    if (config.stride == 0 || config.repeats == 0) {
        refuse("stride and repeats must be at least 1");
    }
    if (!(config.keep >= 0.0 && config.keep <= 1.0)) {
        refuse("keep must lie within 0 to 1");
    }
    if (config.hop_size == 0 || config.hop_size > config.window_size) {
        refuse("the hop must be above 0 and at most the window");
    }
    for (const auto& measure : config.measures) {
        if (!(measure.weight > 0.0) || !std::isfinite(measure.weight)) {
            refuse("a measure's weight must be a positive number");
        }
    }
    const auto pattern = static_cast<Kakshya::RegionSelectionPattern>(config.pattern);
    if (order == GrainOrder::WALK) {
        using Kakshya::RegionSelectionPattern;
        if (pattern != RegionSelectionPattern::SEQUENTIAL && pattern != RegionSelectionPattern::ROUND_ROBIN
            && pattern != RegionSelectionPattern::RANDOM && pattern != RegionSelectionPattern::WEIGHTED) {
            refuse("a walk is SEQUENTIAL, ROUND_ROBIN, RANDOM or WEIGHTED");
        }
    }
    const bool weighted = order == GrainOrder::WALK && pattern == Kakshya::RegionSelectionPattern::WEIGHTED;
    if ((weighted || order == GrainOrder::LIKENESS || order == GrainOrder::FOLLOW) && config.measures.empty()) {
        refuse("LIKENESS, FOLLOW and a WEIGHTED walk need at least one measure");
    }
}

std::vector<size_t> grain_sequence(std::span<const Kakshya::Region> regions,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const RegionSelection* clusters, const GrainSorterConfig& cfg)
{
    const size_t n = regions.size();
    if (n == 0) {
        return {};
    }
    const Read input { .regions = regions, .container = container, .selection = clusters };
    switch (static_cast<GrainOrder>(cfg.method)) {
    case GrainOrder::LIKENESS:
        return by_likeness(input, cfg);
    case GrainOrder::FOLLOW:
        return following(input, cfg);
    case GrainOrder::INTERLEAVE:
        return interleaved(input);
    case GrainOrder::REPEAT:
        return repeated(input, cfg);
    case GrainOrder::SHUFFLE:
        return shuffled(n, cfg);
    case GrainOrder::MIRROR:
        return mirrored(n);
    case GrainOrder::THIN:
        return thinned(n, cfg);
    case GrainOrder::LINKED:
        return linked(input, cfg);
    case GrainOrder::WALK:
    default:
        return walked(input, cfg);
    }
}

} // namespace MayaFlux::Yantra::Granular
