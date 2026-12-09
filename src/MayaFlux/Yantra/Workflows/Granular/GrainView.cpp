#include "GrainView.hpp"

#include "GrainNotes.hpp"
#include "Grains.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/Scalar.hpp"
#include "MayaFlux/Kinesis/Spatial/HitTest.hpp"
#include "MayaFlux/Kinesis/Spatial/ProximityGraphs.hpp"
#include "MayaFlux/Kinesis/Stochastic/Stochastic.hpp"
#include "MayaFlux/Kinesis/Viewport/ViewpointOperations.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
#include "MayaFlux/Kriya/SlicePattern.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Transitive/Parallel/AsyncGroup.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSourceUtils.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/ConfigView.hpp"

namespace MayaFlux::Yantra::Granular {

namespace Forma = Portal::Forma;
namespace View = Common::View;
using Common::AudioSource;
using Common::Stretch;
using Topology = Portal::Graphics::PrimitiveTopology;

namespace {

    constexpr float k_stage_edge = 0.30F; ///< Where the stage ends across, the panes beginning past it
    constexpr float k_panes_left = 0.33F;
    constexpr float k_cut_share = 0.38F; ///< Of the panes' height, the cut pane's; the scatter's follows it and the space's takes the rest
    constexpr float k_scatter_share = 0.36F;
    constexpr uint32_t k_release_frames = 240;
    constexpr float k_point_pixels = 6.0F;
    constexpr float k_space_fov = 0.9F;
    constexpr float k_space_near_plane = 0.05F;
    constexpr float k_space_far_plane = 100.0F;
    constexpr float k_space_nearest = 1.2F; ///< The least the eye comes to what it turns about
    constexpr float k_space_farthest = 12.0F;

