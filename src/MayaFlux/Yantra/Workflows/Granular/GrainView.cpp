#include "GrainView.hpp"

#include "Grains.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/Spatial/HitTest.hpp"
#include "MayaFlux/Kinesis/Stochastic/Stochastic.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
#include "MayaFlux/Kriya/SlicePattern.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Transitive/Parallel/AsyncGroup.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSourceUtils.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/ConfigView.hpp"

namespace MayaFlux::Yantra::Granular {

namespace Forma = Portal::Forma;
namespace View = Common::View;
using Common::AudioLane;
using Common::AudioSource;
using Common::Stretch;
using Topology = Portal::Graphics::PrimitiveTopology;

namespace {

    constexpr float k_player_edge = 0.40F;
    constexpr float k_column_left = 0.43F;
    constexpr uint32_t k_release_frames = 240;
    constexpr float k_point_pixels = 6.0F;
    constexpr float k_space_fov = 0.9F;
    constexpr float k_space_reach = 0.012F; ///< How near the pointer's ray a point is hit, per unit of the camera's distance
    constexpr float k_space_far = 1.0e9F; ///< The depth the space is hit at where no point is
    constexpr float k_card_width = 0.3F; ///< In a card's own units, which k_space_text scales into the space's
    constexpr float k_card_side = 0.04F; ///< How far right of the grain hovered the cards stand, in a card's units
    constexpr float k_card_step = 0.21F; ///< How far apart the cards stand up the column, in a card's units
    constexpr float k_space_text = 1.8F; ///< How much larger than on the flat a card or a name stands in the space
    constexpr size_t k_cards = 5;
    constexpr float k_flat_reach = 1.12F; ///< Half the width the flat space shows, the box being 2 across
    constexpr float k_flat_tolerance = 0.035F; ///< How near the pointer a point is hit when flat, in the space's units
    constexpr size_t k_card_columns = 48;
    constexpr const char* k_grain_list = "grains";

    using GrainList = std::vector<Kakshya::RegionSegment>;
    using GrainLists = std::vector<std::pair<std::string, std::shared_ptr<GrainList>>>;
    using Placed = std::tuple<Stretch, std::vector<double>, bool, glm::vec3, Stretch, size_t>;

    /** A Hann window over @p seconds, silent after, the envelope every voice of the pool has. */
    Kinesis::TimeMap hann_over(double seconds)
    {
        return { .fn = [seconds](const double& t) {
            return t >= seconds ? 0.0 : 0.5 * (1.0 - std::cos(2.0 * std::numbers::pi * t / seconds));
        } };
    }

    /**
     * A shape's gains over a reading of @p frames frames heard in @p seconds: the first on its first frame, the last
     * on its last, read linearly between, as Kinesis::Discrete::overlap_add_intervals spreads them; 0 after it.
     */
    Kinesis::TimeMap shape_over(std::vector<double> shape, uint64_t frames, double seconds)
    {
        return { .fn = [shape = std::move(shape), frames, seconds](const double& t) {
            if (shape.empty()) {
                return t < seconds ? 1.0 : 0.0;
            }
            if (t >= seconds || t < 0.0) {
                return 0.0;
            }
            if (shape.size() == 1 || frames < 2) {
                return shape.front();
            }
            const double last = seconds * static_cast<double>(frames - 1) / static_cast<double>(frames);
            const double at = std::min(t / std::max(last, 1.0e-12), 1.0) * static_cast<double>(shape.size() - 1);
            const auto below = static_cast<size_t>(at);
            const size_t above = std::min(below + 1, shape.size() - 1);
            return shape[below] + (shape[above] - shape[below]) * (at - static_cast<double>(below));
        } };
    }

    /** The name of the method field a measure by @p by reads. */
    std::string_view method_of(MeasuredBy by)
    {
        switch (by) {
        case MeasuredBy::STATISTICS:
            return "statistics";
        case MeasuredBy::SPECTRAL:
            return "spectral";
        case MeasuredBy::WAVEFORM:
            return "waveform";
        case MeasuredBy::ENERGY:
        default:
            return "energy";
        }
    }

    /**
     * Keep of each measure's tree only what is read: its analyzer, that analyzer's method, and @p kept besides.
     * The trees are the measures' in their order.
     */
    void keep_read(std::vector<AccessorTree>& trees, const std::vector<RegionMeasure>& measures, std::initializer_list<std::string_view> kept)
    {
        for (size_t i = 0; i < trees.size() && i < measures.size(); ++i) {
            const std::string_view method = method_of(static_cast<MeasuredBy>(measures[i].by));
            std::erase_if(trees[i].values, [&](const Accessor& value) {
                return value.name != "by" && value.name != method && std::ranges::find(kept, value.name) == kept.end();
            });
        }
    }

    /** Every value of a tree as name and text, in order, so two readings differ when any value does. */
    void write_values(const AccessorTree& tree, std::string& out)
    {
        for (const auto& value : tree.values) {
            out += value.name;
            out += '=';
            out += value.text();
            out += ';';
        }
        for (const auto& below : tree.trees) {
            out += below.name;
            out += '{';
            write_values(below, out);
            out += '}';
        }
    }

    using Notes = std::vector<std::pair<const void*, std::string_view>>;

    template <auto Member>
    std::pair<const void*, std::string_view> noted(std::string_view text)
    {
        return { FacetMember<Member>::id(), text };
    }

    /** Give every value of @p tree and below the note @p notes hold for its member. */
    void annotate(AccessorTree& tree, const Notes& notes)
    {
        for (auto& value : tree.values) {
            const auto found = std::ranges::find(notes, value.key, &Notes::value_type::first);
            if (found != notes.end()) {
                value.facets.set(Common::ConfigNote { .text = std::string(found->second) });
            }
        }
        for (auto& below : tree.trees) {
            annotate(below, notes);
        }
    }

    /** What each setting of the scatter does, for the pane. */
    const Notes& scatter_notes()
    {
        static const Notes notes {
            noted<&ScatterTransformerConfig::operation>("The one move made while there are no steps, with built-in values. Not read once a step is added."),
            noted<&ScatterTransformerConfig::outputs>("How many outputs the scatter makes; 0 is as many as the source has. Output n plays source channel n, wrapping round."),
            noted<&ScatterTransformerConfig::shape>("Each grain's envelope, as gains from its start to its end, before any SHAPED move. Heard in hear and render."),
            noted<&ScatterTransformerConfig::window_size>("Samples in each window when something here measures the grains."),
            noted<&ScatterTransformerConfig::hop_size>("Samples between those windows."),
            noted<&ScatterTransformerConfig::channel>("The source channel that measuring reads."),
            noted<&ScatterStep::quantity>("What this move changes: when each grain starts (SPACED), how far it slides to continue what came before (SPLICED), which outputs it sounds on (SPREAD), its echoes (TRAILED), or its envelope (SHAPED)."),
            noted<&ScatterStep::field>("A number from 0 to 1 for every grain, such as its place in the source or a random draw. The map turns it into this move's value."),
            noted<&ScatterStep::map>("How the field becomes the value. LINEAR and EXPONENTIAL run from low at 0 to high at 1. PALETTE picks one of values."),
            noted<&ScatterStep::values>("PALETTE: the values picked from. TURN: how many turns there are."),
            noted<&ScatterStep::low>("LINEAR and EXPONENTIAL: the value at field 0."),
            noted<&ScatterStep::high>("LINEAR and EXPONENTIAL: the value at field 1."),
            noted<&ScatterStep::draw>("DRAWN: how each grain's number is drawn."),
            noted<&ScatterStep::seed>("DRAWN: the seed, so the same seed repeats the draw."),
            noted<&ScatterStep::echoes>("TRAILED: how many echoes each grain gains."),
            noted<&ScatterStep::decay>("TRAILED: each echo's gain over the one before, 0 to 1."),
            noted<&RegionMeasure::by>("The analyzer the grains are measured by."),
            noted<&RegionMeasure::energy>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::statistics>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::spectral>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::waveform>("What the analyzer reads of each grain."),
            noted<&RegionMeasure::weight>("How much this measure counts when several are mixed."),
            noted<&RegionMeasure::direction>("Ascending counts a higher value for, descending against."),
        };
        return notes;
    }

    /** What each setting of the space does, for the pane. */
    const Notes& space_notes()
    {
        static const Notes notes {
            noted<&RegionSelectorConfig::window_size>("3D window only. Samples in each window a grain is measured with. SPECTRAL needs a power of two up to 2048."),
            noted<&RegionSelectorConfig::hop_size>("3D window only. Samples between those windows."),
            noted<&RegionSelectorConfig::channel>("3D window only. The source channel measured."),
            noted<&RegionMeasure::by>("3D window only. The analyzer this measure is read from. The first measure places grains across, the second up."),
            noted<&RegionMeasure::energy>("3D window only. What the analyzer reads of each grain."),
            noted<&RegionMeasure::statistics>("3D window only. What the analyzer reads of each grain."),
            noted<&RegionMeasure::spectral>("3D window only. What the analyzer reads of each grain."),
            noted<&RegionMeasure::waveform>("3D window only. What the analyzer reads of each grain."),
        };
        return notes;
    }

    std::string measure_name(const RegionMeasure& measure)
    {
        switch (static_cast<MeasuredBy>(measure.by)) {
        case MeasuredBy::ENERGY:
            return std::format("energy {}", Reflect::enum_to_string(static_cast<EnergyMethod>(measure.energy)));
        case MeasuredBy::STATISTICS:
            return std::format("statistics {}", Reflect::enum_to_string(static_cast<StatisticalMethod>(measure.statistics)));
        case MeasuredBy::SPECTRAL:
            return std::format("spectral {}", Reflect::enum_to_string(static_cast<SpectralMethod>(measure.spectral)));
        case MeasuredBy::WAVEFORM:
            return std::format("waveform {}", Reflect::enum_to_string(static_cast<WaveformMethod>(measure.waveform)));
        }
        return {};
    }

