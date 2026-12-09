#include "ScatterTransformer.hpp"

#include "MayaFlux/Kakshya/Source/SoundStreamContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Kinesis/Discrete/Spectral.hpp"
#include "MayaFlux/Kinesis/Scalar.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"

namespace MayaFlux::Yantra::Granular {

namespace {

    namespace D = Kinesis::Discrete;

    using Channels = std::vector<std::vector<double>>;
    using Span = std::pair<size_t, size_t>;

    void refuse(std::string_view why)
    {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "ScatterTransformer: {}", why);
    }

    std::vector<ScatterStep> steps_of(const ScatterTransformerConfig& config)
    {
        if (!config.steps.empty()) {
            return config.steps;
        }
        ScatterStep step;
        step.quantity = config.operation;
        switch (static_cast<ScatterQuantity>(config.operation)) {
        case ScatterQuantity::SPLICED:
            step.values = { 0.01 };
            break;
        case ScatterQuantity::SPREAD:
            step.field = ScatterField::ROW;
            step.map = ScatterMap::LINEAR;
            break;
        case ScatterQuantity::TRAILED:
            step.values = { 0.125 };
            break;
        case ScatterQuantity::WEIGHED:
            step.values = { 1.0 };
            break;
        case ScatterQuantity::SHAPED:
            step.field = ScatterField::PERCENTILE;
            step.map = ScatterMap::LINEAR;
            step.low = 0.9;
            step.high = 0.1;
            step.measures = { RegionMeasure {} };
            break;
        case ScatterQuantity::SPACED:
        default:
            break;
        }
        return { step };
    }

    void validate(const ScatterTransformerConfig& config)
    {
        if (config.hop_size == 0 || config.hop_size > config.window_size) {
            refuse("the hop must be above 0 and at most the window");
        }
        if (config.frame_size != 0 && (config.frame_size < 64 || config.frame_size > 2048 || (config.frame_size & (config.frame_size - 1)) != 0)) {
            refuse("a spectral frame is a power of two from 64 to 2048 samples, or 0 for none");
        }
        for (const auto& step : steps_of(config)) {
            const auto field = static_cast<ScatterField>(step.field);
            const auto map = static_cast<ScatterMap>(step.map);
            if ((map == ScatterMap::PALETTE || field == ScatterField::TURN) && step.values.empty()) {
                refuse("a PALETTE map and a TURN field need values");
            }
            if (map == ScatterMap::EXPONENTIAL && !(step.low > 0.0 && step.high > 0.0 && std::isfinite(step.low) && std::isfinite(step.high))) {
                refuse("an EXPONENTIAL map needs both ends above 0");
            }
            if ((field == ScatterField::NOVELTY || field == ScatterField::PERCENTILE) && step.measures.empty()) {
                refuse("NOVELTY and PERCENTILE need at least one measure");
            }
            for (const auto& measure : step.measures) {
                if (!(measure.weight > 0.0) || !std::isfinite(measure.weight)) {
                    refuse("a measure's weight must be a positive number");
                }
            }
            if (!(step.decay >= 0.0 && step.decay <= 1.0)) {
                refuse("a decay must lie within 0 to 1");
            }
        }
    }

    /** Every channel of a container, an interleaved one split apart. */
    Channels channels_of(const std::shared_ptr<Kakshya::SignalSourceContainer>& container)
    {
        Datum<std::shared_ptr<Kakshya::SignalSourceContainer>> whole { container };
        auto [read, info] = OperationHelper::extract_structured_double(whole);
        const auto& structure = container->get_structure();
        const auto count = static_cast<size_t>(structure.get_channel_count());
        if (structure.organization == Kakshya::OrganizationStrategy::INTERLEAVED && count > 1 && read.size() == 1) {
            return Kakshya::deinterleave_channels(std::span<const double>(read.front().data(), read.front().size()), count);
        }
        Channels out;
        for (const auto& channel : read) {
            out.emplace_back(channel.begin(), channel.end());
        }
        return out;
    }

