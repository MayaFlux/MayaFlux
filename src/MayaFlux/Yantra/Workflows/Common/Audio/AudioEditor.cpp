#include "AudioEditor.hpp"

#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Yantra/Analyzers/SpectralAnalyzer.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;
namespace Geo = Portal::Forma::Geometry;
namespace Plot = Portal::Forma::Plot;
using Topology = Portal::Graphics::PrimitiveTopology;

namespace {

    constexpr uint32_t k_hop = 256;
    constexpr size_t k_columns = 1024;
    constexpr size_t k_spectrum_columns = 512;
    constexpr size_t k_bins = k_audio_window / 2;
    constexpr glm::vec3 k_drawn { 1.0F, 1.0F, 1.0F };
    constexpr glm::vec3 k_measured { 0.45F, 0.75F, 0.9F };

    /** Segments, four floats each, drawn as lines of one colour. */
    Forma::GeometryFn<std::vector<float>> segments(glm::vec3 color, float thickness)
    {
        return [color, thickness](const std::vector<float>& state, std::vector<uint8_t>& out, Forma::Element&) {
            std::vector<Kakshya::LineVertex> verts;
            verts.reserve(state.size() / 2);
            for (size_t i = 0; i + 3 < state.size(); i += 4) {
                verts.push_back({ .position = { state[i], state[i + 1], 0.0F }, .color = glm::vec4(color, 1.0F), .thickness = thickness });
                verts.push_back({ .position = { state[i + 2], state[i + 3], 0.0F }, .color = glm::vec4(color, 1.0F), .thickness = thickness });
            }
            if (verts.empty()) {
                verts.assign(2, { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F), .thickness = 0.0F });
            }
            Geo::write_verts(out, verts);
        };
    }

    /** Segments of their own colours, seven floats each: two ends, then the colour. */
    Forma::GeometryFn<std::vector<float>> tinted(float thickness)
    {
        return [thickness](const std::vector<float>& state, std::vector<uint8_t>& out, Forma::Element&) {
            std::vector<Kakshya::LineVertex> verts;
            verts.reserve(state.size() / 7 * 2);
            for (size_t i = 0; i + 6 < state.size(); i += 7) {
                const glm::vec4 color { state[i + 4], state[i + 5], state[i + 6], 1.0F };
                verts.push_back({ .position = { state[i], state[i + 1], 0.0F }, .color = color, .thickness = thickness });
                verts.push_back({ .position = { state[i + 2], state[i + 3], 0.0F }, .color = color, .thickness = thickness });
            }
            if (verts.empty()) {
                verts.assign(2, { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F), .thickness = 0.0F });
            }
            Geo::write_verts(out, verts);
        };
    }

    /** A colour that turns once an octave, continuously: the same pitch in any octave looks the same. */
    glm::vec3 hue_of(double octaves)
    {
        const double turn = octaves - std::floor(octaves);
        const glm::dvec3 phase = glm::dvec3(turn) + glm::dvec3(0.0, 2.0 / 3.0, 1.0 / 3.0);
        const glm::dvec3 wave = 0.5 + 0.5 * glm::cos(phase * (2.0 * std::numbers::pi));
        return glm::vec3(0.25 + 0.75 * wave);
    }

    /** The pitch heard in [from, to), in octaves above 1 Hz, where the network was sure of one. */
    std::optional<double> heard_in(const AudioSource& source, uint64_t from, uint64_t to)
    {
        const auto begin = static_cast<size_t>(std::ranges::lower_bound(source.pitch_at, from) - source.pitch_at.begin());
        const auto stop = static_cast<size_t>(std::ranges::lower_bound(source.pitch_at, to) - source.pitch_at.begin());
        const uint64_t spacing = source.pitch_at.size() > 1 ? source.pitch_at[1] - source.pitch_at[0] : 0;
        size_t first = begin;
        size_t end = stop;
        if (end <= first) {
            if (begin == 0 || from > source.pitch_at[begin - 1] + spacing) {
                return std::nullopt;
            }
            first = begin - 1;
            end = begin;
        }
        double sum = 0.0;
        size_t count = 0;
        for (size_t i = first; i < end; ++i) {
            if (source.pitch_sure[i] >= k_pitch_sure && source.pitch_hz[i] > 0.0F) {
                sum += std::log2(source.pitch_hz[i]);
                ++count;
            }
        }
        return count > 0 ? std::optional<double> { sum / static_cast<double>(count) } : std::nullopt;
    }

    /**
     * The stretch of a spectrogram that is shown, analyzed again: a column a pixel and
     * every bin of the transform, each pixel row taking the bins its frequencies cover
     * and scaled to the band it lies in, so both pictures keep one brightness.
     */
    Plot::DetailPatch closer(const AudioSource& source, const Plot::DetailRequest& wanted)
    {
        constexpr size_t bins = k_bins;
        const auto first = static_cast<uint64_t>(std::max(std::floor(wanted.across.min), 0.0));
        if (source.length < first + k_audio_window) {
            return {};
        }
        const auto stretch = static_cast<size_t>(std::ceil(wanted.across.width()));
        const size_t hop = std::clamp<size_t>(stretch / std::max<size_t>(wanted.pixels.x, 1), 1, k_hop);
        const size_t windows = std::min<size_t>(std::max<size_t>(stretch / hop, 1), (source.length - first - k_audio_window) / hop + 1);
        const size_t rows = std::clamp<size_t>(wanted.pixels.y, 1, bins);

        std::vector<double> part((windows - 1) * hop + k_audio_window, 0.0);
        source.stream->get_channel_frames(std::span<double>(part), 0, first);

        SpectralAnalyzerConfig config;
        config.window_size = k_audio_window;
        config.hop_size = static_cast<uint32_t>(hop);
        config.band_edges.clear();
        for (size_t k = 0; k <= bins; ++k) {
            config.band_edges.push_back(static_cast<double>(k) / static_cast<double>(bins));
        }
        StandardSpectralAnalyzer analyzer(config);
        const auto found = analyzer.analyze_spectrum(
            DataIO { std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { std::move(part) } }, source.stream });
        if (found.channels.empty() || found.channels.front().band_energies.empty()) {
            return {};
        }
        const auto& energies = found.channels.front().band_energies;

        const auto edge = [](double band) {
            const double at = std::clamp(band, 0.0, static_cast<double>(k_audio_bands));
            const auto low = std::min<size_t>(static_cast<size_t>(at), k_audio_bands - 1);
            const auto& whole = band_bins();
            return static_cast<size_t>(std::ceil(std::lerp(
                static_cast<double>(whole[low]), static_cast<double>(whole[low + 1]), at - static_cast<double>(low))));
        };
        struct Row {
            size_t first;
            size_t last;
            double scale;
        };
        std::vector<Row> layout(rows);
        for (size_t r = 0; r < rows; ++r) {
            const double step = wanted.up.width() * k_audio_bands / static_cast<double>(rows);
            const double low = wanted.up.min * k_audio_bands + step * static_cast<double>(r);
            const size_t from = std::min<size_t>(edge(low), bins - 1);
            const size_t to = std::clamp<size_t>(edge(low + step), from + 1, bins);
            const double inside = std::min<double>(std::floor(low + 0.5 * step), k_audio_bands - 1);
            const size_t whole = std::max<size_t>(edge(inside + 1.0) - edge(inside), 1);
            layout[r] = { from, to, static_cast<double>(whole) / static_cast<double>(to - from) };
        }

        std::vector<double> table(energies.size() * rows, 0.0);
        for (size_t w = 0; w < energies.size(); ++w) {
            for (size_t r = 0; r < rows; ++r) {
                double sum = 0.0;
                for (size_t k = layout[r].first; k < layout[r].last && k < energies[w].size(); ++k) {
                    sum += energies[w][k];
                }
                table[w * rows + r] = sum * layout[r].scale;
            }
        }

        auto storage = std::make_shared<Plot::SeriesStorage>(table.size(), Kakshya::GpuDataFormat::FLOAT32);
        storage->write(table);
        return {
            .data = storage->source().grouped(static_cast<uint32_t>(rows)),
            .across = { .min = static_cast<double>(first), .max = static_cast<double>(first + energies.size() * hop) },
            .up = wanted.up,
            .range = std::nullopt,
        };
    }

} // namespace