    /**
     * Each row's rank in a column among its finite values, from 0 for the least to 1 for the greatest, equal values
     * sharing the middle of their ranks, so a few outliers do not crowd the rest into a corner. 0.5 for one value or none.
     * With no such column, each row's place among the rows, which is the grains' order.
     */
    std::vector<float> spread_of(const Eigen::MatrixXd& values, Eigen::Index column)
    {
        std::vector<float> out(static_cast<size_t>(values.rows()), 0.5F);
        if (column >= values.cols()) {
            const auto last = static_cast<float>(std::max<Eigen::Index>(values.rows() - 1, 1));
            for (size_t r = 0; r < out.size(); ++r) {
                out[r] = static_cast<float>(r) / last;
            }
            return out;
        }
        std::vector<std::pair<double, size_t>> finite;
        for (Eigen::Index r = 0; r < values.rows(); ++r) {
            const double v = values(r, column);
            if (std::isfinite(v)) {
                finite.emplace_back(v, static_cast<size_t>(r));
            }
        }
        if (finite.size() < 2) {
            return out;
        }
        std::ranges::sort(finite);
        const auto last = static_cast<float>(finite.size() - 1);
        for (size_t i = 0; i < finite.size();) {
            size_t j = i;
            while (j + 1 < finite.size() && finite[j + 1].first == finite[i].first) {
                ++j;
            }
            const float rank = 0.5F * static_cast<float>(i + j) / last;
            for (size_t k = i; k <= j; ++k) {
                out[finite[k].second] = rank;
            }
            i = j + 1;
        }
        return out;
    }

}

// =============================================================================
// GrainPlayer
// =============================================================================

GrainPlayer::GrainPlayer(Forma::Surface surface, std::shared_ptr<AudioSource> source, Events events, Voices voices, Scatter scatter)
    : AudioPlayer(std::move(surface), std::move(source), std::move(events))
    , m_voices(std::move(voices))
    , m_scatter(std::move(scatter))
{
}

std::vector<Common::AudioPlayer::LaneSpec> GrainPlayer::lanes() const
{
    return {
        { .lane = AudioLane::Waveform, .laid = true, .open = true, .eye = false },
        { .lane = AudioLane::Own, .laid = true, .open = true, .eye = false },
        { .lane = AudioLane::Taps, .laid = true, .open = true, .eye = false },
    };
}

std::string GrainPlayer::own_name() const
{
    if (!m_scatter) {
        return "scatter";
    }
    const auto frames = std::get<1>(m_scatter());
    return frames > 0 ? std::format("scatter, {:.1f} s", static_cast<double>(frames) / std::max(m_source->rate, 1.0)) : "scatter";
}

bool GrainPlayer::sounding() const
{
    return AudioPlayer::sounding() || (m_scatter && std::get<2>(m_scatter()).has_value());
}

void GrainPlayer::build_lanes()
{
    if (m_scatter && open(AudioLane::Own)) {
        const auto scattered = m_scatter();
        const size_t outputs = scatter_outputs(std::get<0>(scattered), std::get<3>(scattered));
        const auto& box = lane_box(AudioLane::Own);
        const float band = box.height() / static_cast<float>(outputs);
        for (size_t o = 0; o < outputs && outputs > 1; ++o) {
            const float middle = box.max.y - band * (static_cast<float>(o) + 0.5F);
            View::label(m_surface, m_metrics, m_elements,
                { .min = { m_names_left, middle - m_metrics.row * 0.5F }, .max = { m_left - m_metrics.gap.x, middle + m_metrics.row * 0.5F } },
                std::format("out {}", o + 1), Common::palette().faded);
        }
    }
    m_scatter_boxes = shape(Forma::Geometry::tinted_boxes(m_metrics.pixel, 0.0F), Topology::TRIANGLE_LIST);
    m_voice_ticks = shape(Forma::Geometry::tinted_boxes(m_metrics.pixel, 0.0F), Topology::TRIANGLE_LIST);
    if (m_scatter && open(AudioLane::Own)) {
        const auto& box = lane_box(AudioLane::Own);
        const uint32_t id = m_surface.add(Forma::Element {}.with_name("scatter_lane").with_bounds(box)).id();
        m_elements.push_back(id);
        auto& ctx = m_surface.ctx();
        ctx.on_scroll(id, [this, box](uint32_t, glm::vec2 at, double, double dy) {
            const uint64_t frames = std::max<uint64_t>(std::get<1>(m_scatter()), 1);
            const Stretch shown = scatter_shown(frames);
            const double across = std::clamp(static_cast<double>((at.x - box.min.x) / box.width()), 0.0, 1.0);
            const double width = static_cast<double>(shown.second - shown.first);
            const double pivot = static_cast<double>(shown.first) + width * across;
            const double wider = std::clamp(width * std::pow(0.85, dy), std::min(64.0, static_cast<double>(frames)), static_cast<double>(frames));
            const double first = std::clamp(pivot - wider * across, 0.0, static_cast<double>(frames) - wider);
            m_scatter_shown = { static_cast<uint64_t>(first), static_cast<uint64_t>(first + wider) };
            draw_grains();
        });
        ctx.on_drag_begin(id, IO::MouseButtons::Left, [this](uint32_t, glm::vec2 at) { m_scatter_held = at.x; });
        ctx.on_drag(id, IO::MouseButtons::Left, [this, box](uint32_t, glm::vec2 at) {
            if (!m_scatter_held) {
                return;
            }
            const uint64_t frames = std::max<uint64_t>(std::get<1>(m_scatter()), 1);
            const Stretch shown = scatter_shown(frames);
            const double width = static_cast<double>(shown.second - shown.first);
            const double moved = static_cast<double>((*m_scatter_held - at.x) / box.width()) * width;
            m_scatter_held = at.x;
            const double first = std::clamp(static_cast<double>(shown.first) + moved, 0.0, static_cast<double>(frames) - width);
            m_scatter_shown = { static_cast<uint64_t>(first), static_cast<uint64_t>(first + width) };
            draw_grains();
        });
        ctx.on_drag_end(id, IO::MouseButtons::Left, [this](uint32_t, glm::vec2) { m_scatter_held.reset(); });
        ctx.on_move(id, [this, box](uint32_t, glm::vec2 at) {
            std::optional<size_t> found;
            if (!m_scatter_loudest.empty() && !m_scatter_loudest.front().empty()) {
                const size_t outputs = m_scatter_loudest.size();
                const size_t columns = m_scatter_loudest.front().size();
                const auto o = std::min(outputs - 1, static_cast<size_t>(std::max(0.0F, (box.max.y - at.y) / box.height()) * static_cast<float>(outputs)));
                const auto c = std::min(columns - 1, static_cast<size_t>(std::max(0.0F, (at.x - box.min.x) / box.width()) * static_cast<float>(columns)));
                if (const size_t index = m_scatter_loudest[o][c].second; index != SIZE_MAX) {
                    found = index;
                }
            }
            if (found != m_scatter_hovered) {
                m_scatter_hovered = found;
                draw_grains();
            }
        });
        ctx.on_leave(id, [this](uint32_t) {
            if (m_scatter_hovered) {
                m_scatter_hovered.reset();
                draw_grains();
            }
        });
        m_scatter_note = View::label(m_surface, m_metrics, m_elements, { .min = box.min, .max = { box.min.x, box.min.y + m_metrics.row } }, "");
    }
}

Common::Stretch GrainPlayer::scatter_shown(uint64_t frames) const
{
    if (m_scatter_shown.second <= m_scatter_shown.first || m_scatter_shown.second > frames) {
        return { 0, frames };
    }
    return m_scatter_shown;
}

size_t GrainPlayer::scatter_outputs(const std::vector<std::tuple<Stretch, std::vector<double>, bool, glm::vec3, Stretch, size_t>>& grains,
    const std::shared_ptr<const std::vector<std::vector<double>>>& sound)
{
    size_t outputs = sound ? std::max<size_t>(sound->size(), 1) : 1;
    for (const auto& grain : grains) {
        outputs = std::max(outputs, std::get<1>(grain).size());
    }
    return outputs;
}

void GrainPlayer::clear_lanes()
{
    m_scatter_loudest.clear();
    m_columns_for = {};
    m_scatter_hovered.reset();
    m_scatter_note.reset();
    m_scatter_boxes.reset();
    m_voice_ticks.reset();
}

void GrainPlayer::draw_lanes()
{
    draw_grains();
}

void GrainPlayer::draw_grains()
{
    if (m_scatter_boxes && open(AudioLane::Own) && m_scatter) {
        const auto& box = lane_box(AudioLane::Own);
        const auto [grains, frames, at, sound] = m_scatter();
        const size_t outputs = scatter_outputs(grains, sound);
        const float band = box.height() / static_cast<float>(outputs);
        const float strip = std::min(band * 0.14F, m_metrics.pixel.y * 10.0F);
        const Stretch shown = scatter_shown(std::max<uint64_t>(frames, 1));
        const double width = static_cast<double>(std::max<uint64_t>(shown.second - shown.first, 1));
        const auto x_at = [&box, shown, width](uint64_t frame) {
            const auto clamped = std::clamp(frame, shown.first, shown.second);
            return box.min.x + box.width() * static_cast<float>(static_cast<double>(clamped - shown.first) / width);
        };
        const auto columns = static_cast<size_t>(std::max(box.width() / m_metrics.pixel.x, 1.0F));
        if (m_scatter_hovered && *m_scatter_hovered >= grains.size()) {
            m_scatter_hovered.reset();
        }

        const std::tuple<const void*, Stretch, size_t> key { sound.get(), shown, columns };
        if (key != m_columns_for) {
            m_columns_for = key;
            m_columns.assign(outputs, std::vector<std::pair<float, float>>(columns, { 0.0F, 0.0F }));
            if (sound) {
                double peak = 1.0e-9;
                for (const auto& channel : *sound) {
                    for (const double sample : channel) {
                        peak = std::max(peak, std::abs(sample));
                    }
                }
                for (size_t o = 0; o < outputs && o < sound->size(); ++o) {
                    const auto& channel = (*sound)[o];
                    for (size_t c = 0; c < columns; ++c) {
                        const auto from = static_cast<size_t>(static_cast<double>(shown.first) + width * static_cast<double>(c) / static_cast<double>(columns));
                        const auto to = std::max(from + 1, static_cast<size_t>(static_cast<double>(shown.first) + width * static_cast<double>(c + 1) / static_cast<double>(columns)));
                        double low = 0.0;
                        double high = 0.0;
                        for (size_t k = from; k < to && k < channel.size(); ++k) {
                            low = std::min(low, channel[k]);
                            high = std::max(high, channel[k]);
                        }
                        m_columns[o][c] = { static_cast<float>(low / peak), static_cast<float>(high / peak) };
                    }
                }
            }
        }

        std::vector<std::vector<std::pair<float, size_t>>> loudest(outputs, std::vector<std::pair<float, size_t>>(columns, { 0.0F, SIZE_MAX }));
        std::vector<float> boxes;
        boxes.reserve((columns + grains.size()) * outputs * 7);
        for (size_t i = 0; i < grains.size(); ++i) {
            const auto& [span, levels, lit, tint, cut, number] = grains[i];
            if (span.second <= shown.first || span.first >= shown.second) {
                continue;
            }
            const auto first = static_cast<double>(span.first);
            const auto length = static_cast<double>(std::max<uint64_t>(span.second - span.first, 1));
            const auto c0 = static_cast<size_t>(std::max(0.0, (first - static_cast<double>(shown.first)) / width * static_cast<double>(columns)));
            const auto c1 = std::min(columns, static_cast<size_t>(std::ceil((static_cast<double>(span.second) - static_cast<double>(shown.first)) / width * static_cast<double>(columns))));
            for (size_t o = 0; o < levels.size() && o < outputs; ++o) {
                const auto level = static_cast<float>(std::clamp(levels[o], 0.0, 1.0));
                if (level <= 0.0F) {
                    continue;
                }
                for (size_t c = c0; c < c1; ++c) {
                    const double frame = static_cast<double>(shown.first) + width * (static_cast<double>(c) + 0.5) / static_cast<double>(columns);
                    const double phase = std::clamp((frame - first) / length, 0.0, 1.0);
                    const auto weight = level * static_cast<float>(0.5 - 0.5 * std::cos(2.0 * glm::pi<double>() * phase));
                    if (weight > loudest[o][c].first) {
                        loudest[o][c] = { weight, i };
                    }
                }
                const float x = x_at(span.first);
                const float bottom = box.max.y - band * static_cast<float>(o + 1);
                const bool marked = m_scatter_hovered == i;
                const glm::vec3 color = marked ? glm::vec3(1.0F) : lit ? glm::min(tint * 1.3F, glm::vec3(1.0F)) : tint * (0.35F + 0.5F * level);
                boxes.insert(boxes.end(), { x, x + m_metrics.pixel.x * (marked ? 3.0F : 1.0F), bottom + m_metrics.pixel.y, bottom + strip, color.r, color.g, color.b });
            }
        }

        const float step = box.width() / static_cast<float>(columns);
        for (size_t o = 0; o < outputs; ++o) {
            const float bottom = box.max.y - band * static_cast<float>(o + 1) + strip + m_metrics.pixel.y;
            const float top = box.max.y - band * static_cast<float>(o) - m_metrics.pixel.y * 2.0F;
            const float middle = (bottom + top) * 0.5F;
            const float half = (top - bottom) * 0.5F;
            boxes.insert(boxes.end(), { box.min.x, box.max.x, middle, middle + m_metrics.pixel.y, 0.18F, 0.18F, 0.18F });
            for (size_t c = 0; c < columns; ++c) {
                const auto [low, high] = o < m_columns.size() ? m_columns[o][c] : std::pair { 0.0F, 0.0F };
                const auto [weight, index] = loudest[o][c];
                if (index == SIZE_MAX && high - low <= 0.0F) {
                    continue;
                }
                glm::vec3 color(0.4F);
                if (index != SIZE_MAX) {
                    const auto& grain = grains[index];
                    color = m_scatter_hovered == index ? glm::vec3(1.0F)
                        : std::get<2>(grain)           ? glm::min(std::get<3>(grain) * 1.3F, glm::vec3(1.0F))
                                                       : std::get<3>(grain);
                }
                const float x = box.min.x + step * static_cast<float>(c);
                const float from = middle + half * low;
                const float to = std::max(middle + half * high, from + m_metrics.pixel.y);
                boxes.insert(boxes.end(), { x, x + step, from, to, color.r, color.g, color.b });
            }
        }
        m_scatter_loudest = std::move(loudest);

        if (m_scatter_note) {
            std::string note;
            Kinesis::AABB2D place { .min = box.min, .max = { box.min.x, box.min.y + m_metrics.row } };
            if (m_scatter_hovered) {
                const auto& [span, levels, lit, tint, cut, number] = grains[*m_scatter_hovered];
                const double rate = std::max(m_source->rate, 1.0);
                note = std::format("grain {}, cut at {:.3f} s, lands at {:.3f} s, level", number,
                    static_cast<double>(cut.first) / rate, static_cast<double>(span.first) / rate);
                for (const double level : levels) {
                    note += std::format(" {:.2f}", level);
                }
                const float wide = m_metrics.width_of(note) + m_metrics.pad.x * 2.0F;
                const float left = std::clamp(x_at(span.first), box.min.x, std::max(box.min.x, box.max.x - wide));
                place = { .min = { left, box.max.y - m_metrics.row * 1.1F }, .max = { left + wide, box.max.y - m_metrics.row * 0.1F } };
                const glm::vec4 ground = Common::palette().ground;
                boxes.insert(boxes.end(), { place.min.x, place.max.x, place.min.y, place.max.y, ground.r, ground.g, ground.b });
            }
            View::relabel(m_surface, m_metrics, *m_scatter_note, place, note);
        }
        if (shown.second - shown.first < frames) {
            const float total = static_cast<float>(std::max<uint64_t>(frames, 1));
            const float from = box.min.x + box.width() * static_cast<float>(shown.first) / total;
            const float to = std::max(box.min.x + box.width() * static_cast<float>(shown.second) / total, from + m_metrics.pixel.x * 2.0F);
            const glm::vec4 rule = Common::palette().faded;
            boxes.insert(boxes.end(), { box.min.x, box.max.x, box.max.y - m_metrics.pixel.y, box.max.y, rule.r * 0.4F, rule.g * 0.4F, rule.b * 0.4F });
            boxes.insert(boxes.end(), { from, to, box.max.y - m_metrics.pixel.y * 3.0F, box.max.y, rule.r, rule.g, rule.b });
        }
        if (at && *at >= shown.first && *at < shown.second) {
            const float x = x_at(*at);
            const glm::vec4 line = Common::palette().text;
            boxes.insert(boxes.end(), { x, x + m_metrics.pixel.x, box.min.y, box.max.y, line.r, line.g, line.b });
        }
        put(*m_scatter_boxes, std::move(boxes));
    }

    if (m_voice_ticks && open(AudioLane::Waveform) && m_voices) {
        const auto& box = lane_box(AudioLane::Waveform);
        const Stretch& view = m_source->view;
        const auto voices = m_voices();
        std::vector<float> ticks;
        for (size_t i = 0; i < voices.size(); ++i) {
            if (!voices[i]) {
                continue;
            }
            const auto& [stretch, reading] = *voices[i];
            if (stretch.second <= view.first || stretch.first >= view.second) {
                continue;
            }
            const glm::vec3 color = Common::k_tap_colors[i % Common::k_tap_colors.size()];
            const glm::vec3 wash = color * 0.35F;
            const float from = x_of(std::max(stretch.first, view.first));
            const float to = std::max(x_of(std::min(stretch.second, view.second)), from + m_metrics.pixel.x);
            ticks.insert(ticks.end(), { from, to, box.min.y, box.min.y + box.height() * 0.08F, wash.r, wash.g, wash.b });
            if (reading >= view.first && reading < view.second) {
                const float x = x_of(reading);
                ticks.insert(ticks.end(), { x - m_metrics.pixel.x, x + m_metrics.pixel.x, box.min.y, box.max.y, color.r, color.g, color.b });
            }
        }
        if (m_scatter_hovered && m_scatter) {
            const auto scattered = std::get<0>(m_scatter());
            if (*m_scatter_hovered < scattered.size()) {
                const auto& cut = std::get<4>(scattered[*m_scatter_hovered]);
                if (cut.second > view.first && cut.first < view.second) {
                    const float from = x_of(std::max(cut.first, view.first));
                    const float to = std::max(x_of(std::min(cut.second, view.second)), from + m_metrics.pixel.x * 2.0F);
                    const float thick = m_metrics.pixel.y * 4.0F;
                    for (const auto& [left, right, low, high] : std::array {
                             std::array { from, to, box.min.y, box.min.y + thick },
                             std::array { from, to, box.max.y - thick, box.max.y },
                             std::array { from, from + m_metrics.pixel.x * 2.0F, box.min.y, box.max.y },
                             std::array { to - m_metrics.pixel.x * 2.0F, to, box.min.y, box.max.y } }) {
                        ticks.insert(ticks.end(), { left, right, low, high, 1.0F, 1.0F, 1.0F });
                    }
                }
            }
        }
        put(*m_voice_ticks, std::move(ticks));
    }
}

// =============================================================================
// GrainView
// =============================================================================

struct GrainView::State {
    std::weak_ptr<Vruta::TaskScheduler> scheduler;
    std::weak_ptr<Buffers::BufferManager> buffers;
    std::shared_ptr<AudioSource> source;
    Keep keep;
    Forma::Surface surface;
    std::weak_ptr<State> self;

