#include "ContourTransformer.hpp"

#include "MayaFlux/Kakshya/Source/SoundStreamContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Kinesis/Discrete/Analysis.hpp"
#include "MayaFlux/Kinesis/Discrete/Extract.hpp"
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Kinesis/Discrete/Spectral.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"
#include "MayaFlux/Kinesis/Discrete/Transform.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"
#include "MayaFlux/Yantra/Executors/Audio/SpectralChain.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationHelper.hpp"
#include "MayaFlux/Yantra/Transformers/GpuSpectralTransformer.hpp"

namespace MayaFlux::Yantra::Granular {

namespace {

    namespace D = Kinesis::Discrete;

    using Spans = std::vector<std::pair<size_t, size_t>>;
    using Channels = std::vector<std::vector<double>>;

    /** Moves samples by one value per window in [-1, 1], 0 leaving a window as it is. */
    using Move = std::function<std::vector<double>(const std::vector<double>&, const std::vector<double>&)>;

    constexpr double k_none = std::numeric_limits<double>::quiet_NaN();

    /** Cost of a move against how near it comes, so of moves that come as near the least is kept. */
    constexpr double k_lean = 1.0e-4;

    constexpr uint32_t k_rounds = 2;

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

    /** A value per window spread over every sample, linear between window centres and held past the outer ones. */
    std::vector<double> along(const std::vector<double>& per_window, size_t samples, uint32_t window, uint32_t hop)
    {
        std::vector<double> out(samples, per_window.empty() ? 0.0 : per_window.front());
        if (per_window.size() < 2 || samples == 0) {
            return out;
        }
        const double half = static_cast<double>(window) / 2.0;
        const double step = static_cast<double>(hop);
        const double inverse = 1.0 / step;
        const auto sample_at = [samples](double place) {
            return static_cast<size_t>(std::clamp(std::ceil(place), 0.0, static_cast<double>(samples)));
        };
        for (size_t i = 0; i + 1 < per_window.size(); ++i) {
            const double centre = half + static_cast<double>(i) * step;
            const size_t first = sample_at(centre);
            const size_t end = sample_at(centre + step);
            const double a = per_window[i];
            const double slope = (per_window[i + 1] - a) * inverse;
            for (size_t s = first; s < end; ++s) {
                out[s] = a + slope * (static_cast<double>(s) - centre);
            }
        }
        const size_t tail = sample_at(half + static_cast<double>(per_window.size() - 1) * step);
        std::fill(out.begin() + static_cast<std::ptrdiff_t>(tail), out.end(), per_window.back());
        return out;
    }

    bool still(const std::vector<double>& contour)
    {
        return std::ranges::all_of(contour, [](double u) { return u == 0.0; });
    }

    // ------------------------------------------------------------------------
    // Matching measures
    // ------------------------------------------------------------------------

    /** What each window should measure, per measure, and how far apart values of each measure lie. */
    struct Aim {
        std::vector<std::vector<double>> wanted;
        std::vector<double> spread;
        std::vector<bool> aimed;
        size_t windows { 0 };
    };

    std::vector<std::vector<double>> measured(const ContourStep& step, const std::vector<double>& samples, double rate)
    {
        std::vector<std::vector<double>> out;
        out.reserve(step.measures.size());
        for (const auto& measure : step.measures) {
            out.push_back(measure_windows(measure, samples, step.window_size, step.hop_size, rate));
        }
        return out;
    }

    Aim aim_of(const ContourStep& step, const std::vector<double>& samples, double rate, const Spans& grains)
    {
        const auto own = measured(step, samples, rate);
        Aim aim;
        aim.windows = std::numeric_limits<size_t>::max();
        for (size_t m = 0; m < own.size(); ++m) {
            if (own[m].empty()) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                    std::source_location::current(),
                    "ContourTransformer: measure {} gave no windows; the sound may be shorter than the window, or its analyzer needs a device or a longer window",
                    m);
            }
            aim.windows = std::min(aim.windows, own[m].size());
        }

        std::vector<size_t> starts(aim.windows);
        for (size_t i = 0; i < starts.size(); ++i) {
            starts[i] = i * step.hop_size;
        }
        const size_t length = length_of(grains);
        aim.aimed.assign(aim.windows, false);