AudioEditor::AudioEditor(Forma::Surface surface, std::shared_ptr<AudioSource> source, Events events,
    std::array<bool, 3> plots)
    : AudioPlayer(std::move(surface), std::move(source), std::move(events))
    , m_plots(plots)
{
}

std::vector<AudioPlayer::LaneSpec> AudioEditor::lanes() const
{
    const auto plot = [this](AudioLane lane) {
        const auto index = static_cast<size_t>(lane);
        return LaneSpec { .lane = lane,
            .laid = m_plots[index],
            .open = m_plots[index] && !m_source->hidden[index],
            .eye = m_plots[index] };
    };
    return {
        plot(AudioLane::Waveform),
        plot(AudioLane::Spectrogram),
        plot(AudioLane::Pitch),
        { .lane = AudioLane::Curves, .laid = !m_source->curves.empty(), .open = !m_source->curves.empty(), .eye = false },
        { .lane = AudioLane::Taps, .laid = true, .open = true, .eye = false },
        { .lane = AudioLane::Regions, .laid = true, .open = true, .eye = false },
    };
}

void AudioEditor::build_lanes()
{
    m_level = shape(segments(k_drawn, 2.0F), Topology::LINE_LIST);
    m_heard = shape(tinted(2.0F), Topology::LINE_LIST);
    m_target = shape(segments(k_drawn, 2.0F), Topology::LINE_LIST);
    build_measured();
    if (!open(AudioLane::Spectrogram)) {
        return;
    }
    m_storage = std::make_shared<Plot::SeriesStorage>(k_spectrum_columns * k_audio_bands, Kakshya::GpuDataFormat::FLOAT32);
    m_storage->write(std::vector<double>(k_spectrum_columns * k_audio_bands, 0.0));
    Plot::DevicePlotSpec spec;
    spec.data = m_storage->source().grouped(k_audio_bands);
    spec.bounds = lane_box(AudioLane::Spectrogram);
    spec.name = m_source->name + "/spectrogram";
    const float peak = std::max(m_source->spectrum_peak, 1.0e-6F);
    spec.range.min = peak * 1.0e-7F;
    spec.range.max = peak;
    spec.look = Plot::PlotRaster { .logarithmic = true };
    m_raster = Plot::DevicePlot::place(m_surface, std::move(spec));
    m_surface.layer().set_interactive(m_raster.id(), false);
}