    std::shared_ptr<ScatterTransformerConfig> scatter { std::make_shared<ScatterTransformerConfig>() };
    std::shared_ptr<RegionSelectorConfig> browse { std::make_shared<RegionSelectorConfig>() };
    double grain { 0.08 }; ///< Seconds of a grain cut, and of every voice's window
    double hop { 0.04 }; ///< Seconds between grains cut, and between grains followed
    double stray { 0.05 }; ///< Seconds either side of the play position a followed grain may lie
    uint32_t voices { 16 };
    std::pair<double, double> cut_with { grain, hop }; ///< The grain and hop the grains were last cut with
    double voices_speed { 1.0 }; ///< The speed the voices were last given
    std::shared_ptr<GrainList> chosen_list; ///< The list of the source's grains heard and drawn; the one named "grains" while none is held or the one held has left the source

    std::vector<std::shared_ptr<Kriya::SamplingPipeline>> pool;
    std::pair<uint32_t, double> pool_made;
    std::shared_ptr<Vruta::SoundRoutine> running;
    bool hearing {};
    bool following {};
    std::shared_ptr<double> place { std::make_shared<double>(0.0) }; ///< Frame grains follow, read by the routine
    std::string heard; ///< The settings what sounds was started with
    std::chrono::steady_clock::time_point loop_started;
    uint64_t loop_frames {};

    std::shared_ptr<const GrainScatter> table; ///< The scatter drawn, of table_regions
    std::shared_ptr<const Common::Planar> table_sound; ///< What each output of the scatter drawn makes
    std::vector<Kakshya::Region> table_regions;
    std::string table_for;
    std::string table_trying;
    bool table_pending {};

    Eigen::MatrixXd measured; ///< A row for each grain, a column for each measure of browse
    std::string measured_for;
    std::string measured_trying;
    bool measuring_pending {};
    std::vector<Kakshya::Region> measured_regions; ///< The grains measured, a row each
    std::shared_ptr<std::vector<glm::vec3>> spots { std::make_shared<std::vector<glm::vec3>>() }; ///< Each grain's place in the space
    std::vector<glm::vec3> spot_tints; ///< The colour the waveform gives each grain's stretch
    std::optional<size_t> hovered;
    std::tuple<std::optional<size_t>, std::optional<size_t>, size_t> points_drawn { std::nullopt, std::nullopt, SIZE_MAX };
    std::string space_names;

    std::shared_ptr<GrainPlayer> player;
    std::shared_ptr<Common::ConfigView> pane;
    std::optional<Forma::Surface> space_surface; ///< The space's window
    bool own_window { true }; ///< Whether the surface is a window this made, and is closed with it
    glm::uvec2 space_built {};
    std::optional<Forma::Mapped<std::vector<Kakshya::PointVertex>>> cloud; ///< A point for each grain
    std::vector<std::pair<Forma::Mapped<std::vector<float>>, View::Label>> cards; ///< Tint, whether centred, then the outline; and its name
    std::vector<std::optional<size_t>> card_grains; ///< The grain each card shows
    std::vector<size_t> carded;
    std::vector<uint32_t> space_ids;
    float yaw { 0.7F };
    float pitch { 0.35F };
    float distance { 4.6F };
    bool depth { true }; ///< Whether the space places grains in depth and turns, or lies flat and faces the eye
    bool spots_deep { true }; ///< What spots were placed for
    std::optional<size_t> card_centre; ///< The grain the cards stand beside
    std::optional<Forma::Mapped<std::vector<Kakshya::LineVertex>>> leaders; ///< A line from each card to its grain
    std::tuple<float, float, float, glm::uvec2, std::vector<size_t>> leaders_for {};
    std::optional<glm::vec2> turning; ///< Where a middle drag turning the space was last
    glm::uvec2 built {};
    uint32_t anchor {};
    bool first_frame { true };
    std::pair<uint64_t, size_t> laid_scatter {}; ///< The scatter's frames and outputs the player was laid out for