    /** The eye the space opens on, at yaw 0.7, pitch 0.35 and distance 4.6 from the origin. */
    Kinesis::Viewpoint opening_viewpoint()
    {
        constexpr float yaw = 0.7F;
        constexpr float pitch = 0.35F;
        constexpr float distance = 4.6F;
        const glm::vec3 eye = distance * glm::vec3(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
        return { glm::inverse(glm::lookAt(eye, glm::vec3(0.0F), glm::vec3(0.0F, 1.0F, 0.0F))),
            Kinesis::frustum_from_fov(k_space_fov, 1.0, k_space_near_plane, k_space_far_plane) };
    }
    constexpr float k_space_reach = 0.012F; ///< How near the pointer's ray a point is hit, per unit of the camera's distance
    constexpr float k_space_far = 1.0e9F; ///< The depth the space is hit at where no point is
    constexpr float k_card_width = 0.3F; ///< In a card's own units, which k_space_text scales into the space's
    constexpr float k_card_side = 0.04F; ///< How far right of the grain hovered the cards stand, in a card's units
    constexpr float k_card_step = 0.21F; ///< How far apart the cards stand up the column, in a card's units
    constexpr float k_space_text = 1.8F; ///< How much larger than on the flat a card or a name stands in the space
    constexpr size_t k_cards = 5;
    constexpr float k_handle_size = 0.028F; ///< The ring a point grows, as a share of its distance from the eye
    constexpr float k_handle_flat = 0.04F; ///< The same in the flat space, in the space's units
    constexpr float k_port_reach = 2.5F; ///< Where the port stands from the point, in ring radii
    constexpr float k_port_hit = 0.04F; ///< How near the port a press grabs it, across the window
    constexpr size_t k_walk = 64; ///< Grains a walk along connections takes
    constexpr float k_flat_reach = 1.25F; ///< Half the width the flat space shows, the box being 2 across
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
     * A shape's weights over a reading of @p frames frames heard in @p seconds: the first on its first frame, the last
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

    /** What each setting of the space does, for the pane. */
    const Notes& space_notes()
    {
        static const Notes notes {
            noted<&RegionSelectorConfig::window_size>("3D window only. Samples in each window a grain is measured with. SPECTRAL needs a power of two up to 2048."),
            noted<&RegionSelectorConfig::hop_size>("3D window only. Samples between those windows."),
            noted<&RegionSelectorConfig::channel>("3D window only. The source channel measured."),
            noted<&RegionMeasure::by>("3D window only. The analyzer this measure is read from. The first measure places grains across, the second up, a third in depth."),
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

    constexpr size_t k_axes = 3;
    constexpr double k_weight_reach = 2.0; ///< The weight at the edge of the space

    constexpr std::array<ScatterQuantity, 6> k_quantities { ScatterQuantity::SPACED, ScatterQuantity::SPLICED, ScatterQuantity::SPREAD,
        ScatterQuantity::TRAILED, ScatterQuantity::SHAPED, ScatterQuantity::WEIGHED };

    /**
     * What was done to a grain by hand in the space: how far it was moved on each axis from where a measure puts it,
     * then the place on each axis it was handed to, NaN where it was not.
     */
    const Facet<std::array<float, 6>>& hand_key()
    {
        static const Facet<std::array<float, 6>> key;
        return key;
    }

    constexpr std::array<float, 6> k_unhanded { 0.0F, 0.0F, 0.0F, std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN() };

    std::array<float, 6> hand_of(const Kakshya::RegionSegment& grain)
    {
        const auto* held = grain.get(hand_key());
        return held ? *held : k_unhanded;
    }

    /** The span of a quantity's values the space's edges stand for, from 0 to the reach. */
    double reach_of(ScatterQuantity quantity, double grain_seconds)
    {
        switch (quantity) {
        case ScatterQuantity::SPREAD:
        case ScatterQuantity::SHAPED:
            return 1.0;
        case ScatterQuantity::WEIGHED:
            return k_weight_reach;
        case ScatterQuantity::SPACED:
        case ScatterQuantity::SPLICED:
        case ScatterQuantity::TRAILED:
        default:
            return 2.0 * grain_seconds;
        }
    }

    float place_of(double value, double reach)
    {
        return static_cast<float>(std::clamp(value / reach, 0.0, 1.0) * 2.0 - 1.0);
    }

    double value_of(float place, double reach)
    {
        return (std::clamp(static_cast<double>(place), -1.0, 1.0) + 1.0) * 0.5 * reach;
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
    std::vector<size_t> points_picked; ///< The grains selected when the points were last drawn
    std::optional<Forma::Mapped<std::vector<float>>> handle; ///< The ring a point grows under the pointer, with a port to connect from
    std::optional<size_t> handle_grain; ///< The grain the ring stands round
    uint64_t walks {}; ///< Walks made, so each draws its own turns
    std::string space_buttons_for; ///< What the buttons of the space pane were last made for
    std::string space_names;

    std::shared_ptr<GrainStage> stage;
    std::shared_ptr<Common::ConfigView> cut_pane;
    std::shared_ptr<Common::ConfigView> scatter_pane;
    std::shared_ptr<Common::ConfigView> space_pane;
    std::shared_ptr<Common::ConfigView> selection_pane;
    TintedBy tint { TintedBy::PLACE };
    std::vector<glm::vec3> colours; ///< The colour of each grain of the list used, by what tint says
    std::string colours_for;
    bool colours_changed {};
    bool keyed {}; ///< Whether the stage shows the key of the ramp
    bool selecting { true }; ///< Whether the selection pane is laid out: always, so nothing moves when a grain is selected
    double level { 1.0 }; ///< The volume of every grain sounded, taken from the source when opened
    double speed { 1.0 }; ///< How fast each grain reads the source
    bool loop { true }; ///< Whether hear plays the arrangement round and round
    std::shared_ptr<double> level_live { std::make_shared<double>(1.0) }; ///< level, read by the routine
    bool placed {}; ///< Whether a press on the waveform has set where grains are followed
    std::string cut_for;
    std::vector<Stretch> cut_cache;
    std::optional<Forma::Surface> space_surface; ///< The space's window
    bool own_window { true }; ///< Whether the surface is a window this made, and is closed with it
    glm::uvec2 space_built {};
    std::optional<Forma::Mapped<std::vector<Kakshya::PointVertex>>> cloud; ///< A point for each grain
    std::vector<std::pair<Forma::Mapped<std::vector<float>>, View::Label>> cards; ///< Tint, whether centred, then the outline; and its name
    std::vector<std::optional<size_t>> card_grains; ///< The grain each card shows
    std::vector<size_t> carded;
    std::vector<uint32_t> space_ids;
    Kinesis::Viewpoint eye { opening_viewpoint() }; ///< Where the space is seen from, turning about the pivot
    glm::vec3 pivot { 0.0F }; ///< What the eye turns about; a Shift middle drag moves it with the eye
    bool depth { true }; ///< Whether the space places grains in depth and turns, or lies flat and faces the eye
    bool spots_deep { true }; ///< What spots were placed for
    bool across_by_hand {}; ///< Whether the axis across is the value grains own for across_quantity, in place of a measure
    bool up_by_hand {};
    bool deep_by_hand {};
    ScatterQuantity across_quantity { ScatterQuantity::SPREAD };
    ScatterQuantity up_quantity { ScatterQuantity::WEIGHED };
    ScatterQuantity deep_quantity { ScatterQuantity::SPACED };
    bool as_stage {}; ///< Whether the space is the sound field: a place round the outputs for the angle, weight for the distance, and the spacing in depth
    std::string spots_for; ///< What the points were last placed by
    std::array<std::vector<float>, k_axes> bases; ///< Where each axis puts each grain by its measure, before any hand placement
    std::optional<size_t> dragging; ///< The grain a left drag in the space is moving
    std::optional<size_t> linking; ///< The grain a Ctrl and left drag in the space is making a connection from
    std::optional<glm::vec3> link_to; ///< Where that drag is now
    std::optional<glm::vec2> marquee_from; ///< Where a drag across empty space began, across the window
    std::optional<glm::vec2> marquee_to; ///< Where it is now
    std::optional<Forma::Mapped<std::vector<Kakshya::PointVertex>>> port; ///< The port of the ring, a point that stays one size on screen
    std::optional<Forma::Mapped<std::vector<float>>> field_marks; ///< The rings and the spokes of the outputs, while the space is the sound field
    std::string field_marks_for;
    uint32_t nearest { 2 }; ///< How many of the nearest grains "connect nearest" connects each selected grain to
    std::optional<Forma::Mapped<std::vector<Kakshya::LineVertex>>> links; ///< A line along each connection
    std::string links_for;
    std::optional<size_t> card_centre; ///< The grain the cards stand beside
    std::optional<Forma::Mapped<std::vector<Kakshya::LineVertex>>> leaders; ///< A line from each card to its grain
    std::tuple<glm::mat4, glm::uvec2, std::vector<size_t>> leaders_for {};
    std::optional<glm::vec2> turning; ///< Where a middle drag turning the space was last
    glm::uvec2 built {};
    uint32_t anchor {};
    bool first_frame { true };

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

        across_by_hand = true;
        up_by_hand = true;
        deep_by_hand = true;
        across_quantity = ScatterQuantity::SPACED;
        up_quantity = ScatterQuantity::WEIGHED;
        deep_quantity = ScatterQuantity::SHAPED;
        ScatterStep spaced;
        spaced.quantity = ScatterQuantity::SPACED;
        spaced.field = ScatterField::PERCENTILE;
        spaced.map = ScatterMap::LINEAR;
        spaced.low = 0.005;
        spaced.high = 0.12;
        spaced.measures = { across };
        ScatterStep weighed;
        weighed.quantity = ScatterQuantity::WEIGHED;
        weighed.field = ScatterField::PERCENTILE;
        weighed.map = ScatterMap::LINEAR;
        weighed.low = 0.4;
        weighed.high = 1.6;
        weighed.measures = { up };
        ScatterStep shaped;
        shaped.quantity = ScatterQuantity::SHAPED;
        shaped.field = ScatterField::PLACE;
        shaped.map = ScatterMap::LINEAR;
        shaped.low = 0.2;
        shaped.high = 0.8;
        scatter->steps = { spaced, weighed, shaped };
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
            with_covered(*list, [&out](std::span<const Kakshya::Region> regions) {
                out.assign(regions.begin(), regions.end());
            });
        }
        return out;
    }

    /** A number that changes when a grain of the list is given, changes or loses a value of its own for any quantity of the scatter, or a connection. */
    [[nodiscard]] static size_t own_values_of(const GrainList& list)
    {
        size_t out = list.size();
        for (const auto& grain : list) {
            for (const auto quantity : k_quantities) {
                const double* own = grain.get(own_value(quantity));
                out = out * 1099511628211ULL ^ (own != nullptr ? std::hash<double> {}(*own) : size_t { 0x9e3779b9 });
            }
            if (const auto* kept = grain.get(connected_to())) {
                for (const auto& [first, last] : *kept) {
                    out = out * 1099511628211ULL ^ std::hash<uint64_t> {}(first * 31 + last);
                }
            }
        }
        return out;
    }

    /** A number that changes when a grain of the list is moved by hand in the space. */
    [[nodiscard]] static size_t hands_of(const GrainList& list)
    {
        size_t out = list.size();
        for (const auto& grain : list) {
            for (const float v : hand_of(grain)) {
                out = out * 1099511628211ULL ^ std::hash<float> {}(v);
            }
        }
        return out;
    }

    /** What the points of the space are placed by: the grains and what is owned or done by hand to them, the scatter, and the bindings. */
    [[nodiscard]] std::string spot_key() const
    {
        const auto list = grains();
        return std::format("{};{:x};{};{};{};{};{};{};{};{};{}", grains_key(), list ? hands_of(*list) : size_t { 0 }, table_for,
            across_by_hand, up_by_hand, deep_by_hand, as_stage, static_cast<int>(across_quantity), static_cast<int>(up_quantity),
            static_cast<int>(deep_quantity), depth);
    }

    /** The quantity an axis (0 across, 1 up, 2 in depth) is bound to, or nothing where a measure places it. */
    [[nodiscard]] std::optional<ScatterQuantity> bound(size_t axis) const
    {
        if (as_stage) {
            return axis == 0 ? ScatterQuantity::SPREAD : axis == 1 ? ScatterQuantity::WEIGHED : ScatterQuantity::SPACED;
        }
        const bool hand = axis == 0 ? across_by_hand : axis == 1 ? up_by_hand : deep_by_hand;
        if (!hand || axis >= k_axes) {
            return std::nullopt;
        }
        return axis == 0 ? across_quantity : axis == 1 ? up_quantity : deep_quantity;
    }

    void bind(size_t axis, std::optional<ScatterQuantity> quantity)
    {
        if (axis >= k_axes) {
            return;
        }
        bool& hand = axis == 0 ? across_by_hand : axis == 1 ? up_by_hand : deep_by_hand;
        ScatterQuantity& what = axis == 0 ? across_quantity : axis == 1 ? up_quantity : deep_quantity;
        hand = quantity.has_value();
        if (quantity) {
            what = *quantity;
        }
        as_stage = false;
    }

    /** The first row of the scatter drawn that each grain of the list has, where the scatter drawn is of this list. */
    [[nodiscard]] std::vector<std::optional<size_t>> rows_of(size_t grain_count) const
    {
        std::vector<std::optional<size_t>> out(grain_count);
        if (!table || table_for != scatter_key()) {
            return out;
        }
        for (size_t r = 0; r < table->grain.size(); ++r) {
            const size_t g = table->grain[r];
            if (g < out.size() && !out[g]) {
                out[g] = r;
            }
        }
        return out;
    }

    /** A grain's value for a quantity: the one it owns, else the one the scatter drawn gives its first row, else nothing. */
    [[nodiscard]] std::optional<double> shown_value(const GrainList& list, size_t g, std::optional<size_t> row, ScatterQuantity quantity) const
    {
        if (const double* own = list[g].get(own_value(quantity)); own != nullptr && std::isfinite(*own)) {
            return *own;
        }
        if (!row || !table) {
            return std::nullopt;
        }
        const size_t r = *row;
        const double rate = std::max(source->rate, 1.0);
        switch (quantity) {
        case ScatterQuantity::SPACED:
            return r == 0 ? 0.0 : std::max(static_cast<double>(table->start[r]) - static_cast<double>(table->start[r - 1]), 0.0) / rate;
        case ScatterQuantity::SPREAD:
            return Kinesis::cyclic_place(table->levels[r]);
        case ScatterQuantity::TRAILED:
            if (r + 1 < table->grain.size() && table->grain[r + 1] == table->grain[r]) {
                return static_cast<double>(table->start[r + 1] - table->start[r]) / rate;
            }
            return std::nullopt;
        case ScatterQuantity::SHAPED: {
            const auto& shape = table->shape[r];
            if (shape.size() < 2) {
                return std::nullopt;
            }
            const auto peak = std::ranges::max_element(shape);
            return static_cast<double>(peak - shape.begin()) / static_cast<double>(shape.size() - 1);
        }
        case ScatterQuantity::WEIGHED:
            return table->weight[r];
        case ScatterQuantity::SPLICED:
        default:
            return std::nullopt;
        }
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
        const auto list = grains();
        std::string out = grains_key();
        out += std::format("{:x};", list ? own_values_of(*list) : size_t { 0 });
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
        return std::format("{};{};{};{};{};{};{}", grain, hop, stray, voices, loop, speed, scatter_key());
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

    /** The pane beside the source: how it is cut, which list is used, and how grains are followed. */
    [[nodiscard]] AccessorTree cut_tree()
    {
        AccessorTree out;
        out.name = "cut";
        out.add(field("grain seconds", &State::grain,
            "Length of each grain. Changing it cuts the source again. hear and follow play grains this long."));
        out.add(field("hop seconds", &State::hop,
            "Distance between the starts of the grains a cut makes. Changing it cuts again. follow starts a grain this often, and hear waits this long after the last grain before it loops."));
        out.add(field("stray seconds", &State::stray,
            "Only for follow: each grain is centred up to this far either side of the point a press on the waveform set, drawn at random."));
        out.add(field("voices", &State::voices,
            "How many grains can sound at once on each output. Used by hear, follow and hovering a point in the 3D window."));
        out.add(field("tint", &State::tint,
            "What a grain's colour says in the strips and in the space: where it was cut from, what it holds (the waveform's colours), how often the scatter uses it, or its rank by a measure of the space."));
        out.trees.push_back(lists_tree());
        return out;
    }

    /** The pane beside the arrangement: how grains are sounded, and the scatter that lays them. */
    [[nodiscard]] AccessorTree arrange_tree()
    {
        AccessorTree out;
        out.name = "arrange";
        out.add(field("level", &State::level,
            "Volume of every grain, as it starts. Used by hear, follow and hovering a point in the 3D window."));
        out.add(field("speed", &State::speed,
            "How fast each grain reads the source. Where grains land stays as it is. Taken when a sound restarts."));
        out.add(field("loop", &State::loop,
            "On, hear plays the arrangement round and round. Off, once."));
        out.trees.push_back(scatter_tree());
        return out;
    }

    /** The pane for the space's window. */
    [[nodiscard]] AccessorTree space_pane_tree()
    {
        AccessorTree out;
        out.name = "space";
        out.trees.push_back(space_tree());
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
        std::string out = std::format("{};{};{}{}{};", browse->measures.size(), as_stage, across_by_hand, up_by_hand, deep_by_hand);
        for (const auto& measure : browse->measures) {
            out += std::format("{},", static_cast<int>(static_cast<MeasuredBy>(measure.by)));
        }
        return out;
    }

    /** The settings that bind the axes of the space. Only those that are read are shown: the stage binds them itself. */
    [[nodiscard]] std::vector<Accessor> axis_fields() const
    {
        std::vector<Accessor> out;
        out.push_back(field("as stage", &State::as_stage,
            "3D window only. On, the space is the sound field: a grain's place round the outputs is the angle, its weight the distance from the middle, and its spacing the depth. Dragging a grain writes those values to it."));
        if (as_stage) {
            return out;
        }
        out.push_back(field("across by hand", &State::across_by_hand,
            "3D window only. On, grains are placed across by the value they own for across quantity, and a drag writes it. Off, by the first measure."));
        if (across_by_hand) {
            out.push_back(field("across quantity", &State::across_quantity,
                "3D window only. What a drag across writes to a grain, which the scatter's step of that quantity then takes."));
        }
        out.push_back(field("up by hand", &State::up_by_hand,
            "3D window only. On, grains are placed up by the value they own for up quantity, and a drag writes it. Off, by the second measure."));
        if (up_by_hand) {
            out.push_back(field("up quantity", &State::up_quantity,
                "3D window only. What a drag up writes to a grain, which the scatter's step of that quantity then takes."));
        }
        if (depth) {
            out.push_back(field("depth by hand", &State::deep_by_hand,
                "3D window only. On, grains are placed in depth by the value they own for depth quantity, and a drag writes it. Off, by a third measure where there is one, and by where they lie in the source where there is not."));
            if (deep_by_hand) {
                out.push_back(field("depth quantity", &State::deep_quantity,
                    "3D window only. What a drag in depth writes to a grain, which the scatter's step of that quantity then takes."));
            }
        }
        return out;
    }

    /** The scatter's settings, only those its steps, or its operation, read. Made again when that changes. */
    [[nodiscard]] AccessorTree scatter_tree() const
    {
        auto tree = members(scatter);
        tree.name = "scatter";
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
        explain(tree);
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
        tree.name = "space";
        std::erase_if(tree.values, [](const Accessor& value) { return value.name == "method" || value.name == "clusters"; });
        for (auto& sub : tree.trees) {
            if (sub.name == "measures") {
                keep_read(sub.trees, browse->measures, {});
            }
        }
        explain(tree);
        annotate(tree, space_notes());
        auto axes = axis_fields();
        axes.insert(axes.begin(),
            field("depth", &State::depth,
                "3D window only. On, grains are placed in depth and cards stand beside the grain hovered. Off, the window lies flat. Changes no sound."));
        tree.values.insert(tree.values.begin(), std::make_move_iterator(axes.begin()), std::make_move_iterator(axes.end()));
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

    /** The buttons of the cut pane, or of the arrangement's. */
    [[nodiscard]] std::vector<Common::ConfigAction> actions(bool cutting)
    {
        const auto act = [weak = self](void (*run)(State&)) {
            return [weak, run] {
                if (const auto held = weak.lock()) {
                    run(*held);
                }
            };
        };
        if (cutting) {
            return {
                { .name = "cut", .run = act([](State& state) { state.cut(); }) },
                { .name = "follow", .run = act([](State& state) { state.follow(!state.following); }), .on = following },
            };
        }
        return {
            { .name = "hear", .run = act([](State& state) { state.hear(!state.hearing); }), .on = hearing },
            { .name = "render", .run = act([](State& state) { state.render(); }) },
        };
    }

    void retool()
    {
        if (cut_pane) {
            cut_pane->set_actions(actions(true));
        }
        if (scatter_pane) {
            scatter_pane->set_actions(actions(false));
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
        const double volume = level / std::sqrt(static_cast<double>(pool.size()));
        const auto envelope = grain_envelope();
        for (const auto& pipeline : pool) {
            static_cast<void>(pipeline->processor()->start(regions[index], 0, volume, envelope));
        }
    }

    // ---- hearing ----

    /** Seconds a reading of @p frames lasts at the source's speed. */
    [[nodiscard]] double heard_seconds(uint64_t frames) const
    {
        return static_cast<double>(frames) / std::max(source->rate, 1.0) / std::max(std::abs(speed), 1.0e-3);
    }

    /** A Hann window over a grain as long as a cut makes, at the source's speed. */
    [[nodiscard]] std::shared_ptr<const Kinesis::TimeMap> grain_envelope() const
    {
        return std::make_shared<const Kinesis::TimeMap>(hann_over(heard_seconds(frames_of(grain))));
    }

    /** Give every voice the source's speed. Voices take it at their next block. */
    void speed_voices()
    {
        if (voices_speed == speed) {
            return;
        }
        voices_speed = speed;
        for (const auto& pipeline : pool) {
            const auto processor = pipeline->processor();
            for (size_t slot = 0; slot < processor->slot_count(); ++slot) {
                processor->slice(slot).speed = speed;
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
                const double level = drawn->weight[r] * drawn->levels[r][o];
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
        const auto reading = [rows, live = level_live](size_t i) {
            const auto& [region, levels, envelope] = (*rows)[i];
            const double volume = *live;
            return std::tuple { std::cref(region),
                std::views::transform(std::span<const double>(levels), [volume](double level) { return level * volume; }), envelope };
        };
        auto steps = std::views::iota(size_t { 0 }, rows->size()) | std::views::transform(reading);
        running = loop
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
        auto around = [place = place, draw, reach, size, length, channels, live = level_live, envelope = grain_envelope(),
                          levels = std::vector<double>(pool.size(), 1.0 / std::sqrt(static_cast<double>(pool.size())))](uint64_t) {
            const double at = *place + (reach > 0.0 ? (*draw)(-reach, reach) : 0.0) - static_cast<double>(size) * 0.5;
            const auto first = static_cast<uint64_t>(std::clamp(at, 0.0, static_cast<double>(length - size)));
            const double volume = *live;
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
            [weak = self, name = source->name + " " + std::string(Reflect::short_type_name<ScatterTransformer>('<'))](std::shared_ptr<Kakshya::DynamicSoundStream> made) {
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
                level *= table->weight[r];
            }
            const bool lit = std::ranges::contains(sounding, region.start_coordinates[0]);
            const glm::vec3 tint = table->grain[r] < colours.size()
                ? colours[table->grain[r]]
                : Common::tint_of(*source, region.start_coordinates[0], region.end_coordinates[0] + 1);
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
        if (settings.measures.size() > k_axes) {
            settings.measures.resize(k_axes);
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

    /** Where each axis puts each grain of the list by what places it, before any hand placement: a measure's rank, or the grain's place in the source. */
    void place_bases(size_t count)
    {
        const double length = static_cast<double>(std::max<uint64_t>(source->length, 1));
        for (size_t axis = 0; axis < k_axes; ++axis) {
            bases[axis].assign(count, 0.0F);
            if (axis == 2 && browse->measures.size() < 3) {
                for (size_t i = 0; i < count && i < measured_regions.size(); ++i) {
                    const auto& region = measured_regions[i];
                    bases[axis][i] = region.start_coordinates.empty() ? 0.0F
                                                                       : static_cast<float>(static_cast<double>(region.start_coordinates[0]) / length) * 2.0F - 1.0F;
                }
                continue;
            }
            const auto rank = spread_of(measured, static_cast<Eigen::Index>(axis));
            for (size_t i = 0; i < count; ++i) {
                bases[axis][i] = rank[i] * 2.0F - 1.0F;
            }
        }
    }

    void place_points()
    {
        spots_deep = depth;
        spots_for = spot_key();
        spots->clear();
        spot_tints.clear();
        hovered.reset();
        carded.clear();
        std::get<2>(points_drawn) = SIZE_MAX;
        if (measured.rows() == 0) {
            return;
        }
        const auto count = static_cast<size_t>(measured.rows());
        const auto list = grains();
        const bool aligned = list && list->size() == count;
        place_bases(count);
        const auto rows = aligned ? rows_of(count) : std::vector<std::optional<size_t>>(count);
        const double seconds = grain;

        const auto along = [&](size_t g, ScatterQuantity quantity) {
            const auto value = aligned ? shown_value(*list, g, rows[g], quantity) : std::nullopt;
            return value ? place_of(*value, reach_of(quantity, seconds)) : -1.0F;
        };

        spots->reserve(count);
        spot_tints.reserve(count);
        for (size_t g = 0; g < count; ++g) {
            glm::vec3 at(0.0F);
            const auto hand = aligned ? hand_of((*list)[g]) : k_unhanded;
            for (size_t axis = 0; axis < (depth ? k_axes : size_t { 2 }); ++axis) {
                if (const auto quantity = bound(axis)) {
                    at[static_cast<int>(axis)] = along(g, *quantity);
                } else if (!std::isnan(hand[3 + axis])) {
                    at[static_cast<int>(axis)] = std::clamp(hand[3 + axis], -1.0F, 1.0F);
                } else {
                    at[static_cast<int>(axis)] = std::clamp(bases[axis][g] + hand[axis], -1.0F, 1.0F);
                }
            }
            if (as_stage) {
                const double turns = aligned ? shown_value(*list, g, rows[g], ScatterQuantity::SPREAD).value_or(0.0) : 0.0;
                const double weight = aligned ? shown_value(*list, g, rows[g], ScatterQuantity::WEIGHED).value_or(1.0) : 1.0;
                const auto radius = static_cast<float>(std::clamp(weight / k_weight_reach, 0.0, 1.0));
                const auto angle = static_cast<float>(turns * 2.0 * std::numbers::pi);
                at.x = radius * std::cos(angle);
                at.y = radius * std::sin(angle);
            }
            spots->push_back(at);
            const auto& region = measured_regions[std::min(g, measured_regions.size() - 1)];
            spot_tints.push_back(g < colours.size()                ? colours[g]
                    : region.start_coordinates.empty() ? glm::vec3(0.55F, 0.75F, 0.9F)
                                                       : Common::tint_of(*source, region.start_coordinates[0], region.end_coordinates[0] + 1));
        }
    }

    /**
     * Put a grain where @p to is in the space, as a drag does. Where an axis is bound to a quantity the value it stands for
     * is written to the grain as its own. Where a measure places it, the grain is moved from the measure's place by hand,
     * or with @p hand handed over to the hand, which keeps the place it was given whatever the measure says.
     */
    bool move(size_t number, glm::vec3 to, bool hand)
    {
        const auto list = grains();
        if (!list || number >= list->size() || number >= bases[0].size()) {
            return false;
        }
        to = glm::clamp(to, glm::vec3(-1.0F), glm::vec3(1.0F));
        if (!depth) {
            to.z = 0.0F;
        }
        auto& segment = (*list)[number];
        auto held = hand_of(segment);
        const size_t axes = depth ? k_axes : size_t { 2 };
        const double seconds = grain;
        if (as_stage) {
            const double radius = std::min(glm::length(glm::vec2(to)), 1.0F);
            const double turns = std::atan2(static_cast<double>(to.y), static_cast<double>(to.x)) / (2.0 * std::numbers::pi);
            segment.set(own_value(ScatterQuantity::WEIGHED), radius * k_weight_reach);
            segment.set(own_value(ScatterQuantity::SPREAD), turns - std::floor(turns));
            if (depth) {
                segment.set(own_value(ScatterQuantity::SPACED), value_of(to.z, reach_of(ScatterQuantity::SPACED, seconds)));
            }
        } else {
            for (size_t axis = 0; axis < axes; ++axis) {
                const float place = to[static_cast<int>(axis)];
                if (const auto quantity = bound(axis)) {
                    segment.set(own_value(*quantity), value_of(place, reach_of(*quantity, seconds)));
                } else if (hand || !std::isnan(held[3 + axis])) {
                    held[3 + axis] = place;
                } else {
                    held[axis] = place - bases[axis][number];
                }
            }
        }
        segment.set(hand_key(), held);
        place_points();
        return true;
    }

    /** Make grain @p from connect to grain @p to, as the stretch it covers; already connected, nothing changes. */
    bool connect(size_t from, size_t to)
    {
        const auto list = grains();
        if (!list || from >= list->size() || to >= list->size()) {
            return false;
        }
        const auto covered_to = (*list)[to].covered();
        if (covered_to.start_coordinates.empty() || covered_to.end_coordinates.empty()) {
            return false;
        }
        const std::pair<uint64_t, uint64_t> stretch { covered_to.start_coordinates[0], covered_to.end_coordinates[0] };
        auto& segment = (*list)[from];
        const auto* held = segment.get(connected_to());
        auto kept = held ? *held : std::vector<std::pair<uint64_t, uint64_t>> {};
        if (std::ranges::find(kept, stretch) == kept.end()) {
            kept.push_back(stretch);
            segment.set(connected_to(), std::move(kept));
        }
        return true;
    }

    /** Connect each of the grains to the @p count grains nearest it by the measures of the space, standardised. */
    void connect_nearest(const std::vector<size_t>& numbers, size_t count)
    {
        const auto list = grains();
        if (!list || measured.rows() < 2 || measured.cols() == 0 || static_cast<size_t>(measured.rows()) != list->size()) {
            return;
        }
        Eigen::MatrixXd points(measured.cols(), measured.rows());
        for (Eigen::Index m = 0; m < measured.cols(); ++m) {
            double sum = 0.0;
            double squares = 0.0;
            size_t finite = 0;
            for (Eigen::Index g = 0; g < measured.rows(); ++g) {
                const double v = measured(g, m);
                if (std::isfinite(v)) {
                    sum += v;
                    squares += v * v;
                    ++finite;
                }
            }
            const double mean = finite > 0 ? sum / static_cast<double>(finite) : 0.0;
            const double spread = finite > 0 ? std::sqrt(std::max(squares / static_cast<double>(finite) - mean * mean, 0.0)) : 0.0;
            for (Eigen::Index g = 0; g < measured.rows(); ++g) {
                const double v = measured(g, m);
                points(m, g) = std::isfinite(v) && spread > 0.0 ? (v - mean) / spread : 0.0;
            }
        }
        std::vector<size_t> sorted = numbers;
        std::ranges::sort(sorted);
        for (const auto& [from, to] : Kinesis::k_nearest_neighbors(points, count)) {
            if (std::ranges::binary_search(sorted, from)) {
                connect(from, to);
            }
        }
    }

    /** Take away every connection of the grains. */
    void disconnect(const std::vector<size_t>& numbers)
    {
        const auto list = grains();
        if (!list) {
            return;
        }
        for (const size_t number : numbers) {
            if (number < list->size()) {
                (*list)[number].set(connected_to(), std::vector<std::pair<uint64_t, uint64_t>> {});
            }
        }
    }

    /** Let go of what was done by hand to grains: their places in the space, and the values they own for the quantities the axes are bound to. */
    void release(const std::vector<size_t>& numbers)
    {
        const auto list = grains();
        if (!list) {
            return;
        }
        for (const size_t number : numbers) {
            if (number >= list->size()) {
                continue;
            }
            auto& segment = (*list)[number];
            segment.set(hand_key(), k_unhanded);
            for (size_t axis = 0; axis < k_axes; ++axis) {
                if (const auto quantity = bound(axis)) {
                    segment.set(own_value(*quantity), std::numeric_limits<double>::quiet_NaN());
                }
            }
        }
        place_points();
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
        return Kinesis::view_from_frustum(eye.first, eye.second, aspect);
    }

    /** How far the eye is from what it turns about. */
    [[nodiscard]] float reach() const
    {
        return glm::distance(glm::vec3(eye.first[3]), pivot);
    }

    void turn()
    {
        if (space_surface) {
            space_surface->set_view(view());
        }
    }

    [[nodiscard]] std::optional<std::pair<size_t, float>> spot_under(glm::vec2 screen) const
    {
        const float tolerance = depth ? k_space_reach * reach() : k_flat_tolerance;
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
        const auto& picked = chosen();
        const std::tuple<std::optional<size_t>, std::optional<size_t>, size_t> now { hovered, taken_index(), spots->size() };
        if (now == points_drawn && picked == points_picked) {
            return;
        }
        points_drawn = now;
        points_picked = picked;
        std::vector<Kakshya::PointVertex> vertices;
        vertices.reserve(spots->size());
        for (size_t i = 0; i < spots->size(); ++i) {
            const bool lit = hovered == i || taken_index() == i;
            const bool shown = std::ranges::contains(carded, i);
            const bool chosen_here = std::ranges::binary_search(picked, i);
            const glm::vec3 color = chosen_here ? glm::vec3(1.0F) : lit || shown ? glm::min(spot_tints[i] * 1.3F, glm::vec3(1.0F)) : spot_tints[i] * 0.85F;
            vertices.push_back(Kakshya::PointVertex {
                .position = (*spots)[i], .color = glm::vec4(color, chosen_here || lit || shown ? 1.0F : 0.8F),
                .size = lit ? k_point_pixels * 2.5F : chosen_here ? k_point_pixels * 2.0F : shown ? k_point_pixels * 1.7F : k_point_pixels });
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
        const auto vt = view();
        bool in_front = false;
        const glm::vec2 centre = ndc_of(vt.projection * vt.view, (*spots)[*card_centre], in_front);
        const float stack = in_front && centre.y > 0.1F ? -1.0F : 1.0F;
        return Kinesis::facing_placement((*spots)[*card_centre], vt)
            * glm::scale(glm::mat4(1.0F), glm::vec3(k_space_text, k_space_text, 1.0F))
            * glm::translate(glm::mat4(1.0F), glm::vec3(k_card_side, stack * k_card_step * static_cast<float>(slot), 0.0F));
    }

    void draw_leaders()
    {
        if (!leaders || !space_surface) {
            return;
        }
        const std::tuple<glm::mat4, glm::uvec2, std::vector<size_t>> now { eye.first, space_surface->extent(), carded };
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

    /**
     * Make a list of the grains reached by walking along connections from grain @p from, @p count at most, named "walk"
     * in place of one of that name, and use it. Each walk draws its own turns.
     */
    std::shared_ptr<GrainList> walk(size_t from, size_t count)
    {
        const auto list = grains();
        if (!list || from >= list->size() || !source->stream) {
            return nullptr;
        }
        GrainList rotated;
        rotated.reserve(list->size());
        rotated.insert(rotated.end(), list->begin() + static_cast<std::ptrdiff_t>(from), list->end());
        rotated.insert(rotated.end(), list->begin(), list->begin() + static_cast<std::ptrdiff_t>(from));
        GrainSorterConfig order;
        order.method = GrainOrder::LINKED;
        order.count = static_cast<uint32_t>(std::max<size_t>(count, 1));
        order.seed = walks++;
        try {
            const std::shared_ptr<Kakshya::SignalSourceContainer> sound = source->stream;
            auto found = SegmentGrains(Datum<GrainList> { std::move(rotated), sound }).order(order).found();
            auto made = std::make_shared<GrainList>(std::move(found.data));
            const auto held = std::ranges::find(source->grains, std::string("walk"), &GrainLists::value_type::first);
            if (held == source->grains.end()) {
                source->grains.emplace_back("walk", made);
            } else {
                held->second = made;
            }
            use(made);
            stage->select({});
            return made;
        } catch (const std::exception& e) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime, "GrainView: the walk failed: {}", e.what());
            return nullptr;
        }
    }

    /** What a press on an axis button binds it to next: each quantity in turn, then the measure again. */
    void cycle(size_t axis)
    {
        if (as_stage) {
            as_stage = false;
            return;
        }
        const auto now = bound(axis);
        if (!now) {
            bind(axis, k_quantities.front());
            return;
        }
        const auto at = std::ranges::find(k_quantities, *now);
        const auto next = at + 1;
        bind(axis, next == k_quantities.end() ? std::nullopt : std::optional<ScatterQuantity>(*next));
    }

    /** The buttons of the space pane: what each axis is placed by, a press binding it to the next, and the sound field. */
    [[nodiscard]] std::vector<Common::ConfigAction> space_actions()
    {
        const auto weak = self;
        std::vector<Common::ConfigAction> out;
        if (!as_stage) {
            static constexpr std::array<std::string_view, k_axes> words { "across", "up", "depth" };
            const auto named = axis_names();
            for (size_t axis = 0; axis < (depth ? k_axes : size_t { 2 }); ++axis) {
                out.push_back({ .name = std::format("{}: {}", words[axis], named[axis]), .run = [weak, axis] {
                                   if (const auto held = weak.lock()) {
                                       held->cycle(axis);
                                   }
                               } });
            }
        }
        out.push_back({ .name = "as stage", .run = [weak] {
                           if (const auto held = weak.lock()) {
                               held->as_stage = !held->as_stage;
                           }
                       },
            .on = as_stage });
        return out;
    }

    /** What the buttons of the space pane say, so they are made again when it changes. */
    [[nodiscard]] std::string space_buttons_key() const
    {
        const auto named = axis_names();
        return std::format("{}|{}|{}|{}|{}", named[0], named[1], named[2], as_stage, depth);
    }

    [[nodiscard]] static glm::vec2 ndc_of(const glm::mat4& through, const glm::vec3& world, bool& in_front)
    {
        const glm::vec4 clip = through * glm::vec4(world, 1.0F);
        in_front = clip.w > 0.0F;
        return in_front ? glm::vec2(clip.x, clip.y) / clip.w : glm::vec2(0.0F);
    }

    [[nodiscard]] float handle_scale() const
    {
        if (!handle_grain || *handle_grain >= spots->size()) {
            return k_handle_flat;
        }
        return depth ? k_handle_size * glm::distance(glm::vec3(eye.first[3]), (*spots)[*handle_grain]) : k_handle_flat;
    }

    [[nodiscard]] std::optional<glm::mat4> handle_placement() const
    {
        if (!handle_grain || *handle_grain >= spots->size()) {
            return std::nullopt;
        }
        return Kinesis::facing_placement((*spots)[*handle_grain], view()) * glm::scale(glm::mat4(1.0F), glm::vec3(handle_scale()));
    }

    /** Where the point under the ring and the port beside it stand across the window, nothing before the ring is up. */
    [[nodiscard]] std::optional<std::pair<glm::vec2, glm::vec2>> handle_ndc() const
    {
        const auto placed = handle_placement();
        if (!placed) {
            return std::nullopt;
        }
        const auto vt = view();
        const glm::mat4 through = vt.projection * vt.view;
        bool front_point = false;
        bool front_port = false;
        const glm::vec2 point = ndc_of(through, glm::vec3(*placed * glm::vec4(0.0F, 0.0F, 0.0F, 1.0F)), front_point);
        const glm::vec2 port = ndc_of(through, glm::vec3(*placed * glm::vec4(-k_port_reach, 0.0F, 0.0F, 1.0F)), front_port);
        if (!front_point || !front_port) {
            return std::nullopt;
        }
        return std::pair { point, port };
    }

    [[nodiscard]] bool near_port(glm::vec2 at) const
    {
        const auto ends = handle_ndc();
        return ends && glm::distance(at, ends->second) < k_port_hit;
    }

    /** Whether the pointer is on the ring, the port or between them, where the ring stays up. */
    [[nodiscard]] bool near_handle(glm::vec2 at) const
    {
        const auto ends = handle_ndc();
        if (!ends) {
            return false;
        }
        const glm::vec2 along = ends->second - ends->first;
        const float length = glm::dot(along, along);
        const float t = length > 0.0F ? std::clamp(glm::dot(at - ends->first, along) / length, 0.0F, 1.0F) : 0.0F;
        return glm::distance(at, ends->first + along * t) < k_port_hit;
    }

    /** Stand the ring round the grain being moved, connected from or pointed at, or take it down. */
    void draw_handle()
    {
        if (!handle || !space_surface) {
            return;
        }
        const std::optional<size_t> want = linking ? linking : dragging ? dragging : hovered;
        const std::optional<size_t> shown = want && *want < spots->size() ? want : std::nullopt;
        if (shown == handle_grain) {
            return;
        }
        handle_grain = shown;
        space_surface->layer().set_visible(handle->element.id, shown.has_value());
        if (port) {
            space_surface->layer().set_visible(port->element.id, shown.has_value());
        }
        if (shown) {
            const glm::vec3 tint = *shown < spot_tints.size() ? spot_tints[*shown] : glm::vec3(0.8F);
            handle->state->write({ tint.r, tint.g, tint.b });
            handle->sync(&space_surface->layer());
        }
    }

    /** A line along each connection, dim at the grain it leaves and bright at the grain it reaches, and one from the grain being connected to the pointer. */
    void draw_links()
    {
        if (!links || !space_surface) {
            return;
        }
        const auto list = grains();
        const std::string key = std::format("{};{:x};{};{};{};{}", spots_for, list ? own_values_of(*list) : size_t { 0 }, linking.value_or(SIZE_MAX),
            link_to ? std::format("{:.3f},{:.3f},{:.3f}", link_to->x, link_to->y, link_to->z) : std::string(),
            marquee_from ? std::format("{:.3f},{:.3f}", marquee_from->x, marquee_from->y) : std::string(),
            marquee_to ? std::format("{:.3f},{:.3f}", marquee_to->x, marquee_to->y) : std::string());
        if (key == links_for) {
            return;
        }
        links_for = key;
        std::vector<Kakshya::LineVertex> lines;
        if (list && list->size() == spots->size()) {
            const auto regions = covered();
            const auto connections = grain_connections(regions);
            const auto selected = chosen();
            const glm::vec4 dim = glm::mix(glm::vec4(Common::palette().faded), glm::vec4(Common::palette().text), 0.4F);
            const glm::vec4 bright = Common::palette().text;
            for (size_t from = 0; from < connections.size(); ++from) {
                const bool lit = std::ranges::binary_search(selected, from);
                for (const size_t to : connections[from]) {
                    lines.push_back(Kakshya::LineVertex { .position = (*spots)[from], .color = lit ? bright : dim, .thickness = lit ? 3.0F : 2.0F });
                    lines.push_back(Kakshya::LineVertex { .position = (*spots)[to], .color = bright, .thickness = lit ? 3.0F : 2.0F });
                }
            }
            if (linking && link_to && *linking < spots->size()) {
                lines.push_back(Kakshya::LineVertex { .position = (*spots)[*linking], .color = dim, .thickness = 2.0F });
                lines.push_back(Kakshya::LineVertex { .position = *link_to, .color = bright, .thickness = 2.0F });
            }
        }
        if (marquee_from && marquee_to) {
            const auto vt = view();
            const auto facing = -Kinesis::ray_through(glm::vec2(0.0F), vt).direction;
            const auto corner = [&](glm::vec2 across) {
                const auto ray = Kinesis::ray_through(across, vt);
                const auto at = Kinesis::ray_plane_parameter(ray, pivot, facing);
                return ray.origin + ray.direction * at.value_or(1.0F);
            };
            const glm::vec2 low = glm::min(*marquee_from, *marquee_to);
            const glm::vec2 high = glm::max(*marquee_from, *marquee_to);
            const std::array<glm::vec3, 4> edge { corner({ low.x, low.y }), corner({ high.x, low.y }), corner({ high.x, high.y }), corner({ low.x, high.y }) };
            for (size_t k = 0; k < edge.size(); ++k) {
                lines.push_back(Kakshya::LineVertex { .position = edge[k], .color = Common::palette().text, .thickness = 2.0F });
                lines.push_back(Kakshya::LineVertex { .position = edge[(k + 1) % edge.size()], .color = Common::palette().text, .thickness = 2.0F });
            }
        }
        links->state->write(std::move(lines));
        links->sync(&space_surface->layer());
    }

    /** How many outputs the scatter makes: its setting, or the channels of the source. */
    [[nodiscard]] size_t outputs_made() const
    {
        if (scatter->outputs > 0) {
            return scatter->outputs;
        }
        return source->stream ? std::max<size_t>(source->stream->get_num_channels(), 1) : size_t { 1 };
    }

    /** While the space is the sound field: the rings of the weights 1 and 2 and a spoke at the place of each output. */
    void draw_field()
    {
        if (!field_marks || !space_surface) {
            return;
        }
        const size_t outputs = outputs_made();
        const std::string key = std::format("{};{}", as_stage, outputs);
        if (key == field_marks_for) {
            return;
        }
        field_marks_for = key;
        field_marks->state->write(as_stage ? std::vector<float> { static_cast<float>(outputs) } : std::vector<float> {});
        field_marks->sync(&space_surface->layer());
    }

    void hover(glm::vec2 at)
    {
        if (dragging || linking) {
            return;
        }
        const auto found = spot_under(at);
        if (!found && hovered && handle_grain == hovered && near_handle(at)) {
            return;
        }
        const std::optional<size_t> index = found ? std::optional(found->first) : std::nullopt;
        if (index == hovered) {
            return;
        }
        hovered = index;
        if (index) {
            sound_grain(*index);
        }
    }

    /** Take grain @p index of the list in use: the grain taken, where grains are followed, and its sound. */
    void choose_grain(size_t index)
    {
        const auto list = grains();
        if (!list || index >= list->size()) {
            return;
        }
        source->grain_taken.emplace(list, index);
        const auto span = (*list)[index].covered();
        *place = static_cast<double>(span.start_coordinates[0]);
        placed = true;
        if (stage->selection() != std::vector<size_t> { index }) {
            stage->select({ index });
        }
        stage->draw();
        sound_grain(index);
    }

    void take(glm::vec2 at)
    {
        if (const auto found = spot_under(at)) {
            if (has_flag(space_surface->ctx().modifiers(), IO::Modifiers::Shift)) {
                auto next = chosen();
                const auto here = std::ranges::find(next, found->first);
                if (here == next.end()) {
                    next.push_back(found->first);
                } else {
                    next.erase(here);
                }
                stage->select(next);
            } else {
                choose_grain(found->first);
            }
        } else if (!near_handle(at) && !has_flag(space_surface->ctx().modifiers(), IO::Modifiers::Shift)) {
            stage->select({});
        }
    }

    /** The grains whose points lie inside the rectangle across the window, in place of those selected, or added to them. */
    void select_within(glm::vec2 a, glm::vec2 b, bool more)
    {
        const glm::vec2 low = glm::min(a, b);
        const glm::vec2 high = glm::max(a, b);
        const auto vt = view();
        const glm::mat4 through = vt.projection * vt.view;
        std::vector<size_t> numbers = more ? chosen() : std::vector<size_t> {};
        for (size_t i = 0; i < spots->size(); ++i) {
            bool in_front = false;
            const glm::vec2 at = ndc_of(through, (*spots)[i], in_front);
            if (in_front && at.x >= low.x && at.x <= high.x && at.y >= low.y && at.y <= high.y) {
                numbers.push_back(i);
            }
        }
        stage->select(numbers);
    }

    /** A line of text standing at @p at in the space, turned to face the eye. */
    void name_in_space(const View::Metrics& metrics, glm::vec3 at, const std::string& text, glm::vec4 color, float scale = k_space_text)
    {
        auto& surface = *space_surface;
        const float width = metrics.width_of(text) + metrics.pad.x * 2.0F;
        const auto made = View::label(surface, metrics, space_ids,
            { .min = { -width * 0.5F, 0.0F }, .max = { width * 0.5F, metrics.row } }, text, color);
        surface.place(made.id, [weak = self, at, scale]() {
            const auto held = weak.lock();
            return held ? Kinesis::facing_placement(at, held->view()) * glm::scale(glm::mat4(1.0F), glm::vec3(scale, scale, 1.0F))
                        : glm::mat4(1.0F);
        });
    }

    /** What each axis of the space is placed by, in words: across, up, then in depth. */
    [[nodiscard]] std::array<std::string, k_axes> axis_names() const
    {
        if (as_stage) {
            return { "place round the outputs", "weight, out from the middle", "spacing" };
        }
        std::array<std::string, k_axes> out;
        for (size_t axis = 0; axis < k_axes; ++axis) {
            if (const auto quantity = bound(axis)) {
                out[axis] = std::format("own {}", Reflect::enum_to_string(*quantity));
            } else if (axis < browse->measures.size()) {
                out[axis] = measure_name(browse->measures[axis]);
            } else {
                out[axis] = axis == 2 ? "later in the sound" : "order";
            }
        }
        return out;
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
        links.reset();
        handle.reset();
        handle_grain.reset();
        port.reset();
        field_marks.reset();
        field_marks_for.clear();
        cards.clear();
        card_grains.clear();
        carded.clear();
        turn();

        const auto metrics = View::Metrics::of(surface);
        const auto named = axis_names();
        const std::string& across = named[0];
        const std::string& up = named[1];
        space_names = std::format("{}|{}|{}|{}", across, up, named[2], depth);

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

        handle = Forma::create_element<std::vector<float>>(surface,
            [](const std::vector<float>& value, std::vector<uint8_t>& out, Forma::Element& element) {
                std::vector<Kakshya::LineVertex> lines;
                element.bounds_hint = Kinesis::AABB2D { .min = { -3.0F, -1.0F }, .max = { 1.0F, 1.0F } };
                if (value.size() >= 3) {
                    const glm::vec4 tone(glm::mix(glm::vec3(value[0], value[1], value[2]), glm::vec3(1.0F), 0.9F), 1.0F);
                    const auto circle = [&lines, &tone](glm::vec2 middle, float radius, size_t sides, float thickness) {
                        for (size_t k = 0; k < sides; ++k) {
                            const float a = 6.2831853F * static_cast<float>(k) / static_cast<float>(sides);
                            const float b = 6.2831853F * static_cast<float>(k + 1) / static_cast<float>(sides);
                            lines.push_back(Kakshya::LineVertex { .position = glm::vec3(middle + radius * glm::vec2(std::cos(a), std::sin(a)), 0.0F), .color = tone, .thickness = thickness });
                            lines.push_back(Kakshya::LineVertex { .position = glm::vec3(middle + radius * glm::vec2(std::cos(b), std::sin(b)), 0.0F), .color = tone, .thickness = thickness });
                        }
                    };
                    circle({ 0.0F, 0.0F }, 1.0F, 28, 2.5F);
                    lines.push_back(Kakshya::LineVertex { .position = glm::vec3(-1.0F, 0.0F, 0.0F), .color = tone, .thickness = 2.5F });
                    lines.push_back(Kakshya::LineVertex { .position = glm::vec3(-(k_port_reach - 0.5F), 0.0F, 0.0F), .color = tone, .thickness = 2.5F });
                    circle({ -k_port_reach, 0.0F }, 0.5F, 16, 3.5F);
                }
                Forma::Geometry::write_verts(out, lines);
            },
            std::vector<float> {}, Topology::LINE_LIST);
        surface.layer().set_interactive(handle->element.id, false);
        space_ids.push_back(handle->element.id);
        surface.layer().set_visible(handle->element.id, false);
        surface.place(handle->element.id, [weak = self]() {
            const auto held = weak.lock();
            const auto placed = held ? held->handle_placement() : std::nullopt;
            return placed.value_or(glm::mat4(1.0F));
        });

        port = Forma::create_element<std::vector<Kakshya::PointVertex>>(surface,
            [](const std::vector<Kakshya::PointVertex>& vertices, std::vector<uint8_t>& out, Forma::Element&) {
                Forma::Geometry::write_verts(out, vertices);
            },
            std::vector<Kakshya::PointVertex> {}, Topology::POINT_LIST);
        surface.layer().set_interactive(port->element.id, false);
        space_ids.push_back(port->element.id);
        surface.layer().set_visible(port->element.id, false);
        surface.place(port->element.id, [weak = self]() {
            const auto held = weak.lock();
            const auto placed = held ? held->handle_placement() : std::nullopt;
            return placed.value_or(glm::mat4(1.0F));
        });
        port->state->write({ Kakshya::PointVertex { .position = glm::vec3(-k_port_reach, 0.0F, 0.0F), .color = glm::vec4(1.0F), .size = 15.0F } });
        port->sync(&surface.layer());

        field_marks = Forma::create_element<std::vector<float>>(surface,
            [](const std::vector<float>& value, std::vector<uint8_t>& out, Forma::Element&) {
                std::vector<Kakshya::LineVertex> lines;
                if (!value.empty()) {
                    const auto outputs = static_cast<size_t>(std::max(value[0], 1.0F));
                    const glm::vec4 tone = glm::mix(glm::vec4(Common::palette().faded), glm::vec4(Common::palette().text), 0.5F);
                    for (const float radius : { 0.5F, 1.0F }) {
                        for (size_t k = 0; k < 64; ++k) {
                            const float a = 6.2831853F * static_cast<float>(k) / 64.0F;
                            const float b = 6.2831853F * static_cast<float>(k + 1) / 64.0F;
                            lines.push_back(Kakshya::LineVertex { .position = glm::vec3(radius * std::cos(a), radius * std::sin(a), 0.0F), .color = tone, .thickness = 1.5F });
                            lines.push_back(Kakshya::LineVertex { .position = glm::vec3(radius * std::cos(b), radius * std::sin(b), 0.0F), .color = tone, .thickness = 1.5F });
                        }
                    }
                    for (size_t o = 0; o < outputs; ++o) {
                        const float a = 6.2831853F * static_cast<float>(o) / static_cast<float>(outputs);
                        lines.push_back(Kakshya::LineVertex { .position = glm::vec3(0.0F), .color = tone, .thickness = 2.0F });
                        lines.push_back(Kakshya::LineVertex { .position = glm::vec3(1.08F * std::cos(a), 1.08F * std::sin(a), 0.0F), .color = Common::palette().text, .thickness = 3.0F });
                    }
                }
                Forma::Geometry::write_verts(out, lines);
            },
            std::vector<float> {}, Topology::LINE_LIST);
        surface.layer().set_interactive(field_marks->element.id, false);
        space_ids.push_back(field_marks->element.id);

        links = Forma::create_element<std::vector<Kakshya::LineVertex>>(surface,
            [](const std::vector<Kakshya::LineVertex>& lines, std::vector<uint8_t>& out, Forma::Element&) {
                Forma::Geometry::write_verts(out, lines);
            },
            std::vector<Kakshya::LineVertex> {}, Topology::LINE_LIST);
        space_ids.push_back(links->element.id);
        links_for.clear();

        if (depth) {
            name_in_space(metrics, { 1.05F, -1.0F, -1.0F }, across + " >", Common::palette().text);
            name_in_space(metrics, { -1.0F, 1.08F, -1.0F }, "^ " + up, Common::palette().text);
            name_in_space(metrics, { -1.0F, -1.0F, 1.12F }, named[2] + " >", Common::palette().text);
        } else {
            constexpr float k_flat_text = 1.0F;
            name_in_space(metrics, { 0.0F, -1.1F, 0.0F }, across + " >", Common::palette().text, k_flat_text);
            name_in_space(metrics, { -0.8F, 1.13F, 0.0F }, "^ " + up, Common::palette().text, k_flat_text);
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
        ctx.on_drag_begin(id, IO::MouseButtons::Left, [weak = self](uint32_t, glm::vec2 at) {
            if (const auto held = weak.lock()) {
                const auto found = held->spot_under(at);
                const std::optional<size_t> grain = found ? std::optional<size_t>(found->first) : std::nullopt;
                const bool connecting = held->space_surface && has_flag(held->space_surface->ctx().modifiers(), IO::Modifiers::Ctrl);
                const std::optional<size_t> from_port = held->handle_grain && held->near_port(at) ? held->handle_grain : std::nullopt;
                held->linking = from_port ? from_port : connecting ? grain : std::nullopt;
                held->dragging = held->linking ? std::nullopt : grain;
                held->link_to.reset();
                held->marquee_from = !held->linking && !held->dragging ? std::optional<glm::vec2>(at) : std::nullopt;
                held->marquee_to = held->marquee_from;
            }
        });
        ctx.on_drag(id, IO::MouseButtons::Left, [weak = self](uint32_t, glm::vec2 at) {
            const auto held = weak.lock();
            if (held && held->marquee_from) {
                held->marquee_to = at;
                return;
            }
            const auto from = held ? (held->dragging ? held->dragging : held->linking) : std::nullopt;
            if (!held || !from || !held->space_surface || *from >= held->spots->size()) {
                return;
            }
            const auto view = held->view();
            const auto ray = Kinesis::ray_through(at, view);
            const auto facing = -Kinesis::ray_through(glm::vec2(0.0F), view).direction;
            const auto along = Kinesis::ray_plane_parameter(ray, (*held->spots)[*from], facing);
            if (!along) {
                return;
            }
            const glm::vec3 where = ray.origin + ray.direction * *along;
            if (held->linking) {
                held->link_to = where;
                return;
            }
            held->move(*from, where, has_flag(held->space_surface->ctx().modifiers(), IO::Modifiers::Shift));
        });
        ctx.on_drag_end(id, IO::MouseButtons::Left, [weak = self](uint32_t, glm::vec2 at) {
            if (const auto held = weak.lock()) {
                if (held->marquee_from) {
                    if (glm::distance(*held->marquee_from, at) > 0.01F) {
                        held->select_within(*held->marquee_from, at, has_flag(held->space_surface->ctx().modifiers(), IO::Modifiers::Shift));
                    }
                    held->marquee_from.reset();
                    held->marquee_to.reset();
                }
                if (held->linking) {
                    const auto found = held->spot_under(at);
                    if (found && found->first != *held->linking) {
                        held->connect(*held->linking, found->first);
                    }
                }
                held->dragging.reset();
                held->linking.reset();
                held->link_to.reset();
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
            if (has_flag(held->space_surface->ctx().modifiers(), IO::Modifiers::Shift)) {
                const float aspect = static_cast<float>(held->space_surface->extent().x) / static_cast<float>(std::max(held->space_surface->extent().y, 1U));
                const float scale = held->reach() * std::tan(k_space_fov * 0.5F);
                const glm::vec3 before(held->eye.first[3]);
                held->eye = Kinesis::translate_viewpoint(held->eye, { -moved.x * scale * aspect, -moved.y * scale, 0.0F });
                held->pivot += glm::vec3(held->eye.first[3]) - before;
            } else {
                held->eye = Kinesis::rotate_viewpoint_about(held->eye, held->pivot, -moved.x * 2.0F, moved.y * 2.0F);
            }
            held->turn();
        });
        ctx.on_drag_end(id, IO::MouseButtons::Middle, [weak = self](uint32_t, glm::vec2) {
            if (const auto held = weak.lock()) {
                held->turning.reset();
            }
        });
        ctx.on_scroll(id, [weak = self](uint32_t, glm::vec2, double, double dy) {
            if (const auto held = weak.lock(); held && held->depth) {
                held->eye = Kinesis::scale_viewpoint_distance(
                    held->eye, held->pivot, static_cast<float>(std::pow(0.9, dy)), k_space_nearest, k_space_farthest).first;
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

    void layout(glm::uvec2 extent)
    {
        built = extent;
        stage->clear();
        cut_pane->clear();
        scatter_pane->clear();
        selection_pane->clear();
        space_pane->clear();
        const glm::vec2 margin = 12.0F / glm::vec2(extent);
        const float top = 1.0F - margin.y;
        const float bottom = -1.0F + margin.y;
        const float tall = top - bottom;
        const float right = 1.0F - margin.x;
        const float cut_share = selecting ? 0.30F : k_cut_share;
        const float scatter_share = selecting ? 0.28F : k_scatter_share;
        const float selection_share = selecting ? 0.22F : 0.0F;
        const float cut_low = top - tall * cut_share;
        const float scatter_low = cut_low - tall * scatter_share;
        const float selection_low = scatter_low - tall * selection_share;
        stage->build({ .min = { -1.0F + margin.x, bottom }, .max = { k_stage_edge, top } });
        cut_pane->build({ .min = { k_panes_left, cut_low + margin.y }, .max = { right, top } });
        scatter_pane->build({ .min = { k_panes_left, scatter_low + margin.y }, .max = { right, cut_low } });
        if (selecting) {
            selection_pane->build({ .min = { k_panes_left, selection_low + margin.y }, .max = { right, scatter_low } });
        }
        space_pane->build({ .min = { k_panes_left, bottom }, .max = { right, selection_low } });
    }

    /** The colour of each grain of the list used, made again when the list, what tint says, or what that reads changes. */
    void refresh_colours()
    {
        std::string key = std::format("{};{};{}", grains_key(), static_cast<int>(tint), source->length);
        if (tint == TintedBy::USES) {
            key += table_for;
        } else if (tint == TintedBy::FIRST_MEASURE || tint == TintedBy::SECOND_MEASURE) {
            key += measured_for;
        }
        if (key == colours_for) {
            return;
        }
        colours_for = key;
        colours_changed = true;
        colours.clear();
        const auto regions = covered();
        const auto length = static_cast<double>(std::max<uint64_t>(source->length, 1));
        std::vector<size_t> uses;
        std::vector<float> ranks;
        if (tint == TintedBy::USES && table) {
            uses.assign(regions.size(), 0);
            for (const size_t number : table->grain) {
                if (number < uses.size()) {
                    ++uses[number];
                }
            }
        }
        std::vector<float> loudness;
        if ((tint == TintedBy::PLACE || tint == TintedBy::USES) && source->stream) {
            loudness.reserve(regions.size());
            std::vector<double> samples;
            float loudest = 1.0e-9F;
            for (const auto& region : regions) {
                const uint64_t from = region.start_coordinates[0];
                const uint64_t count = std::max<uint64_t>(region.end_coordinates[0] + 1 - from, 1);
                samples.assign(count, 0.0);
                source->stream->get_channel_frames(std::span<double>(samples), 0, from);
                double squares = 0.0;
                for (const double sample : samples) {
                    squares += sample * sample;
                }
                loudness.push_back(static_cast<float>(std::sqrt(squares / static_cast<double>(count))));
                loudest = std::max(loudness.back(), loudest);
            }
            for (auto& value : loudness) {
                value = 0.3F + 0.7F * std::sqrt(value / loudest);
            }
        }
        const auto energetic = [&loudness](size_t i, glm::vec3 colour) { return i < loudness.size() ? colour * loudness[i] : colour; };
        const bool by_measure = tint == TintedBy::FIRST_MEASURE || tint == TintedBy::SECOND_MEASURE;
        if (by_measure && static_cast<size_t>(measured.rows()) == regions.size()) {
            ranks = spread_of(measured, tint == TintedBy::FIRST_MEASURE ? 0 : 1);
        }
        colours.reserve(regions.size());
        for (size_t i = 0; i < regions.size(); ++i) {
            const uint64_t from = regions[i].start_coordinates[0];
            const uint64_t to = regions[i].end_coordinates[0] + 1;
            const auto place_colour = [&] { return energetic(i, grain_ramp(static_cast<float>(static_cast<double>(from + to) * 0.5 / length))); };
            switch (tint) {
            case TintedBy::SPECTRUM:
                colours.push_back(Common::tint_of(*source, from, to));
                break;
            case TintedBy::USES:
                colours.push_back(i < uses.size() ? (uses[i] == 0 ? glm::vec3(0.16F, 0.18F, 0.28F) : energetic(i, grain_ramp(static_cast<float>(std::min<size_t>(uses[i], 4)) / 4.0F))) : place_colour());
                break;
            case TintedBy::FIRST_MEASURE:
            case TintedBy::SECOND_MEASURE:
                colours.push_back(i < ranks.size() ? grain_ramp(ranks[i]) : place_colour());
                break;
            case TintedBy::PLACE:
            default:
                colours.push_back(place_colour());
                break;
            }
        }
    }

    /** Where each grain was cut from the source, in the list's order, and its colour. */
    [[nodiscard]] std::pair<std::vector<Stretch>, std::vector<glm::vec3>> cut_spans()
    {
        const std::string key = grains_key();
        if (key != cut_for) {
            cut_cache.clear();
            for (const auto& region : covered()) {
                cut_cache.emplace_back(region.start_coordinates[0], region.end_coordinates[0] + 1);
            }
            cut_for = key;
        }
        return { cut_cache, colours };
    }

    // ---- the selection ----

    [[nodiscard]] const std::vector<size_t>& chosen() const
    {
        static const std::vector<size_t> none;
        return stage ? stage->selection() : none;
    }

    [[nodiscard]] std::optional<Kakshya::Region> chosen_first() const
    {
        const auto list = grains();
        if (!list || chosen().empty() || chosen().front() >= list->size()) {
            return std::nullopt;
        }
        return (*list)[chosen().front()].covered();
    }

    [[nodiscard]] std::string chosen_count_text() const
    {
        const auto list = grains();
        return std::format("{} of {}", chosen().size(), list ? list->size() : 0);
    }

    [[nodiscard]] std::string chosen_cut_text() const
    {
        const auto list = grains();
        if (!list || chosen().empty()) {
            return {};
        }
        const double rate = std::max(source->rate, 1.0);
        uint64_t first = UINT64_MAX;
        uint64_t last = 0;
        for (const size_t number : chosen()) {
            if (number < list->size()) {
                const auto span = (*list)[number].covered();
                first = std::min<uint64_t>(first, span.start_coordinates[0]);
                last = std::max<uint64_t>(last, span.end_coordinates[0] + 1);
            }
        }
        return chosen().size() == 1 ? std::format("{:.3f} s, {:.3f} s long", static_cast<double>(first) / rate, static_cast<double>(last - first) / rate)
                                    : std::format("{:.3f} s to {:.3f} s", static_cast<double>(first) / rate, static_cast<double>(last) / rate);
    }

    [[nodiscard]] std::string chosen_lands_text() const
    {
        if (!table || chosen().empty()) {
            return {};
        }
        const double rate = std::max(source->rate, 1.0);
        size_t times = 0;
        std::optional<size_t> first;
        for (size_t r = 0; r < table->grain.size(); ++r) {
            if (std::ranges::binary_search(chosen(), table->grain[r])) {
                ++times;
                if (!first || table->start[r] < table->start[*first]) {
                    first = r;
                }
            }
        }
        if (!first) {
            return "not used";
        }
        return std::format("{} times, from {:.3f} s", times, static_cast<double>(table->start[*first]) / rate);
    }

    [[nodiscard]] std::string chosen_levels_text() const
    {
        if (!table || chosen().empty()) {
            return {};
        }
        for (size_t r = 0; r < table->grain.size(); ++r) {
            if (table->grain[r] == chosen().front()) {
                std::string out;
                for (const double level : table->levels[r]) {
                    out += std::format("{}{:.2f}", out.empty() ? "" : " ", level * table->weight[r]);
                }
                return out;
            }
        }
        return {};
    }

    [[nodiscard]] std::string chosen_measures_text() const
    {
        if (chosen().empty() || measured.rows() == 0 || chosen().front() >= static_cast<size_t>(measured.rows())) {
            return {};
        }
        std::string out;
        for (Eigen::Index c = 0; c < measured.cols(); ++c) {
            out += std::format("{}{:.4g}", out.empty() ? "" : "  ", measured(static_cast<Eigen::Index>(chosen().front()), c));
        }
        return out;
    }

    /** A value of the selection, read as text each time and never written. */
    [[nodiscard]] Accessor readout(std::string name, std::string (State::*text)() const, std::string note) const
    {
        auto made = Accessor::make<std::string>(
            [weak = self, text]() -> std::optional<std::string> {
                const auto held = weak.lock();
                return held ? std::optional<std::string>(((*held).*text)()) : std::nullopt;
            },
            {}, std::move(name));
        made.facets.set(Common::ConfigNote { .text = std::move(note) });
        return made;
    }

    /** The pane for the grains selected on the stage. */
    [[nodiscard]] AccessorTree selection_tree() const
    {
        AccessorTree out;
        out.name = "selection";
        out.add(readout("selected", &State::chosen_count_text, "How many grains of the list used are selected."));
        out.add(readout("cut", &State::chosen_cut_text, "Where the first selected grain was cut from the source and how long it is, or the stretch all of them cover."));
        out.add(readout("laid", &State::chosen_lands_text, "How often the scatter uses the selected grains, and where the first of them lands."));
        out.add(readout("levels", &State::chosen_levels_text, "The first selected grain's level on each output, where the scatter lays it."));
        out.add(readout("measures", &State::chosen_measures_text, "The first selected grain's value of each measure of the space's settings."));
        out.add(field("connect to nearest", &State::nearest,
            "How many of the nearest grains, by the measures of the space, connect nearest connects each selected grain to."));
        return out;
    }

    [[nodiscard]] std::vector<Common::ConfigAction> selection_actions()
    {
        const auto act = [weak = self](void (*run)(State&)) {
            return [weak, run] {
                if (const auto held = weak.lock()) {
                    run(*held);
                }
            };
        };
        return {
            { .name = "hear", .run = act([](State& state) {
                  size_t sounded = 0;
                  for (const size_t number : state.chosen()) {
                      if (sounded++ < 8) {
                          state.sound_grain(number);
                      }
                  }
              }) },
            { .name = "follow here", .run = act([](State& state) {
                  if (const auto first = state.chosen_first()) {
                      *state.place = static_cast<double>(first->start_coordinates[0]);
                      state.placed = true;
                      state.stage->draw();
                  }
              }) },
            { .name = "connect nearest", .run = act([](State& state) { state.connect_nearest(state.chosen(), state.nearest); }) },
            { .name = "walk", .run = act([](State& state) {
                  if (!state.chosen().empty()) {
                      state.walk(state.chosen().front(), k_walk);
                  }
              }) },
            { .name = "disconnect", .run = act([](State& state) { state.disconnect(state.chosen()); }) },
            { .name = "release", .run = act([](State& state) { state.release(state.chosen()); }) },
            { .name = "keep", .run = act([](State& state) { state.list_of(true); }) },
            { .name = "drop", .run = act([](State& state) { state.list_of(false); }) },
            { .name = "clear", .run = act([](State& state) { state.stage->select({}); }) },
        };
    }

    /** A list of the grains selected or of the rest, used in place of the list now used. */
    std::shared_ptr<GrainList> list_of(bool selected)
    {
        const auto list = grains();
        if (!list) {
            return nullptr;
        }
        const std::vector<size_t> numbers = chosen();
        auto made = std::make_shared<GrainList>();
        for (size_t i = 0; i < list->size(); ++i) {
            if (std::ranges::binary_search(numbers, i) == selected) {
                made->push_back((*list)[i]);
            }
        }
        if (made->empty()) {
            return nullptr;
        }
        const std::string name = selected ? "selection" : "remaining";
        const auto held = std::ranges::find(source->grains, name, &GrainLists::value_type::first);
        if (held == source->grains.end()) {
            source->grains.emplace_back(name, made);
        } else {
            held->second = made;
        }
        use(made);
        stage->select({});
        return made;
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
            const auto named = axis_names();
            const std::string names = std::format("{}|{}|{}|{}", named[0], named[1], named[2], depth);
            const auto space_extent = space_surface->extent();
            if (space_extent.x > 0 && space_extent.y > 0 && (space_extent != space_built || names != space_names)) {
                build_space(space_extent);
            }
        }
        *level_live = level;
        if (const auto key = space_buttons_key(); key != space_buttons_for) {
            space_buttons_for = key;
            space_pane->set_actions(space_actions());
        }
        refresh_table();
        refresh_measures();
        refresh_colours();
        if (std::exchange(colours_changed, false) && measured.rows() > 0) {
            place_points();
        }
        if (const bool now = tint != TintedBy::SPECTRUM; now != keyed) {
            keyed = now;
            stage->key(keyed);
        }
        if (depth != spots_deep || (measured.rows() > 0 && spot_key() != spots_for)) {
            place_points();
        }
        stage->draw();
        draw_cards();
        draw_points();
        draw_handle();
        draw_field();
        draw_leaders();
        draw_links();
        cut_pane->follow();
        scatter_pane->follow();
        if (selecting) {
            selection_pane->follow();
        }
        space_pane->follow();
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
        Core::WindowCreateInfo { .title = number ? std::format("{} ({})", title, number + 1) : title, .width = 1800, .height = 1100 },
        std::format("grain_view_{}", number));
    const std::string space_title = (number ? std::format("{} ({})", title, number + 1) : title) + ", space";
    auto space = Forma::create_surface(
        Core::WindowCreateInfo { .title = space_title, .width = 1100, .height = 900 }, std::format("grain_space_{}", number));
    begin(scheduler, buffers, std::move(source), std::move(surface), std::move(space), std::move(keep), true);
}

GrainView::GrainView(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
    std::shared_ptr<AudioSource> source, Forma::Surface surface, Keep keep)
{
    if (!source) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
            std::source_location::current(), "GrainView: there is no source to show");
    }
    begin(scheduler, buffers, std::move(source), std::move(surface), std::nullopt, std::move(keep), false);
}

GrainView::GrainView(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
    std::shared_ptr<AudioSource> source, Forma::Surface surface, Forma::Surface space, Keep keep)
{
    if (!source) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
            std::source_location::current(), "GrainView: there is no source to show");
    }
    begin(scheduler, buffers, std::move(source), std::move(surface), std::move(space), std::move(keep), false);
}

void GrainView::begin(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
    std::shared_ptr<AudioSource> source, Forma::Surface surface, std::optional<Forma::Surface> space, Keep keep, bool own_windows)
{
    m_state = std::make_shared<State>(std::move(source), std::move(keep), surface);
    m_state->self = m_state;
    m_state->scheduler = scheduler;
    m_state->buffers = buffers;
    m_state->space_surface = std::move(space);
    m_state->own_window = own_windows;

    const auto look = Forma::Pastelle::make_palette();
    static_cast<void>(Forma::Pastelle::ground(m_state->surface,
        Forma::Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));

    m_state->level = m_state->source->volume;
    m_state->speed = m_state->source->speed;
    m_state->loop = m_state->source->loop;
    *m_state->level_live = m_state->level;

    const std::weak_ptr<State> weak = m_state;
    m_state->stage = std::make_shared<GrainStage>(m_state->surface, m_state->source,
        [weak] {
            const auto held = weak.lock();
            return held ? held->voices_now() : std::vector<std::optional<std::pair<Stretch, uint64_t>>> {};
        },
        [weak] {
            const auto held = weak.lock();
            return held ? held->scatter_now() : std::tuple<std::vector<Placed>, uint64_t, std::optional<uint64_t>, std::shared_ptr<const Common::Planar>> {};
        },
        [weak] {
            const auto held = weak.lock();
            return held ? held->cut_spans() : std::pair<std::vector<Stretch>, std::vector<glm::vec3>> {};
        },
        [weak]() -> std::optional<uint64_t> {
            const auto held = weak.lock();
            return held && held->placed ? std::optional<uint64_t>(static_cast<uint64_t>(*held->place)) : std::nullopt;
        });
    m_state->stage->sought = [weak](uint64_t frame) {
        if (const auto held = weak.lock()) {
            *held->place = static_cast<double>(frame);
            held->placed = true;
            held->stage->draw();
        }
    };
    m_state->stage->taken = [weak](size_t number) {
        if (const auto held = weak.lock()) {
            held->choose_grain(number);
        }
    };
    m_state->cut_pane = std::make_shared<Common::ConfigView>(m_state->surface, m_state->cut_tree(), m_state->actions(true));
    m_state->scatter_pane = std::make_shared<Common::ConfigView>(m_state->surface, m_state->arrange_tree(), m_state->actions(false));
    m_state->space_buttons_for = m_state->space_buttons_key();
    m_state->space_pane = std::make_shared<Common::ConfigView>(m_state->surface, m_state->space_pane_tree(), m_state->space_actions());
    m_state->selection_pane = std::make_shared<Common::ConfigView>(m_state->surface, m_state->selection_tree(), m_state->selection_actions());
    m_state->stage->key(true);
    m_state->keyed = true;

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
            if (m_state->space_surface) {
                m_state->space_surface->destroy(m_state->space_ids);
            }
            m_state->stage->clear();
            m_state->cut_pane->clear();
            m_state->scatter_pane->clear();
            m_state->selection_pane->clear();
            m_state->space_pane->clear();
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

void GrainView::set_depth(bool deep) { m_state->depth = deep; }

bool GrainView::depth() const { return m_state->depth; }

void GrainView::point_at(std::optional<size_t> number) { m_state->hovered = number; }

void GrainView::bind(size_t axis, std::optional<ScatterQuantity> quantity) { m_state->bind(axis, quantity); }

std::optional<ScatterQuantity> GrainView::bound(size_t axis) const { return m_state->bound(axis); }

void GrainView::as_stage(bool on) { m_state->as_stage = on; }

bool GrainView::staged() const { return m_state->as_stage; }

std::optional<glm::vec3> GrainView::spot(size_t number) const
{
    if (number >= m_state->spots->size()) {
        return std::nullopt;
    }
    return (*m_state->spots)[number];
}

bool GrainView::move(size_t number, glm::vec3 to, bool hand) { return m_state->move(number, to, hand); }

void GrainView::release(const std::vector<size_t>& numbers) { m_state->release(numbers); }

bool GrainView::connect(size_t from, size_t to) { return m_state->connect(from, to); }

void GrainView::connect_nearest(const std::vector<size_t>& numbers, size_t count) { m_state->connect_nearest(numbers, count); }

void GrainView::disconnect(const std::vector<size_t>& numbers) { m_state->disconnect(numbers); }

std::shared_ptr<std::vector<Kakshya::RegionSegment>> GrainView::walk(size_t from, size_t count) { return m_state->walk(from, count); }

void GrainView::select_within(glm::vec2 a, glm::vec2 b, bool more) { m_state->select_within(a, b, more); }

void GrainView::tint_by(TintedBy by) { m_state->tint = by; }

TintedBy GrainView::tinted_by() const { return m_state->tint; }

void GrainView::select(const std::vector<size_t>& numbers) { m_state->stage->select(numbers); }

std::vector<size_t> GrainView::selected() const { return m_state->chosen(); }

std::shared_ptr<std::vector<Kakshya::RegionSegment>> GrainView::keep(bool selected) { return m_state->list_of(selected); }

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