void AudioEditor::attached()
{
    if (!m_raster) {
        return;
    }
    m_detail = Plot::Detail::attach(m_surface, m_raster, m_navigator,
        [source = std::weak_ptr<AudioSource>(m_source)](const Plot::DetailRequest& wanted,
            const std::function<void(Plot::DetailPatch)>& deliver) {
            const auto held = source.lock();
            deliver(held ? closer(*held, wanted) : Plot::DetailPatch {});
        });
}

void AudioEditor::clear_lanes()
{
    m_detail.clear();
    if (m_raster) {
        m_raster.remove();
        m_raster = {};
    }
}

bool AudioEditor::focus()
{
    if (!m_detail || m_source->hidden[static_cast<size_t>(AudioLane::Spectrogram)]
        || m_source->shown[static_cast<size_t>(AudioLane::Spectrogram)].width() < 1.0 || !m_detail.request()) {
        return false;
    }
    m_surface.layer().bring_to_front(m_playhead.element.id);
    return true;
}

void AudioEditor::chosen(const std::optional<Forma::NavigatorSelection>& selection)
{
    if (!selection || !m_source->selected || !open(AudioLane::Spectrogram)) {
        return;
    }
    const auto rows = m_navigator.up().area(selection->up);
    const auto& box = lane_box(AudioLane::Spectrogram);
    if (!rows) {
        return;
    }
    const double low = std::max<double>(rows->min, box.min.y);
    const double high = std::min<double>(rows->max, box.max.y);
    if (high <= low || (low <= box.min.y && high >= box.max.y)) {
        return;
    }
    const auto& shown = m_source->shown[static_cast<size_t>(AudioLane::Spectrogram)];
    const auto bin = [&](double y) {
        const double along = std::clamp((y - box.min.y) / std::max<double>(box.height(), 1.0e-6), 0.0, 1.0);
        const double band = std::clamp(shown.min + along * shown.width(), 0.0, 1.0) * k_audio_bands;
        const auto at = std::min<size_t>(static_cast<size_t>(band), k_audio_bands - 1);
        return std::lerp(static_cast<double>(band_bins()[at]), static_cast<double>(band_bins()[at + 1]), band - static_cast<double>(at));
    };
    constexpr double k_exact = 1.0e-4;
    const auto first = static_cast<uint64_t>(std::floor(bin(low) + k_exact));
    const auto end = std::max<uint64_t>(static_cast<uint64_t>(std::ceil(bin(high) - k_exact)), first + 1);
    m_source->band = Stretch { first, end };
}