    Parallel::AsyncGroup<std::shared_ptr<Kakshya::DynamicSoundStream>> work { [](const std::exception_ptr& failed) {
        try {
            std::rethrow_exception(failed);
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::AsyncIO, "GrainView: render failed: {}", e.what());
        } catch (...) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::AsyncIO, "GrainView: render failed");
        }
    } };
    Parallel::AsyncGroup<std::pair<std::shared_ptr<const GrainScatter>, std::shared_ptr<const Common::Planar>>> tabling { [this](const std::exception_ptr& failed) {
        table.reset();
        table_sound.reset();
        table_for = table_trying;
        table_pending = false;
        try {
            std::rethrow_exception(failed);
        } catch (const std::exception& e) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::AsyncIO, "GrainView: the scatter refused: {}", e.what());
        } catch (...) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::AsyncIO, "GrainView: the scatter refused");
        }
    } };
    Parallel::AsyncGroup<Eigen::MatrixXd> measuring { [this](const std::exception_ptr& failed) {
        measured.resize(0, 0);
        measured_for = measured_trying;
        measuring_pending = false;
        try {
            std::rethrow_exception(failed);
        } catch (const std::exception& e) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::AsyncIO, "GrainView: the grains could not be measured: {}", e.what());
        } catch (...) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::AsyncIO, "GrainView: the grains could not be measured");
        }
    } };

    State(std::shared_ptr<AudioSource> held, Keep kept, Forma::Surface made)
        : source(std::move(held))
        , keep(std::move(kept))
        , surface(std::move(made))
    {
        RegionMeasure across;
        across.by = MeasuredBy::ENERGY;
        across.energy = EnergyMethod::RMS;
        RegionMeasure up;
        up.by = MeasuredBy::SPECTRAL;
        up.spectral = SpectralMethod::CENTROID;
        browse->measures = { across, up };
    }

    // ---- grains ----

    [[nodiscard]] bool holds(const std::shared_ptr<GrainList>& list) const
    {
        return list && std::ranges::find(source->grains, list, &GrainLists::value_type::second) != source->grains.end();
    }

    [[nodiscard]] std::shared_ptr<GrainList> grains() const
    {
        if (holds(chosen_list)) {
            return chosen_list;
        }
        const auto found = std::ranges::find(source->grains, std::string(k_grain_list),
            &std::pair<std::string, std::shared_ptr<GrainList>>::first);
        return found == source->grains.end() ? nullptr : found->second;
    }

    [[nodiscard]] std::vector<Kakshya::Region> covered() const
    {
        std::vector<Kakshya::Region> out;
        if (const auto list = grains()) {
            out.reserve(list->size());
            for (const auto& grain : *list) {
                out.push_back(grain.covered());
            }
        }
        return out;
    }

    /** Work on a list the source holds, and let go of a grain taken from another. */
    bool use(const std::shared_ptr<GrainList>& list)
    {
        if (!holds(list)) {
            return false;
        }
        chosen_list = list;
        if (source->grain_taken && source->grain_taken->first != list) {
            source->grain_taken.reset();
        }
        return true;
    }

    [[nodiscard]] std::string grains_key() const
    {
        const auto list = grains();
        return list ? std::format("{}:{};", static_cast<const void*>(list.get()), list->size()) : std::string(";");
    }

    [[nodiscard]] std::string scatter_key() const
    {
        std::string out = grains_key();
        write_values(members(scatter), out);
        return out;
    }

    [[nodiscard]] std::string browse_key() const
    {
        std::string out = grains_key();
        write_values(members(browse), out);
        return out;
    }

    [[nodiscard]] std::string signature() const
    {
        return std::format("{};{};{};{};{};{};{}", grain, hop, stray, voices, source->loop, source->speed, scatter_key());
    }

    [[nodiscard]] uint64_t frames_of(double seconds) const
    {
        return static_cast<uint64_t>(std::max(std::llround(seconds * source->rate), 1LL));
    }

    /** Make the list named "grains" again, and hear it when @p take, as a press of "cut" does. */
    void cut(bool take = true)
    {
        if (!source->stream) {
            return;
        }
        cut_with = { grain, hop };
        const uint64_t size = std::max<uint64_t>(frames_of(grain), 2);
        const uint64_t step = std::min(frames_of(hop), size);
        try {
            const std::shared_ptr<Kakshya::SignalSourceContainer> sound = source->stream;
            auto found = SegmentGrains(sound).windows(static_cast<uint32_t>(size), static_cast<uint32_t>(step)).found();
            const auto list = std::make_shared<GrainList>(std::move(found.data));
            const auto held = std::ranges::find(source->grains, std::string(k_grain_list),
                &std::pair<std::string, std::shared_ptr<GrainList>>::first);
            if (held == source->grains.end()) {
                source->grains.emplace_back(k_grain_list, list);
            } else {
                held->second = list;
            }
            if (take) {
                chosen_list = list;
            }
            source->grain_taken.reset();
            hovered.reset();
        } catch (const std::exception& e) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime, "GrainView: the cut failed: {}", e.what());
        }
    }

    // ---- the pane ----

    /** A setting of the view itself, shown with @p note on the stage. */
    template <typename T>
    [[nodiscard]] Accessor field(std::string name, T State::* member, std::string note) const
    {
        auto made = Accessor::make<T>(
            [weak = self, member]() -> std::optional<T> {
                const auto held = weak.lock();
                return held ? std::optional<T>(held.get()->*member) : std::nullopt;
            },
            [weak = self, member](const T& value) {
                if (const auto held = weak.lock()) {
                    held.get()->*member = value;
                }
            },
            std::move(name));
        made.facets.set(Common::ConfigNote { .text = std::move(note) });
        return made;
    }

    [[nodiscard]] AccessorTree tree()
    {
        AccessorTree out;
        out.name = "grains";
        out.add(field("grain seconds", &State::grain,
            "Length of each grain. Changing it cuts the source again. hear and follow play grains this long."));
        out.add(field("hop seconds", &State::hop,
            "Distance between the starts of the grains a cut makes. Changing it cuts again. follow starts a grain this often, and hear waits this long after the last grain before it loops."));
        out.add(field("stray seconds", &State::stray,
            "Only for follow: each grain is centred up to this far either side of the play position, drawn at random."));
        out.add(field("voices", &State::voices,
            "How many grains can sound at once on each output. Used by hear, follow and hovering a point in the 3D window."));
        out.trees.push_back(scatter_tree());
        out.trees.push_back(space_tree());
        out.trees.push_back(lists_tree());
        return out;
    }

    /** What decides which lists the pane offers: each list's name and place, in order. */
    [[nodiscard]] std::string lists_shape() const
    {
        std::string out;
        for (const auto& [name, list] : source->grains) {
            out += std::format("{}@{};", name, static_cast<const void*>(list.get()));
        }
        return out;
    }

    /** The lists of grains the source holds, one button each, the one heard lit. Made again when the lists change. */
    [[nodiscard]] AccessorTree lists_tree() const
    {
        struct Choices {
            std::vector<std::shared_ptr<GrainList>> lists;
            std::vector<std::string> names;
            std::vector<std::string_view> views;
            std::vector<double> values;
        };
        auto choices = std::make_shared<Choices>();
        for (size_t i = 0; i < source->grains.size(); ++i) {
            const auto& [name, list] = source->grains[i];
            const auto earlier = std::count_if(source->grains.begin(), source->grains.begin() + static_cast<std::ptrdiff_t>(i),
                [&](const auto& before) { return before.first == name; });
            std::string label = name.empty() ? std::string(k_grain_list) : name;
            if (earlier > 0) {
                label += std::format(" {}", earlier + 1);
            }
            choices->lists.push_back(list);
            choices->names.push_back(std::move(label));
            choices->values.push_back(static_cast<double>(i));
        }
        for (const auto& name : choices->names) {
            choices->views.emplace_back(name);
        }

        AccessorTree tree { .name = "grain list" };
        if (!choices->lists.empty()) {
            auto on = Accessor::make<uint32_t>(
                [weak = self, choices]() -> std::optional<uint32_t> {
                    const auto held = weak.lock();
                    if (!held) {
                        return std::nullopt;
                    }
                    const auto found = std::ranges::find(choices->lists, held->grains());
                    return found == choices->lists.end() ? std::nullopt
                                                         : std::optional<uint32_t>(static_cast<uint32_t>(found - choices->lists.begin()));
                },
                [weak = self, choices](const uint32_t& index) {
                    const auto held = weak.lock();
                    if (held && index < choices->lists.size()) {
                        held->use(choices->lists[index]);
                    }
                },
                "grains from");
            on.facets.set(ControlType { .id = typeid(uint32_t), .number = false, .enumeration = true, .combines = false,
                .names = choices->views, .values = choices->values });
            on.facets.set(Common::ConfigNote { .text = "Which list of the source's grains is heard, drawn and scattered. cut makes the one named grains; operations that find grains make others." });
            tree.add(std::move(on));
        }
        tree.stale = [weak = self, made = lists_shape()] {
            const auto held = weak.lock();
            return held && held->lists_shape() != made;
        };
        tree.remake = [weak = self] {
            const auto held = weak.lock();
            return held ? held->lists_tree() : AccessorTree {};
        };
        return tree;
    }

    /** What decides which of the scatter's settings are read: the steps and their kinds, or the operation. */
    [[nodiscard]] std::string scatter_settings_shape() const
    {
        std::string out = std::format("{};", scatter->steps.size());
        if (scatter->steps.empty()) {
            out += std::format("{};", static_cast<int>(static_cast<ScatterQuantity>(scatter->operation)));
        }
        for (const auto& step : scatter->steps) {
            out += std::format("{},{},{},{}:", static_cast<int>(static_cast<ScatterQuantity>(step.quantity)),
                static_cast<int>(static_cast<ScatterField>(step.field)), static_cast<int>(static_cast<ScatterMap>(step.map)),
                step.measures.size());
            for (const auto& measure : step.measures) {
                out += std::format("{},", static_cast<int>(static_cast<MeasuredBy>(measure.by)));
            }
        }
        return out;
    }

    [[nodiscard]] std::string space_settings_shape() const
    {
        std::string out = std::format("{};", browse->measures.size());
        for (const auto& measure : browse->measures) {
            out += std::format("{},", static_cast<int>(static_cast<MeasuredBy>(measure.by)));
        }
        return out;
    }

    /** The scatter's settings, only those its steps, or its operation, read. Made again when that changes. */
    [[nodiscard]] AccessorTree scatter_tree() const
    {
        auto tree = members(scatter);
        tree.name = "scatter (sound)";
        const auto& steps = scatter->steps;
        const auto measuring = [](ScatterQuantity quantity, ScatterField field) {
            return quantity == ScatterQuantity::SPLICED || field == ScatterField::NOVELTY || field == ScatterField::PERCENTILE;
        };
        bool measures = false;
        if (steps.empty()) {
            const auto operation = static_cast<ScatterQuantity>(scatter->operation);
            measures = operation == ScatterQuantity::SPLICED || operation == ScatterQuantity::SHAPED;
        }
        for (const auto& step : steps) {
            measures = measures || measuring(static_cast<ScatterQuantity>(step.quantity), static_cast<ScatterField>(step.field));
        }
        std::erase_if(tree.values, [&](const Accessor& value) {
            const auto& name = value.name;
            return name == "strategy" || name == "quality" || name == "scope" || name == "intensity"
                || (name == "operation" && !steps.empty())
                || ((name == "window_size" || name == "hop_size" || name == "channel") && !measures);
        });
        for (auto& sub : tree.trees) {
            if (sub.name != "steps") {
                continue;
            }
            for (size_t i = 0; i < sub.trees.size() && i < steps.size(); ++i) {
                const auto& step = steps[i];
                const auto quantity = static_cast<ScatterQuantity>(step.quantity);
                const auto field = static_cast<ScatterField>(step.field);
                const auto map = static_cast<ScatterMap>(step.map);
                const bool ranged = map == ScatterMap::LINEAR || map == ScatterMap::EXPONENTIAL;
                const bool picked = map == ScatterMap::PALETTE || field == ScatterField::TURN;
                std::erase_if(sub.trees[i].values, [&](const Accessor& value) {
                    const auto& name = value.name;
                    return ((name == "low" || name == "high") && !ranged)
                        || (name == "values" && !picked)
                        || ((name == "draw" || name == "seed") && field != ScatterField::DRAWN)
                        || ((name == "echoes" || name == "decay") && quantity != ScatterQuantity::TRAILED);
                });
                const bool by_measures = field == ScatterField::NOVELTY || field == ScatterField::PERCENTILE;
                std::erase_if(sub.trees[i].trees, [&](const AccessorTree& below) { return below.name == "measures" && !by_measures; });
                for (auto& below : sub.trees[i].trees) {
                    if (below.name == "measures") {
                        keep_read(below.trees, step.measures, { "weight", "direction" });
                    }
                }
            }
        }
        annotate(tree, scatter_notes());
        tree.stale = [weak = self, made = scatter_settings_shape()] {
            const auto held = weak.lock();
            return held && held->scatter_settings_shape() != made;
        };
        tree.remake = [weak = self] {
            const auto held = weak.lock();
            return held ? held->scatter_tree() : AccessorTree {};
        };
        return tree;
    }

    /** The measures that place the space, and how they read the sound: only what the space reads. */
    [[nodiscard]] AccessorTree space_tree() const
    {
        auto tree = members(browse);
        tree.name = "space (3D only)";
        std::erase_if(tree.values, [](const Accessor& value) { return value.name == "method" || value.name == "clusters"; });
        for (auto& sub : tree.trees) {
            if (sub.name == "measures") {
                keep_read(sub.trees, browse->measures, {});
            }
        }
        annotate(tree, space_notes());
        tree.values.insert(tree.values.begin(),
            field("depth", &State::depth,
                "3D window only. On, grains are placed in depth by where they lie in the source and cards stand beside the grain hovered. Off, the window lies flat. Changes no sound."));
        tree.stale = [weak = self, made = space_settings_shape()] {
            const auto held = weak.lock();
            return held && held->space_settings_shape() != made;
        };
        tree.remake = [weak = self] {
            const auto held = weak.lock();
            return held ? held->space_tree() : AccessorTree {};
        };
        return tree;
    }

    [[nodiscard]] std::vector<Common::ConfigAction> actions()
    {
        const auto act = [weak = self](void (*run)(State&)) {
            return [weak, run] {
                if (const auto held = weak.lock()) {
                    run(*held);
                }
            };
        };
        return {
            { .name = "cut", .run = act([](State& state) { state.cut(); }) },
            { .name = "hear", .run = act([](State& state) { state.hear(!state.hearing); }), .on = hearing },
            { .name = "follow", .run = act([](State& state) { state.follow(!state.following); }), .on = following },
            { .name = "render", .run = act([](State& state) { state.render(); }) },
        };
    }

    void retool()
    {
        if (pane) {
            pane->set_actions(actions());
        }
    }

    // ---- the pool ----

    /** The pool for the voices and window now set, made again when either changed. */
    bool ready_pool()
    {
        const std::pair<uint32_t, double> wanted { std::max(voices, 1U), grain };
        if (!pool.empty() && pool_made == wanted) {
            return true;
        }
        pool.clear();
        if (!source->open_output || !source->stream) {
            return false;
        }
        const uint32_t channels = std::max(source->stream->get_num_channels(), 1U);
        const uint64_t window = std::max<uint64_t>(frames_of(grain), 2);
        for (uint32_t output = 0; output < std::max(source->outputs, 1U); ++output) {
            auto pipeline = source->open_output(output);
            if (!pipeline) {
                continue;
            }
            auto voice = Kakshya::StreamSlice::from_frame_range(source->stream, 0, window - 1);
            voice.with_envelope(hann_over(grain)).with_source_channel(output % channels);
            for (uint32_t slot = 0; slot < wanted.first; ++slot) {
                pipeline->load(slot, voice);
            }
            pipeline->set_release(k_release_frames);
            pool.push_back(std::move(pipeline));
        }
        pool_made = wanted;
        return !pool.empty();
    }

    [[nodiscard]] std::vector<std::shared_ptr<Buffers::StreamSliceProcessor>> processors() const
    {
        std::vector<std::shared_ptr<Buffers::StreamSliceProcessor>> out;
        out.reserve(pool.size());
        for (const auto& pipeline : pool) {
            out.push_back(pipeline->processor());
        }
        return out;
    }

    /** The first frame of the stretch every voice of the first output is reading, for the voices sounding. */
    [[nodiscard]] std::vector<uint64_t> sounding_starts() const
    {
        std::vector<uint64_t> out;
        if (pool.empty()) {
            return out;
        }
        const auto& first = pool.front();
        for (size_t slot = 0; slot < pool_made.first; ++slot) {
            const auto& slice = first->slice(slot);
            if (slice.active && !slice.region.start_coordinates.empty()) {
                out.push_back(slice.region.start_coordinates[0]);
            }
        }
        return out;
    }

    void sound_grain(size_t index)
    {
        const auto regions = covered();
        if (index >= regions.size() || !ready_pool()) {
            return;
        }
        const double level = source->volume / std::sqrt(static_cast<double>(pool.size()));
        const auto envelope = grain_envelope();
        for (const auto& pipeline : pool) {
            static_cast<void>(pipeline->processor()->start(regions[index], 0, level, envelope));
        }
    }

    // ---- hearing ----

    /** Seconds a reading of @p frames lasts at the source's speed. */
    [[nodiscard]] double heard_seconds(uint64_t frames) const
    {
        return static_cast<double>(frames) / std::max(source->rate, 1.0) / std::max(std::abs(source->speed), 1.0e-3);
    }

    /** A Hann window over a grain as long as a cut makes, at the source's speed. */
    [[nodiscard]] std::shared_ptr<const Kinesis::TimeMap> grain_envelope() const
    {
        return std::make_shared<const Kinesis::TimeMap>(hann_over(heard_seconds(frames_of(grain))));
    }

    /** Give every voice the source's speed. Voices take it at their next block. */
    void speed_voices()
    {
        if (voices_speed == source->speed) {
            return;
        }
        voices_speed = source->speed;
        for (const auto& pipeline : pool) {
            const auto processor = pipeline->processor();
            for (size_t slot = 0; slot < processor->slot_count(); ++slot) {
                processor->slice(slot).speed = source->speed;
            }
        }
    }

    void stop()
    {
        if (running) {
            if (const auto on = scheduler.lock()) {
                static_cast<void>(on->cancel_task(running));
            }
            running.reset();
        }
        loop_frames = 0;
    }

    bool start_scatter()
    {
        const auto on = scheduler.lock();
        if (!on || !ready_pool()) {
            return false;
        }
        auto regions = table_regions;
        auto drawn = table;
        if (!drawn || table_for != scatter_key()) {
            regions = covered();
            if (regions.empty()) {
                return false;
            }
            try {
                drawn = std::make_shared<const GrainScatter>(scatter_table(regions, source->stream, *scatter));
            } catch (const std::exception& e) {
                MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime, "GrainView: the scatter refused: {}", e.what());
                return false;
            }
        }
        if (drawn->start.empty()) {
            return false;
        }
        std::vector<size_t> order(drawn->start.size());
        std::iota(order.begin(), order.end(), size_t { 0 });
        std::ranges::stable_sort(order, {}, [&drawn](size_t r) { return drawn->start[r]; });

        const size_t outputs = pool.size();
        auto rows = std::make_shared<std::vector<std::tuple<Kakshya::Region, std::vector<double>, std::shared_ptr<const Kinesis::TimeMap>>>>();
        std::vector<double> durations;
        rows->reserve(order.size());
        durations.reserve(order.size());
        const uint64_t first_start = drawn->start[order.front()];
        for (size_t i = 0; i < order.size(); ++i) {
            const size_t r = order[i];
            const auto& region = regions[drawn->grain[r]];
            std::vector<double> levels(outputs, 0.0);
            for (size_t o = 0; o < drawn->levels[r].size(); ++o) {
                const double level = drawn->gain[r] * drawn->levels[r][o];
                levels[o % outputs] += level * level;
            }
            for (auto& level : levels) {
                level = std::sqrt(level);
            }
            const uint64_t frames = region.end_coordinates[0] + 1 - region.start_coordinates[0];
            auto envelope = std::make_shared<const Kinesis::TimeMap>(shape_over(drawn->shape[r], frames, heard_seconds(frames)));
            rows->emplace_back(region, std::move(levels), std::move(envelope));
            const uint64_t next = i + 1 < order.size() ? drawn->start[order[i + 1]] : drawn->start[r] + frames_of(hop);
            durations.push_back(static_cast<double>(next - drawn->start[r]) / source->rate);
        }
        loop_frames = drawn->start[order.back()] + frames_of(hop) - first_start;
        loop_started = std::chrono::steady_clock::now();
        const auto reading = [rows, held = source](size_t i) {
            const auto& [region, levels, envelope] = (*rows)[i];
            const double volume = held->volume;
            return std::tuple { std::cref(region),
                std::views::transform(std::span<const double>(levels), [volume](double level) { return level * volume; }), envelope };
        };
        auto steps = std::views::iota(size_t { 0 }, rows->size()) | std::views::transform(reading);
        running = source->loop
            ? Kriya::slice_pattern(on, processors(), Kriya::recurring(std::move(steps)), std::move(durations))
            : Kriya::slice_pattern(on, processors(), std::move(steps), std::move(durations));
        return running != nullptr;
    }

    bool start_following()
    {
        const auto on = scheduler.lock();
        if (!on || !source->stream || !ready_pool()) {
            return false;
        }
        const uint64_t length = std::max<uint64_t>(source->length, 2);
        const uint64_t size = std::min(std::max<uint64_t>(frames_of(grain), 2), length);
        const double reach = stray * source->rate;
        const uint32_t channels = std::max(source->stream->get_num_channels(), 1U);
        auto draw = std::make_shared<Kinesis::Stochastic::Stochastic>(Kinesis::Stochastic::Algorithm::UNIFORM);
        auto around = [place = place, draw, reach, size, length, channels, held = source, envelope = grain_envelope(),
                          levels = std::vector<double>(pool.size(), 1.0 / std::sqrt(static_cast<double>(pool.size())))](uint64_t) {
            const double at = *place + (reach > 0.0 ? (*draw)(-reach, reach) : 0.0) - static_cast<double>(size) * 0.5;
            const auto first = static_cast<uint64_t>(std::clamp(at, 0.0, static_cast<double>(length - size)));
            const double volume = held->volume;
            return std::tuple { Kakshya::Region::audio_span(first, first + size - 1, 0, channels - 1),
                std::views::transform(std::span<const double>(levels), [volume](double level) { return level * volume; }), envelope };
        };
        running = Kriya::slice_pattern(on, processors(), std::move(around), std::vector { std::max(hop, 1.0 / source->rate) });
        return running != nullptr;
    }

    void restart()
    {
        stop();
        heard = signature();
        const bool started = hearing ? start_scatter() : (following && start_following());
        if (!started) {
            hearing = false;
            following = false;
            retool();
        }
    }

    void hear(bool on)
    {
        hearing = on;
        following = on ? false : following;
        if (on || following) {
            restart();
        } else {
            stop();
        }
        retool();
    }

    void follow(bool on)
    {
        following = on;
        hearing = on ? false : hearing;
        if (on || hearing) {
            restart();
        } else {
            stop();
        }
        retool();
    }

    void render()
    {
        const auto regions = covered();
        if (regions.empty() || !source->stream) {
            return;
        }
        std::shared_ptr<Kakshya::SignalSourceContainer> sound = source->stream;
        const double rate = source->rate;
        ScatterTransformerConfig settings = *scatter;
        work.submit(std::async(std::launch::async, [regions, sound, rate, settings]() {
            return Common::stream_of(Common::planar_of(scatter_sound(regions, sound, settings)), rate);
        }),
            [weak = self, name = source->name + " scattered"](std::shared_ptr<Kakshya::DynamicSoundStream> made) {
                if (const auto held = weak.lock(); held && held->keep && made) {
                    held->keep(std::move(made), name);
                }
            });
    }

    // ---- what is drawn ----

    void refresh_table()
    {
        const std::string key = scatter_key();
        if (key == table_for || table_pending) {
            return;
        }
        auto regions = covered();
        if (regions.empty() || !source->stream) {
            table.reset();
            table_sound.reset();
            table_regions.clear();
            table_for = key;
            return;
        }
        table_pending = true;
        table_trying = key;
        std::shared_ptr<Kakshya::SignalSourceContainer> sound = source->stream;
        ScatterTransformerConfig settings = *scatter;
        tabling.submit(std::async(std::launch::async, [regions, sound, settings]() {
            return std::pair { std::make_shared<const GrainScatter>(scatter_table(regions, sound, settings)),
                std::make_shared<const Common::Planar>(Common::planar_of(scatter_sound(regions, sound, settings))) };
        }),
            [weak = self, key, regions](std::pair<std::shared_ptr<const GrainScatter>, std::shared_ptr<const Common::Planar>> made) {
                if (const auto held = weak.lock()) {
                    held->table = std::move(made.first);
                    held->table_sound = std::move(made.second);
                    held->table_regions = regions;
                    held->table_for = key;
                    held->table_pending = false;
                }
            });
    }

    [[nodiscard]] std::tuple<std::vector<Placed>, uint64_t, std::optional<uint64_t>, std::shared_ptr<const Common::Planar>> scatter_now() const
    {
        std::vector<Placed> out;
        uint64_t frames = 0;
        if (!table) {
            return { out, frames, std::nullopt, nullptr };
        }
        const auto sounding = sounding_starts();
        out.reserve(table->start.size());
        for (size_t r = 0; r < table->start.size(); ++r) {
            const auto& region = table_regions[table->grain[r]];
            const uint64_t length = region.end_coordinates[0] + 1 - region.start_coordinates[0];
            const uint64_t first = table->start[r];
            frames = std::max(frames, first + length);
            std::vector<double> levels = table->levels[r];
            for (auto& level : levels) {
                level *= table->gain[r];
            }
            const bool lit = std::ranges::contains(sounding, region.start_coordinates[0]);
            const glm::vec3 tint = Common::tint_of(*source, region.start_coordinates[0], region.end_coordinates[0] + 1);
            out.emplace_back(Stretch { first, first + length }, std::move(levels), lit, tint,
                Stretch { region.start_coordinates[0], region.end_coordinates[0] + 1 }, table->grain[r]);
        }
        std::optional<uint64_t> at;
        if (hearing && loop_frames > 0) {
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - loop_started).count();
            at = static_cast<uint64_t>(elapsed * source->rate) % loop_frames;
        }
        return { std::move(out), frames, at, table_sound };
    }

    [[nodiscard]] std::vector<std::optional<std::pair<Stretch, uint64_t>>> voices_now() const
    {
        std::vector<std::optional<std::pair<Stretch, uint64_t>>> out;
        if (pool.empty()) {
            return out;
        }
        const auto& first = pool.front();
        out.resize(pool_made.first);
        for (size_t slot = 0; slot < out.size(); ++slot) {
            const auto& slice = first->slice(slot);
            const auto at = first->position(slot);
            if (!slice.active || !at || slice.region.start_coordinates.empty() || slice.region.end_coordinates.empty()) {
                continue;
            }
            out[slot] = std::pair { Stretch { slice.region.start_coordinates[0], slice.region.end_coordinates[0] + 1 }, *at };
        }
        return out;
    }

    // ---- the measures ----

    void refresh_measures()
    {
        const std::string key = browse_key();
        if (key == measured_for || measuring_pending) {
            return;
        }
        auto regions = covered();
        if (regions.empty() || !source->stream) {
            measured.resize(0, 0);
            measured_regions.clear();
            measured_for = key;
            place_points();
            return;
        }
        measuring_pending = true;
        measured_trying = key;
        std::shared_ptr<Kakshya::SignalSourceContainer> sound = source->stream;
        RegionSelectorConfig settings = *browse;
        if (settings.measures.size() > 2) {
            settings.measures.resize(2);
        }
        measuring.submit(std::async(std::launch::async, [regions, sound, settings]() {
            return measure_regions(regions, sound, settings);
        }),
            [weak = self, key, regions](Eigen::MatrixXd made) {
                if (const auto held = weak.lock()) {
                    held->measured = std::move(made);
                    held->measured_regions = regions;
                    held->measured_for = key;
                    held->measuring_pending = false;
                    held->place_points();
                }
            });
    }

    void place_points()
    {
        spots_deep = depth;
        spots->clear();
        spot_tints.clear();
        hovered.reset();
        carded.clear();
        std::get<2>(points_drawn) = SIZE_MAX;
        if (measured.rows() == 0) {
            return;
        }
        const auto across = spread_of(measured, 0);
        const auto up = spread_of(measured, 1);
        const double length = static_cast<double>(std::max<uint64_t>(source->length, 1));
        spots->reserve(across.size());
        spot_tints.reserve(across.size());
        for (size_t i = 0; i < across.size(); ++i) {
            const auto& region = measured_regions[std::min(i, measured_regions.size() - 1)];
            const double at = region.start_coordinates.empty() ? 0.5 : static_cast<double>(region.start_coordinates[0]) / length;
            spots->emplace_back(across[i] * 2.0F - 1.0F, up[i] * 2.0F - 1.0F, depth ? static_cast<float>(at) * 2.0F - 1.0F : 0.0F);
            spot_tints.push_back(region.start_coordinates.empty()
                    ? glm::vec3(0.55F, 0.75F, 0.9F)
                    : Common::tint_of(*source, region.start_coordinates[0], region.end_coordinates[0] + 1));
        }
    }

    [[nodiscard]] std::optional<size_t> taken_index() const
    {
        const auto list = grains();
        if (!source->grain_taken || !list || source->grain_taken->first != list) {
            return std::nullopt;
        }
        return source->grain_taken->second;
    }

    // ---- the space ----

    [[nodiscard]] Kinesis::ViewTransform view() const
    {
        const glm::uvec2 extent = space_surface ? space_surface->extent() : glm::uvec2(1);
        const float aspect = static_cast<float>(std::max(extent.x, 1U)) / static_cast<float>(std::max(extent.y, 1U));
        if (!depth) {
            const auto facing = Kinesis::look_at({ 0.0F, 0.0F, 5.0F }, glm::vec3(0.0F));
            const auto flat = Kinesis::ortho(-k_flat_reach, k_flat_reach, -k_flat_reach, k_flat_reach, 0.1F, 10.0F);
            return { .view = facing.view, .projection = flat.projection };
        }
        const glm::vec3 eye = distance * glm::vec3(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
        return Kinesis::look_at_perspective(eye, glm::vec3(0.0F), k_space_fov, aspect, 0.05F, 100.0F);
    }

    void turn()
    {
        if (space_surface) {
            space_surface->set_view(view());
        }
    }

    [[nodiscard]] std::optional<std::pair<size_t, float>> spot_under(glm::vec2 screen) const
    {
        const float tolerance = depth ? k_space_reach * distance : k_flat_tolerance;
        const auto hit = Kinesis::ray_nearest(*spots, Kinesis::ray_through(screen, view()), tolerance);
        if (!hit) {
            return std::nullopt;
        }
        return std::pair { static_cast<size_t>(hit->id), hit->t };
    }

    void draw_points()
    {
        if (!cloud || !space_surface) {
            return;
        }
        const std::tuple<std::optional<size_t>, std::optional<size_t>, size_t> now { hovered, taken_index(), spots->size() };
        if (now == points_drawn) {
            return;
        }
        points_drawn = now;
        std::vector<Kakshya::PointVertex> vertices;
        vertices.reserve(spots->size());
        for (size_t i = 0; i < spots->size(); ++i) {
            const bool lit = hovered == i || taken_index() == i;
            const bool shown = std::ranges::contains(carded, i);
            const glm::vec3 color = lit || shown ? glm::min(spot_tints[i] * 1.3F, glm::vec3(1.0F)) : spot_tints[i] * 0.85F;
            vertices.push_back(Kakshya::PointVertex {
                .position = (*spots)[i], .color = glm::vec4(color, lit || shown ? 1.0F : 0.8F),
                .size = lit ? k_point_pixels * 2.5F : shown ? k_point_pixels * 1.7F : k_point_pixels });
        }
        cloud->state->write(std::move(vertices));
        cloud->sync(&space_surface->layer());
        draw_cards();
    }

    /** The grains a card is shown for: the one hovered, else the one taken, and those nearest it in the space. */
    [[nodiscard]] std::vector<size_t> to_card() const
    {
        if (!depth) {
            return {};
        }
        const auto centre = hovered ? hovered : taken_index();
        if (!centre || *centre >= spots->size()) {
            return {};
        }
        std::vector<std::pair<float, size_t>> near;
        near.reserve(spots->size());
        for (size_t i = 0; i < spots->size(); ++i) {
            near.emplace_back(glm::distance((*spots)[i], (*spots)[*centre]), i);
        }
        const size_t count = std::min(cards.size(), near.size());
        std::ranges::partial_sort(near, near.begin() + static_cast<std::ptrdiff_t>(count));
        std::vector<size_t> out;
        out.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            out.push_back(near[i].second);
        }
        return out;
    }

    /** Tint, whether centred, then the least and greatest of the grain's first channel over k_card_columns columns, from -1 to 1. */
    [[nodiscard]] std::vector<float> card_of(size_t grain, bool centre) const
    {
        std::vector<float> out(4 + k_card_columns * 2, 0.0F);
        const glm::vec3 tint = grain < spot_tints.size() ? spot_tints[grain] : glm::vec3(0.6F);
        out[0] = tint.r;
        out[1] = tint.g;
        out[2] = tint.b;
        out[3] = centre ? 1.0F : 0.0F;
        if (grain >= measured_regions.size() || measured_regions[grain].start_coordinates.empty()) {
            return out;
        }
        const auto& region = measured_regions[grain];
        const auto channels = Common::channels_of(*source, { region.start_coordinates[0], region.end_coordinates[0] + 1 });
        if (channels.empty() || channels.front().empty()) {
            return out;
        }
        const auto& samples = channels.front();
        double peak = 1.0e-6;
        for (const double sample : samples) {
            peak = std::max(peak, std::abs(sample));
        }
        for (size_t c = 0; c < k_card_columns; ++c) {
            const size_t from = c * samples.size() / k_card_columns;
            const size_t to = std::max(from + 1, (c + 1) * samples.size() / k_card_columns);
            double low = 0.0;
            double high = 0.0;
            for (size_t k = from; k < to && k < samples.size(); ++k) {
                low = std::min(low, samples[k]);
                high = std::max(high, samples[k]);
            }
            out[4 + c * 2] = static_cast<float>(low / peak);
            out[4 + c * 2 + 1] = static_cast<float>(high / peak);
        }
        return out;
    }

    void draw_cards()
    {
        if (!space_surface || cards.empty()) {
            return;
        }
        const auto wanted = to_card();
        if (wanted == carded) {
            return;
        }
        carded = wanted;
        card_centre = wanted.empty() ? std::nullopt : std::optional(wanted.front());
        std::get<2>(points_drawn) = SIZE_MAX;
        auto& surface = *space_surface;
        const auto metrics = View::Metrics::of(surface);
        const double rate = std::max(source->rate, 1.0);
        const auto centre = hovered ? hovered : taken_index();
        for (size_t slot = 0; slot < cards.size(); ++slot) {
            auto& [card, name] = cards[slot];
            const bool used = slot < carded.size();
            card_grains[slot] = used ? std::optional(carded[slot]) : std::nullopt;
            surface.layer().set_visible(card.element.id, used);
            surface.layer().set_visible(name.id, used);
            if (!used) {
                continue;
            }
            const size_t grain = carded[slot];
            card.state->write(card_of(grain, centre == grain));
            card.sync(&surface.layer());
            const double at = grain < measured_regions.size() && !measured_regions[grain].start_coordinates.empty()
                ? static_cast<double>(measured_regions[grain].start_coordinates[0]) / rate
                : 0.0;
            View::relabel(surface, metrics, name, card_name_box(metrics), std::format("{}  {:.2f} s", grain, at));
        }
    }

    [[nodiscard]] static Kinesis::AABB2D card_box()
    {
        return { .min = { 0.0F, 0.0F }, .max = { k_card_width, k_card_width * 0.45F } };
    }

    [[nodiscard]] static Kinesis::AABB2D card_name_box(const View::Metrics& metrics)
    {
        const auto box = card_box();
        return { .min = { box.min.x, box.max.y }, .max = { box.max.x + k_card_width, box.max.y + metrics.row } };
    }

    /** Where card @p slot stands: in a column right of the grain hovered, facing the eye. */
    [[nodiscard]] std::optional<glm::mat4> card_placement(size_t slot) const
    {
        if (!card_centre || *card_centre >= spots->size() || slot >= card_grains.size() || !card_grains[slot]) {
            return std::nullopt;
        }
        return Kinesis::facing_placement((*spots)[*card_centre], view())
            * glm::scale(glm::mat4(1.0F), glm::vec3(k_space_text, k_space_text, 1.0F))
            * glm::translate(glm::mat4(1.0F), glm::vec3(k_card_side, k_card_step * static_cast<float>(slot), 0.0F));
    }

    void draw_leaders()
    {
        if (!leaders || !space_surface) {
            return;
        }
        const std::tuple<float, float, float, glm::uvec2, std::vector<size_t>> now { yaw, pitch, distance, space_surface->extent(), carded };
        if (now == leaders_for) {
            return;
        }
        leaders_for = now;
        std::vector<Kakshya::LineVertex> lines;
        for (size_t slot = 0; slot < carded.size(); ++slot) {
            const auto placed = card_placement(slot);
            if (!placed || carded[slot] >= spots->size()) {
                continue;
            }
            const float middle = card_box().max.y * 0.5F;
            const glm::vec3 from = glm::vec3(*placed * glm::vec4(0.0F, middle, 0.0F, 1.0F));
            const glm::vec4 tone(spot_tints[carded[slot]] * 0.8F, 1.0F);
            lines.push_back(Kakshya::LineVertex { .position = (*spots)[carded[slot]], .color = tone, .thickness = 1.0F });
            lines.push_back(Kakshya::LineVertex { .position = from, .color = tone, .thickness = 1.0F });
        }
        leaders->state->write(std::move(lines));
        leaders->sync(&space_surface->layer());
    }

    void hover(glm::vec2 at)
    {
        const auto found = spot_under(at);
        const std::optional<size_t> index = found ? std::optional(found->first) : std::nullopt;
        if (index == hovered) {
            return;
        }
        hovered = index;
        if (index) {
            sound_grain(*index);
        }
    }

    void take(glm::vec2 at)
    {
        const auto found = spot_under(at);
        const auto list = grains();
        if (!found || !list || found->first >= list->size()) {
            return;
        }
        const size_t index = found->first;
        source->grain_taken.emplace(list, index);
        const auto span = (*list)[index].covered();
        source->selected = Stretch { span.start_coordinates[0], span.end_coordinates[0] + 1 };
        source->position = span.start_coordinates[0];
        *place = static_cast<double>(span.start_coordinates[0]);
        player->show_selection();
        player->draw();
        sound_grain(index);
    }

    /** A line of text standing at @p at in the space, turned to face the eye. */
    void name_in_space(const View::Metrics& metrics, glm::vec3 at, const std::string& text, glm::vec4 color)
    {
        auto& surface = *space_surface;
        const float width = metrics.width_of(text) + metrics.pad.x * 2.0F;
        const auto made = View::label(surface, metrics, space_ids,
            { .min = { -width * 0.5F, 0.0F }, .max = { width * 0.5F, metrics.row } }, text, color);
        surface.place(made.id, [weak = self, at]() {
            const auto held = weak.lock();
            return held ? Kinesis::facing_placement(at, held->view()) * glm::scale(glm::mat4(1.0F), glm::vec3(k_space_text, k_space_text, 1.0F))
                        : glm::mat4(1.0F);
        });
    }

    void build_space(glm::uvec2 extent)
    {
        if (!space_surface) {
            return;
        }
        auto& surface = *space_surface;
        space_built = extent;
        surface.destroy(space_ids);
        space_ids.clear();
        cloud.reset();
        leaders.reset();
        leaders_for = {};
        cards.clear();
        card_grains.clear();
        carded.clear();
        turn();

        const auto metrics = View::Metrics::of(surface);
        const std::string across = browse->measures.empty() ? std::string("order") : measure_name(browse->measures[0]);
        const std::string up = browse->measures.size() < 2 ? std::string("order") : measure_name(browse->measures[1]);
        space_names = std::format("{}|{}|{}", across, up, depth);

        auto frame = Forma::create_element<float>(surface,
            [](const float&, std::vector<uint8_t>& out, Forma::Element&) {
                std::vector<Kakshya::LineVertex> lines;
                const glm::vec4 edge = Common::palette().edge;
                const glm::vec4 axis_tone = Common::palette().faded;
                for (int axis = 0; axis < 3; ++axis) {
                    for (int a = -1; a <= 1; a += 2) {
                        for (int b = -1; b <= 1; b += 2) {
                            glm::vec3 from(0.0F);
                            glm::vec3 to(0.0F);
                            from[axis] = -1.0F;
                            to[axis] = 1.0F;
                            from[(axis + 1) % 3] = to[(axis + 1) % 3] = static_cast<float>(a);
                            from[(axis + 2) % 3] = to[(axis + 2) % 3] = static_cast<float>(b);
                            const bool from_origin = a == -1 && b == -1;
                            const glm::vec4 tone = from_origin ? axis_tone : edge;
                            lines.push_back(Kakshya::LineVertex { .position = from, .color = tone, .thickness = from_origin ? 2.0F : 1.0F });
                            lines.push_back(Kakshya::LineVertex { .position = to, .color = tone, .thickness = from_origin ? 2.0F : 1.0F });
                        }
                    }
                }
                Forma::Geometry::write_verts(out, lines);
            },
            0.0F, Topology::LINE_LIST);
        space_ids.push_back(frame.element.id);

        cloud = Forma::create_element<std::vector<Kakshya::PointVertex>>(surface,
            [](const std::vector<Kakshya::PointVertex>& vertices, std::vector<uint8_t>& out, Forma::Element&) {
                Forma::Geometry::write_verts(out, vertices);
            },
            std::vector<Kakshya::PointVertex> {}, Topology::POINT_LIST);
        space_ids.push_back(cloud->element.id);
        std::get<2>(points_drawn) = SIZE_MAX;

        leaders = Forma::create_element<std::vector<Kakshya::LineVertex>>(surface,
            [](const std::vector<Kakshya::LineVertex>& lines, std::vector<uint8_t>& out, Forma::Element&) {
                Forma::Geometry::write_verts(out, lines);
            },
            std::vector<Kakshya::LineVertex> {}, Topology::LINE_LIST);
        space_ids.push_back(leaders->element.id);

        name_in_space(metrics, { 1.05F, -1.0F, -1.0F }, across + " >", Common::palette().text);
        name_in_space(metrics, { -1.0F, 1.08F, -1.0F }, "^ " + up, Common::palette().text);
        if (depth) {
            name_in_space(metrics, { -1.0F, -1.0F, 1.12F }, "later in the sound >", Common::palette().text);
            name_in_space(metrics, { 0.0F, -1.35F, 0.0F }, "middle drag turns, wheel goes nearer, hover hears, press takes",
                Common::palette().faded);
        } else {
            name_in_space(metrics, { 0.0F, -1.08F, 0.0F }, "hover hears, press takes", Common::palette().faded);
        }

        const uint32_t id = surface.add(Forma::Element {}
                                            .with_name("grain_space")
                                            .with_bounds({ .min = glm::vec2(-1.0F), .max = glm::vec2(1.0F) })
                                            .with_to_local([weak = self](glm::vec2 screen) -> std::optional<glm::vec3> {
                                                const auto held = weak.lock();
                                                if (!held) {
                                                    return std::nullopt;
                                                }
                                                const auto found = held->spot_under(screen);
                                                return glm::vec3(screen, found ? found->second : k_space_far);
                                            }))
                                .id();
        space_ids.push_back(id);

        for (size_t slot = 0; slot < k_cards; ++slot) {
            auto card = Forma::create_element<std::vector<float>>(surface,
                [](const std::vector<float>& value, std::vector<uint8_t>& out, Forma::Element& element) {
                    std::vector<Kakshya::LineVertex> lines;
                    const auto box = card_box();
                    element.bounds_hint = box;
                    if (value.size() < 4 + k_card_columns * 2) {
                        Forma::Geometry::write_verts(out, lines);
                        return;
                    }
                    const glm::vec3 tint(value[0], value[1], value[2]);
                    const bool centre = value[3] > 0.5F;
                    const auto segment = [&lines](glm::vec2 a, glm::vec2 b, glm::vec4 color, float thickness) {
                        lines.push_back(Kakshya::LineVertex { .position = glm::vec3(a, 0.0F), .color = color, .thickness = thickness });
                        lines.push_back(Kakshya::LineVertex { .position = glm::vec3(b, 0.0F), .color = color, .thickness = thickness });
                    };
                    const glm::vec4 rim(tint * (centre ? 1.0F : 0.6F), 1.0F);
                    segment(box.min, { box.max.x, box.min.y }, rim, 1.0F);
                    segment({ box.max.x, box.min.y }, box.max, rim, 1.0F);
                    segment(box.max, { box.min.x, box.max.y }, rim, 1.0F);
                    segment({ box.min.x, box.max.y }, box.min, rim, 1.0F);
                    const float middle = (box.min.y + box.max.y) * 0.5F;
                    const float reach = (box.max.y - box.min.y) * 0.45F;
                    const glm::vec4 trace(glm::min(tint * 1.2F, glm::vec3(1.0F)), 1.0F);
                    for (size_t c = 0; c < k_card_columns; ++c) {
                        const float x = box.min.x + (box.max.x - box.min.x) * (static_cast<float>(c) + 0.5F) / static_cast<float>(k_card_columns);
                        segment({ x, middle + reach * value[4 + c * 2] }, { x, middle + reach * value[4 + c * 2 + 1] }, trace, centre ? 2.0F : 1.5F);
                    }
                    Forma::Geometry::write_verts(out, lines);
                },
                std::vector<float> {}, Topology::LINE_LIST);
            auto name = View::label(surface, metrics, space_ids, card_name_box(metrics), "", Common::palette().text);
            space_ids.push_back(card.element.id);
            surface.layer().own(card.element.id, name.id);
            surface.place(card.element.id, [weak = self, slot]() {
                const auto held = weak.lock();
                const auto placed = held ? held->card_placement(slot) : std::nullopt;
                return placed.value_or(glm::mat4(1.0F));
            });
            surface.layer().set_visible(card.element.id, false);
            surface.layer().set_visible(name.id, false);
            cards.emplace_back(std::move(card), std::move(name));
            card_grains.emplace_back();
        }

        auto& ctx = surface.ctx();
        ctx.on_move(id, [weak = self](uint32_t, glm::vec2 at) {
            if (const auto held = weak.lock()) {
                held->hover(at);
            }
        });
        ctx.on_leave(id, [weak = self](uint32_t) {
            if (const auto held = weak.lock()) {
                held->hovered.reset();
            }
        });
        ctx.on_press(id, IO::MouseButtons::Left, [weak = self](uint32_t, glm::vec2 at) {
            if (const auto held = weak.lock()) {
                held->take(at);
            }
        });
        ctx.on_drag_begin(id, IO::MouseButtons::Middle, [weak = self](uint32_t, glm::vec2 at) {
            if (const auto held = weak.lock()) {
                held->turning = at;
            }
        });
        ctx.on_drag(id, IO::MouseButtons::Middle, [weak = self](uint32_t, glm::vec2 at) {
            const auto held = weak.lock();
            if (!held || !held->turning || !held->depth) {
                return;
            }
            const glm::vec2 moved = at - *held->turning;
            held->turning = at;
            held->yaw -= moved.x * 2.0F;
            held->pitch = std::clamp(held->pitch - moved.y * 2.0F, -1.45F, 1.45F);
            held->turn();
        });
        ctx.on_drag_end(id, IO::MouseButtons::Middle, [weak = self](uint32_t, glm::vec2) {
            if (const auto held = weak.lock()) {
                held->turning.reset();
            }
        });
        ctx.on_scroll(id, [weak = self](uint32_t, glm::vec2, double, double dy) {
            if (const auto held = weak.lock(); held && held->depth) {
                held->distance = std::clamp(held->distance * static_cast<float>(std::pow(0.9, dy)), 1.2F, 12.0F);
                held->turn();
            }
        });
    }

    // ---- the window ----

    [[nodiscard]] std::pair<uint64_t, size_t> scatter_shape() const
    {
        if (!table) {
            return {};
        }
        size_t outputs = 1;
        for (const auto& levels : table->levels) {
            outputs = std::max(outputs, levels.size());
        }
        uint64_t frames = 0;
        for (size_t r = 0; r < table->start.size(); ++r) {
            const auto& region = table_regions[table->grain[r]];
            frames = std::max(frames, table->start[r] + region.end_coordinates[0] + 1 - region.start_coordinates[0]);
        }
        return { frames, outputs };
    }

    void lay_player()
    {
        const glm::vec2 margin = 12.0F / glm::vec2(glm::max(built, glm::uvec2(1)));
        player->clear();
        player->build(1.0F - margin.y, -1.0F + margin.y, k_player_edge);
        laid_scatter = scatter_shape();
    }

    void layout(glm::uvec2 extent)
    {
        built = extent;
        player->clear();
        pane->clear();
        const glm::vec2 margin = 12.0F / glm::vec2(extent);
        lay_player();
        pane->build({ .min = { k_column_left, -1.0F + margin.y }, .max = { 1.0F - margin.x, 1.0F - margin.y } });
    }

    void tick()
    {
        work.hand_back();
        tabling.hand_back();
        measuring.hand_back();
        const auto extent = surface.extent();
        if (!surface.is_open() || extent.x == 0 || extent.y == 0) {
            return;
        }
        if (!holds(chosen_list)) {
            chosen_list.reset();
        }
        if (source->grain_taken && holds(source->grain_taken->first) && source->grain_taken->first != grains()) {
            chosen_list = source->grain_taken->first;
        }
        if (std::exchange(first_frame, false) && !grains()) {
            cut(false);
        } else if (cut_with != std::pair { grain, hop }) {
            cut(false);
        }
        speed_voices();
        if (hearing && running && !running->is_active()) {
            stop();
            hearing = false;
            retool();
        }
        if (extent != built) {
            layout(extent);
        }
        if (space_surface && space_surface->is_open()) {
            const std::string names = std::format("{}|{}|{}",
                browse->measures.empty() ? std::string("order") : measure_name(browse->measures[0]),
                browse->measures.size() < 2 ? std::string("order") : measure_name(browse->measures[1]), depth);
            const auto space_extent = space_surface->extent();
            if (space_extent.x > 0 && space_extent.y > 0 && (space_extent != space_built || names != space_names)) {
                build_space(space_extent);
            }
        }
        if (source->position) {
            *place = static_cast<double>(*source->position);
        }
        if (player->follow()) {
            layout(extent);
        }
        refresh_table();
        refresh_measures();
        if (depth != spots_deep) {
            place_points();
        }
        if (scatter_shape() != laid_scatter) {
            lay_player();
        }
        player->draw_grains();
        draw_cards();
        draw_points();
        draw_leaders();
        pane->follow();
        if ((hearing || following) && signature() != heard) {
            restart();
        }
    }
};