        for (const auto& values : own) {
            const std::vector<double> mine(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(aim.windows));
            const auto [at, gathered] = D::gather_intervals(mine, starts, grains);
            std::vector<double> wanted(aim.windows, k_none);
            for (size_t i = 0; i < aim.windows; ++i) {
                const auto from = gathered_at(at, starts[i], length);
                if (from && *from < gathered.size() && std::isfinite(gathered[*from]) && std::isfinite(mine[i])) {
                    wanted[i] = mine[i] + step.amount * (gathered[*from] - mine[i]);
                    aim.aimed[i] = true;
                }
            }
            aim.wanted.push_back(std::move(wanted));

            double sum = 0.0;
            double squares = 0.0;
            size_t count = 0;
            for (const double v : mine) {
                if (std::isfinite(v)) {
                    sum += v;
                    squares += v * v;
                    ++count;
                }
            }
            const double mean = count > 0 ? sum / static_cast<double>(count) : 0.0;
            const double deviation = count > 0 ? std::sqrt(std::max(squares / static_cast<double>(count) - mean * mean, 0.0)) : 0.0;
            aim.spread.push_back(deviation > 0.0 ? deviation : (std::abs(mean) > 0.0 ? std::abs(mean) : 1.0));
        }
        return aim;
    }

    /** Weighted squared standard scores of one window from its aim, nothing when no measure reaches it. */
    double distance(const Aim& aim, const std::vector<std::vector<double>>& values, const ContourStep& step, size_t window)
    {
        double sum = 0.0;
        bool any = false;
        for (size_t m = 0; m < values.size(); ++m) {
            if (window >= values[m].size()) {
                continue;
            }
            const double wanted = aim.wanted[m][window];
            const double value = values[m][window];
            if (!std::isfinite(wanted) || !std::isfinite(value)) {
                continue;
            }
            const double z = (value - wanted) / aim.spread[m];
            sum += step.measures[m].weight * z * z;
            any = true;
        }
        return any ? sum : k_none;
    }

    /**
     * Values in [lower, upper] per window, searched so that the samples moved by them come nearest the aim.
     * Each round tries the same offsets on every window at once and measures the moved samples once per offset.
     */
    std::vector<double> searched(const ContourStep& step, const Aim& aim, const std::vector<double>& samples, double rate,
        const Move& move, const std::vector<double>& lower, const std::vector<double>& upper)
    {
        const size_t n = aim.windows;
        std::vector<double> settled(n, 0.0);
        if (std::ranges::none_of(aim.aimed, [](bool a) { return a; })) {
            return settled;
        }

        const uint32_t count = step.candidates;
        const uint32_t middle = count / 2;
        std::vector<uint32_t> nearest_first(count);
        std::iota(nearest_first.begin(), nearest_first.end(), 0U);
        std::ranges::stable_sort(nearest_first, [middle](uint32_t a, uint32_t b) {
            return std::abs(static_cast<int64_t>(a) - middle) < std::abs(static_cast<int64_t>(b) - middle);
        });

        double reach = 1.0;
        std::vector<double> contour(n);
        for (uint32_t round = 0; round < k_rounds; ++round) {
            const double spacing = 2.0 * reach / static_cast<double>(count - 1);
            std::vector<double> offsets(count);
            for (uint32_t c = 0; c < count; ++c) {
                offsets[c] = c == middle ? 0.0 : (static_cast<double>(c) - static_cast<double>(middle)) * spacing;
            }

            std::vector<std::vector<double>> error(count, std::vector<double>(n, k_none));
            for (uint32_t c = 0; c < count; ++c) {
                for (size_t i = 0; i < n; ++i) {
                    contour[i] = aim.aimed[i] ? std::clamp(settled[i] + offsets[c], lower[i], upper[i]) : 0.0;
                }
                const auto values = measured(step, move(samples, contour), rate);
                for (size_t i = 0; i < n; ++i) {
                    if (aim.aimed[i]) {
                        const double d = distance(aim, values, step, i);
                        error[c][i] = std::isfinite(d) ? d + k_lean * contour[i] * contour[i] : k_none;
                    }
                }
            }

            for (size_t i = 0; i < n; ++i) {
                if (!aim.aimed[i]) {
                    continue;
                }
                uint32_t best = middle;
                double least = error[middle][i];
                for (const uint32_t c : nearest_first) {
                    if (std::isfinite(error[c][i]) && (!std::isfinite(least) || error[c][i] < least)) {
                        best = c;
                        least = error[c][i];
                    }
                }
                if (!std::isfinite(least)) {
                    continue;
                }
                double offset = offsets[best];
                if (least > 0.0 && best > 0 && best + 1 < count) {
                    const double before = error[best - 1][i];
                    const double after = error[best + 1][i];
                    const double bend = before - 2.0 * least + after;
                    if (std::isfinite(before) && std::isfinite(after) && bend > 0.0) {
                        offset += std::clamp(spacing * (before - after) / (2.0 * bend), -spacing / 2.0, spacing / 2.0);
                    }
                }
                settled[i] = std::clamp(settled[i] + offset, lower[i], upper[i]);
            }
            reach = spacing;
        }
        return settled;
    }

    // ------------------------------------------------------------------------
    // DYNAMICS
    // ------------------------------------------------------------------------

    std::vector<double> gained(const std::vector<double>& samples, const std::vector<double>& contour, const ContourStep& step)
    {
        if (still(contour)) {
            return samples;
        }
        const double reach = std::log(step.most_gain);
        std::vector<double> per_window(contour.size());
        for (size_t i = 0; i < contour.size(); ++i) {
            per_window[i] = contour[i] == 0.0 ? 1.0 : std::exp(contour[i] * reach);
        }
        const auto gain = along(per_window, samples.size(), step.window_size, step.hop_size);
        auto out = samples;
        for (size_t s = 0; s < out.size(); ++s) {
            out[s] *= gain[s];
        }
        return out;
    }

    /** The moved samples with each window's level brought back to what it was before the move. */
    std::vector<double> level_kept(const std::vector<double>& before, std::vector<double> moved, const ContourStep& step)
    {
        const size_t windows = D::num_windows(std::min(before.size(), moved.size()), step.window_size, step.hop_size);
        if (windows == 0) {
            return moved;
        }
        const auto was = D::rms(before, windows, step.hop_size, step.window_size);
        const auto is = D::rms(moved, windows, step.hop_size, step.window_size);
        std::vector<double> restore(windows, 1.0);
        for (size_t i = 0; i < windows; ++i) {
            if (was[i] > 0.0 && is[i] > 0.0) {
                restore[i] = was[i] / is[i];
            }
        }
        const auto level = along(restore, moved.size(), step.window_size, step.hop_size);
        for (size_t s = 0; s < moved.size(); ++s) {
            moved[s] *= level[s];
        }
        return moved;
    }

    /** Each magnitude raised to an exponent of its window, each window's level then restored. */
    std::vector<double> curved(const std::vector<double>& samples, const std::vector<double>& contour, const ContourStep& step)
    {
        if (still(contour)) {
            return samples;
        }
        const double reach = std::log(step.most_curve);
        std::vector<double> per_window(contour.size());
        for (size_t i = 0; i < contour.size(); ++i) {
            per_window[i] = contour[i] == 0.0 ? 1.0 : std::exp(contour[i] * reach);
        }
        const auto exponent = along(per_window, samples.size(), step.window_size, step.hop_size);
        std::vector<double> shaped(samples.size());
        for (size_t s = 0; s < shaped.size(); ++s) {
            shaped[s] = exponent[s] == 1.0 ? samples[s] : std::copysign(std::pow(std::abs(samples[s]), exponent[s]), samples[s]);
        }
        return level_kept(samples, std::move(shaped), step);
    }

    Channels moved_dynamics(Channels channels, uint32_t measured_channel, double rate, const Spans& grains, const ContourStep& step)
    {
        const Move gain = [&step](const std::vector<double>& x, const std::vector<double>& u) { return gained(x, u, step); };
        const Move curve = [&step](const std::vector<double>& x, const std::vector<double>& u) { return curved(x, u, step); };

        auto x = channels[measured_channel];
        const auto aim = aim_of(step, x, rate, grains);
        const std::vector<double> least(aim.windows, -1.0);
        const std::vector<double> most(aim.windows, 1.0);

        const auto first = searched(step, aim, x, rate, gain, least, most);
        x = gain(x, first);
        const auto shape = searched(step, aim, x, rate, curve, least, most);
        x = curve(x, shape);
        std::vector<double> lower(aim.windows);
        std::vector<double> upper(aim.windows);
        for (size_t i = 0; i < aim.windows; ++i) {
            lower[i] = -1.0 - first[i];
            upper[i] = 1.0 - first[i];
        }
        const auto second = searched(step, aim, x, rate, gain, lower, upper);

        for (auto& channel : channels) {
            channel = gain(curve(gain(channel, first), shape), second);
        }
        return channels;
    }

    // ------------------------------------------------------------------------
    // PITCHED
    // ------------------------------------------------------------------------

    /** Where periods were heard and at what frequency, 0 where none was. */
    struct Heard {
        std::vector<size_t> positions;
        std::vector<double> frequencies;
    };

    Heard heard_by_model(const std::vector<double>& samples, double rate, const ContourStep& step)
    {
        constexpr uint32_t k_network_rate = 16000;
        PitchAnalyzerConfig heard_with;
        heard_with.weights_path = step.pitch_weights;
        heard_with.flush_tail = true;
        PitchAnalysis found;
        try {
            PitchAnalyzer<> network(heard_with);
            const auto heard = D::resample(samples, static_cast<uint32_t>(rate), k_network_rate);
            found = network.analyze_pitch(std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { heard } });
        } catch (const std::exception& e) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                std::source_location::current(), "ContourTransformer: the pitch was not heard: {}", e.what());
        }

        Heard out;
        const size_t count = std::min({ found.positions.size(), found.frequencies.size(), found.confidence.size() });
        for (size_t i = 0; i < count; ++i) {
            const auto frame = static_cast<size_t>(static_cast<double>(found.positions[i]) * rate / k_network_rate);
            if (frame >= samples.size()) {
                break;
            }
            out.positions.push_back(frame);
            out.frequencies.push_back(found.confidence[i] >= step.confidence_threshold ? found.frequencies[i] : 0.0);
        }
        return out;
    }

    /** Repetition heard by WaveformAnalyzer on the device, unbiased so one threshold serves every pitch, or nothing without one. */
    std::optional<Heard> heard_on_device(const std::vector<double>& samples, double rate, uint32_t window, const ContourStep& step)
    {
        const DataIO input { std::vector<Kakshya::DataVariant> { samples } };
        if (!(StandardWaveformAnalyzer::fitness(input) > 0.0F)) {
            return std::nullopt;
        }
        WaveformAnalyzerConfig settings;
        settings.method = WaveformMethod::PERIOD;
        settings.window_size = window;
        settings.hop_size = step.hop_size;
        settings.sample_rate = rate;
        settings.low_frequency = step.low_frequency;
        settings.high_frequency = step.high_frequency;
        settings.unbiased_periodicity = true;
        StandardWaveformAnalyzer analyzer(settings);
        const auto answer = analyzer.apply_operation(input);
        const auto* record = answer.facets.get<WaveformAnalysis>();
        if (!record || record->channels.empty()) {
            return std::nullopt;
        }
        const auto& found = record->channels.front();
        Heard out;
        const size_t count = std::min({ found.period.size(), found.periodicity.size(), found.window_positions.size() });
        for (size_t i = 0; i < count; ++i) {
            const auto [first, end] = found.window_positions[i];
            out.positions.push_back((first + end) / 2);
            out.frequencies.push_back(found.period[i] > 0.0 && found.periodicity[i] >= step.confidence_threshold
                    ? rate / found.period[i]
                    : 0.0);
        }
        return out;
    }

    Heard heard_by_repetition(const std::vector<double>& samples, double rate, const ContourStep& step)
    {
        const auto shortest = static_cast<uint32_t>(std::max(1.0, std::floor(rate / step.high_frequency)));
        const auto longest = static_cast<uint32_t>(std::ceil(rate / step.low_frequency));
        const uint32_t window = std::max(step.window_size, 2 * longest + 2);
        if (auto heard = heard_on_device(samples, rate, window, step)) {
            return std::move(*heard);
        }
        const size_t windows = D::num_windows(samples.size(), window, step.hop_size);
        const auto [strengths, lags] = D::periodicity(samples, windows, step.hop_size, window, shortest, longest);

        Heard out;
        for (size_t i = 0; i < windows && i < lags.size() && i < strengths.size(); ++i) {
            out.positions.push_back(i * step.hop_size + window / 2);
            out.frequencies.push_back(lags[i] > 0 && strengths[i] >= step.confidence_threshold
                    ? rate / static_cast<double>(lags[i])
                    : 0.0);
        }
        return out;
    }

    /**
     * The period in samples at every sample, from what was heard sharpened by refine_fundamental: linear between
     * two heard periods, held from the nearer one next to a stretch with none, 0 inside such a stretch.
     */
    std::vector<double> periods_along(const Heard& heard, const std::vector<double>& samples, double rate)
    {
        std::vector<double> out(samples.size(), 0.0);
        const size_t count = std::min(heard.positions.size(), heard.frequencies.size());
        if (count == 0) {
            return out;
        }
        std::vector<double> period(count, 0.0);
        for (size_t i = 0; i < count; ++i) {
            if (heard.frequencies[i] > 0.0) {
                const double hz = D::refine_fundamental(samples, heard.positions[i], heard.frequencies[i], rate);
                period[i] = hz > 0.0 ? rate / hz : 0.0;
            }
        }
        size_t j = 0;
        for (size_t s = 0; s < out.size(); ++s) {
            while (j + 1 < count && heard.positions[j + 1] <= s) {
                ++j;
            }
            if (s <= heard.positions[0] || j + 1 >= count) {
                out[s] = s <= heard.positions[0] ? period[0] : period[count - 1];
                continue;
            }
            const double a = period[j];
            const double b = period[j + 1];
            const auto from = static_cast<double>(heard.positions[j]);
            const auto to = static_cast<double>(heard.positions[j + 1]);
            const double along_span = (static_cast<double>(s) - from) / std::max(to - from, 1.0);
            if (a > 0.0 && b > 0.0) {
                out[s] = a + (b - a) * along_span;
            } else {
                out[s] = along_span < 0.5 ? a : b;
            }
        }
        return out;
    }

    /**
     * The two parts remixed: each window's odds of repeating energy against the rest moved by a factor of up to
     * most_share either way, with their summed energy kept.
     */
    std::vector<double> remixed(const std::pair<std::vector<double>, std::vector<double>>& parts,
        const std::vector<double>& contour, const ContourStep& step)
    {
        const auto& [periodic, aperiodic] = parts;
        std::vector<double> out(periodic.size());
        for (size_t i = 0; i < out.size(); ++i) {
            out[i] = periodic[i] + aperiodic[i];
        }
        if (still(contour)) {
            return out;
        }
        const size_t windows = D::num_windows(out.size(), step.window_size, step.hop_size);
        if (windows == 0) {
            return out;
        }
        const auto repeating = D::rms(periodic, windows, step.hop_size, step.window_size);
        const auto rest = D::rms(aperiodic, windows, step.hop_size, step.window_size);
        const double reach = std::log(step.most_share);
        std::vector<double> lift(windows, 1.0);
        std::vector<double> keep(windows, 1.0);
        for (size_t i = 0; i < windows && i < contour.size(); ++i) {
            const double ep = repeating[i] * repeating[i];
            const double ea = rest[i] * rest[i];
            if (contour[i] == 0.0 || !(ep > 0.0) || !(ea > 0.0)) {
                continue;
            }
            const double share = ep / (ep + ea);
            const double odds = (ep / ea) * std::exp(contour[i] * reach);
            const double moved = odds / (1.0 + odds);
            lift[i] = std::sqrt(moved / share);
            keep[i] = std::sqrt((1.0 - moved) / (1.0 - share));
        }
        const auto lifted = along(lift, out.size(), step.window_size, step.hop_size);
        const auto kept = along(keep, out.size(), step.window_size, step.hop_size);
        for (size_t i = 0; i < out.size(); ++i) {
            out[i] = lifted[i] * periodic[i] + kept[i] * aperiodic[i];
        }
        return out;
    }

    std::vector<double> ratios_of(const std::vector<double>& contour, size_t samples, const ContourStep& step)
    {
        std::vector<double> per_window(contour.size());
        for (size_t i = 0; i < contour.size(); ++i) {
            per_window[i] = contour[i] == 0.0 ? 1.0 : std::exp2(contour[i] * step.most_octaves);
        }
        return along(per_window, samples, step.window_size, step.hop_size);
    }

    Channels moved_pitched(Channels channels, uint32_t measured_channel, double rate, const Spans& grains, const ContourStep& step)
    {
        const auto& source = channels[measured_channel];
        Heard heard;
        const auto how = static_cast<PitchedMove>(step.pitched_move);
        if (how == PitchedMove::PERIODS || how == PitchedMove::PERIODIC_SHARE) {
            heard = step.pitch_weights.empty() ? heard_by_repetition(source, rate, step) : heard_by_model(source, rate, step);
        }

        if (how == PitchedMove::PERIODIC_SHARE) {
            constexpr uint32_t k_periods = 4;
            const auto period_at = periods_along(heard, source, rate);
            const auto parts = D::pitch_scaled_split(source, period_at, k_periods, step.hop_size);
            const Move share = [&](const std::vector<double>&, const std::vector<double>& u) { return remixed(parts, u, step); };
            const auto aim = aim_of(step, source, rate, grains);
            const auto contour = searched(step, aim, source, rate, share,
                std::vector<double>(aim.windows, -1.0), std::vector<double>(aim.windows, 1.0));
            for (size_t c = 0; c < channels.size(); ++c) {
                channels[c] = c == measured_channel
                    ? remixed(parts, contour, step)
                    : remixed(D::pitch_scaled_split(channels[c], period_at, k_periods, step.hop_size), contour, step);
            }
            return channels;
        }

        const Move move = [&](const std::vector<double>& x, const std::vector<double>& u) {
            if (still(u)) {
                return x;
            }
            const auto ratios = ratios_of(u, x.size(), step);
            switch (how) {
            case PitchedMove::RESAMPLED_WINDOWS:
                return level_kept(x, D::resampled_overlap_add(x, ratios, step.window_size, step.hop_size), step);
            case PitchedMove::SCALED_BINS:
                return level_kept(x, D::frequency_scale(x, ratios, step.window_size, step.hop_size), step);
            case PitchedMove::PERIODS:
            default: {
                std::vector<double> targets(heard.positions.size(), 0.0);
                for (size_t p = 0; p < targets.size(); ++p) {
                    if (heard.frequencies[p] > 0.0) {
                        targets[p] = heard.frequencies[p] * ratios[std::min(heard.positions[p], ratios.size() - 1)];
                    }
                }
                auto out = D::pitch_synchronous_overlap_add(x, heard.positions, heard.frequencies, rate, 1.0, 1.0, targets);
                out.resize(x.size(), 0.0);
                return level_kept(x, std::move(out), step);
            }
            }
        };

        const auto aim = aim_of(step, source, rate, grains);
        const auto contour = searched(step, aim, source, rate, move,
            std::vector<double>(aim.windows, -1.0), std::vector<double>(aim.windows, 1.0));
        for (auto& channel : channels) {
            channel = move(channel, contour);
        }
        return channels;
    }

    // ------------------------------------------------------------------------
    // PROJECTIONS
    // ------------------------------------------------------------------------

    std::vector<double> trimmed(const std::vector<double>& padded, uint32_t pad, size_t size)
    {
        return { padded.begin() + pad, padded.begin() + pad + static_cast<std::ptrdiff_t>(size) };
    }

    /** The step's rows, SpectralAnalyzer's total, first moment and bands when it gives none. */
    std::vector<double> rows_of(const ContourStep& step)
    {
        if (!step.rows.empty()) {
            return step.rows;
        }
        SpectralAnalyzerConfig shape;
        shape.window_size = step.window_size;
        shape.band_edges = step.band_edges;
        return StandardSpectralAnalyzer::weights_for(shape);
    }

    /**
     * What each frame's rows should come to, from every frame's own values and the grains; empty for a frame
     * where any row has none. Frame f of a signal continued by window_size on each side is centred on sample
     * f * hop - window_size / 2 of the sound.
     */
    std::vector<std::vector<double>> projection_aims(const std::vector<double>& projected, size_t count, size_t size,
        const Spans& grains, const ContourStep& step)
    {
        const size_t frames = projected.size() / count;
        const double lead = static_cast<double>(step.window_size) / 2.0 - static_cast<double>(step.window_size);
        const auto last = static_cast<double>(size - 1);
        const auto centre_of = [&](size_t f) { return static_cast<double>(f * step.hop_size) + lead; };
        const auto value = [&](size_t f, size_t r) {
            const double amount = projected[f * count + r];
            if (!step.as_ratios || r == 0) {
                return amount;
            }
            const double whole = projected[f * count];
            return whole > 0.0 ? amount / whole : k_none;
        };

        std::vector<size_t> positions;
        std::vector<size_t> placed;
        for (size_t f = 0; f < frames; ++f) {
            const double centre = centre_of(f);
            if (centre >= 0.0 && centre <= last) {
                positions.push_back(static_cast<size_t>(centre));
                placed.push_back(f);
            }
        }

        const size_t length = length_of(grains);
        std::vector<std::vector<double>> wanted(frames, std::vector<double>(count, k_none));
        std::vector<bool> aimed(frames, true);
        for (size_t r = 0; r < count; ++r) {
            std::vector<double> series(placed.size());
            for (size_t j = 0; j < placed.size(); ++j) {
                series[j] = value(placed[j], r);
            }
            const auto [at, gathered] = D::gather_intervals(series, positions, grains);
            for (size_t f = 0; f < frames; ++f) {
                const auto position = static_cast<size_t>(std::clamp(centre_of(f), 0.0, last));
                const auto from = gathered_at(at, position, length);
                const double own = value(f, r);
                if (from && *from < gathered.size() && std::isfinite(gathered[*from]) && std::isfinite(own)) {
                    wanted[f][r] = own + step.amount * (gathered[*from] - own);
                } else {
                    aimed[f] = false;
                }
            }
        }
        for (size_t f = 0; f < frames; ++f) {
            if (!aimed[f]) {
                wanted[f].clear();
            }
        }
        return wanted;
    }

    /** Amplitude gains of one frame's bins that bring its rows to what they should come to, from its power. */
    std::vector<double> tilt_of(std::span<const double> power, const std::vector<double>& rows,
        const std::vector<double>& wanted, const ContourStep& step)
    {
        double whole = 0.0;
        for (size_t b = 0; b < power.size(); ++b) {
            whole += rows[b] * power[b];
        }
        std::vector<double> targets(wanted.size());
        for (size_t r = 0; r < wanted.size(); ++r) {
            targets[r] = !step.as_ratios ? wanted[r] : (r == 0 ? whole : wanted[r] * whole);
        }
        auto gains = D::exponential_tilt(power, rows, targets, step.most_tilt);
        for (double& g : gains) {
            g = std::sqrt(g);
        }
        return gains;
    }

    /**
     * PROJECTIONS with the power measured by SpectralAnalyzer and the gains applied by SpectralChain, where
     * GpuSpectralTransformer would take the device for the same channels; nothing otherwise.
     */
    std::optional<Channels> projections_on_device(const Channels& channels, uint32_t measured_channel, const Spans& grains,
        const ContourStep& step, const std::vector<double>& rows)
    {
        const uint32_t window = step.window_size;
        if (window > SpectralChain::max_points
            || !(GpuSpectralTransformer<>::fitness(DataIO { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()) }) > 1.0F)) {
            return std::nullopt;
        }
        const size_t bins = window / 2 + 1;
        const size_t count = rows.size() / bins;
        const size_t size = channels[measured_channel].size();
        const auto padded = D::autoregressive_extension(channels[measured_channel], window);

        std::vector<double> power;
        try {
            SpectralAnalyzerConfig settings;
            settings.window_size = window;
            settings.hop_size = step.hop_size;
            settings.keep_spectrum = true;
            StandardSpectralAnalyzer analyzer(settings);
            const auto analysis = analyzer.analyze_spectrum(std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { padded } });
            if (analysis.channels.empty()) {
                return std::nullopt;
            }
            power = analysis.channels.front().power;
        } catch (const std::exception&) {
            return std::nullopt;
        }
        const size_t frames = power.size() / bins;
        if (frames == 0) {
            return std::nullopt;
        }

        std::vector<double> projected(frames * count, 0.0);
        for (size_t f = 0; f < frames; ++f) {
            for (size_t r = 0; r < count; ++r) {
                for (size_t b = 0; b < bins; ++b) {
                    projected[f * count + r] += rows[r * bins + b] * power[f * bins + b];
                }
            }
        }
        const auto wanted = projection_aims(projected, count, size, grains, step);

        std::vector<std::vector<double>> tilts(frames);
        for (size_t f = 0; f < frames; ++f) {
            if (wanted[f].empty()) {
                continue;
            }
            const auto gains = tilt_of(std::span<const double>(power.data() + f * bins, bins), rows, wanted[f], step);
            auto& full = tilts[f];
            full.resize(window);
            for (uint32_t k = 0; k < window; ++k) {
                full[k] = gains[k <= window / 2 ? k : window - k];
            }
        }

        SpectralChain chain(window);
        const auto gain_rows = [&tilts, window](size_t first, size_t many) {
            std::vector<double> out(many * window, 1.0);
            for (size_t f = first; f < first + many; ++f) {
                if (f < tilts.size() && !tilts[f].empty()) {
                    std::ranges::copy(tilts[f], out.begin() + static_cast<std::ptrdiff_t>((f - first) * window));
                }
            }
            return out;
        };
        Channels out(channels.size());
        for (size_t c = 0; c < channels.size(); ++c) {
            const auto extended = c == measured_channel ? padded : D::autoregressive_extension(channels[c], window);
            out[c] = trimmed(chain.apply_gain_rows(extended, step.hop_size, gain_rows), window, channels[c].size());
        }
        return out;
    }

    Channels moved_projections(Channels channels, uint32_t measured_channel, const Spans& grains, const ContourStep& step)
    {
        const uint32_t window = step.window_size;
        const uint32_t hop = step.hop_size;
        const size_t bins = window / 2 + 1;
        const auto rows = rows_of(step);
        const size_t count = rows.size() / bins;
        const size_t size = channels[measured_channel].size();
        if (size == 0 || count == 0) {
            return channels;
        }
        if (auto moved = projections_on_device(channels, measured_channel, grains, step, rows)) {
            return std::move(*moved);
        }

        const auto padded = D::autoregressive_extension(channels[measured_channel], window);
        const auto wanted = projection_aims(D::spectral_projection(padded, window, hop, rows, D::hann(window)), count, size, grains, step);

        std::vector<std::vector<double>> tilts(wanted.size());
        std::vector<double> power(bins);
        const auto measured_moved = D::apply_spectral(padded, window, hop,
            [&](std::vector<std::complex<double>>& spec, size_t f) {
                if (f >= wanted.size() || wanted[f].empty()) {
                    return;
                }
                for (size_t b = 0; b < bins; ++b) {
                    power[b] = std::norm(spec[b]);
                }
                auto gains = tilt_of(power, rows, wanted[f], step);
                for (size_t b = 0; b < bins; ++b) {
                    spec[b] *= gains[b];
                }
                tilts[f] = std::move(gains);
            });

        for (size_t c = 0; c < channels.size(); ++c) {
            if (c == measured_channel) {
                channels[c] = trimmed(measured_moved, window, size);
                continue;
            }
            const auto moved = D::apply_spectral(D::autoregressive_extension(channels[c], window), window, hop,
                [&tilts](std::vector<std::complex<double>>& spec, size_t f) {
                    if (f >= tilts.size() || tilts[f].empty()) {
                        return;
                    }
                    for (size_t b = 0; b < spec.size(); ++b) {
                        spec[b] *= tilts[f][b];
                    }
                });
            channels[c] = trimmed(moved, window, channels[c].size());
        }
        return channels;
    }

    /** The steps to make: those given, or one of the selected family with Granular's defaults. */
    std::vector<ContourStep> steps_of(const ContourTransformerConfig& config)
    {
        if (!config.steps.empty()) {
            return config.steps;
        }
        ContourStep step;
        step.quantity = config.operation;
        if (static_cast<ContourQuantity>(config.operation) == ContourQuantity::PITCHED) {
            step.measures = { { .by = MeasuredBy::ENERGY, .energy = EnergyMethod::ZERO_CROSSING } };
        }
        return { step };
    }

    void refuse(std::string_view why)
    {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "ContourTransformer: {}", why);
    }

    void validate(const ContourStep& step)
    {
        const auto quantity = static_cast<ContourQuantity>(step.quantity);
        if (step.window_size < 2 || step.hop_size == 0 || step.hop_size > step.window_size) {
            refuse("a step's hop must be above 0 and at most its window");
        }
        if (!std::isfinite(step.amount)) {
            refuse("a step's amount must be a number");
        }
        const bool spectral_window = step.window_size >= 64 && std::has_single_bit(step.window_size)
            && step.hop_size <= step.window_size / 2;

        if (quantity == ContourQuantity::PROJECTIONS) {
            if (!spectral_window) {
                refuse("PROJECTIONS needs a window that is a power of two from 64 and a hop of at most half of it");
            }
            const size_t bins = step.window_size / 2 + 1;
            if (!step.rows.empty() && step.rows.size() % bins != 0) {
                refuse("PROJECTIONS rows must hold window_size / 2 + 1 weights each");
            }
            if (step.rows.empty()) {
                const auto& edges = step.band_edges;
                bool ascending = edges.size() >= 2;
                for (size_t i = 0; ascending && i < edges.size(); ++i) {
                    ascending = edges[i] >= 0.0 && edges[i] <= 1.0 && (i == 0 || edges[i] > edges[i - 1]);
                }
                if (!ascending) {
                    refuse("PROJECTIONS band edges must ascend strictly within 0 to 1");
                }
            }
            if (!(step.most_tilt >= 0.0)) {
                refuse("PROJECTIONS most_tilt must be 0 or above");
            }
            return;
        }

        if (step.measures.empty()) {
            refuse("PITCHED and DYNAMICS need at least one measure");
        }
        for (const auto& measure : step.measures) {
            if (!(measure.weight > 0.0) || !std::isfinite(measure.weight)) {
                refuse("a measure's weight must be a positive number");
            }
        }
        if (step.candidates < 3 || step.candidates % 2 == 0) {
            refuse("a step tries an odd number of candidates, at least 3");
        }

        if (quantity == ContourQuantity::DYNAMICS) {
            if (!(step.most_gain >= 1.0) || !std::isfinite(step.most_gain) || !(step.most_curve >= 1.0) || !std::isfinite(step.most_curve)) {
                refuse("DYNAMICS most_gain and most_curve must be numbers of at least 1");
            }
            return;
        }

        if (!(step.most_octaves >= 0.0) || !std::isfinite(step.most_octaves)) {
            refuse("PITCHED most_octaves must be a number of at least 0");
        }
        const auto how = static_cast<PitchedMove>(step.pitched_move);
        if (how == PitchedMove::RESAMPLED_WINDOWS && step.hop_size > step.window_size / 2) {
            refuse("RESAMPLED_WINDOWS needs a hop of at most half the window");
        }
        if (how == PitchedMove::SCALED_BINS && !spectral_window) {
            refuse("SCALED_BINS needs a window that is a power of two from 64 and a hop of at most half of it");
        }
        const bool hears = how == PitchedMove::PERIODS || how == PitchedMove::PERIODIC_SHARE;
        if (hears && step.pitch_weights.empty() && !(step.low_frequency > 0.0 && step.high_frequency > step.low_frequency)) {
            refuse("PERIODS and PERIODIC_SHARE by autocorrelation need 0 < low_frequency < high_frequency");
        }
        if (how == PitchedMove::PERIODIC_SHARE && (!(step.most_share >= 1.0) || !std::isfinite(step.most_share))) {
            refuse("PERIODIC_SHARE most_share must be a number of at least 1");
        }
    }

}

ContourTransformer::ContourTransformer(ContourTransformerConfig config)
{
    for (const auto& step : steps_of(config)) {
        validate(step);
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
    for (const auto& step : steps_of(cfg)) {
        switch (static_cast<ContourQuantity>(step.quantity)) {
        case ContourQuantity::PITCHED:
            channels = moved_pitched(std::move(channels), cfg.channel, rate, grains, step);
            break;
        case ContourQuantity::PROJECTIONS:
            channels = moved_projections(std::move(channels), cfg.channel, grains, step);
            break;
        case ContourQuantity::DYNAMICS:
        default:
            channels = moved_dynamics(std::move(channels), cfg.channel, rate, grains, step);
            break;
        }
    }

    return output_type { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()) };
}

} // namespace MayaFlux::Yantra::Granular
