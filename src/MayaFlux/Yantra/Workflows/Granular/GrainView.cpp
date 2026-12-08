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
    constexpr float k_point_pixels = 5.0F;
    constexpr float k_reach_pixels = 10.0F;
    constexpr size_t k_point_floats = 7;
    constexpr const char* k_grain_list = "grains";

    using GrainList = std::vector<Kakshya::RegionSegment>;
    using Placed = std::tuple<Stretch, std::vector<double>, bool, glm::vec3>;

    /** A Hann window over @p seconds, silent after, the envelope every voice of the pool has. */
    Kinesis::TimeMap hann_over(double seconds)
    {
        return { .fn = [seconds](const double& t) {
            return t >= seconds ? 0.0 : 0.5 * (1.0 - std::cos(2.0 * std::numbers::pi * t / seconds));
        } };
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
     */
    std::vector<float> spread_of(const Eigen::MatrixXd& values, Eigen::Index column)
    {
        std::vector<float> out(static_cast<size_t>(values.rows()), 0.5F);
        if (column >= values.cols()) {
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

void GrainPlayer::build_lanes()
{
    if (m_scatter && open(AudioLane::Own)) {
        size_t outputs = 1;
        for (const auto& grain : std::get<0>(m_scatter())) {
            outputs = std::max(outputs, std::get<1>(grain).size());
        }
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
}

void GrainPlayer::clear_lanes()
{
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
        const auto [grains, frames, at] = m_scatter();
        size_t outputs = 1;
        for (const auto& grain : grains) {
            outputs = std::max(outputs, std::get<1>(grain).size());
        }
        const float band = box.height() / static_cast<float>(outputs);
        const auto x_at = [&box, total = std::max<uint64_t>(frames, 1)](uint64_t frame) {
            return box.min.x + box.width() * static_cast<float>(std::min(frame, total)) / static_cast<float>(total);
        };

        std::vector<float> boxes;
        boxes.reserve(grains.size() * outputs * 7);
        for (const auto& [span, levels, lit, tint] : grains) {
            const float from = x_at(span.first);
            const float to = std::max(x_at(span.second), from + m_metrics.pixel.x);
            for (size_t o = 0; o < levels.size(); ++o) {
                const auto level = static_cast<float>(std::clamp(levels[o], 0.0, 1.0));
                if (level <= 0.0F) {
                    continue;
                }
                const float bottom = box.max.y - band * static_cast<float>(o + 1) + m_metrics.pixel.y;
                const float top = bottom + std::max((band - m_metrics.pixel.y) * level, m_metrics.pixel.y);
                const glm::vec3 color = lit ? glm::min(tint * 1.25F, glm::vec3(1.0F)) : tint * 0.6F;
                boxes.insert(boxes.end(), { from, to, bottom, top, color.r, color.g, color.b });
            }
        }
        if (at) {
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
    std::vector<Kakshya::Region> table_regions;
    std::string table_for;
    std::string table_trying;
    bool table_pending {};

    Eigen::MatrixXd measured; ///< A row for each grain, a column for each measure of browse
    std::string measured_for;
    std::string measured_trying;
    bool measuring_pending {};
    std::vector<Kakshya::Region> measured_regions; ///< The grains measured, a row each
    std::vector<glm::vec2> spots; ///< Where each grain's point is on the plane
    std::vector<glm::vec3> spot_tints; ///< The colour the waveform gives each grain's stretch
    std::optional<size_t> hovered;
    std::tuple<std::optional<size_t>, std::optional<size_t>, size_t> points_drawn { std::nullopt, std::nullopt, SIZE_MAX };
    std::string plane_names;

    std::shared_ptr<GrainPlayer> player;
    std::shared_ptr<Common::ConfigView> pane;
    std::optional<Forma::Surface> plane_surface; ///< The plane's window
    glm::uvec2 plane_built {};
    Kinesis::AABB2D plane {};
    std::optional<Forma::Mapped<std::vector<float>>> points;
    std::vector<uint32_t> plane_ids;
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
    Parallel::AsyncGroup<std::shared_ptr<const GrainScatter>> tabling { [this](const std::exception_ptr& failed) {
        table.reset();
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

    [[nodiscard]] std::shared_ptr<GrainList> grains() const
    {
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
        return std::format("{};{};{};{};{}", grain, hop, stray, voices, scatter_key());
    }

    [[nodiscard]] uint64_t frames_of(double seconds) const
    {
        return static_cast<uint64_t>(std::max(std::llround(seconds * source->rate), 1LL));
    }

    void cut()
    {
        if (!source->stream) {
            return;
        }
        const uint64_t size = std::max<uint64_t>(frames_of(grain), 2);
        const uint64_t step = std::min(frames_of(hop), size);
        try {
            const std::shared_ptr<Kakshya::SignalSourceContainer> sound = source->stream;
            auto found = SegmentGrains(sound).windows(static_cast<uint32_t>(size), static_cast<uint32_t>(step)).found();
            auto list = std::make_shared<GrainList>(std::move(found.data));
            const auto held = std::ranges::find(source->grains, std::string(k_grain_list),
                &std::pair<std::string, std::shared_ptr<GrainList>>::first);
            if (held == source->grains.end()) {
                source->grains.emplace_back(k_grain_list, std::move(list));
            } else {
                held->second = std::move(list);
            }
            source->grain_taken.reset();
            hovered.reset();
        } catch (const std::exception& e) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime, "GrainView: the cut failed: {}", e.what());
        }
    }

    // ---- the pane ----

    [[nodiscard]] AccessorTree tree()
    {
        const auto field = [weak = self]<typename T>(std::string name, T State::* member) {
            return Accessor::make<T>(
                [weak, member]() -> std::optional<T> {
                    const auto held = weak.lock();
                    return held ? std::optional<T>(held.get()->*member) : std::nullopt;
                },
                [weak, member](const T& value) {
                    if (const auto held = weak.lock()) {
                        held.get()->*member = value;
                    }
                },
                std::move(name));
        };
        AccessorTree out;
        out.name = "grains";
        out.add(field("grain seconds", &State::grain));
        out.add(field("hop seconds", &State::hop));
        out.add(field("stray seconds", &State::stray));
        out.add(field("voices", &State::voices));
        auto scattered = members(scatter);
        scattered.name = "scatter";
        std::erase_if(scattered.values, [](const Accessor& value) {
            return value.name == "strategy" || value.name == "quality" || value.name == "scope" || value.name == "intensity";
        });
        out.trees.push_back(std::move(scattered));
        auto placed = members(browse);
        placed.name = "plane";
        out.trees.push_back(std::move(placed));
        return out;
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
        const double level = 1.0 / std::sqrt(static_cast<double>(pool.size()));
        for (const auto& pipeline : pool) {
            static_cast<void>(pipeline->start(regions[index], 0, level));
        }
    }

    // ---- hearing ----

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

        std::vector<std::pair<Kakshya::Region, std::vector<double>>> values;
        std::vector<double> durations;
        values.reserve(order.size());
        durations.reserve(order.size());
        const uint64_t first_start = drawn->start[order.front()];
        for (size_t i = 0; i < order.size(); ++i) {
            const size_t r = order[i];
            std::vector<double> levels(pool.size(), drawn->gain[r]);
            for (size_t o = 0; o < levels.size() && o < drawn->levels[r].size(); ++o) {
                levels[o] *= drawn->levels[r][o];
            }
            values.emplace_back(regions[drawn->grain[r]], std::move(levels));
            const uint64_t next = i + 1 < order.size() ? drawn->start[order[i + 1]] : drawn->start[r] + frames_of(hop);
            durations.push_back(static_cast<double>(next - drawn->start[r]) / source->rate);
        }
        loop_frames = drawn->start[order.back()] + frames_of(hop) - first_start;
        loop_started = std::chrono::steady_clock::now();
        running = Kriya::slice_pattern(on, processors(), Kriya::recurring(std::move(values)), std::move(durations));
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
        auto around = [place = place, draw, reach, size, length, channels](uint64_t) {
            const double at = *place + (reach > 0.0 ? (*draw)(-reach, reach) : 0.0) - static_cast<double>(size) * 0.5;
            const auto first = static_cast<uint64_t>(std::clamp(at, 0.0, static_cast<double>(length - size)));
            return Kakshya::Region::audio_span(first, first + size - 1, 0, channels - 1);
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
            table_regions.clear();
            table_for = key;
            return;
        }
        table_pending = true;
        table_trying = key;
        std::shared_ptr<Kakshya::SignalSourceContainer> sound = source->stream;
        ScatterTransformerConfig settings = *scatter;
        tabling.submit(std::async(std::launch::async, [regions, sound, settings]() {
            return std::make_shared<const GrainScatter>(scatter_table(regions, sound, settings));
        }),
            [weak = self, key, regions](std::shared_ptr<const GrainScatter> made) {
                if (const auto held = weak.lock()) {
                    held->table = std::move(made);
                    held->table_regions = regions;
                    held->table_for = key;
                    held->table_pending = false;
                }
            });
    }

    [[nodiscard]] std::tuple<std::vector<Placed>, uint64_t, std::optional<uint64_t>> scatter_now() const
    {
        std::vector<Placed> out;
        uint64_t frames = 0;
        if (!table) {
            return { out, frames, std::nullopt };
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
            out.emplace_back(Stretch { first, first + length }, std::move(levels), lit, tint);
        }
        std::optional<uint64_t> at;
        if (hearing && loop_frames > 0) {
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - loop_started).count();
            at = static_cast<uint64_t>(elapsed * source->rate) % loop_frames;
        }
        return { std::move(out), frames, at };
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

    // ---- the plane ----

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
        spots.clear();
        spot_tints.clear();
        hovered.reset();
        std::get<2>(points_drawn) = SIZE_MAX;
        if (measured.rows() == 0 || !plane_surface) {
            return;
        }
        const auto across = spread_of(measured, 0);
        const auto up = spread_of(measured, 1);
        const auto metrics = View::Metrics::of(*plane_surface);
        const glm::vec2 inset = (k_point_pixels * 2.0F) * metrics.pixel + glm::vec2(0.0F, metrics.row);
        const Kinesis::AABB2D inner { .min = plane.min + inset, .max = plane.max - inset };
        spots.reserve(across.size());
        spot_tints.reserve(across.size());
        for (size_t i = 0; i < across.size(); ++i) {
            spots.push_back(inner.point_at({ across[i], up[i] }));
            const auto& region = measured_regions[std::min(i, measured_regions.size() - 1)];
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

    void draw_points()
    {
        if (!points) {
            return;
        }
        const std::tuple<std::optional<size_t>, std::optional<size_t>, size_t> now { hovered, taken_index(), spots.size() };
        if (now == points_drawn) {
            return;
        }
        points_drawn = now;
        std::vector<float> packed;
        packed.reserve(spots.size() * k_point_floats);
        for (size_t i = 0; i < spots.size(); ++i) {
            const bool lit = hovered == i || taken_index() == i;
            const glm::vec3 color = lit ? glm::min(spot_tints[i] * 1.3F, glm::vec3(1.0F)) : spot_tints[i];
            const float size = lit ? k_point_pixels * 2.5F : k_point_pixels;
            packed.insert(packed.end(), { spots[i].x, spots[i].y, color.r, color.g, color.b, lit ? 1.0F : 0.75F, size });
        }
        points->state->write(std::move(packed));
        points->sync(&plane_surface->layer());
    }

    [[nodiscard]] std::optional<size_t> spot_at(glm::vec2 at) const
    {
        if (!plane_surface) {
            return std::nullopt;
        }
        const float reach = k_reach_pixels * View::Metrics::of(*plane_surface).pixel.x;
        return Kinesis::nearest_point(spots, at, reach);
    }

    void hover(glm::vec2 at)
    {
        const auto found = spot_at(at);
        if (found == hovered) {
            return;
        }
        hovered = found;
        if (found) {
            sound_grain(*found);
        }
    }

    void take(glm::vec2 at)
    {
        const auto found = spot_at(at);
        const auto list = grains();
        if (!found || !list || *found >= list->size()) {
            return;
        }
        source->grain_taken.emplace(list, *found);
        const auto span = (*list)[*found].covered();
        source->selected = Stretch { span.start_coordinates[0], span.end_coordinates[0] + 1 };
        source->position = span.start_coordinates[0];
        *place = static_cast<double>(span.start_coordinates[0]);
        player->show_selection();
        player->draw();
        sound_grain(*found);
    }

    void build_plane(glm::uvec2 extent)
    {
        if (!plane_surface) {
            return;
        }
        auto& surface = *plane_surface;
        plane_built = extent;
        surface.destroy(plane_ids);
        points.reset();
        const glm::vec2 margin = 12.0F / glm::vec2(extent);
        plane = { .min = glm::vec2(-1.0F) + margin, .max = glm::vec2(1.0F) - margin };
        const auto metrics = View::Metrics::of(surface);
        View::dress(surface, plane_ids, plane, Common::palette().well, 6.0F);
        const std::string across = browse->measures.empty() ? std::string("order") : measure_name(browse->measures[0]);
        const std::string up = browse->measures.size() < 2 ? std::string("order") : measure_name(browse->measures[1]);
        plane_names = across + "|" + up;
        View::label(surface, metrics, plane_ids,
            { .min = { plane.min.x, plane.min.y }, .max = { plane.max.x, plane.min.y + metrics.row } }, "across: " + across);
        View::label(surface, metrics, plane_ids,
            { .min = { plane.min.x, plane.max.y - metrics.row }, .max = { plane.max.x, plane.max.y } }, "up: " + up);

        const Kinesis::AABB2D bounds = plane;
        auto made = Forma::create_element<std::vector<float>>(surface,
            [bounds](const std::vector<float>& packed, std::vector<uint8_t>& out, Forma::Element& element) {
                std::vector<Kakshya::PointVertex> vertices;
                vertices.reserve(packed.size() / k_point_floats);
                for (size_t i = 0; i + k_point_floats <= packed.size(); i += k_point_floats) {
                    vertices.push_back(Kakshya::PointVertex {
                        .position = { packed[i], packed[i + 1], 0.0F },
                        .color = { packed[i + 2], packed[i + 3], packed[i + 4], packed[i + 5] },
                        .size = packed[i + 6] });
                }
                Forma::Geometry::write_verts(out, vertices);
                element.bounds_hint = bounds;
            },
            std::vector<float> {}, Topology::POINT_LIST);
        plane_ids.push_back(made.element.id);
        const uint32_t id = made.element.id;
        points = std::move(made);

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
        place_points();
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
        if (std::exchange(first_frame, false) && !grains()) {
            cut();
        }
        if (extent != built) {
            layout(extent);
        }
        if (plane_surface && plane_surface->is_open()) {
            const std::string names = std::format("{}|{}",
                browse->measures.empty() ? std::string("order") : measure_name(browse->measures[0]),
                browse->measures.size() < 2 ? std::string("order") : measure_name(browse->measures[1]));
            const auto plane_extent = plane_surface->extent();
            if (plane_extent.x > 0 && plane_extent.y > 0 && (plane_extent != plane_built || names != plane_names)) {
                build_plane(plane_extent);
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
        if (scatter_shape() != laid_scatter) {
            lay_player();
        }
        player->draw_grains();
        draw_points();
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
    m_state = std::make_shared<State>(std::move(source), std::move(keep), surface);
    m_state->self = m_state;
    m_state->scheduler = scheduler;
    m_state->buffers = buffers;

    const std::string plane_title = (number ? std::format("{} ({})", title, number + 1) : title) + ", plane";
    m_state->plane_surface = Forma::create_surface(
        Core::WindowCreateInfo { .title = plane_title, .width = 820, .height = 820 }, std::format("grain_plane_{}", number));

    const auto look = Forma::Pastelle::make_palette();
    for (auto* each : { &m_state->surface, &*m_state->plane_surface }) {
        static_cast<void>(Forma::Pastelle::ground(*each,
            Forma::Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));
    }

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
            return held ? held->scatter_now() : std::tuple<std::vector<Placed>, uint64_t, std::optional<uint64_t>> {};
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
        m_state->surface.request_close();
        if (m_state->plane_surface) {
            m_state->plane_surface->request_close();
        }
    }
}

bool GrainView::open() const { return m_state->surface.is_open(); }

const std::shared_ptr<AudioSource>& GrainView::source() const { return m_state->source; }

const std::shared_ptr<ScatterTransformerConfig>& GrainView::scatter() const { return m_state->scatter; }

const std::shared_ptr<RegionSelectorConfig>& GrainView::browse() const { return m_state->browse; }

void GrainView::set_grain(double seconds, double hop)
{
    m_state->grain = std::max(seconds, 2.0 / std::max(m_state->source->rate, 1.0));
    m_state->hop = std::clamp(hop, 1.0 / std::max(m_state->source->rate, 1.0), m_state->grain);
}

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