GrainView::GrainView(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
    std::shared_ptr<AudioSource> source, Keep keep, const std::string& title)
{
    if (!source) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
            std::source_location::current(), "GrainView: there is no source to show");
    }
    static uint64_t next {};
    const uint64_t number = next++;
    auto surface = Forma::create_surface(
        Core::WindowCreateInfo { .title = number ? std::format("{} ({})", title, number + 1) : title, .width = 1800, .height = 880 },
        std::format("grain_view_{}", number));
    const std::string space_title = (number ? std::format("{} ({})", title, number + 1) : title) + ", space";
    auto space = Forma::create_surface(
        Core::WindowCreateInfo { .title = space_title, .width = 1100, .height = 900 }, std::format("grain_space_{}", number));
    begin(scheduler, buffers, std::move(source), std::move(surface), std::move(space), std::move(keep));
}

GrainView::GrainView(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
    std::shared_ptr<AudioSource> source, Forma::Surface surface, Keep keep)
{
    if (!source) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
            std::source_location::current(), "GrainView: there is no source to show");
    }
    begin(scheduler, buffers, std::move(source), std::move(surface), std::nullopt, std::move(keep));
}

void GrainView::begin(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
    std::shared_ptr<AudioSource> source, Forma::Surface surface, std::optional<Forma::Surface> space, Keep keep)
{
    m_state = std::make_shared<State>(std::move(source), std::move(keep), surface);
    m_state->self = m_state;
    m_state->scheduler = scheduler;
    m_state->buffers = buffers;
    m_state->space_surface = std::move(space);
    m_state->own_window = m_state->space_surface.has_value();

    const auto look = Forma::Pastelle::make_palette();
    static_cast<void>(Forma::Pastelle::ground(m_state->surface,
        Forma::Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));

    Common::AudioPlayer::Events events;
    events.play = [weak = std::weak_ptr<State>(m_state)] {
        if (const auto held = weak.lock()) {
            held->hear(!held->hearing);
        }
    };
    const std::weak_ptr<State> weak = m_state;
    m_state->player = std::make_shared<GrainPlayer>(m_state->surface, m_state->source, std::move(events),
        [weak] {
            const auto held = weak.lock();
            return held ? held->voices_now() : std::vector<std::optional<std::pair<Stretch, uint64_t>>> {};
        },
        [weak] {
            const auto held = weak.lock();
            return held ? held->scatter_now() : std::tuple<std::vector<Placed>, uint64_t, std::optional<uint64_t>, std::shared_ptr<const Common::Planar>> {};
        });
    m_state->player->set_active(true);
    m_state->pane = std::make_shared<Common::ConfigView>(m_state->surface, m_state->tree(), m_state->actions());

    m_state->anchor = m_state->surface.each_frame("grain_view", [weak] {
        if (const auto held = weak.lock()) {
            held->tick();
        }
    });
}