    /** What the steps read besides the table. */
    struct Sound {
        std::span<const Kakshya::Region> regions;
        std::shared_ptr<Kakshya::SignalSourceContainer> container;
        const ScatterTransformerConfig& config;
        Channels channels;
        std::vector<std::optional<Span>> spans;
        std::vector<std::vector<size_t>> connections;
        size_t length {};
        double rate {};
    };

    Sound sound_of(std::span<const Kakshya::Region> regions, const std::shared_ptr<Kakshya::SignalSourceContainer>& container,
        const ScatterTransformerConfig& config)
    {
        const auto sound = std::dynamic_pointer_cast<Kakshya::SoundStreamContainer>(container);
        if (!sound) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "ScatterTransformer: the grains come without the sound they lie in");
        }
        Sound out { .regions = regions, .container = container, .config = config, .channels = channels_of(container) };
        if (config.channel >= out.channels.size() || out.channels[config.channel].empty()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "ScatterTransformer: channel {} is not in a sound of {}", config.channel, out.channels.size());
        }
        out.length = out.channels[config.channel].size();
        out.rate = std::max<double>(sound->get_sample_rate(), 1.0);
        for (const auto& region : regions) {
            std::optional<Span> span;
            if (!region.start_coordinates.empty() && !region.end_coordinates.empty()) {
                const auto first = static_cast<size_t>(region.start_coordinates[0]);
                const auto end = std::min(static_cast<size_t>(region.end_coordinates[0]) + 1, out.length);
                if (first < end) {
                    span = Span { first, end };
                }
            }
            out.spans.push_back(span);
        }
        out.connections = grain_connections(regions);
        return out;
    }

    size_t length_of(const Span& span)
    {
        return span.second - span.first;
    }

    /** Each grain's standard score on each measure, 0 where a value is missing or the measure does not vary. */
    std::vector<std::vector<double>> scores_of(const Sound& sound, const ScatterStep& step)
    {
        RegionSelectorConfig measuring;
        measuring.measures = step.measures;
        measuring.window_size = sound.config.window_size;
        measuring.hop_size = sound.config.hop_size;
        measuring.channel = sound.config.channel;
        const auto values = measure_regions(sound.regions, sound.container, measuring);

        const auto grains = static_cast<size_t>(values.rows());
        const auto measures = static_cast<size_t>(values.cols());
        std::vector<std::vector<double>> out(grains, std::vector<double>(measures, 0.0));
        for (size_t m = 0; m < measures; ++m) {
            double sum = 0.0;
            double squares = 0.0;
            size_t finite = 0;
            for (size_t g = 0; g < grains; ++g) {
                const double v = values(static_cast<Eigen::Index>(g), static_cast<Eigen::Index>(m));
                if (std::isfinite(v)) {
                    sum += v;
                    squares += v * v;
                    ++finite;
                }
            }
            if (finite == 0) {
                continue;
            }
            const double mean = sum / static_cast<double>(finite);
            const double spread = std::sqrt(std::max(squares / static_cast<double>(finite) - mean * mean, 0.0));
            for (size_t g = 0; g < grains; ++g) {
                const double v = values(static_cast<Eigen::Index>(g), static_cast<Eigen::Index>(m));
                out[g][m] = std::isfinite(v) && spread > 0.0 ? (v - mean) / spread : 0.0;
            }
        }
        return out;
    }

    /** Each value over the greatest, all 0 when the greatest is not above 0. */
    std::vector<double> shares_of(std::vector<double> values)
    {
        const double most = values.empty() ? 0.0 : std::ranges::max(values);
        for (double& v : values) {
            v = most > 0.0 ? v / most : 0.0;
        }
        return values;
    }

    std::vector<double> field_of(const GrainScatter& table, const Sound& sound, const ScatterStep& step)
    {
        const size_t rows = table.grain.size();
        std::vector<double> out(rows, 0.0);
        if (rows == 0) {
            return out;
        }
        const auto last = static_cast<double>(std::max<size_t>(rows - 1, 1));
        const auto span = [&](size_t row) { return *sound.spans[table.grain[row]]; };

        switch (static_cast<ScatterField>(step.field)) {
        case ScatterField::TURN: {
            const auto turns = static_cast<double>(step.values.size());
            for (size_t r = 0; r < rows; ++r) {
                out[r] = static_cast<double>(r % step.values.size()) / turns;
            }
            return out;
        }
        case ScatterField::ROW:
            for (size_t r = 0; r < rows; ++r) {
                out[r] = static_cast<double>(r) / last;
            }
            return out;
        case ScatterField::PLACE: {
            const auto end = static_cast<double>(std::max<size_t>(sound.length - 1, 1));
            for (size_t r = 0; r < rows; ++r) {
                out[r] = std::min(static_cast<double>(span(r).first) / end, 1.0);
            }
            return out;
        }
        case ScatterField::DURATION: {
            std::vector<double> lengths(rows);
            for (size_t r = 0; r < rows; ++r) {
                lengths[r] = static_cast<double>(length_of(span(r)));
            }
            const auto [low, high] = std::ranges::minmax(lengths);
            for (size_t r = 0; r < rows; ++r) {
                out[r] = high > low ? (lengths[r] - low) / (high - low) : 0.0;
            }
            return out;
        }
        case ScatterField::DISPLACEMENT:
            for (size_t r = 1; r < rows; ++r) {
                const auto here = static_cast<double>(span(r).first);
                const auto before = static_cast<double>(span(r - 1).first);
                out[r] = std::abs(here - before);
            }
            return shares_of(std::move(out));
        case ScatterField::NOVELTY: {
            const auto scores = scores_of(sound, step);
            for (size_t r = 1; r < rows; ++r) {
                const auto& here = scores[table.grain[r]];
                const auto& before = scores[table.grain[r - 1]];
                double sum = 0.0;
                for (size_t m = 0; m < step.measures.size(); ++m) {
                    const double d = here[m] - before[m];
                    sum += step.measures[m].weight * d * d;
                }
                out[r] = std::sqrt(sum);
            }
            return shares_of(std::move(out));
        }
        case ScatterField::PERCENTILE: {
            const auto scores = scores_of(sound, step);
            std::vector<double> score(rows, 0.0);
            for (size_t r = 0; r < rows; ++r) {
                for (size_t m = 0; m < step.measures.size(); ++m) {
                    const double sign = step.measures[m].direction == SortingDirection::ASCENDING ? 1.0 : -1.0;
                    score[r] += sign * step.measures[m].weight * scores[table.grain[r]][m];
                }
            }
            for (size_t r = 0; r < rows; ++r) {
                const auto below = std::ranges::count_if(score, [&](double other) { return other < score[r]; });
                out[r] = static_cast<double>(below) / last;
            }
            return out;
        }
        case ScatterField::RECURRENCE: {
            std::map<Span, size_t> seen;
            for (size_t r = 0; r < rows; ++r) {
                out[r] = static_cast<double>(seen[span(r)]++);
            }
            return shares_of(std::move(out));
        }
        case ScatterField::DRAWN: {
            Kinesis::Stochastic::Stochastic draw(static_cast<Kinesis::Stochastic::Algorithm>(step.draw), step.seed);
            for (size_t r = 0; r < rows; ++r) {
                out[r] = std::clamp(draw(0.0, 1.0), 0.0, 1.0);
            }
            return out;
        }
        case ScatterField::START:
            for (size_t r = 0; r < rows; ++r) {
                out[r] = static_cast<double>(table.start[r]);
            }
            return shares_of(std::move(out));
        case ScatterField::GAP: {
            std::vector<size_t> by_start(rows);
            std::iota(by_start.begin(), by_start.end(), size_t { 0 });
            std::ranges::stable_sort(by_start, {}, [&](size_t r) { return table.start[r]; });
            for (size_t k = 0; k + 1 < rows; ++k) {
                out[by_start[k]] = static_cast<double>(table.start[by_start[k + 1]] - table.start[by_start[k]]);
            }
            if (rows > 1) {
                out[by_start[rows - 1]] = out[by_start[rows - 2]];
            }
            return shares_of(std::move(out));
        }
        }
        return out;
    }

    double mapped(double field, const ScatterStep& step)
    {
        switch (static_cast<ScatterMap>(step.map)) {
        case ScatterMap::LINEAR:
            return step.low + (step.high - step.low) * field;
        case ScatterMap::EXPONENTIAL:
            return step.low * std::pow(step.high / step.low, field);
        case ScatterMap::PALETTE:
        default: {
            const size_t count = step.values.size();
            const auto at = static_cast<size_t>(std::floor(field * static_cast<double>(count)));
            return step.values[std::min(at, count - 1)];
        }
        }
    }

    /** Each row's value replaced by its grain's own for the quantity, where it has a finite one. */
    void owned(std::vector<double>& values, const GrainScatter& table, const Sound& sound, ScatterQuantity quantity)
    {
        const auto& key = own_value(quantity);
        for (size_t r = 0; r < values.size(); ++r) {
            const double* own = sound.regions[table.grain[r]].get(key);
            if (own != nullptr && std::isfinite(*own)) {
                values[r] = *own;
            }
        }
    }

    void spaced(GrainScatter& table, const std::vector<double>& values, double rate)
    {
        double elapsed = 0.0;
        for (size_t r = 0; r < table.start.size(); ++r) {
            if (r > 0) {
                elapsed += std::max(values[r], 0.0);
            }
            table.start[r] = static_cast<uint64_t>(std::llround(elapsed * rate));
        }
    }

    /** Where in [start - reach, start + reach] the head of a piece best correlates with what is laid, the nearest of equals. */
    uint64_t best_fit(std::span<const double> head, const std::vector<double>& laid, uint64_t start, uint64_t reach)
    {
        double head_energy = 0.0;
        for (const double v : head) {
            head_energy += v * v;
        }
        uint64_t best = start;
        double best_score = 0.0;
        uint64_t best_move = 0;
        const uint64_t from = start > reach ? start - reach : 0;
        for (uint64_t at = from; at <= start + reach; ++at) {
            double dot = 0.0;
            double laid_energy = 0.0;
            for (size_t j = 0; j < head.size() && at + j < laid.size(); ++j) {
                dot += head[j] * laid[at + j];
                laid_energy += laid[at + j] * laid[at + j];
            }
            if (laid_energy <= 0.0 || head_energy <= 0.0) {
                continue;
            }
            const double score = dot / std::sqrt(head_energy * laid_energy);
            const uint64_t move = at > start ? at - start : start - at;
            if (score > best_score || (score == best_score && score > 0.0 && move < best_move)) {
                best = at;
                best_score = score;
                best_move = move;
            }
        }
        return best;
    }

    void lay(std::vector<double>& laid, const std::vector<double>& piece, uint64_t start, double weight)
    {
        if (laid.size() < start + piece.size()) {
            laid.resize(start + piece.size(), 0.0);
        }
        for (size_t j = 0; j < piece.size(); ++j) {
            laid[start + j] += weight * piece[j];
        }
    }

    std::vector<double> piece_of(const Sound& sound, const Span& span, const std::vector<double>& shape, uint32_t channel)
    {
        const std::vector<size_t> at_zero { 0 };
        return D::overlap_add_intervals(sound.channels[channel], { span }, at_zero, shape);
    }

    void spliced(GrainScatter& table, const std::vector<double>& values, const Sound& sound)
    {
        const uint32_t channel = sound.config.channel;
        std::vector<double> laid;
        for (size_t r = 0; r < table.start.size(); ++r) {
            const auto& span = *sound.spans[table.grain[r]];
            if (r > 0) {
                const auto reach = static_cast<uint64_t>(std::llround(std::max(values[r], 0.0) * sound.rate));
                const size_t head = std::min<size_t>(length_of(span), sound.config.window_size);
                const std::span<const double> source(sound.channels[channel].data() + span.first, head);
                table.start[r] = best_fit(source, laid, table.start[r], reach);
            }
            lay(laid, piece_of(sound, span, table.shape[r], channel), table.start[r], table.weight[r]);
        }
    }

    void weighed(GrainScatter& table, const std::vector<double>& values)
    {
        for (size_t r = 0; r < table.weight.size(); ++r) {
            table.weight[r] = std::max(values[r], 0.0);
        }
    }

    void spread(GrainScatter& table, const std::vector<double>& values)
    {
        for (size_t r = 0; r < table.levels.size(); ++r) {
            Kinesis::cyclic_weights(values[r], table.levels[r]);
        }
    }

    void trailed(GrainScatter& table, const std::vector<double>& values, const ScatterStep& step, const Sound& sound)
    {
        GrainScatter out { .config = table.config };
        for (size_t r = 0; r < table.grain.size(); ++r) {
            const auto apart = static_cast<uint64_t>(std::llround(std::max(values[r], 0.0) * sound.rate));
            std::vector<size_t> echoed;
            for (const size_t to : sound.connections[table.grain[r]]) {
                if (sound.spans[to]) {
                    echoed.push_back(to);
                }
            }
            double weight = table.weight[r];
            for (uint32_t k = 0; k <= step.echoes; ++k) {
                const size_t grain = k == 0 || echoed.empty() ? table.grain[r] : echoed[(k - 1) % echoed.size()];
                out.grain.push_back(grain);
                out.start.push_back(table.start[r] + k * apart);
                out.weight.push_back(weight);
                out.levels.push_back(table.levels[r]);
                out.shape.push_back(table.shape[r]);
                weight *= step.decay;
            }
        }
        table = std::move(out);
    }

    /** The shape with its middle moved to a place from 0 to 1 along it, each half stretched to fit. */
    std::vector<double> leaned(const std::vector<double>& shape, double middle)
    {
        const size_t count = shape.size();
        if (count < 2) {
            return shape;
        }
        const double p = std::clamp(middle, 0.0, 1.0);
        const auto last = static_cast<double>(count - 1);
        std::vector<double> out(count);
        for (size_t j = 0; j < count; ++j) {
            const double u = static_cast<double>(j) / last;
            const double t = u <= p ? (p > 0.0 ? 0.5 * u / p : 0.5) : 0.5 + 0.5 * (u - p) / (1.0 - p);
            const double at = t * last;
            const auto k = std::min(static_cast<size_t>(at), count - 2);
            const double w = at - static_cast<double>(k);
            out[j] = shape[k] + (shape[k + 1] - shape[k]) * w;
        }
        return out;
    }

    uint32_t outputs_of(const Sound& sound)
    {
        return sound.config.outputs > 0 ? sound.config.outputs : static_cast<uint32_t>(sound.channels.size());
    }

    GrainScatter table_of(const Sound& sound)
    {
        GrainScatter table { .config = sound.config };
        const uint32_t outputs = outputs_of(sound);
        uint64_t at = 0;
        for (size_t g = 0; g < sound.spans.size(); ++g) {
            if (!sound.spans[g]) {
                continue;
            }
            table.grain.push_back(g);
            table.start.push_back(at);
            table.weight.push_back(1.0);
            table.levels.emplace_back(outputs, 1.0);
            table.shape.push_back(sound.config.shape);
            at += length_of(*sound.spans[g]);
        }

        for (const auto& step : steps_of(sound.config)) {
            auto values = field_of(table, sound, step);
            for (double& v : values) {
                v = mapped(v, step);
            }
            owned(values, table, sound, static_cast<ScatterQuantity>(step.quantity));
            switch (static_cast<ScatterQuantity>(step.quantity)) {
            case ScatterQuantity::SPLICED:
                spliced(table, values, sound);
                break;
            case ScatterQuantity::SPREAD:
                spread(table, values);
                break;
            case ScatterQuantity::TRAILED:
                trailed(table, values, step, sound);
                break;
            case ScatterQuantity::WEIGHED:
                weighed(table, values);
                break;
            case ScatterQuantity::SHAPED:
                for (size_t r = 0; r < table.shape.size(); ++r) {
                    table.shape[r] = leaned(table.shape[r], values[r]);
                }
                break;
            case ScatterQuantity::SPACED:
            default:
                spaced(table, values, sound.rate);
                break;
            }
        }
        return table;
    }

}