std::optional<Kinesis::AABB1D> AudioEditor::selection_up() const
{
    if (!m_source->band || !open(AudioLane::Spectrogram) || !m_navigator) {
        return std::nullopt;
    }
    const auto& bins = band_bins();
    const auto band_of = [&bins](double bin) {
        const auto after = std::upper_bound(bins.begin(), bins.end(), static_cast<size_t>(std::max(bin, 0.0)));
        const size_t low = std::min<size_t>(after == bins.begin() ? 0 : static_cast<size_t>(after - bins.begin()) - 1, k_audio_bands - 1);
        const double span = std::max<double>(static_cast<double>(bins[low + 1]) - static_cast<double>(bins[low]), 1.0);
        return std::clamp((static_cast<double>(low) + (bin - static_cast<double>(bins[low])) / span) / static_cast<double>(k_audio_bands), 0.0, 1.0);
    };
    const auto& box = lane_box(AudioLane::Spectrogram);
    const auto& shown = m_source->shown[static_cast<size_t>(AudioLane::Spectrogram)];
    const auto height = [&](double bin) {
        const double along = (band_of(bin) - shown.min) / std::max(shown.width(), 1.0e-9);
        return m_navigator.up().to_content(static_cast<double>(box.min.y) + along * static_cast<double>(box.height()));
    };
    const double low = height(static_cast<double>(m_source->band->first));
    const double high = height(static_cast<double>(m_source->band->second));
    return Kinesis::AABB1D { .min = std::min(low, high), .max = std::max(low, high) };
}

AudioPointer AudioEditor::pointer_at(glm::vec2 at) const
{
    if (has_flag(m_surface.ctx().modifiers(), IO::Modifiers::Shift)) {
        for (const AudioLane lane : { AudioLane::Waveform, AudioLane::Pitch }) {
            if (within(lane, at)) {
                return AudioPointer::Edit;
            }
        }
    }
    return AudioPlayer::pointer_at(at);
}

void AudioEditor::pressed(glm::vec2 at)
{
    AudioPlayer::pressed(at);
    m_stroking.reset();
    if ((m_surface.ctx().modifiers() & IO::Modifiers::Shift) == IO::Modifiers {}) {
        return;
    }
    for (const AudioLane lane : { AudioLane::Waveform, AudioLane::Pitch }) {
        if (within(lane, at)) {
            m_stroking = { lane, at };
            stroke(at, at);
        }
    }
}

void AudioEditor::dragged(glm::vec2 at)
{
    AudioPlayer::dragged(at);
    if (m_stroking) {
        stroke(m_stroking->second, at);
        m_stroking->second = at;
    }
}