GrainView::~GrainView()
{
    m_state->stop();
    m_state->pool.clear();
    m_state->work.drain();
    m_state->tabling.drain();
    m_state->measuring.drain();
    if (Forma::is_initialized()) {
        if (m_state->own_window) {
            m_state->surface.request_close();
            if (m_state->space_surface) {
                m_state->space_surface->request_close();
            }
        } else {
            m_state->surface.destroy(m_state->anchor);
            m_state->player->clear();
            m_state->pane->clear();
        }
    }
}

bool GrainView::open() const { return m_state->surface.is_open(); }

Forma::Surface& GrainView::surface() { return m_state->surface; }

std::optional<Forma::Surface> GrainView::space() const { return m_state->space_surface; }

const std::shared_ptr<AudioSource>& GrainView::source() const { return m_state->source; }

const std::shared_ptr<ScatterTransformerConfig>& GrainView::scatter() const { return m_state->scatter; }

const std::shared_ptr<RegionSelectorConfig>& GrainView::browse() const { return m_state->browse; }

void GrainView::set_grain(double seconds, double hop)
{
    m_state->grain = std::max(seconds, 2.0 / std::max(m_state->source->rate, 1.0));
    m_state->hop = std::clamp(hop, 1.0 / std::max(m_state->source->rate, 1.0), m_state->grain);
}