const Facet<double>& own_value(ScatterQuantity quantity)
{
    static const std::array<Facet<double>, static_cast<size_t>(ScatterQuantity::WEIGHED) + 1> keys {};
    return keys.at(static_cast<size_t>(quantity));
}

void detail::check_scatter(const ScatterTransformerConfig& config)
{
    validate(config);
}

GrainScatter scatter_table(std::span<const Kakshya::Region> regions,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const ScatterTransformerConfig& config)
{
    validate(config);
    return table_of(sound_of(regions, container, config));
}

namespace {

    /** What one output makes when each grain is a run of spectral frames laid in the spectral domain. */
    std::vector<double> framed(const Sound& sound, const GrainScatter& table, uint32_t from, size_t output, size_t length)
    {
        const uint32_t size = sound.config.frame_size;
        const uint32_t hop = size / 4;
        std::vector<double> out(length, 0.0);
        std::vector<double> norm(length, 0.0);
        for (size_t r = 0; r < table.grain.size(); ++r) {
            const double weight = table.weight[r] * table.levels[r][output];
            if (weight == 0.0) {
                continue;
            }
            const auto& span = *sound.spans[table.grain[r]];
            const std::span<const double> grain(sound.channels[from].data() + span.first, length_of(span));
            const auto spectra = D::spectral_frames(grain, size, hop);
            const auto reach = static_cast<double>(grain.size());
            for (size_t f = 0; f < spectra.size(); ++f) {
                const double centre = (static_cast<double>(f * hop) + 0.5 * static_cast<double>(size)) / reach;
                const double envelope = table.shape[r].empty() ? 1.0 : Kinesis::sample_table(table.shape[r], centre);
                D::accumulate_spectrum(out, norm, spectra[f], static_cast<size_t>(table.start[r]) + f * hop, weight * envelope, size);
            }
        }
        D::normalise_overlap(out, norm);
        return out;
    }

}