void AudioEditor::stroke(glm::vec2 from, glm::vec2 to)
{
    auto& source = *m_source;
    const AudioLane lane = m_stroking->first;
    const auto& box = lane_box(lane);
    const auto& shown = source.shown[static_cast<size_t>(lane)];
    const auto height = [&box, &shown](float y) {
        const double along = std::clamp((y - box.min.y) / std::max(box.height(), 1.0e-6F), 0.0F, 1.0F);
        return shown.min + along * shown.width();
    };
    const uint64_t a = frame_at(from.x);
    const uint64_t b = frame_at(to.x);
    if (lane == AudioLane::Waveform) {
        source.level.stroke(a, 2.0 * height(from.y), b, 2.0 * height(to.y));
    } else {
        source.target.stroke(a, std::lerp(k_pitch_low, k_pitch_high, height(from.y)),
            b, std::lerp(k_pitch_low, k_pitch_high, height(to.y)));
    }
    source.reconcile_stack();
    draw_curves();
}

AudioPlayer::Ticks AudioEditor::ticks_of(AudioLane lane) const
{
    if (lane == AudioLane::Spectrogram) {
        const double rate = m_source->rate;
        return spread(m_source->shown[static_cast<size_t>(lane)], 5, [rate](double at) {
            const double band = std::clamp(at, 0.0, 1.0) * k_audio_bands;
            const auto low = std::min<size_t>(static_cast<size_t>(band), k_audio_bands - 1);
            const double bin = std::lerp(static_cast<double>(band_bins()[low]), static_cast<double>(band_bins()[low + 1]),
                band - static_cast<double>(low));
            return std::format("{:.0f} Hz", bin * rate / k_audio_window);
        });
    }
    if (lane == AudioLane::Pitch) {
        const auto& shown = m_source->shown[static_cast<size_t>(lane)];
        Ticks out;
        for (double octave = std::ceil(k_pitch_low); octave <= k_pitch_high; octave += 1.0) {
            const float at = lift(shown, (octave - k_pitch_low) / (k_pitch_high - k_pitch_low));
            if (at >= 0.0F && at <= 1.0F) {
                out.emplace_back(at, std::format("{:.0f} Hz", std::exp2(octave)));
            }
        }
        if (out.size() >= 2) {
            return out;
        }
        return spread(shown, 3, [](double at) {
            return std::format("{:.1f} Hz", std::exp2(std::lerp(k_pitch_low, k_pitch_high, at)));
        });
    }
    return AudioPlayer::ticks_of(lane);
}

std::vector<std::pair<Kinesis::AABB2D, Kinesis::AABB1D*>> AudioEditor::plot_boxes()
{
    auto out = AudioPlayer::plot_boxes();
    for (const auto& one : m_measured) {
        out.emplace_back(one.box, &one.curves->shown);
    }
    return out;
}

void AudioEditor::draw_lane_guides()
{
    for (const auto& one : m_measured) {
        const double low = one.low;
        const double high = one.high;
        draw_guides(one.box, one.curves->guides,
            spread(one.curves->shown, 3, [low, high](double at) { return std::format("{:.3g}", std::lerp(low, high, at)); }),
            one.curves->name);
    }
}

std::string AudioEditor::legend_of(AudioLane lane) const
{
    if (lane == AudioLane::Spectrogram) {
        return "brighter is louder";
    }
    if (lane == AudioLane::Pitch) {
        return "heard: coloured by place in the octave, drawn: white";
    }
    return AudioPlayer::legend_of(lane);
}