std::shared_ptr<std::vector<Kakshya::RegionSegment>> GrainView::grains() const { return m_state->grains(); }

bool GrainView::use(const std::shared_ptr<std::vector<Kakshya::RegionSegment>>& list) { return m_state->use(list); }

void GrainView::cut() { m_state->cut(); }

void GrainView::hear(bool on) { m_state->hear(on); }

void GrainView::follow(bool on) { m_state->follow(on); }

bool GrainView::hearing() const { return m_state->hearing; }

bool GrainView::following() const { return m_state->following; }

void GrainView::render() { m_state->render(); }

std::pair<std::string,
    std::function<void(const std::shared_ptr<AudioSource>&, std::function<void(std::shared_ptr<Kakshya::DynamicSoundStream>, std::string)>)>>
GrainView::offer(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers)
{
    auto held = std::make_shared<std::vector<std::unique_ptr<GrainView>>>();
    return { "grains",
        [on = std::weak_ptr<Vruta::TaskScheduler>(scheduler), with = std::weak_ptr<Buffers::BufferManager>(buffers), held](
            const std::shared_ptr<AudioSource>& source, std::function<void(std::shared_ptr<Kakshya::DynamicSoundStream>, std::string)> keep) {
            const auto scheduler_now = on.lock();
            const auto buffers_now = with.lock();
            if (!source || !scheduler_now || !buffers_now) {
                return;
            }
            std::erase_if(*held, [](const std::unique_ptr<GrainView>& view) { return !view->open(); });
            held->push_back(std::make_unique<GrainView>(scheduler_now, buffers_now, source, std::move(keep)));
        } };
}

} // namespace MayaFlux::Yantra::Granular