DataIO scatter_sound(std::span<const Kakshya::Region> regions,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container, const ScatterTransformerConfig& cfg)
{
    const auto sound = sound_of(regions, container, cfg);
    auto table = table_of(sound);
    const uint32_t outputs = outputs_of(sound);

    size_t length = 0;
    for (size_t r = 0; r < table.grain.size(); ++r) {
        length = std::max<size_t>(length, table.start[r] + length_of(*sound.spans[table.grain[r]]));
    }

    std::vector<Kakshya::DataVariant> channels;
    channels.reserve(outputs);
    for (uint32_t o = 0; o < outputs; ++o) {
        const auto from = static_cast<uint32_t>(o % sound.channels.size());
        if (sound.config.frame_size > 0) {
            channels.emplace_back(framed(sound, table, from, o, length));
            continue;
        }
        std::vector<double> out(length, 0.0);
        for (size_t r = 0; r < table.grain.size(); ++r) {
            const double weight = table.weight[r] * table.levels[r][o];
            if (weight == 0.0) {
                continue;
            }
            lay(out, piece_of(sound, *sound.spans[table.grain[r]], table.shape[r], from), table.start[r], weight);
        }
        channels.emplace_back(std::move(out));
    }

    std::vector<std::pair<std::pair<size_t, size_t>, std::pair<size_t, size_t>>> laid;
    laid.reserve(table.grain.size());
    for (size_t r = 0; r < table.grain.size(); ++r) {
        const auto& span = *sound.spans[table.grain[r]];
        const auto start = static_cast<size_t>(table.start[r]);
        laid.emplace_back(std::pair { start, start + length_of(span) }, span);
    }

    DataIO answer { std::move(channels) };
    answer.facets.set(laid_from(), std::move(laid));
    answer.facets.set(std::move(table));
    return answer;
}

} // namespace MayaFlux::Yantra::Granular