void AudioEditor::build_measured()
{
    m_measured.clear();
    if (!open(AudioLane::Curves)) {
        return;
    }
    const auto& lane = lane_box(AudioLane::Curves);
    const auto& held = m_source->curves;
    const float tall = lane.height() / static_cast<float>(std::max<size_t>(held.size(), 1));
    const float row = std::min(tall, m_metrics.row);
    const float left = m_names_left;
    const float right = lane.min.x - m_metrics.gap.x;
    const float cross = m_metrics.width_of("x");

    float top = lane.max.y;
    for (const auto& curves : held) {
        Measured one { .curves = curves, .box = { .min = { lane.min.x, top - tall + m_metrics.pixel.y }, .max = { lane.max.x, top } } };
        one.low = std::numeric_limits<double>::max();
        one.high = std::numeric_limits<double>::lowest();
        for (const auto& line : curves->lines) {
            for (const double value : line) {
                if (std::isfinite(value)) {
                    one.low = std::min(one.low, value);
                    one.high = std::max(one.high, value);
                }
            }
        }
        if (one.high < one.low) {
            one.low = one.high = 0.0;
        }

        View::label(m_surface, m_metrics, m_elements, { .min = { left, top - row }, .max = { right - cross, top } }, curves->name);
        if (tall >= 2.0F * row) {
            guide_switches({ .min = { left, top - 2.0F * row }, .max = { right, top - row } },
                [weak = std::weak_ptr<AudioCurves>(curves)]() -> PlotGuides* {
                    const auto held = weak.lock();
                    return held ? &held->guides : nullptr;
                });
        }
        View::button(m_surface, m_metrics, m_elements, { .min = { right - cross, top - row }, .max = { right, top } }, "x",
            [source = std::weak_ptr<AudioSource>(m_source), gone = std::weak_ptr<AudioCurves>(curves)] {
                if (const auto from = source.lock()) {
                    std::erase(from->curves, gone.lock());
                }
            });

        one.line = shape(segments(k_measured, 1.0F), Topology::LINE_LIST);
        m_measured.push_back(std::move(one));
        top -= tall;
    }
}

/** Where more points than columns are in view, each column keeps its furthest from zero. */
void AudioEditor::draw_measured()
{
    const auto& view = m_source->view;
    const size_t columns = columns_of(k_columns);
    for (auto& one : m_measured) {
        const auto& positions = one.curves->positions;
        auto first = static_cast<size_t>(std::ranges::lower_bound(positions, view.first) - positions.begin());
        auto end = static_cast<size_t>(std::ranges::lower_bound(positions, view.second) - positions.begin());
        first -= first > 0 ? 1 : 0;
        end = std::min(end + 1, positions.size());

        const double range = one.high - one.low;
        const size_t stride = std::max<size_t>((end - std::min(first, end)) / columns, 1);
        std::vector<float> drawn;
        for (const auto& line : one.curves->lines) {
            std::optional<glm::vec2> last;
            const size_t count = std::min(end, line.size());
            for (size_t from = first; from < count; from += stride) {
                double kept = line[from];
                for (size_t i = from; i < std::min(from + stride, count); ++i) {
                    if (std::isfinite(line[i]) && !(std::abs(line[i]) <= std::abs(kept))) {
                        kept = line[i];
                    }
                }
                if (!std::isfinite(kept)) {
                    last.reset();
                    continue;
                }
                const float height = lift(one.curves->shown, range > 0.0 ? (kept - one.low) / range : 0.5);
                if (height < 0.0F || height > 1.0F) {
                    last.reset();
                    continue;
                }
                const glm::vec2 point { x_of(positions[from]), one.box.min.y + one.box.height() * height };
                if (last) {
                    drawn.insert(drawn.end(), { last->x, last->y, point.x, point.y });
                }
                last = point;
            }
        }
        put(one.line, std::move(drawn));
    }
}

void AudioEditor::draw_lanes()
{
    draw_measured();
    draw_spectrum();
    draw_heard();
    draw_curves();
}

void AudioEditor::draw_spectrum()
{
    if (!m_raster) {
        return;
    }
    const auto& source = *m_source;
    std::vector<double> table(k_spectrum_columns * k_audio_bands, 0.0);
    for (size_t column = 0; column < k_spectrum_columns && !source.windows.empty(); ++column) {
        const uint64_t from = column_start(source.view, column, k_spectrum_columns);
        const uint64_t to = std::max(column_start(source.view, column + 1, k_spectrum_columns), from + 1);
        const auto first = static_cast<size_t>(std::ranges::lower_bound(source.windows, from) - source.windows.begin());
        auto end = static_cast<size_t>(std::ranges::lower_bound(source.windows, to) - source.windows.begin());
        size_t start = first;
        if (end <= start) {
            if (first == 0 || from >= source.windows[first - 1] + k_audio_window) {
                continue;
            }
            start = first - 1;
            end = first;
        }
        for (size_t w = start; w < end; ++w) {
            for (uint32_t band = 0; band < k_audio_bands; ++band) {
                table[column * k_audio_bands + band] += source.spectrum[w * k_audio_bands + band] / static_cast<double>(end - start);
            }
        }
    }
    m_storage->write(table);
    const auto& shown = source.shown[static_cast<size_t>(AudioLane::Spectrogram)];
    auto spec = m_raster.spec();
    auto look = std::get<Plot::PlotRaster>(spec.look);
    look.window = { .min = { 0.0F, static_cast<float>(shown.min) }, .max = { 1.0F, static_cast<float>(shown.max) } };
    spec.look = look;
    m_raster.sync(std::move(spec));
    if (shown.width() < 1.0) {
        m_detail.clear();
    }
}

/** One unbroken line: where no pitch was heard it holds the last one, drawn faintly. */
void AudioEditor::draw_heard()
{
    if (!open(AudioLane::Pitch)) {
        put(m_heard, {});
        return;
    }
    const auto& source = *m_source;
    const auto& lane = lane_box(AudioLane::Pitch);
    const size_t columns = columns_of(k_columns);

    std::vector<float> lines;
    lines.reserve(columns * 7);
    std::optional<glm::vec2> last;
    double held = 0.0;
    bool any = false;
    for (size_t column = 0; column < columns; ++column) {
        const uint64_t from = column_start(source.view, column, columns);
        const uint64_t to = std::max(column_start(source.view, column + 1, columns), from + 1);
        const auto heard = heard_in(source, from, to);
        if (heard) {
            held = std::clamp(*heard, k_pitch_low, k_pitch_high);
            any = true;
        }
        if (!any) {
            continue;
        }
        const float height = lift(source.shown[static_cast<size_t>(AudioLane::Pitch)],
            (held - k_pitch_low) / (k_pitch_high - k_pitch_low));
        if (height < 0.0F || height > 1.0F) {
            last.reset();
            continue;
        }
        const glm::vec2 at {
            lane.min.x + lane.width() * (static_cast<float>(column) + 0.5F) / static_cast<float>(columns),
            lane.min.y + lane.height() * height
        };
        const glm::vec2 start = last.value_or(at - glm::vec2(m_metrics.pixel.x, 0.0F));
        const glm::vec3 color = heard ? hue_of(held) : hue_of(held) * 0.4F;
        lines.insert(lines.end(), { start.x, start.y, at.x, at.y, color.r, color.g, color.b });
        last = at;
    }
    put(m_heard, std::move(lines));
}

void AudioEditor::draw_curves()
{
    const auto& source = *m_source;
    const auto polyline = [this, &source](AudioLane which, auto value) {
        const auto& lane = lane_box(which);
        const size_t columns = columns_of(k_columns);
        std::vector<float> lines;
        std::optional<glm::vec2> last;
        for (size_t column = 0; column < columns; ++column) {
            const std::optional<double> height = value(column_start(source.view, column, columns));
            if (!height) {
                last.reset();
                continue;
            }
            const glm::vec2 at {
                lane.min.x + lane.width() * (static_cast<float>(column) + 0.5F) / static_cast<float>(columns),
                lane.min.y + lane.height() * std::clamp(lift(source.shown[static_cast<size_t>(which)], *height), 0.0F, 1.0F)
            };
            if (last) {
                lines.insert(lines.end(), { last->x, last->y, at.x, at.y });
            }
            last = at;
        }
        return lines;
    };

    std::vector<float> level;
    if (open(AudioLane::Waveform)) {
        level = polyline(AudioLane::Waveform, [&](uint64_t from) -> std::optional<double> {
            const auto value = source.level.at(from);
            return value ? std::optional<double> { *value / 2.0 } : std::nullopt;
        });
    }
    put(m_level, std::move(level));

    std::vector<float> target;
    if (open(AudioLane::Pitch)) {
        target = polyline(AudioLane::Pitch, [&](uint64_t from) -> std::optional<double> {
            const auto value = source.target.at(from);
            return value ? std::optional<double> { (*value - k_pitch_low) / (k_pitch_high - k_pitch_low) } : std::nullopt;
        });
    }
    put(m_target, std::move(target));
}

} // namespace MayaFlux::Yantra::Common
