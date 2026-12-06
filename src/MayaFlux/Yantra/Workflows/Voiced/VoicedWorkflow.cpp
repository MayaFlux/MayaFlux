#include "VoicedWorkflow.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/GlobalGraphicsInfo.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Tend.hpp"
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
#include "MayaFlux/Yantra/Workflows/Common/AnalysisView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/AudioEditor.hpp"
#include "MayaFlux/Yantra/Workflows/Common/CaptureView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/OperationsView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/StackView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/TreeWindow.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <filesystem>

namespace MayaFlux::Yantra::Voiced {

namespace Forma = Portal::Forma;
using Common::AudioEditor;
using Common::AudioPlayer;
using Common::AudioSource;
using Stretch = VoicedWorkflow::Stretch;
using Label = AudioPlayer::Label;

namespace {

    constexpr uint32_t k_hop = 256;
    constexpr size_t k_bins = Common::k_audio_window / 2;
    constexpr float k_column_pixels = 560.0F;
    constexpr float k_column_least = 240.0F;
    constexpr size_t k_plots = 3;

    /** Samples by channel. */
    using Planar = std::vector<std::vector<double>>;

    using EditOffers = std::pair<std::vector<std::pair<std::string, std::string>>, std::vector<std::pair<uint8_t, uint8_t>>>;

    template <typename E>
    void offer(EditOffers& into, uint8_t kind, std::string_view of)
    {
        static constexpr auto choices = Reflect::enum_choices<E>();
        for (size_t i = 0; i < choices.second; ++i) {
            into.first.emplace_back(std::string(of), std::string(Reflect::enum_to_string(choices.first[i])));
            into.second.emplace_back(kind, static_cast<uint8_t>(choices.first[i]));
        }
    }

    /**
     * Every operation of every transformer, from the enums that name them: each as its class and its name, and as
     * the index of its class among the alternatives of EditConfig and its value.
     */
    const EditOffers& edit_offers()
    {
        static const EditOffers offers = [] {
            EditOffers out;
            offer<SpectralOperation>(out, 0, "SpectralTransformer");
            offer<TemporalOperation>(out, 1, "TemporalTransformer");
            offer<MathematicalOperation>(out, 2, "MathematicalTransformer");
            offer<ConvolutionOperation>(out, 3, "ConvolutionTransformer");
            return out;
        }();
        return offers;
    }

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

    constexpr std::array<std::string_view, k_plots> k_plot_names { "waveform", "spectrogram", "pitch" };

    /** Share of the way to the pointer a scrub moves at each reading of its map. */
    constexpr double k_scrub_follow = 0.5;

    /** From where the target was towards where it is, so sound is heard while it moves. */
    Kinesis::TimeMap scrub_map(std::shared_ptr<const double> target)
    {
        const double start = *target;
        return { .fn = [target = std::move(target), at = start, last = 0.0](const double& seconds) mutable {
            if (seconds > last) {
                last = seconds;
                at += k_scrub_follow * (*target - at);
            }
            return at;
        } };
    }

    /** One method of one audio analyzer, giving its values at the first frame of each of its windows. */
    struct Measure {
        size_t column {}; ///< Which analyzer's, counting from 0
        std::string_view analyzer;
        std::string_view method;
        std::function<std::pair<std::vector<uint64_t>, std::vector<double>>(const DataIO&)> run;
    };

    /** A Measure for each enumerator an analyzer's config takes as its method. */
    template <typename Analyzer, typename Config, typename Method, typename Record, typename Channel>
    void offer_methods(std::vector<Measure>& out, size_t column, std::string_view analyzer,
        std::vector<Channel> Record::*channels, std::vector<double> Channel::*values)
    {
        for (const Method method : Reflect::get_enum_values<Method>()) {
            out.push_back({ .column = column,
                .analyzer = analyzer,
                .method = Reflect::enum_to_string(method),
                .run = [method, channels, values](const DataIO& input) {
                    Config config;
                    config.method = method;
                    Analyzer made(config);
                    const auto answer = made.apply_operation(input);

                    std::pair<std::vector<uint64_t>, std::vector<double>> found;
                    const Record* record = answer.facets.template get<Record>();
                    if (record && !(record->*channels).empty()) {
                        const Channel& first = (record->*channels).front();
                        for (const auto& window : first.window_positions) {
                            found.first.push_back(window.first);
                        }
                        found.second = first.*values;
                    }
                    return found;
                } });
        }
    }

    /** What "+ plot" lists. */
    const std::vector<Measure>& audio_measures()
    {
        static const std::vector<Measure> made = [] {
            std::vector<Measure> out;
            offer_methods<StandardEnergyAnalyzer, EnergyAnalyzerConfig, EnergyMethod>(
                out, 0, "energy", &EnergyAnalysis::channels, &ChannelEnergy::energy_values);
            offer_methods<StandardStatisticalAnalyzer, StatisticalAnalyzerConfig, StatisticalMethod>(
                out, 1, "statistics", &StatisticalAnalysis::channel_statistics, &ChannelStatistics::statistical_values);
            offer_methods<StandardSpectralAnalyzer, SpectralAnalyzerConfig, SpectralMethod>(
                out, 2, "spectral", &SpectralAnalysis::channels, &ChannelSpectrum::values);
            offer_methods<StandardWaveformAnalyzer, WaveformAnalyzerConfig, WaveformMethod>(
                out, 3, "waveform", &WaveformAnalysis::channels, &ChannelWaveform::values);
            return out;
        }();
        return made;
    }

} // namespace

struct VoicedWorkflow::State {
    std::weak_ptr<Vruta::TaskScheduler> scheduler;
    std::weak_ptr<Buffers::BufferManager> buffers;
    std::optional<Forma::Surface> surface; ///< Of the view, once one is shown
    VoicedOptions options;
    std::weak_ptr<State> self;

    Memory::PendingQueue<std::shared_ptr<AudioSource>, 64> incoming;

    std::vector<std::shared_ptr<AudioSource>> sources;
    std::vector<std::shared_ptr<AudioPlayer>> views;
    std::vector<uint32_t> fixed;
    Label status;
    std::shared_ptr<AudioSource> active;
    size_t first_shown { 0 };
    size_t last_start { 0 };
    uint32_t anchor {};
    glm::uvec2 built_extent {};
    std::array<bool, k_plots> plots { true, true, true };
    bool rechrome { false };
    bool rearrange { false };
    bool built { false };
    bool closed { false };
    bool editor_tools { false }; ///< The toolbar was made for an active editor

    AudioPlayer::Metrics metrics;
    float status_left { 0.0F };
    float edge { 0.97F }; ///< Where the views end, short of the operation's controls
    float panel_pixels { k_column_pixels }; ///< Width of the column beside the views, set by dragging its edge
    std::optional<uint32_t> panel_divider; ///< The strip between the views and that column, kept while the window is

    std::unique_ptr<Common::OperationsWindow> operations_window;
    std::shared_ptr<Common::OperationsView> column; ///< The operations on a surface with no window
    bool column_shown { false };
    std::shared_ptr<Common::StackView> stack_view; ///< The rows of the active source's stack, in the column
    bool stack_shown { false };

    /** Each with the source it was opened to capture again, if any. */
    std::vector<std::pair<std::weak_ptr<AudioSource>, std::unique_ptr<Common::CaptureWindow>>> captures;
    std::vector<std::shared_ptr<AudioSource>> removed; ///< Released once no view draws them
    std::vector<std::unique_ptr<VoicedWorkflow>> spawned; ///< Made by "new Voiced"
    std::unique_ptr<Common::TreeWindow> records_window; ///< Of the region pressed last
    std::shared_ptr<double> scrub_target; ///< The frame a scrub heads for, while a plot is held
    std::weak_ptr<AudioSource> scrubbed;
    bool resume_after_scrub { false };

    /** The toolbar menus that open into rows below their button. */
    enum class Menu : uint8_t {
        None,
        Plots,
        Actions
    };

    /** One row of a menu: its caption, whether it shows a check, what it does and whether choosing it closes the menu. */
    struct MenuRow {
        std::string label;
        std::optional<bool> checked;
        std::function<void(State&)> act;
        bool closes {};
    };

    Menu menu_open { Menu::None };
    std::vector<uint32_t> menu_ids; ///< The open menu's elements
    std::array<float, 2> menu_left {}; ///< Where the Plots and Actions buttons start
    bool unmarking { false }; ///< The mark button reads "Unmark", a mark being taken
    bool editable { false }; ///< The edit button is shown, a time and a band being selected
    std::vector<std::pair<std::string, Kinesis::AABB2D>> toolbar_parts;
    std::vector<std::pair<std::string, Kinesis::AABB2D>> menu_parts;
    std::shared_ptr<Common::AnalysisView> analysis_view; ///< The methods that can be drawn, in the column
    bool analysis_shown { false };
    std::shared_ptr<Common::AnalysisView> edit_view; ///< The operations an edit can be made of
    std::shared_ptr<Common::SoundRenderConfig> render_settings { std::make_shared<Common::SoundRenderConfig>() }; ///< What the render pane edits
    std::shared_ptr<Common::ConfigView> render_view; ///< Those settings, with the buttons that render by them
    bool render_shown { false };
    std::unique_ptr<Common::ConfigWindow> render_window; ///< The render view, in a window of its own
    std::optional<uint32_t> recording; ///< The IOManager's id of the capture of the engine output, while there is one
    std::chrono::steady_clock::time_point recording_since;
    double recording_seconds { 0.0 }; ///< How long that capture is to last, 0 until stopped
    std::string recording_path;
    std::string note; ///< What the last render or recording said, shown beside the toolbar
    std::string render_laid; ///< What the render pane was made for
    bool edit_shown { false };
    std::vector<size_t> edit_picks; ///< Offers picked for the next edit row, in the order picked
    std::optional<size_t> new_row; ///< A row of the stack to select when it is next laid out
    std::shared_ptr<Common::ConfigView> regions_view; ///< Which regions the picked operations run on and how the answer is placed
    bool regions_shown { false };
    std::string regions_laid; ///< What regions_view was made for
    std::unique_ptr<Common::OperationsWindow> regions_operations_window; ///< The picker of the regions pane, in a window of its own
    std::shared_ptr<Common::OperationsView> regions_operations; ///< Its picker on a surface with no window, in the pane
    bool regions_operations_shown { false };
    bool run_each { true }; ///< Run on each region, else on all joined
    bool run_in_place { false }; ///< Write the answers over their regions
    bool run_overlap_add { false }; ///< Sum the answers where their regions lie, when not in place. Otherwise they are joined
    uint32_t run_crossfade { 0 }; ///< Frames of blend at each end of a stretch written in place

    State(const std::shared_ptr<Vruta::TaskScheduler>& on_scheduler,
        const std::shared_ptr<Buffers::BufferManager>& manager, VoicedOptions given)
        : scheduler(on_scheduler)
        , buffers(manager)
        , options(std::move(given))
    {
    }

    // ---- operations ----

    [[nodiscard]] std::vector<Common::ConfigAction> operation_actions() const
    {
        return {
            { .name = "apply", .run = [weak = self] {
                 if (const auto state = weak.lock(); state && !state->closed) {
                     static_cast<void>(state->apply_operation());
                 }
             } },
        };
    }

    /** The view holding what was picked, open or not, or null before one was asked for. */
    [[nodiscard]] std::shared_ptr<Common::OperationsView> picks() const
    {
        return operations_window ? operations_window->view() : column;
    }

    /** A window of its own, or a column where there is no window. A closed one hands over its picks. */
    std::shared_ptr<Common::OperationsView> open_operations()
    {
        if (!surface) {
            return nullptr;
        }
        if (!surface->window()) {
            if (!column) {
                column = std::make_shared<Common::OperationsView>(*surface, options.operations, operation_actions());
            }
            if (!std::exchange(column_shown, true)) {
                rechrome = true;
            }
            return column;
        }
        if (!operations_window || !operations_window->open()) {
            auto made = std::make_unique<Common::OperationsWindow>(options.operations, operation_actions());
            if (operations_window) {
                made->view()->take_picks(*operations_window->view());
            }
            operations_window = std::move(made);
        }
        return operations_window->view();
    }

    void close_operations()
    {
        if (std::exchange(column_shown, false)) {
            rechrome = true;
        }
        operations_window.reset();
    }

    // ---- curves ----

    /**
     * Run a measure on channel 0 of a source and give the source what it answers.
     * Null when it fails or the answer does not fit its windows.
     */
    std::shared_ptr<Common::AudioCurves> add_measure(const std::shared_ptr<AudioSource>& source, size_t index)
    {
        if (!holds(source) || index >= audio_measures().size()) {
            return nullptr;
        }
        const Measure& measure = audio_measures()[index];
        const auto samples = samples_of(*source, 0);
        auto curves = std::make_shared<Common::AudioCurves>();
        curves->name = std::format("{} {}", measure.analyzer, measure.method);
        try {
            auto [positions, values] = measure.run(DataIO {
                std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { samples } }, source->stream });
            if (values.empty() || values.size() != positions.size()) {
                MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                    "VoicedWorkflow: {} of '{}' gave {} values for {} windows",
                    curves->name, source->name, values.size(), positions.size());
                return nullptr;
            }
            curves->positions = std::move(positions);
            curves->lines.push_back(std::move(values));
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: {} of '{}' failed: {}", curves->name, source->name, e.what());
            return nullptr;
        }
        source->curves.push_back(curves);
        return curves;
    }

    // ---- regions ----

    template <typename Record>
    static void add_record(const Kakshya::Region& region, AccessorTree& into)
    {
        if (const Record* held = region.get<Record>()) {
            auto kept = std::make_shared<Record>(*held);
            into.trees.push_back(members_at<Record>([kept] { return kept; }));
        }
    }

    [[nodiscard]] AccessorTree records() const
    {
        if (!active || !active->taken || active->taken->second >= active->taken->first->regions.size()) {
            return {};
        }
        const auto& region = active->taken->first->regions[active->taken->second];
        AccessorTree tree { .name = region.label.value_or(active->taken->first->name) };
        add_record<PhonemeEvent>(region, tree);
        add_record<SpeechPresence>(region, tree);
        return tree;
    }

    void open_records()
    {
        auto tree = records();
        if (tree.trees.empty()) {
            return;
        }
        const std::string title = tree.name;
        records_window.reset();
        records_window = std::make_unique<Common::TreeWindow>(std::move(tree), title);
    }

    // ---- capture ----

    std::shared_ptr<Common::CaptureSubject> capture(const std::shared_ptr<AudioSource>& old)
    {
        const auto on_scheduler = scheduler.lock();
        const auto manager = buffers.lock();
        if ((old && !holds(old)) || !on_scheduler || !manager || !Forma::is_initialized()) {
            return nullptr;
        }
        std::erase_if(captures, [](const auto& one) { return !one.second->open(); });

        auto held = std::make_shared<std::weak_ptr<Common::CaptureSubject>>();
        const auto send = [weak = self, held](auto act) {
            return [weak, held, act] {
                const auto state = weak.lock();
                const auto subject = held->lock();
                if (state && !state->closed && subject && !subject->taken().empty()) {
                    act(*state, subject->taken(), subject->taken_by());
                }
            };
        };
        using Streams = Common::CaptureSubject::Streams;
        using Recipe = std::optional<Common::CaptureRecipe>;

        std::vector<Common::ConfigAction> destinations {
            { .name = "add here", .run = send([](State& state, const Streams& taken, const Recipe& made) {
                 state.add_takes(taken, 0, "take", made);
             }) },
            { .name = "new Voiced", .run = send([](State& state, const Streams& taken, const Recipe& made) {
                 state.spawn(taken, made);
             }) },
        };
        if (old) {
            destinations.push_back({ .name = "replace", .run = send([replaced = std::weak_ptr<AudioSource>(old)](State& state, const Streams& taken, const Recipe& made) {
                                        state.replace(replaced.lock(), taken, made);
                                    }) });
        }

        auto window = std::make_unique<Common::CaptureWindow>(on_scheduler, manager, options.io,
            std::move(destinations), old ? "Capture: " + old->name : std::string("Capture"));
        auto subject = window->subject();
        *held = subject;
        if (old) {
            if (old->made_from) {
                subject->restore(*old->made_from, old->name);
            } else {
                subject->offer(old->stream, old->name);
                if (manager->get_num_input_channels() > 0) {
                    subject->use(uint32_t { 0 });
                }
            }
        }
        captures.emplace_back(old, std::move(window));
        return subject;
    }

    void add_takes(const Common::CaptureSubject::Streams& taken, size_t from, const std::string& name,
        const std::optional<Common::CaptureRecipe>& made)
    {
        static_cast<void>(adopt());
        const size_t before = sources.size();
        for (size_t i = from; i < taken.size(); ++i) {
            try {
                auto source = make_source(taken[i], name);
                source->made_from = made;
                sources.push_back(std::move(source));
            } catch (const std::exception& e) {
                MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                    "VoicedWorkflow: a captured piece was not added: {}", e.what());
            }
        }
        if (sources.size() > before) {
            active = sources[before];
            first_shown = before;
            rearrange = true;
        }
    }

    void spawn(const Common::CaptureSubject::Streams& taken, const std::optional<Common::CaptureRecipe>& made)
    {
        const auto on_scheduler = scheduler.lock();
        const auto manager = buffers.lock();
        if (!on_scheduler || !manager) {
            return;
        }
        auto other = std::make_unique<VoicedWorkflow>(on_scheduler, manager, options);
        other->show();
        size_t added = 0;
        for (const auto& stream : taken) {
            try {
                auto source = other->m_state->make_source(stream, "take");
                source->made_from = made;
                added += other->m_state->incoming.push(std::move(source)) ? 1 : 0;
            } catch (const std::exception& e) {
                MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                    "VoicedWorkflow: a captured piece was not added: {}", e.what());
            }
        }
        if (added < taken.size()) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: a new view took {} of {} pieces at once", added, taken.size());
        }
        spawned.push_back(std::move(other));
    }

    /** The first piece takes the place of a stream, with its voices, and the rest are added. */
    void replace(const std::shared_ptr<AudioSource>& old, const Common::CaptureSubject::Streams& taken,
        const std::optional<Common::CaptureRecipe>& made)
    {
        if (!old || !holds(old)) {
            add_takes(taken, 0, "take", made);
            return;
        }
        if (taken.front() == old->stream) {
            return;
        }
        std::shared_ptr<AudioSource> source;
        try {
            source = make_source(taken.front(), old->name);
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: '{}' was not replaced: {}", old->name, e.what());
            return;
        }
        source->made_from = made;
        source->editing = old->editing;
        source->hidden = old->hidden;
        source->loop = old->loop;

        old->stop_audition();
        old->stop_voices();
        old->map_windows.clear();

        for (const auto& voice : old->voices) {
            source->volume = voice.setting.level;
            source->speed = voice.setting.speed;
            const uint64_t end = std::min(voice.setting.end_frame, source->length);
            const uint64_t first = std::min(voice.setting.start_frame, end > 2 ? end - 2 : 0);
            const auto made_voice = source->add_voice({ first, end });
            if (!made_voice) {
                continue;
            }
            source->loop_voice(*made_voice, voice.setting.loop);
            source->reverse_voice(*made_voice, voice.setting.backward);
            for (const auto& seat : voice.seats) {
                source->route_voice(*made_voice, seat.output, true);
            }
            const bool first_output = std::ranges::any_of(voice.seats, [](const auto& seat) { return seat.output == 0; });
            if (!first_output) {
                source->route_voice(*made_voice, 0, false);
            }
            if (voice.curve) {
                source->set_voice_curve(*made_voice, voice.curve);
            }
        }
        source->volume = old->volume;
        source->speed = old->speed;

        *old = std::move(*source);
        active = old;
        rearrange = true;
        add_takes(taken, 1, old->name, made);
    }

    // ---- sources ----

    [[nodiscard]] bool holds(const std::shared_ptr<AudioSource>& source) const
    {
        return source && std::ranges::find(sources, source) != sources.end();
    }

    [[nodiscard]] std::shared_ptr<AudioPlayer> view_of(const std::shared_ptr<AudioSource>& source) const
    {
        for (const auto& one : views) {
            if (one->source() == source) {
                return one;
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool editing_active() const
    {
        return active && active->editing;
    }

    [[nodiscard]] static std::vector<double> samples_of(const AudioSource& source, uint32_t channel)
    {
        std::vector<double> samples(source.length, 0.0);
        source.stream->get_channel_frames(std::span<double>(samples), channel, 0);
        return samples;
    }

    void measure(AudioSource& source)
    {
        const std::vector<double> samples = samples_of(source, 0);

        double peak = 0.0;
        for (const double sample : samples) {
            peak = std::max(peak, std::abs(sample));
        }
        source.peak = static_cast<float>(std::max(peak, 1.0e-4));

        if (samples.size() >= Common::k_audio_window) {
            SpectralAnalyzerConfig config;
            config.window_size = Common::k_audio_window;
            config.hop_size = k_hop;
            config.band_edges.clear();
            for (const size_t bin : Common::band_bins()) {
                config.band_edges.push_back(static_cast<double>(bin) / static_cast<double>(k_bins));
            }
            StandardSpectralAnalyzer analyzer(config);
            const auto found = analyzer.analyze_spectrum(
                DataIO { std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { samples } }, source.stream });
            if (!found.channels.empty()) {
                const auto& channel = found.channels.front();
                const size_t windows = std::min(channel.band_energies.size(), channel.window_positions.size());
                source.spectrum.reserve(windows * Common::k_audio_bands);
                for (size_t w = 0; w < windows; ++w) {
                    source.windows.push_back(channel.window_positions[w].first);
                    for (uint32_t band = 0; band < Common::k_audio_bands; ++band) {
                        const auto energy = band < channel.band_energies[w].size()
                            ? static_cast<float>(channel.band_energies[w][band])
                            : 0.0F;
                        source.spectrum.push_back(energy);
                        source.spectrum_peak = std::max(source.spectrum_peak, energy);
                    }
                }
            }
        }

        measure_pitch(source, samples);
    }

    void measure_pitch(AudioSource& source, const std::vector<double>& samples)
    {
        if (!std::filesystem::exists(options.pitch_weights)) {
            MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: no pitch weights at '{}', the pitch plot stays empty", options.pitch_weights);
            return;
        }
        try {
            PitchAnalyzerConfig config;
            config.weights_path = options.pitch_weights;
            config.flush_tail = true;
            PitchAnalyzer<> network(config);
            constexpr uint32_t k_network_rate = 16000;
            const auto rate = static_cast<uint32_t>(source.rate);
            const auto heard = Kinesis::Discrete::resample(samples, rate, k_network_rate);
            const auto found = network.analyze_pitch(
                std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { heard } });

            const size_t count = std::min({ found.positions.size(), found.frequencies.size(), found.confidence.size() });
            for (size_t i = 0; i < count; ++i) {
                const auto frame = static_cast<uint64_t>(static_cast<double>(found.positions[i]) * source.rate / k_network_rate);
                if (frame >= source.length) {
                    break;
                }
                source.pitch_at.push_back(frame);
                source.pitch_hz.push_back(found.frequencies[i]);
                source.pitch_sure.push_back(found.confidence[i]);
            }
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: pitch of '{}' was not measured: {}", source.name, e.what());
        }
    }

    [[nodiscard]] std::shared_ptr<AudioSource> make_source(std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name)
    {
        if (!stream) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
                std::source_location::current(), "VoicedWorkflow: there is no stream to add");
        }
        const uint64_t written = stream->is_circular() ? 0 : stream->get_write_head(0);
        const uint64_t length = written > 0 ? written : stream->get_num_frames();
        if (length < 2) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Configuration,
                std::source_location::current(), "VoicedWorkflow: the stream '{}' holds nothing", name);
        }

        auto source = std::make_shared<AudioSource>();
        source->name = std::move(name);
        source->stream = std::move(stream);
        if (const auto manager = buffers.lock()) {
            source->outputs = std::max(manager->get_num_channels(Buffers::ProcessingToken::AUDIO_BACKEND), 1U);
        }
        source->open_output = [on = scheduler, with = buffers, held = source->stream](uint32_t output)
            -> std::shared_ptr<Kriya::SamplingPipeline> {
            const auto on_scheduler = on.lock();
            const auto manager = with.lock();
            if (!on_scheduler || !manager) {
                return nullptr;
            }
            auto made = std::make_shared<Kriya::SamplingPipeline>(held, *manager, on_scheduler, output,
                manager->get_buffer_size(Buffers::ProcessingToken::AUDIO_BACKEND));
            made->build();
            return made;
        };
        source->length = length;
        source->rate = std::max<double>(source->stream->get_sample_rate(), 1.0);
        source->view = { 0, length };
        source->level.values.resize(length / Common::Curve::hop + 1);
        source->target.values.resize(length / Common::Curve::hop + 1);
        source->level.clear();
        source->target.clear();
        measure(*source);
        return source;
    }

    /**
     * Stop a source and drop it. Its resources are let go of at once with no view,
     * otherwise after the views have been made again without it.
     */
    bool remove(const std::shared_ptr<AudioSource>& source)
    {
        static_cast<void>(adopt());
        const auto found = std::ranges::find(sources, source);
        if (found == sources.end()) {
            return false;
        }
        const std::shared_ptr<AudioSource> gone = *found;
        const auto at = static_cast<size_t>(found - sources.begin());

        if (scrubbed.lock() == gone) {
            end_scrub();
        }
        gone->stop_audition();
        gone->stop_voices();
        gone->map_windows.clear();
        std::erase_if(captures, [&gone](const auto& one) { return one.first.lock() == gone; });

        sources.erase(found);
        if (active == gone) {
            records_window.reset();
            active = sources.empty() ? nullptr : sources[std::min(at, sources.size() - 1)];
        }
        first_shown = std::min(first_shown, sources.empty() ? 0 : sources.size() - 1);

        if (surface) {
            removed.push_back(gone);
            rearrange = true;
        } else {
            gone->release();
        }
        return true;
    }

    void release_removed()
    {
        for (const auto& source : removed) {
            source->release();
        }
        removed.clear();
    }

    /** Take in what add() queued. */
    bool adopt()
    {
        bool any = false;
        incoming.drain([this, &any](std::shared_ptr<AudioSource>&& source) {
            if (!active) {
                active = source;
            }
            sources.push_back(std::move(source));
            any = true;
        });
        return any;
    }

    // ---- toolbar and layout ----

    [[nodiscard]] Kinesis::AABB2D toolbar_box(float from, float to) const
    {
        const float top = 1.0F - metrics.margin.y;
        return { .min = { from, top - metrics.row }, .max = { to, top } };
    }

    void button(const Kinesis::AABB2D& box, const std::string& name, std::function<void(State&)> act,
        const glm::vec4& color = Common::palette().control)
    {
        AudioPlayer::button(*surface, metrics, fixed, box, name, [weak = self, act = std::move(act)] {
            if (const auto state = weak.lock(); state && !state->closed) {
                act(*state);
            } }, color);
    }

    void show_plot(size_t plot, bool shown_now)
    {
        if (plot < plots.size() && plots[plot] != shown_now) {
            plots[plot] = shown_now;
            rechrome = true;
        }
    }

    void chrome()
    {
        if (column) {
            column->clear();
        }
        if (stack_view) {
            stack_view->clear();
        }
        if (analysis_view) {
            analysis_view->clear();
        }
        if (edit_view) {
            edit_view->clear();
        }
        if (render_view) {
            render_view->clear();
            render_view.reset();
        }
        if (regions_view) {
            regions_view->clear();
            regions_view.reset();
        }
        if (regions_operations) {
            regions_operations->clear();
        }
        for (const uint32_t id : fixed) {
            Forma::destroy(*surface, id);
        }
        fixed.clear();
        built_extent = surface->extent();
        editor_tools = editing_active();
        metrics = AudioPlayer::Metrics::of(*surface);
        const float beside = editor_tools && (column_shown || stack_shown || analysis_shown || regions_shown || edit_shown || render_shown)
            ? std::min(panel_pixels * metrics.pixel.x, 0.95F) + metrics.gap.x
            : 0.0F;
        edge = 1.0F - metrics.margin.x - beside;

        const auto& look = Common::palette();
        fixed.push_back(Forma::Pastelle::ground(*surface,
            Forma::Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));

        float at = -1.0F + metrics.margin.x;
        Portal::Text::load_icon_font();
        const auto icon = [this, &at](Portal::Text::Icon which, std::span<const glm::vec2> shape, void (*act)(State&)) {
            const auto text = Portal::Text::icon(which);
            const float wide = text ? metrics.width_of(*text) : 1.6F * metrics.row * metrics.pixel.x / metrics.pixel.y;
            const auto box = toolbar_box(at, at + wide);
            if (text) {
                button(box, *text, act);
            } else {
                button(box, "", act);
                AudioPlayer::glyph(*surface, fixed, box, shape);
            }
            at += wide + metrics.gap.x;
        };
        icon(Portal::Text::Icon::Play, Common::k_play_shape, [](State& state) { state.play(); });
        icon(Portal::Text::Icon::Stop, Common::k_stop_shape, [](State& state) { state.stop_all(); });
        icon(Portal::Text::Icon::ChevronUp, Common::k_up_shape, [](State& state) { state.scroll(-1); });
        icon(Portal::Text::Icon::ChevronDown, Common::k_down_shape, [](State& state) { state.scroll(1); });

        toolbar_parts.clear();
        unmarking = marked_now();
        editable = selection_editable();
        using Act = void (*)(State&);
        const auto tool = [this, &at](const std::string& name, const std::string& caption, Act act, const glm::vec4& color) {
            const auto box = toolbar_box(at, at + metrics.width_of(caption));
            button(box, caption, act, color);
            toolbar_parts.emplace_back(name, box);
            at = box.max.x + metrics.gap.x;
        };
        const glm::vec4 plain = Common::palette().control;
        const glm::vec4 lit = Common::palette().chosen_edge;

        tool("+", "+", [](State& state) { static_cast<void>(state.capture({})); }, plain);
        tool("-", "-", [](State& state) { static_cast<void>(state.remove(state.active)); }, plain);
        const std::string mark_name = unmarking ? "Unmark" : "Mark";
        tool(mark_name, mark_name, [](State& state) {
            if (state.marked_now()) {
                state.erase();
            } else {
                state.mark();
            } }, plain);

        tool("Record", recording ? "Stop rec" : "Record", [](State& state) { state.record_pressed(); }, recording ? lit : plain);

        if (editor_tools) {
            tool("Focus", "Focus", [](State& state) { static_cast<void>(state.focus()); }, plain);
            if (editable) {
                tool("Edit", "Edit", [](State& state) { state.show_edit(!state.edit_shown); }, edit_shown ? lit : plain);
            }

            at += metrics.gap.x;
            menu_left[0] = at;
            tool("Plots", "Plots " + Portal::Text::icon_or(menu_open == Menu::Plots ? Portal::Text::Icon::ChevronUp : Portal::Text::Icon::ChevronDown, menu_open == Menu::Plots ? "^" : "v"), [](State& state) {
                state.menu_open = state.menu_open == Menu::Plots ? Menu::None : Menu::Plots;
                state.rechrome = true; }, menu_open == Menu::Plots ? lit : plain);
            menu_left[1] = at;
            tool("Actions", "Actions " + Portal::Text::icon_or(menu_open == Menu::Actions ? Portal::Text::Icon::ChevronUp : Portal::Text::Icon::ChevronDown, menu_open == Menu::Actions ? "^" : "v"), [](State& state) {
                state.menu_open = state.menu_open == Menu::Actions ? Menu::None : Menu::Actions;
                state.rechrome = true; }, menu_open == Menu::Actions ? lit : plain);

            at += metrics.gap.x;
            tool("operations", "operations", [](State& state) {
                if (state.column_shown) {
                    state.close_operations();
                } else {
                    static_cast<void>(state.open_operations());
                } }, column_shown ? lit : plain);
            at -= metrics.gap.x;
        }

        status_left = at + metrics.gap.x;
        status = AudioPlayer::label(*surface, metrics, fixed, toolbar_box(status_left, 1.0F - metrics.margin.x), " ");
        if (editor_tools && analysis_shown && !stack_shown && !column_shown) {
            if (!analysis_view) {
                analysis_view = make_analysis_view();
            }
            const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
            analysis_view->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
                .max = { 1.0F - metrics.margin.x, highest } });
        }
        if (editor_tools && render_shown && !column_shown) {
            render_view = make_render_view();
            const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
            const Kinesis::AABB2D box { .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
                .max = { 1.0F - metrics.margin.x, highest } };
            const float below = pane_heading(box, "render",
                { { recording ? "stop" : "record", [](State& state) { state.record_now(); } },
                    { "lanes", [](State& state) { static_cast<void>(state.render_picked_lanes()); } },
                    { "regions", [](State& state) { state.render_chosen(); } } },
                [](State& state) { state.show_render(false); });
            render_view->build({ .min = box.min, .max = { box.max.x, below } });
        }
        if (editor_tools && edit_shown && !column_shown) {
            if (!edit_view) {
                edit_view = make_edit_view();
            }
            const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
            edit_view->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
                .max = { 1.0F - metrics.margin.x, highest } });
        }
        if (editor_tools && stack_shown && !column_shown) {
            if (!stack_view) {
                stack_view = make_stack_view();
            }
            const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
            if (new_row) {
                stack_view->select(*std::exchange(new_row, std::nullopt));
            }
            stack_view->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
                .max = { 1.0F - metrics.margin.x, highest } });
        }
        if (editor_tools && regions_shown && !column_shown) {
            regions_view = make_regions_view();
            regions_laid = regions_signature();
            const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
            const Kinesis::AABB2D box { .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
                .max = { 1.0F - metrics.margin.x, highest } };
            const float step = metrics.row + metrics.gap.y;
            AudioPlayer::dress(*surface, fixed,
                { .min = { box.min.x - metrics.pad.x, box.min.y - metrics.pad.y }, .max = { box.max.x + metrics.pad.x, box.max.y + metrics.pad.y } },
                look.ground, 6.0F);
            const std::string cross = Portal::Text::icon_or(Portal::Text::Icon::Close, "x");
            const float square = metrics.width_of(cross);
            const float picker = metrics.width_of("operations");
            const Kinesis::AABB2D close_box { .min = { box.max.x - square, box.max.y - metrics.row }, .max = box.max };
            const Kinesis::AABB2D picker_box { .min = { close_box.min.x - metrics.gap.x - picker, box.max.y - metrics.row },
                .max = { close_box.min.x - metrics.gap.x, box.max.y } };
            const float renderer = metrics.width_of("render");
            const Kinesis::AABB2D render_box { .min = { picker_box.min.x - metrics.gap.x - renderer, box.max.y - metrics.row },
                .max = { picker_box.min.x - metrics.gap.x, box.max.y } };
            AudioPlayer::label(*surface, metrics, fixed,
                { .min = { box.min.x, box.max.y - metrics.row }, .max = { render_box.min.x - metrics.gap.x, box.max.y } }, "regions", look.heading);
            AudioPlayer::button(*surface, metrics, fixed, render_box, "render", [weak = self] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    state->show_render(true);
                }
            });
            const bool picking = regions_operations_shown || (regions_operations_window && regions_operations_window->open());
            AudioPlayer::button(*surface, metrics, fixed, picker_box, "operations", [weak = self] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    static_cast<void>(state->open_regions_operations());
                }
            },
                picking ? look.chosen_edge : look.control);
            AudioPlayer::button(*surface, metrics, fixed, close_box, cross, [weak = self] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    state->show_regions(false);
                }
            });
            const float below = box.max.y - step;
            if (regions_operations_shown && regions_operations) {
                const float split = std::max(box.min.y, below - 6.0F * step);
                regions_view->build({ .min = { box.min.x, split }, .max = { box.max.x, below } });
                regions_operations->build({ .min = box.min, .max = { box.max.x, std::max(box.min.y, split - step) } });
            } else {
                regions_view->build({ .min = box.min, .max = { box.max.x, below } });
            }
        }
        if (editor_tools && (column_shown || stack_shown || analysis_shown || regions_shown || edit_shown || render_shown)) {
            const float grab = 4.0F * metrics.pixel.x;
            AudioPlayer::divider(*surface, panel_divider,
                { .min = { edge - grab, -1.0F + metrics.margin.y },
                    .max = { edge + grab, toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y } },
                [weak = self](glm::vec2 at) {
                    if (const auto state = weak.lock(); state && !state->closed) {
                        state->resize_panel(at.x);
                    }
                });
        } else if (panel_divider) {
            surface->layer().set_visible(*panel_divider, false);
        }
        if (editor_tools && column_shown && column) {
            const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
            column->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
                .max = { 1.0F - metrics.margin.x, highest } });
        }
    }

    [[nodiscard]] std::vector<MenuRow> menu_rows(Menu which) const
    {
        std::vector<MenuRow> rows;
        if (which == Menu::Plots) {
            for (size_t plot = 0; plot < plots.size(); ++plot) {
                rows.push_back({ .label = std::string(k_plot_names[plot]),
                    .checked = plots[plot],
                    .act = [plot](State& state) { state.show_plot(plot, !state.plots[plot]); },
                    .closes = false });
            }
            rows.push_back({ .label = "analysis", .checked = analysis_shown,
                .act = [](State& state) { state.show_analysis(!state.analysis_shown); }, .closes = true });
        } else if (which == Menu::Actions) {
            rows.push_back({ .label = "Stack", .checked = stack_shown,
                .act = [](State& state) { state.show_stack(!state.stack_shown); }, .closes = true });
            rows.push_back({ .label = "Render", .checked = render_open(),
                .act = [](State& state) { state.show_render(!state.render_open()); }, .closes = true });
            rows.push_back({ .label = "Regions", .checked = regions_shown,
                .act = [](State& state) { state.show_regions(!state.regions_shown); }, .closes = true });
            rows.push_back({ .label = "Apply", .checked = std::nullopt,
                .act = [](State& state) { static_cast<void>(state.apply()); }, .closes = true });
            rows.push_back({ .label = "Revert", .checked = std::nullopt,
                .act = [](State& state) { state.revert(); }, .closes = true });
        }
        return rows;
    }

    void drop_menu()
    {
        for (const uint32_t id : menu_ids) {
            Forma::destroy(*surface, id);
        }
        menu_ids.clear();
        menu_parts.clear();
    }

    void close_menu()
    {
        if (std::exchange(menu_open, Menu::None) != Menu::None) {
            rechrome = true;
        }
    }

    /** Whether the active source has both a time and a band of the spectrum selected, which is what an edit is made of. */
    [[nodiscard]] bool selection_editable() const
    {
        return active && active->selected && active->band;
    }

    /** Whether the selection is exactly the region taken, which is what "Unmark" would remove. */
    [[nodiscard]] bool marked_now() const
    {
        const auto here = active;
        if (!here || !here->taken || !here->selected || here->taken->second >= here->taken->first->regions.size()) {
            return false;
        }
        const auto& region = here->taken->first->regions[here->taken->second];
        return !region.start_coordinates.empty() && region.start_coordinates[0] == here->selected->first
            && region.end_coordinates[0] + 1 == here->selected->second;
    }

    /** The open menu, in rows under its button, over everything else. */
    void build_menu()
    {
        drop_menu();
        if (menu_open == Menu::None || !editor_tools) {
            return;
        }
        const auto rows = menu_rows(menu_open);
        float wide = 0.0F;
        for (const auto& row : rows) {
            wide = std::max(wide, metrics.width_of(row.label));
        }
        const float left = std::clamp(menu_left[menu_open == Menu::Plots ? 0 : 1], -1.0F + metrics.margin.x,
            1.0F - metrics.margin.x - wide);
        const float step = metrics.row + metrics.gap.y;
        const float top = toolbar_box(0.0F, 0.0F).min.y - metrics.gap.y;

        AudioPlayer::dress(*surface, menu_ids,
            { .min = { left - metrics.pad.x, top - step * static_cast<float>(rows.size()) - metrics.pad.y + metrics.gap.y },
                .max = { left + wide + metrics.pad.x, top + metrics.pad.y } },
            Common::palette().ground, 6.0F);
        float at = top;
        for (const auto& row : rows) {
            const Kinesis::AABB2D box { .min = { left, at - metrics.row }, .max = { left + wide, at } };
            AudioPlayer::button(*surface, metrics, menu_ids, box, row.label,
                [weak = self, act = row.act, closes = row.closes] {
                    if (const auto state = weak.lock(); state && !state->closed) {
                        act(*state);
                        if (closes) {
                            state->menu_open = Menu::None;
                        }
                        state->rechrome = true;
                    }
                },
                row.checked.value_or(false) ? Common::palette().chosen_edge : Common::palette().control);
            menu_parts.emplace_back(row.label, box);
            at -= step;
        }
    }

    [[nodiscard]] std::shared_ptr<Common::AnalysisView> make_analysis_view()
    {
        return std::make_shared<Common::AnalysisView>(*surface, offered_measures(),
            [weak = self]() -> std::shared_ptr<AudioSource> {
                const auto state = weak.lock();
                return state ? state->active : nullptr;
            },
            Common::AnalysisView::Events {
                .toggle = [weak = self](size_t index) {
                    if (const auto state = weak.lock(); state && !state->closed) {
                        state->toggle_measure(index);
                    }
                },
                .close = [weak = self] {
                    if (const auto state = weak.lock(); state && !state->closed) {
                        state->show_analysis(false);
                    }
                },
                .clear = [weak = self] {
                    if (const auto state = weak.lock(); state && !state->closed && state->active) {
                        state->active->curves.clear();
                        state->redraw_active();
                    }
                } });
    }

    [[nodiscard]] static std::vector<std::pair<std::string, std::string>> offered_measures()
    {
        std::vector<std::pair<std::string, std::string>> out;
        for (const auto& measure : audio_measures()) {
            out.emplace_back(std::string(measure.analyzer), std::string(measure.method));
        }
        return out;
    }

    /** Draw the method at an index for the active source, or take it away when it is drawn. */
    void toggle_measure(size_t index)
    {
        const auto here = active;
        if (!here || index >= audio_measures().size()) {
            return;
        }
        const Measure& measure = audio_measures()[index];
        const std::string name = std::format("{} {}", measure.analyzer, measure.method);
        if (const auto found = std::ranges::find_if(here->curves, [&](const auto& curves) { return curves->name == name; });
            found != here->curves.end()) {
            here->curves.erase(found);
        } else {
            static_cast<void>(add_measure(here, index));
        }
        redraw_active();
    }

    void show_stack(bool shown)
    {
        if (std::exchange(stack_shown, shown) != shown) {
            if (shown) {
                analysis_shown = false;
                regions_shown = false;
                edit_shown = false;
                render_shown = false;
            }
            rechrome = true;
        }
    }

    void show_analysis(bool shown)
    {
        if (std::exchange(analysis_shown, shown) != shown) {
            if (shown) {
                stack_shown = false;
                regions_shown = false;
                edit_shown = false;
                render_shown = false;
            }
            rechrome = true;
        }
    }

    // ---- render ----

    using RenderFile = std::tuple<std::string, Planar, double>;

    /**
     * Pieces of regions laid in one signal: those whose regions overlap are summed where they lie, and the rest
     * follow one another with no gap. The parts are in the order of their starts. Gives the signal and where each
     * piece begins in it, each tapered by @p crossfade frames at both ends, none for 0.
     */
    [[nodiscard]] static std::pair<Planar, std::vector<uint64_t>> overlapped(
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

    /** What a render of the regions of a group makes, by the settings, each with the name it is to have. */
    [[nodiscard]] static std::vector<RenderFile> region_files(const AudioSource& source, const Kakshya::RegionGroup& group,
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

    /**
     * What a render of lanes makes: each on its own, or all of them one after the other. Nothing, with the reason in
     * @p why, for lanes that cannot be joined because their channels or rates differ.
     */
    [[nodiscard]] static std::optional<std::vector<RenderFile>> lane_files(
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

    void say(std::string message)
    {
        note = std::move(message);
        describe();
    }

    /** Start writing each file, in the background, and say which were started. */
    std::vector<std::string> write_files(std::vector<RenderFile> files, const Common::SoundRenderConfig& config)
    {
        std::vector<std::string> paths;
        if (!options.io) {
            say("there is no IOManager to write with");
            return paths;
        }
        for (auto& [path, channels, rate] : files) {
            if (channels.empty() || channels.front().empty()) {
                continue;
            }
            Common::shape(channels, rate, config);
            options.io->write(std::shared_ptr<Kakshya::SoundStreamContainer>(stream_of(channels, rate)), path, Common::write_options(config));
            paths.push_back(path);
        }
        say(paths.empty() ? std::string("nothing was written")
                          : std::format("rendering {} file{}, the first {}", paths.size(), paths.size() == 1 ? "" : "s", paths.front()));
        return paths;
    }

    std::vector<std::string> render_regions(const std::shared_ptr<Kakshya::RegionGroup>& group, const Common::SoundRenderConfig& config)
    {
        const auto here = active;
        if (config.path.empty()) {
            say("set a path to render to");
            return {};
        }
        if (!here || !group) {
            say("choose a group of regions to render");
            return {};
        }
        auto files = region_files(*here, *group, config);
        if (files.empty()) {
            say("the group has no regions in this stream");
            return {};
        }
        return write_files(std::move(files), config);
    }

    /**
     * The render pane's "regions": the chosen group, by the render pane's own choices, a file for each region with
     * "separate", else one file laid as a new lane is made from them, with "overlap_add" and "crossfade".
     */
    void render_chosen()
    {
        const auto group = active ? active->chosen : nullptr;
        if (!group || group->regions.empty()) {
            say("choose a group under on");
            return;
        }
        static_cast<void>(render_regions(group, *render_settings));
    }

    std::vector<std::string> render_lanes(const std::vector<std::shared_ptr<AudioSource>>& asked, const Common::SoundRenderConfig& config)
    {
        if (config.path.empty()) {
            say("set a path to render to");
            return {};
        }
        std::vector<std::shared_ptr<AudioSource>> lanes;
        std::ranges::copy_if(asked, std::back_inserter(lanes), [this](const auto& lane) { return holds(lane); });
        std::string why;
        auto files = lane_files(lanes, config, why);
        if (!files) {
            say(why);
            return {};
        }
        return write_files(std::move(*files), config);
    }

    /** What every voice of the active source sounds, a file for each, or all of them one after the other. */
    std::vector<std::string> render_voices(const Common::SoundRenderConfig& config)
    {
        if (config.path.empty()) {
            say("set a path to render to");
            return {};
        }
        if (!active || active->voices.empty()) {
            say("there is no voice to render");
            return {};
        }
        std::vector<RenderFile> files;
        Planar whole;
        const size_t count = active->voices.size();
        for (size_t i = 0; i < count; ++i) {
            auto heard = active->render_voice(i, std::max(config.loop_count, 1U));
            if (!heard) {
                continue;
            }
            if (config.separate || count == 1) {
                files.emplace_back(count == 1 ? config.path : Common::render_name(config.path, std::format("voice {}", i + 1), i),
                    std::move(*heard), active->rate);
            } else if (whole.empty()) {
                whole = std::move(*heard);
            } else {
                const size_t width = std::max(whole.size(), heard->size());
                const size_t before = whole.front().size();
                const size_t added = heard->front().size();
                whole.resize(width, std::vector<double>(before, 0.0));
                for (size_t channel = 0; channel < width; ++channel) {
                    if (channel < heard->size()) {
                        whole[channel].insert(whole[channel].end(), (*heard)[channel].begin(), (*heard)[channel].end());
                    } else {
                        whole[channel].resize(before + added, 0.0);
                    }
                }
            }
        }
        if (!whole.empty()) {
            files.emplace_back(config.path, std::move(whole), active->rate);
        }
        if (files.empty()) {
            say("no voice has an output to render");
            return {};
        }
        Common::SoundRenderConfig shaped = config;
        shaped.loop_count = 1;
        return write_files(std::move(files), shaped);
    }

    /** The render pane's lanes: those ticked there, in the order held. */
    std::vector<std::string> render_picked_lanes()
    {
        std::vector<std::shared_ptr<AudioSource>> picked;
        std::ranges::copy_if(sources, std::back_inserter(picked), [](const auto& lane) { return lane->for_render; });
        if (picked.empty()) {
            say("tick the lanes to render under lanes");
            return {};
        }
        return render_lanes(picked, *render_settings);
    }

    /** The toolbar's Record: stops a recording, else opens the render pane, and once it is open records by its path. */
    void record_pressed()
    {
        if (recording) {
            stop_recording();
        } else if (render_open()) {
            record_now();
        } else {
            show_render(true);
        }
    }

    /** The render pane's record: stops a recording, else starts one by the pane's path. */
    void record_now()
    {
        if (recording) {
            stop_recording();
        } else if (render_settings->path.empty()) {
            say("set a path under render, then press record");
        } else {
            static_cast<void>(start_recording(*render_settings));
        }
    }

    /** Record what the engine is playing to the config's path, until stopped or its seconds have gone. */
    bool start_recording(const Common::SoundRenderConfig& config)
    {
        if (recording) {
            return false;
        }
        if (config.path.empty()) {
            say("set a path to record to");
            return false;
        }
        if (!options.io) {
            say("there is no IOManager to record with");
            return false;
        }
        const uint32_t id = options.io->capture_output(config.path, Common::write_options(config));
        if (id == 0) {
            say("the engine output could not be recorded");
            return false;
        }
        recording = id;
        recording_since = std::chrono::steady_clock::now();
        recording_seconds = config.seconds;
        recording_path = config.path;
        rechrome = true;
        say("recording to " + config.path);
        return true;
    }

    void stop_recording()
    {
        if (!recording) {
            return;
        }
        const uint32_t id = *std::exchange(recording, std::nullopt);
        if (options.io) {
            options.io->stop_audio_capture(id);
        }
        rechrome = true;
        if (closed) {
            note = "recorded " + recording_path;
        } else {
            say("recorded " + recording_path);
        }
    }

    [[nodiscard]] std::string render_signature() const
    {
        std::string out;
        for (const auto& lane : sources) {
            out += "|" + lane->name;
        }
        return out;
    }

    /** The render pane: the file and whether it is one or several, then the lanes to render and a recording. */
    [[nodiscard]] AccessorTree render_tree()
    {
        const auto field = [config = render_settings]<typename T>(std::string name, T Common::SoundRenderConfig::* member) {
            return Accessor::make<T>(
                [config, member]() -> std::optional<T> { return config.get()->*member; },
                [config, member](const T& value) { config.get()->*member = value; },
                std::move(name));
        };

        AccessorTree tree;
        tree.name = "render";
        tree.add(Accessor::make<std::string>(
            [weak = self]() -> std::optional<std::string> {
                const auto state = weak.lock();
                return state ? state->note : std::string {};
            },
            nullptr, "status"));
        tree.add(field("path", &Common::SoundRenderConfig::path));
        tree.add(field("separate", &Common::SoundRenderConfig::separate));

        auto codec = Accessor::make<std::string>(
            [config = render_settings]() -> std::optional<std::string> {
                return config->codec_id == AV_CODEC_ID_NONE ? std::string("from path") : std::string(avcodec_get_name(config->codec_id));
            },
            [config = render_settings](const std::string& name) {
                const AVCodecDescriptor* found = avcodec_descriptor_get_by_name(name.c_str());
                config->codec_id = found ? found->id : AV_CODEC_ID_NONE;
            },
            "codec");

        AccessorTree file { .name = "file" };
        file.add(std::move(codec));
        file.add(field("bit_depth", &Common::SoundRenderConfig::bit_depth));
        file.add(field("bit_rate", &Common::SoundRenderConfig::bit_rate));
        tree.trees.push_back(std::move(file));

        const auto tagged = [config = render_settings](std::string key) {
            const auto find = [](IO::ContainerTags& tags, const std::string& of) {
                return std::ranges::find(tags.entries, of, &std::pair<std::string, std::string>::first);
            };
            return Accessor::make<std::string>(
                [config, key, find]() -> std::optional<std::string> {
                    const auto at = find(config->tags, key);
                    return at == config->tags.entries.end() ? std::string {} : at->second;
                },
                [config, key, find](const std::string& value) {
                    const auto at = find(config->tags, key);
                    if (at != config->tags.entries.end()) {
                        value.empty() ? static_cast<void>(config->tags.entries.erase(at)) : static_cast<void>(at->second = value);
                    } else if (!value.empty()) {
                        config->tags.entries.emplace_back(key, value);
                    }
                },
                key);
        };
        AccessorTree tags { .name = "tags" };
        for (const char* key : { "title", "artist", "album", "genre", "date", "comment", "copyright", "encoded_by" }) {
            tags.add(tagged(key));
        }
        tree.trees.push_back(std::move(tags));

        AccessorTree shaping { .name = "shaping" };
        shaping.add(field("loop_count", &Common::SoundRenderConfig::loop_count));
        shaping.add(field("normalize", &Common::SoundRenderConfig::normalize));
        shaping.add(field("peak_db", &Common::SoundRenderConfig::peak_db));
        shaping.add(field("fade_in", &Common::SoundRenderConfig::fade_in));
        shaping.add(field("fade_out", &Common::SoundRenderConfig::fade_out));
        shaping.add(field("tail", &Common::SoundRenderConfig::tail));
        tree.trees.push_back(std::move(shaping));

        AccessorTree regions { .name = "regions" };
        regions.add(Accessor::make<std::string>(
            [weak = self]() -> std::optional<std::string> {
                const auto state = weak.lock();
                const auto group = state && state->active ? state->active->chosen : nullptr;
                return group ? (group->name.empty() ? std::string("group") : group->name) : std::string("none chosen, see on in the regions pane");
            },
            nullptr, "group"));
        regions.add(field("overlap_add", &Common::SoundRenderConfig::overlap_add));
        regions.add(field("crossfade", &Common::SoundRenderConfig::crossfade));
        tree.trees.push_back(std::move(regions));

        AccessorTree lanes { .name = "lanes" };
        std::vector<std::string> named;
        for (const auto& lane : sources) {
            std::string name = lane->name;
            for (size_t again = 2; std::ranges::find(named, name) != named.end(); ++again) {
                name = std::format("{} {}", lane->name, again);
            }
            named.push_back(name);
            lanes.add(Accessor::make<bool>(
                [weak = std::weak_ptr<AudioSource>(lane)]() -> std::optional<bool> {
                    const auto held = weak.lock();
                    return held ? std::optional<bool>(held->for_render) : std::nullopt;
                },
                [weak = std::weak_ptr<AudioSource>(lane)](const bool& on) {
                    if (const auto held = weak.lock()) {
                        held->for_render = on;
                    }
                },
                name));
        }
        tree.trees.push_back(std::move(lanes));

        AccessorTree record { .name = "recording" };
        record.add(field("seconds", &Common::SoundRenderConfig::seconds));
        tree.trees.push_back(std::move(record));

        render_laid = render_signature();
        return tree;
    }

    [[nodiscard]] std::shared_ptr<Common::ConfigView> make_render_view()
    {
        return std::make_shared<Common::ConfigView>(*surface, render_tree());
    }

    /** The render view's buttons, for the window it is shown in. */
    [[nodiscard]] std::vector<Common::ConfigAction> render_actions()
    {
        const auto act = [weak = self](void (*run)(State&)) {
            return [weak, run] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    run(*state);
                }
            };
        };
        return {
            { .name = "render regions", .run = act([](State& state) { state.render_chosen(); }) },
            { .name = "render lanes", .run = act([](State& state) { static_cast<void>(state.render_picked_lanes()); }) },
            { .name = "render voices", .run = act([](State& state) { static_cast<void>(state.render_voices(*state.render_settings)); }) },
            { .name = recording ? "stop recording" : "record", .run = act([](State& state) { state.record_now(); }) },
        };
    }

    [[nodiscard]] bool render_open() const
    {
        return render_shown || (render_window && render_window->open());
    }

    void show_render(bool shown)
    {
        if (surface && surface->window()) {
            if (!shown) {
                render_window.reset();
            } else if (!render_window || !render_window->open() || render_signature() != render_laid) {
                render_window = std::make_unique<Common::ConfigWindow>(render_tree(), render_actions(), "Render");
            }
            return;
        }
        if (std::exchange(render_shown, shown) != shown) {
            if (shown) {
                stack_shown = false;
                analysis_shown = false;
                regions_shown = false;
                edit_shown = false;
            }
            rechrome = true;
        }
    }

    /**
     * Draw the ground of a pane in a box, its title, a button for each of @p buttons from the right, and a close
     * icon. Gives where the pane's contents may begin, the height of the heading below the top.
     */
    float pane_heading(const Kinesis::AABB2D& box, const std::string& title,
        const std::vector<std::pair<std::string, void (*)(State&)>>& buttons, void (*close)(State&))
    {
        const auto& look = Common::palette();
        AudioPlayer::dress(*surface, fixed,
            { .min = { box.min.x - metrics.pad.x, box.min.y - metrics.pad.y }, .max = { box.max.x + metrics.pad.x, box.max.y + metrics.pad.y } },
            look.ground, 6.0F);
        const std::string cross = Portal::Text::icon_or(Portal::Text::Icon::Close, "x");
        const float square = metrics.width_of(cross);
        const Kinesis::AABB2D close_box { .min = { box.max.x - square, box.max.y - metrics.row }, .max = box.max };
        float names_end = close_box.min.x - metrics.gap.x;
        for (const auto& [caption, act] : buttons) {
            const float wide = metrics.width_of(caption);
            const Kinesis::AABB2D at { .min = { names_end - wide, box.max.y - metrics.row }, .max = { names_end, box.max.y } };
            AudioPlayer::button(*surface, metrics, fixed, at, caption, [weak = self, act] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    act(*state);
                }
            });
            names_end = at.min.x - metrics.gap.x;
        }
        AudioPlayer::label(*surface, metrics, fixed,
            { .min = { box.min.x, box.max.y - metrics.row }, .max = { names_end, box.max.y } }, title, look.heading);
        AudioPlayer::button(*surface, metrics, fixed, close_box, cross, [weak = self, close] {
            if (const auto state = weak.lock(); state && !state->closed) {
                close(*state);
            }
        });
        return box.max.y - metrics.row - metrics.gap.y;
    }

    /** Move the edge between the views and the column to where the pointer is, within what the window can hold. */
    void resize_panel(float x)
    {
        const float pixels = std::clamp((1.0F - metrics.margin.x - x - metrics.gap.x) / metrics.pixel.x,
            k_column_least, 0.95F / metrics.pixel.x);
        if (std::abs(pixels - panel_pixels) >= 1.0F) {
            panel_pixels = pixels;
            rechrome = true;
        }
    }

    void show_edit(bool shown)
    {
        if (std::exchange(edit_shown, shown) != shown) {
            if (shown) {
                stack_shown = false;
                analysis_shown = false;
                regions_shown = false;
                render_shown = false;
            }
            rechrome = true;
        }
    }

    [[nodiscard]] std::shared_ptr<Common::AnalysisView> make_edit_view()
    {
        const auto with = [weak = self](auto act) {
            return [weak, act](auto... given) {
                if (const auto state = weak.lock(); state && !state->closed) {
                    act(*state, given...);
                }
            };
        };
        return std::make_shared<Common::AnalysisView>(*surface, edit_offers().first,
            [weak = self]() -> std::shared_ptr<AudioSource> {
                const auto state = weak.lock();
                return state ? state->active : nullptr;
            },
            Common::AnalysisView::Events {
                .toggle = with([](State& state, size_t index) { state.toggle_pick(index); }),
                .close = with([](State& state) { state.show_edit(false); }),
                .add = with([](State& state) { static_cast<void>(state.add_picked()); }),
                .clear = with([](State& state) { state.edit_picks.clear(); }) },
            "edit",
            [weak = self](size_t index) {
                const auto state = weak.lock();
                return state && std::ranges::find(state->edit_picks, index) != state->edit_picks.end();
            });
    }

    void toggle_pick(size_t index)
    {
        if (const auto found = std::ranges::find(edit_picks, index); found != edit_picks.end()) {
            edit_picks.erase(found);
        } else if (index < edit_offers().second.size()) {
            edit_picks.push_back(index);
        }
    }

    /** The picked operations, in the order picked, as one row of the stack, which is then shown selected. */
    bool add_picked()
    {
        const auto here = active;
        const auto region = selection_region();
        if (!here || !region || edit_picks.empty()) {
            return false;
        }
        std::vector<Common::EditConfig> configs;
        for (const size_t pick : edit_picks) {
            configs.push_back(default_config(edit_offers().second[pick], *here, *region));
        }
        edit_picks.clear();
        if (!add_edit(*region, std::move(configs))) {
            return false;
        }
        new_row = here->stack.size() - 1;
        show_stack(true);
        return true;
    }

    void show_regions(bool shown)
    {
        if (std::exchange(regions_shown, shown) != shown) {
            if (shown) {
                stack_shown = false;
                analysis_shown = false;
                edit_shown = false;
                render_shown = false;
            }
            rechrome = true;
        }
    }

    /** The groups the picked operations can run on: those of the active source, but for the queued edits. */
    [[nodiscard]] std::vector<std::shared_ptr<Kakshya::RegionGroup>> runnable() const
    {
        std::vector<std::shared_ptr<Kakshya::RegionGroup>> out;
        if (active) {
            std::ranges::copy_if(active->groups, std::back_inserter(out),
                [this](const auto& group) { return group != active->queued; });
        }
        return out;
    }

    [[nodiscard]] std::string regions_signature() const
    {
        std::string out = std::format("{}", static_cast<const void*>(active.get()));
        for (const auto& group : runnable()) {
            out += std::format("|{}", group->name);
        }
        return out;
    }

    /** What the choice of a group is made of: the names are held for as long as the accessor is. */
    struct Choices {
        std::vector<std::shared_ptr<Kakshya::RegionGroup>> groups;
        std::vector<std::string> names;
        std::vector<std::string_view> views;
        std::vector<double> values;
    };

    /** A choice among "none" and the groups of the active source, which is the group its operations and renders run on. */
    [[nodiscard]] Accessor choose_group(std::string name)
    {
        auto choices = std::make_shared<Choices>();
        choices->groups = runnable();
        choices->names.emplace_back("none");
        for (const auto& group : choices->groups) {
            choices->names.push_back(group->name.empty() ? std::string("group") : group->name);
        }
        for (size_t i = 0; i < choices->names.size(); ++i) {
            choices->views.emplace_back(choices->names[i]);
            choices->values.push_back(static_cast<double>(i));
        }

        auto on = Accessor::make<uint32_t>(
            [weak = self, choices]() -> std::optional<uint32_t> {
                const auto state = weak.lock();
                if (!state) {
                    return std::nullopt;
                }
                const auto target = state->active ? state->active->chosen : nullptr;
                const auto found = std::ranges::find(choices->groups, target);
                return target && found != choices->groups.end() ? static_cast<uint32_t>(found - choices->groups.begin()) + 1U : 0U;
            },
            [weak = self, choices](const uint32_t& index) {
                if (const auto state = weak.lock(); state && state->active) {
                    state->active->chosen = index >= 1 && index <= choices->groups.size()
                        ? choices->groups[index - 1]
                        : std::shared_ptr<Kakshya::RegionGroup> {};
                }
            },
            std::move(name));
        on.facets.set(ControlType { .id = typeid(uint32_t), .number = false, .enumeration = true, .combines = false,
            .names = choices->views, .values = choices->values });
        return on;
    }

    [[nodiscard]] std::shared_ptr<Common::ConfigView> make_regions_view()
    {
        AccessorTree tree;
        tree.name = "run";
        tree.add(choose_group("on"));

        const auto field = [weak = self]<typename T>(std::string name, T State::* member) {
            return Accessor::make<T>(
                [weak, member]() -> std::optional<T> {
                    const auto state = weak.lock();
                    return state ? std::optional<T>(state.get()->*member) : std::nullopt;
                },
                [weak, member](const T& value) {
                    if (const auto state = weak.lock()) {
                        state.get()->*member = value;
                    }
                },
                std::move(name));
        };
        tree.add(field("each", &State::run_each));
        tree.add(field("in_place", &State::run_in_place));
        tree.add(field("overlap_add", &State::run_overlap_add));
        tree.add(field("crossfade", &State::run_crossfade));

        return std::make_shared<Common::ConfigView>(*surface, std::move(tree));
    }

    [[nodiscard]] std::vector<Common::ConfigAction> region_actions()
    {
        return { { .name = "apply", .run = [weak = self] {
                      if (const auto state = weak.lock(); state && !state->closed) {
                          static_cast<void>(state->apply_regions());
                      }
                  } } };
    }

    /** The operations view that runs on regions: its own window, else the one in the pane. Null before it was opened. */
    [[nodiscard]] std::shared_ptr<Common::OperationsView> regions_picks() const
    {
        return regions_operations_window ? regions_operations_window->view() : regions_operations;
    }

    /**
     * The operations view for the regions of the chosen group, apart from the one for the lane: a window of its own,
     * or on a surface with no window a picker folded in under the pane's values. A closed window hands over its picks.
     */
    std::shared_ptr<Common::OperationsView> open_regions_operations()
    {
        if (!surface) {
            return nullptr;
        }
        if (!surface->window()) {
            if (!regions_operations) {
                regions_operations = std::make_shared<Common::OperationsView>(*surface, options.operations, region_actions());
            }
            show_regions_operations(!regions_operations_shown);
            return regions_operations;
        }
        if (!regions_operations_window || !regions_operations_window->open()) {
            auto made = std::make_unique<Common::OperationsWindow>(options.operations, region_actions(), "Operations on regions");
            if (regions_operations_window) {
                made->view()->take_picks(*regions_operations_window->view());
            }
            regions_operations_window = std::move(made);
        }
        return regions_operations_window->view();
    }

    void show_regions_operations(bool shown)
    {
        if (std::exchange(regions_operations_shown, shown) != shown) {
            rechrome = true;
        }
    }

    /** What the regions pane's apply does: its picked operations on the regions of the chosen group of the active source. */
    std::shared_ptr<AudioSource> apply_regions()
    {
        const auto view = regions_picks();
        const auto group = active ? active->chosen : nullptr;
        if (!view || view->picked().empty()) {
            return nullptr;
        }
        if (!group || group->regions.empty()) {
            view->say("choose a group under on");
            return nullptr;
        }
        return apply_operation(group, view, run_each, run_in_place, run_overlap_add, run_crossfade);
    }

    [[nodiscard]] std::shared_ptr<Common::StackView> make_stack_view()
    {
        const auto with = [weak = self](auto act) {
            return [weak, act](auto... given) {
                if (const auto state = weak.lock(); state && !state->closed) {
                    act(*state, given...);
                }
            };
        };
        return std::make_shared<Common::StackView>(*surface,
            [weak = self]() -> std::shared_ptr<AudioSource> {
                const auto state = weak.lock();
                return state ? state->active : nullptr;
            },
            Common::StackView::Events {
                .to_here = with([](State& state, size_t row) { static_cast<void>(state.apply(row + 1)); }),
                .apply_all = with([](State& state) { static_cast<void>(state.apply()); }),
                .clear = with([](State& state) { state.revert(); }),
                .remove = with([](State& state, size_t row) { state.remove_row(row); }),
                .enable = with([](State& state, size_t row, bool on) { state.enable_row(row, on); }),
                .close = with([](State& state) { state.show_stack(false); }),
                .edit = with([](State& state) { state.show_edit(true); }),
            });
    }

    [[nodiscard]] std::shared_ptr<AudioPlayer> make_view(const std::shared_ptr<AudioSource>& source)
    {
        const auto with = [weak = self](auto act) {
            return [weak, act] {
                if (const auto state = weak.lock(); state && !state->closed) {
                    act(*state);
                }
            };
        };
        const auto on = [&with, held = std::weak_ptr<AudioSource>(source)](auto act) {
            return with([held, act](State& state) {
                if (const auto source = held.lock()) {
                    act(state, source);
                }
            });
        };
        AudioPlayer::Events events {
            .pressed = on([](State& state, const std::shared_ptr<AudioSource>& source) {
                state.close_menu();
                state.activate(source); }),
            .play = on([](State& state, const std::shared_ptr<AudioSource>& source) {
                state.activate(source);
                source->sounding() ? state.stop() : state.play();
            }),
            .switched = on([](State& state, const std::shared_ptr<AudioSource>& source) {
                state.set_editing(source, !source->editing);
                state.activate(source);
            }),
            .selected = with([](State& state) { state.describe(); }),
            .recapture = on([](State& state, const std::shared_ptr<AudioSource>& source) {
                state.activate(source);
                static_cast<void>(state.capture(source));
            }),
            .taken = with([](State& state) { state.open_records(); }),
            .sought = on([](State& state, const std::shared_ptr<AudioSource>& source) { state.scrub(source); }),
            .released = with([](State& state) { state.release_scrub(); }),
        };
        if (source->editing) {
            return std::make_shared<AudioEditor>(*surface, source, std::move(events), plots);
        }
        return std::make_shared<AudioPlayer>(*surface, source, std::move(events));
    }

    /** Make the views of the sources that fit, from first_shown. */
    void arrange()
    {
        const auto focus = surface->ctx().focused();
        const bool keyed = !focus || std::ranges::any_of(views, [&](const auto& one) { return one->owns(*focus); });
        for (const auto& one : views) {
            one->clear();
        }
        views.clear();

        const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y - metrics.pad.y;
        const float lowest = -1.0F + metrics.margin.y + metrics.pad.y;
        const float between = metrics.margin.y + 2.0F * metrics.pad.y;
        const float space = highest - lowest;

        std::vector<std::shared_ptr<AudioPlayer>> all;
        std::vector<float> least;
        for (const auto& source : sources) {
            all.push_back(make_view(source));
            least.push_back(all.back()->least_height());
        }
        const size_t count = all.size();
        if (count == 0) {
            first_shown = last_start = 0;
            describe();
            return;
        }

        last_start = count - 1;
        float used = least[last_start];
        while (last_start > 0 && used + between + least[last_start - 1] <= space) {
            used += between + least[--last_start];
        }
        first_shown = std::min(first_shown, last_start);

        size_t end = first_shown + 1;
        used = least[first_shown];
        float total = all[first_shown]->weight();
        while (end < count && used + between + least[end] <= space) {
            used += between + least[end];
            total += all[end]->weight();
            ++end;
        }

        const float spare = std::max(space - used, 0.0F);
        float top = highest;
        for (size_t i = first_shown; i < end; ++i) {
            const float height = std::min(least[i] + spare * all[i]->weight() / total, space);
            views.push_back(all[i]);
            all[i]->build(top, top - height, edge);
            bind(*all[i]);
            top -= height + between;
        }

        if (const auto here = keyed ? view_of(active) : nullptr) {
            surface->ctx().set_focus(here->backdrop());
        }
        describe();
    }

    void bind(const AudioPlayer& view)
    {
        const auto key = [this, &view](IO::Keys pressed, void (*act)(State&)) {
            surface->ctx().on_press(view.backdrop(), pressed, [weak = self, act](uint32_t) {
                if (const auto state = weak.lock(); state && !state->closed) {
                    act(*state);
                }
            });
        };
        key(IO::Keys::Escape, [](State& state) {
            if (state.menu_open != Menu::None) {
                state.close_menu();
            } else if (state.render_shown) {
                state.show_render(false);
            } else if (state.edit_shown) {
                state.show_edit(false);
            } else if (state.regions_shown) {
                state.show_regions(false);
            } else if (state.analysis_shown) {
                state.show_analysis(false);
            } else if (state.stack_shown) {
                state.show_stack(false);
            }
        });
        key(IO::Keys::LeftBracket, [](State& state) { static_cast<void>(state.select_edge(false, state.shifted())); });
        key(IO::Keys::RightBracket, [](State& state) { static_cast<void>(state.select_edge(true, state.shifted())); });
        key(static_cast<IO::Keys>('{'), [](State& state) { static_cast<void>(state.select_edge(false, true)); });
        key(static_cast<IO::Keys>('}'), [](State& state) { static_cast<void>(state.select_edge(true, true)); });
        key(IO::Keys::Space, [](State& state) {
            state.active&& state.active->sounding() ? state.stop() : state.play();
        });
        key(IO::Keys::L, [](State& state) {
            if (const auto here = state.view_of(state.active)) {
                here->toggle_loop();
            }
        });
        key(IO::Keys::E, [](State& state) {
            if (const auto here = state.active) {
                state.set_editing(here, !here->editing);
            }
        });
        key(IO::Keys::Z, [](State& state) { state.zoom_to_selection(); });
        key(IO::Keys::F, [](State& state) { static_cast<void>(state.focus()); });
        key(IO::Keys::N0, [](State& state) { state.show_all(); });
        key(IO::Keys::M, [](State& state) { state.mark(); });
        key(IO::Keys::Delete, [](State& state) { state.erase(); });
        key(IO::Keys::Enter, [](State& state) { static_cast<void>(state.apply()); });
        key(IO::Keys::Backspace, [](State& state) { state.revert(); });
        key(IO::Keys::N1, [](State& state) { state.show_plot(0, !state.plots[0]); });
        key(IO::Keys::N2, [](State& state) { state.show_plot(1, !state.plots[1]); });
        key(IO::Keys::N3, [](State& state) { state.show_plot(2, !state.plots[2]); });
        key(IO::Keys::PageUp, [](State& state) { state.scroll(-1); });
        key(IO::Keys::PageDown, [](State& state) { state.scroll(1); });
    }

    void describe()
    {
        if (!built) {
            return;
        }
        for (const auto& one : views) {
            one->set_active(one->source() == active);
        }
        std::string text;
        if (const auto here = active) {
            if (views.size() < sources.size()) {
                text = std::format("{}-{}/{}  ", first_shown + 1, first_shown + views.size(), sources.size());
            }
            if (here->selected) {
                text += std::format("{:.2f}-{:.2f} s", static_cast<double>(here->selected->first) / here->rate,
                    static_cast<double>(here->selected->second) / here->rate);
            }
            if (here->band) {
                const double hz = here->rate / Common::k_audio_window;
                text += std::format("  {:.0f}-{:.0f} Hz", static_cast<double>(here->band->first) * hz,
                    static_cast<double>(here->band->second) * hz);
            }
            if (here->queued && !here->queued->regions.empty()) {
                text += std::format("  {} queued", here->queued->regions.size());
            }
        }
        if (!note.empty()) {
            text += (text.empty() ? "" : "  ") + note;
        }
        AudioPlayer::relabel(*surface, metrics, status, toolbar_box(status_left, 1.0F - metrics.margin.x), text);
    }

    void start()
    {
        built = true;
        static_cast<void>(adopt());
        if (const auto found = std::ranges::find(sources, active); found != sources.end()) {
            first_shown = static_cast<size_t>(found - sources.begin());
        }
        chrome();
        arrange();
    }

    void tick()
    {
        if (closed) {
            return;
        }
        if (!built) {
            start();
            return;
        }
        if (recording && recording_seconds > 0.0
            && std::chrono::duration<double>(std::chrono::steady_clock::now() - recording_since).count() >= recording_seconds) {
            stop_recording();
        }
        const bool added = adopt();
        const auto extent = surface->extent();
        const bool resized = extent != built_extent && extent.x > 0 && extent.y > 0;
        if (unmarking != marked_now() || editable != selection_editable()) {
            rechrome = true;
        }
        const bool redone = std::exchange(rechrome, false) || resized || editor_tools != editing_active();
        if (redone) {
            chrome();
            rearrange = true;
        }
        const bool arranged = std::exchange(rearrange, false) || added;
        if (arranged) {
            arrange();
        }
        release_removed();
        if (menu_open == Menu::None || !editor_tools) {
            drop_menu();
        } else if (menu_ids.empty() || arranged || redone) {
            build_menu();
        }
        if (column) {
            column->follow();
        }
        if (stack_view && stack_shown && !column_shown) {
            stack_view->follow();
        }
        if (analysis_view && analysis_shown && !column_shown && !stack_shown) {
            analysis_view->follow();
        }
        if (edit_view && edit_shown && !column_shown) {
            edit_view->follow();
        }
        if (render_view && render_shown && !column_shown) {
            if (render_signature() != render_laid) {
                rechrome = true;
            } else {
                render_view->follow();
            }
        }
        if (regions_view && regions_shown && !column_shown) {
            if (regions_signature() != regions_laid) {
                rechrome = true;
            } else {
                regions_view->follow();
                if (regions_operations && regions_operations_shown) {
                    regions_operations->follow();
                }
            }
        }
        for (const auto& one : views) {
            if (one->follow()) {
                rearrange = true;
            }
        }
    }

    // ---- what can be asked ----

    void scroll(int by)
    {
        const auto next = static_cast<size_t>(std::clamp<int64_t>(
            static_cast<int64_t>(first_shown) + by, 0, static_cast<int64_t>(last_start)));
        if (next != first_shown) {
            first_shown = next;
            rearrange = true;
        }
    }

    void activate(const std::shared_ptr<AudioSource>& source)
    {
        if (!holds(source)) {
            return;
        }
        const bool changed = active != source;
        active = source;
        if (!built) {
            return;
        }
        if (!view_of(source)) {
            const auto found = std::ranges::find(sources, source);
            first_shown = static_cast<size_t>(found - sources.begin());
            arrange();
        }
        if (const auto here = view_of(source)) {
            surface->ctx().set_focus(here->backdrop());
        }
        if (changed) {
            describe();
        }
    }

    void set_editing(const std::shared_ptr<AudioSource>& source, bool editing)
    {
        if (!holds(source) || source->editing == editing) {
            return;
        }
        source->editing = editing;
        rearrange = true;
    }

    void redraw_active()
    {
        if (const auto here = view_of(active)) {
            here->draw();
        }
        describe();
    }

    void zoom_to_selection()
    {
        const auto here = active;
        if (!here || !here->selected) {
            return;
        }
        if (const auto view = view_of(active)) {
            view->zoom(*here->selected);
        } else {
            here->view = *here->selected;
        }
    }

    void show_all()
    {
        const auto here = active;
        if (!here) {
            return;
        }
        if (const auto view = view_of(active)) {
            view->show_all();
        } else {
            here->view = { 0, here->length };
        }
    }

    /** Move an edge of the selection to the pointer, of its time or of its band. */
    bool select_edge(bool end, bool band)
    {
        const auto view = view_of(active);
        return view && view->set_edge(end, band);
    }

    /** Whether Shift is held, which turns the bracket keys to the band. */
    [[nodiscard]] bool shifted() const
    {
        return has_flag(surface->ctx().modifiers(), IO::Modifiers::Shift);
    }

    [[nodiscard]] bool focus()
    {
        const auto view = view_of(active);
        return view && view->focus();
    }

    void set_visible(const std::shared_ptr<AudioSource>& source, size_t plot, bool visible)
    {
        if (!holds(source) || plot >= source->hidden.size() || source->hidden[plot] != visible) {
            return;
        }
        source->hidden[plot] = !visible;
        if (source->editing && view_of(source) && plots[plot]) {
            rearrange = true;
        }
    }

    void revert()
    {
        if (const auto here = active) {
            here->level.clear();
            here->target.clear();
            if (here->queued) {
                std::erase(here->groups, here->queued);
                here->queued.reset();
                here->taken.reset();
            }
            here->stack.clear();
            redraw_active();
        }
    }

    /** The channels with the pitch heard moved to the pitch drawn. */
    [[nodiscard]] static std::vector<std::vector<double>> pitch_moved(std::vector<std::vector<double>> out, const AudioSource& here)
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

    /** The channels multiplied by the level drawn. */
    [[nodiscard]] static std::vector<std::vector<double>> level_applied(std::vector<std::vector<double>> out, const AudioSource& here)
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

    /**
     * The active source through the first @p rows of its stack that are on, in order, into a new one.
     * Null when none of them is.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> apply(size_t rows = std::numeric_limits<size_t>::max())
    {
        const auto here = active;
        if (!here) {
            return nullptr;
        }
        here->reconcile_stack();
        const size_t last = std::min(rows, here->stack.size());

        const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
        std::vector<std::vector<double>> out;
        for (uint32_t channel = 0; channel < channels; ++channel) {
            out.push_back(samples_of(*here, channel));
        }

        size_t edits = 0;
        bool any = false;
        for (size_t row = 0; row < here->stack.size() && row < last; ++row) {
            const auto [kind, on] = here->stack[row];
            const size_t edit = kind == Common::AudioAction::Edit ? edits++ : 0;
            if (!on) {
                continue;
            }
            any = true;
            switch (kind) {
            case Common::AudioAction::Edit:
                out = edited(std::move(out), *here, std::span<const Kakshya::Region>(here->queued->regions).subspan(edit, 1));
                break;
            case Common::AudioAction::Pitch:
                out = pitch_moved(std::move(out), *here);
                break;
            case Common::AudioAction::Level:
                out = level_applied(std::move(out), *here);
                break;
            }
        }
        if (!any) {
            return nullptr;
        }
        return keep(here, out, "edit", true, std::nullopt);
    }

    template <typename Transformer, typename Config>
    [[nodiscard]] static Planar transformed(const Config& config, const Planar& given,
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

    /** The pitch heard in frames [first, end) of a source, as the contour a pitch synchronous operation follows, from its start. */
    static void follow_pitch(TemporalTransformerConfig& config, const AudioSource& here, size_t first, size_t end)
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

    /**
     * Each channel through every operation each region carries, in the order the row holds them. A selection gain
     * runs on the whole channel with the selection in its config, which is how it reaches past the stretch. Any
     * other operation runs on the stretch of samples alone and that stretch is replaced by what comes back, whatever
     * its length. The stretch of a spectral config is the one in the config, and of the others the region's.
     * A pitch synchronous operation with no contour follows the pitch heard in its stretch.
     */
    [[nodiscard]] static Planar edited(Planar out, const AudioSource& here, std::span<const Kakshya::Region> edits)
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

    /**
     * The region of the active source's time selection, the whole source when there is none, and of its band, every
     * bin when there is none. Nothing with neither.
     */
    [[nodiscard]] std::optional<Kakshya::Region> selection_region() const
    {
        const auto here = active;
        if (!here || (!here->selected && !here->band)) {
            return std::nullopt;
        }
        const Stretch time = here->selected.value_or(Stretch { 0, here->length });
        const Stretch bins = here->band.value_or(Stretch { 0, Common::k_audio_window / 2 + 1 });
        const double bin_hz = here->rate / Common::k_audio_window;
        return Kakshya::Region::spectral_span(time.first, time.second - 1, bins.first, bins.second - 1,
            here->band
                ? std::format("{:.0f}-{:.0f} Hz", static_cast<double>(bins.first) * bin_hz, static_cast<double>(bins.second) * bin_hz)
                : std::format("{:.2f}-{:.2f} s", static_cast<double>(time.first) / here->rate, static_cast<double>(time.second) / here->rate));
    }

    /** The settings of one operation of a transformer, by its class and value, ready for a region of the active source. */
    [[nodiscard]] static Common::EditConfig default_config(const std::pair<uint8_t, uint8_t>& code, const AudioSource& here,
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

    /** Put a row of these operations, which run in the order given, at the end of the stack. */
    bool add_edit(Kakshya::Region region, std::vector<Common::EditConfig> configs)
    {
        const auto here = active;
        if (!here || configs.empty()) {
            return false;
        }
        region.set(std::move(configs));

        here->reconcile_stack();
        if (!here->queued || std::ranges::find(here->groups, here->queued) == here->groups.end()) {
            here->queued = std::make_shared<Kakshya::RegionGroup>("edits");
            here->groups.push_back(here->queued);
        }
        here->queued->add_region(std::move(region));
        here->stack.emplace_back(Common::AudioAction::Edit, true);
        redraw_active();
        return true;
    }

    /** A row of the active source's selection and band, gained by @p inside and all the rest by @p outside. False without both. */
    bool edit(double inside, double outside)
    {
        const auto here = active;
        if (!here || !here->selected || !here->band) {
            return false;
        }
        auto region = *selection_region();
        std::vector<Common::EditConfig> configs { default_config({ 0, static_cast<uint8_t>(SpectralOperation::SELECTION_GAIN) }, *here, region) };
        const auto& gain = std::get<0>(configs.front());
        gain->inside_gain = inside;
        gain->outside_gain = outside;
        return add_edit(std::move(region), std::move(configs));
    }

    /** A row of these operations, as given, over the active source's selection and band. False with neither or none. */
    bool edit(std::vector<Common::EditConfig> configs)
    {
        auto region = selection_region();
        return region && add_edit(std::move(*region), std::move(configs));
    }

    void remove_row(size_t row)
    {
        if (const auto here = active) {
            here->drop_row(row);
            redraw_active();
        }
    }

    void enable_row(size_t row, bool on)
    {
        if (const auto here = active) {
            here->reconcile_stack();
            if (row < here->stack.size()) {
                here->stack[row].second = on;
                redraw_active();
            }
        }
    }

    void select_band(uint64_t first, uint64_t end)
    {
        if (const auto here = active) {
            here->band.reset();
            if (end > first && end <= Common::k_audio_window / 2 + 1) {
                here->band = Stretch { first, end };
            }
            describe();
        }
    }

    [[nodiscard]] std::shared_ptr<AudioSource> apply_operation()
    {
        const auto here = active;
        const auto view = picks();
        if (!here || !view || view->picked().empty()) {
            return nullptr;
        }
        const auto names = view->picked();
        const Stretch stretch = here->selected.value_or(Stretch { 0, here->length });
        const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
        const auto rate = static_cast<uint32_t>(here->rate);
        const bool first_only = view->takes_one_channel() && channels > 1;

        std::vector<std::vector<double>> given = channels_of(*here, stretch);
        if (first_only) {
            given.resize(1);
        }
        auto piece = std::make_shared<Kakshya::DynamicSoundStream>(rate, static_cast<uint32_t>(given.size()));
        piece->write_frames(std::vector<std::span<const double>>(given.begin(), given.end()), 0);

        const auto fail = [&](const std::string& why) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: '{}': {}", here->name, why);
            view->say(why);
        };

        std::any answer;
        try {
            const std::shared_ptr<Kakshya::SignalSourceContainer> container = piece;
            answer = view->run(std::any(ContainerIO { std::shared_ptr<Kakshya::SignalSourceContainer>(piece), container }));
        } catch (const std::exception& e) {
            fail(e.what());
            return nullptr;
        }

        std::shared_ptr<AudioSource> made;
        std::vector<std::string> told;
        const std::string& what = names.back();
        for (bool once = true; once; once = false) {
            if (const auto* found = std::any_cast<RegionGroupIO>(&answer)) {
                auto group = std::make_shared<Kakshya::RegionGroup>(found->data);
                std::erase_if(group->regions, [](const Kakshya::Region& region) {
                    return region.start_coordinates.empty() || region.end_coordinates.empty();
                });
                for (auto& region : group->regions) {
                    region.start_coordinates[0] += stretch.first;
                    region.end_coordinates[0] += stretch.first;
                }
                if (group->name.empty()) {
                    group->name = what;
                }
                told.push_back(std::format("{} found {} regions", what, group->regions.size()));
                if (!group->regions.empty()) {
                    here->groups.push_back(std::move(group));
                }
                redraw_active();
                continue;
            }
            std::vector<std::vector<double>> result;
            if (const auto* data = std::any_cast<DataIO>(&answer)) {
                for (const auto& variant : data->data) {
                    const auto values = Kakshya::convert_variant<double>(variant);
                    result.emplace_back(values.begin(), values.end());
                }
            } else if (const auto* rows = std::any_cast<Datum<std::vector<std::vector<double>>>>(&answer)) {
                result = rows->data;
            } else {
                const bool numbers = std::any_cast<Datum<Eigen::MatrixXd>>(&answer) != nullptr;
                const bool records = std::any_cast<Datum<Kakshya::CompositeArray>>(&answer) != nullptr;
                told.push_back(what + (numbers ? " is plotted in operations" : records ? " gave records, see results" : " gave something with no way to show it yet"));
                continue;
            }
            if (std::ranges::all_of(result, [](const auto& channel) { return channel.empty(); })) {
                told.push_back(what + " found nothing");
                continue;
            }

            made = splice(here, stretch, result, given.size(), what);
            if (!made) {
                fail(what + " left nothing");
                continue;
            }
            told.push_back("added " + made->name);
        }
        std::string said = first_only ? "on channel 0 only" : "";
        for (const auto& line : told) {
            said += (said.empty() ? "" : ". ") + line;
        }
        if (!said.empty()) {
            view->say(said);
        }
        return made;
    }

    /**
     * A new source of what was answered for a stretch of one: that stretch replaced
     * when the answer has as many channels as were given, otherwise the answer alone.
     * Null when under two frames would be left.
     */
    std::shared_ptr<AudioSource> splice(const std::shared_ptr<AudioSource>& here, const Stretch& stretch,
        const std::vector<std::vector<double>>& result, size_t as_given, const std::string& what)
    {
        const bool replaces = result.size() == as_given;
        std::vector<std::vector<double>> out;
        if (replaces) {
            const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
            for (uint32_t channel = 0; channel < channels; ++channel) {
                out.push_back(samples_of(*here, channel));
            }
        } else {
            out = result;
        }

        size_t length = 0;
        for (size_t channel = 0; !replaces && channel < out.size(); ++channel) {
            length = std::max(length, out[channel].size());
        }
        for (size_t channel = 0; replaces && channel < result.size(); ++channel) {
            auto& one = out[channel];
            const auto from = one.begin() + static_cast<std::ptrdiff_t>(stretch.first);
            const auto to = one.begin() + static_cast<std::ptrdiff_t>(stretch.second);
            const auto at = one.erase(from, to);
            one.insert(at, result[channel].begin(), result[channel].end());
            length = std::max(length, one.size());
        }
        if (length < 2) {
            return nullptr;
        }
        for (auto& channel : out) {
            channel.resize(length, 0.0);
        }

        const auto cut = length != here->length ? std::optional(stretch.first) : std::nullopt;
        return keep(here, out, what, replaces, cut);
    }

    /** A stretch of every channel of a source. */
    [[nodiscard]] static std::vector<std::vector<double>> channels_of(const AudioSource& source, const Stretch& stretch)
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

    /** Copy a source's groups to one made from it, without the regions that reach a cut. */
    static void hand_over(const AudioSource& from, AudioSource& to, std::optional<uint64_t> cut)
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
    }

    /** Hold channels made from a source as a new one beside it, drawn to its scales. */
    std::shared_ptr<AudioSource> keep(const std::shared_ptr<AudioSource>& here, const std::vector<std::vector<double>>& out,
        const std::string& what, bool carry, std::optional<uint64_t> cut)
    {
        auto made = std::make_shared<Kakshya::DynamicSoundStream>(
            static_cast<uint32_t>(here->rate), static_cast<uint32_t>(out.size()));
        made->write_frames(std::vector<std::span<const double>>(out.begin(), out.end()), 0);

        static_cast<void>(adopt());
        auto source = make_source(std::move(made), here->name + " " + what);
        if (carry) {
            hand_over(*here, *source, cut);
        }
        source->peak = here->peak;
        source->spectrum_peak = here->spectrum_peak;
        source->hidden = here->hidden;
        source->editing = here->editing;
        sources.push_back(source);
        active = source;
        first_shown = sources.size() - 1;
        rearrange = true;
        return source;
    }

    /** The frames [first, end) a region covers in time, or nothing when it has none or lies past the end. */
    [[nodiscard]] static std::optional<Stretch> stretch_of(const Kakshya::Region& region, uint64_t length)
    {
        if (region.start_coordinates.empty() || region.end_coordinates.empty()) {
            return std::nullopt;
        }
        const uint64_t first = region.start_coordinates[0];
        const uint64_t end = std::min(region.end_coordinates[0] + 1, length);
        return first < end ? std::optional<Stretch> { Stretch { first, end } } : std::nullopt;
    }

    /** Frames a stream holds. */
    [[nodiscard]] static uint64_t frames_in(const Kakshya::DynamicSoundStream& stream)
    {
        const uint64_t written = stream.is_circular() ? 0 : stream.get_write_head(0);
        return written > 0 ? written : stream.get_num_frames();
    }

    /** Frames [first, end) of every channel of a stream. */
    [[nodiscard]] static Planar read_frames(const Kakshya::DynamicSoundStream& stream, const Stretch& stretch)
    {
        Planar out(std::max(stream.get_num_channels(), 1U), std::vector<double>(stretch.second - stretch.first, 0.0));
        for (uint32_t channel = 0; channel < out.size(); ++channel) {
            stream.get_channel_frames(std::span<double>(out[channel]), channel, stretch.first);
        }
        return out;
    }

    /** Every region of a group that lies in the source, each with the channels it covers, in the group's order. */
    [[nodiscard]] static std::vector<std::pair<Stretch, Planar>> given_of(const AudioSource& source, const Kakshya::RegionGroup& group)
    {
        std::vector<std::pair<Stretch, Planar>> out;
        for (const auto& region : group.regions) {
            if (const auto stretch = stretch_of(region, source.length)) {
                out.emplace_back(*stretch, read_frames(*source.stream, *stretch));
            }
        }
        return out;
    }

    /** The pieces one after the other. */
    [[nodiscard]] static Planar joined(const std::vector<std::pair<Stretch, Planar>>& pieces)
    {
        Planar out(pieces.empty() ? 0 : pieces.front().second.size());
        for (const auto& [stretch, piece] : pieces) {
            for (size_t channel = 0; channel < out.size() && channel < piece.size(); ++channel) {
                out[channel].insert(out[channel].end(), piece[channel].begin(), piece[channel].end());
            }
        }
        return out;
    }

    [[nodiscard]] static std::shared_ptr<Kakshya::DynamicSoundStream> stream_of(const Planar& channels, double rate)
    {
        auto made = std::make_shared<Kakshya::DynamicSoundStream>(
            static_cast<uint32_t>(rate), static_cast<uint32_t>(channels.size()));
        made->write_frames(std::vector<std::span<const double>>(channels.begin(), channels.end()), 0);
        return made;
    }

    [[nodiscard]] static Planar planar_of(const DataIO& answer)
    {
        Planar out;
        for (const auto& variant : answer.data) {
            const auto values = Kakshya::convert_variant<double>(variant);
            out.emplace_back(values.begin(), values.end());
        }
        return out;
    }

    /** What was answered for regions, as regions of a stream of the pieces joined. */
    [[nodiscard]] static RegionGroupIO answered(const AudioSource& from, const std::vector<Stretch>& over,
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
                region.set(replaces, *stretch);
            }
            group.add_region(std::move(region));
            at += length;
        }
        const std::shared_ptr<Kakshya::SignalSourceContainer> held = stream_of(whole, from.rate);
        return RegionGroupIO { std::move(group), held };
    }

    /**
     * Copy the groups of a source to one made from it by writing pieces over stretches, edits being those
     * stretches in order and the length each piece has. A region after one moves by the difference, a region
     * of exactly a stretch takes the piece's length, and any other region that overlaps one is dropped.
     */
    static void carry_groups(const AudioSource& from, AudioSource& to, const std::vector<std::pair<Stretch, uint64_t>>& edits)
    {
        for (const auto& group : from.groups) {
            if (group == from.queued) {
                continue;
            }
            auto copy = std::make_shared<Kakshya::RegionGroup>(*group);
            std::vector<Kakshya::Region> kept;
            for (auto region : copy->regions) {
                if (!region.start_coordinates.empty() && !region.end_coordinates.empty()) {
                    const uint64_t first = region.start_coordinates[0];
                    const uint64_t end = region.end_coordinates[0] + 1;
                    int64_t shift = 0;
                    bool dropped = false;
                    bool resized = false;
                    for (const auto& [over, length] : edits) {
                        if (over.second <= first) {
                            shift += static_cast<int64_t>(length) - static_cast<int64_t>(over.second - over.first);
                            continue;
                        }
                        if (over.first >= end) {
                            break;
                        }
                        if (over.first == first && over.second == end) {
                            resized = true;
                            region.end_coordinates[0] = static_cast<uint64_t>(static_cast<int64_t>(first) + shift) + length - 1;
                        } else {
                            dropped = true;
                        }
                        break;
                    }
                    if (dropped) {
                        continue;
                    }
                    region.start_coordinates[0] = static_cast<uint64_t>(static_cast<int64_t>(first) + shift);
                    if (!resized) {
                        region.end_coordinates[0] = static_cast<uint64_t>(static_cast<int64_t>(end - 1) + shift);
                    }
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
    }

    /**
     * Hold what was answered for regions, as the caller chose: written over the stretches they replace, the pieces
     * summed where their regions lie, or the pieces joined one after the other. The length of what is made is what
     * the work gave. Null, with the reason logged, when the choice cannot be carried out.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> place(const std::shared_ptr<AudioSource>& from, const RegionGroupIO& answer,
        bool in_place, uint32_t crossfade, const std::string& what, bool overlap_add = false)
    {
        const auto fail = [&](const std::string& why) -> std::shared_ptr<AudioSource> {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: '{}': {}", from->name, why);
            return nullptr;
        };
        const auto pieces = std::dynamic_pointer_cast<Kakshya::DynamicSoundStream>(answer.get_container());
        const uint64_t held = pieces ? frames_in(*pieces) : 0;
        if (held < 2) {
            return fail("the answer holds no stream of pieces");
        }

        if (!in_place && !overlap_add) {
            const auto made = keep(from, read_frames(*pieces, { 0, held }), what, false, std::nullopt);
            made->groups.push_back(std::make_shared<Kakshya::RegionGroup>(answer.data));
            redraw_active();
            return made;
        }

        const uint32_t heard = std::max(pieces->get_num_channels(), 1U);
        std::vector<std::tuple<Stretch, Planar, Kakshya::Region>> parts;
        for (const auto& region : answer.data.regions) {
            const auto inside = stretch_of(region, held);
            if (!inside) {
                continue;
            }
            const auto* over = region.get(replaces);
            if (!over) {
                return fail("a region of the answer does not say where it came from, so it can only be placed as pieces one after the other");
            }
            if (over->first >= over->second) {
                return fail("a region of the answer names no frames of the source");
            }
            parts.emplace_back(*over, read_frames(*pieces, *inside), region);
        }
        if (parts.empty()) {
            return fail("the answer has no regions in its stream");
        }

        if (!in_place) {
            std::ranges::sort(parts, {}, [](const auto& part) { return std::get<0>(part).first; });
            std::vector<std::pair<Stretch, const Planar*>> laid_out;
            for (const auto& [over, piece, region] : parts) {
                laid_out.emplace_back(over, &piece);
            }
            const auto [mixed, offsets] = overlapped(laid_out, heard, crossfade);
            auto laid = std::make_shared<Kakshya::RegionGroup>(answer.data);
            laid->regions.clear();
            for (size_t i = 0; i < parts.size(); ++i) {
                auto& region = std::get<2>(parts[i]);
                const uint64_t length = std::get<1>(parts[i]).front().size();
                region.start_coordinates = { offsets[i], 0 };
                region.end_coordinates = { offsets[i] + length - 1, heard - 1 };
                laid->add_region(std::move(region));
            }
            if (mixed.empty() || mixed.front().size() < 2) {
                return fail("nothing would be left");
            }
            const auto made = keep(from, mixed, what, false, std::nullopt);
            made->groups.push_back(std::move(laid));
            redraw_active();
            return made;
        }

        const uint32_t wanted = std::max(from->stream->get_num_channels(), 1U);
        if (heard != wanted) {
            return fail(std::format("pieces of {} channels cannot be written over a source of {}", heard, wanted));
        }
        for (const auto& [over, piece, region] : parts) {
            if (over.second > from->length) {
                return fail("a region of the answer replaces frames that are not in the source");
            }
        }
        std::ranges::sort(parts, {}, [](const auto& part) { return std::get<0>(part).first; });
        for (size_t i = 1; i < parts.size(); ++i) {
            if (std::get<0>(parts[i]).first < std::get<0>(parts[i - 1]).second) {
                return fail("the regions overlap, so they cannot all be written in place");
            }
        }

        Planar out;
        for (uint32_t channel = 0; channel < wanted; ++channel) {
            out.push_back(samples_of(*from, channel));
        }
        std::vector<std::pair<Stretch, uint64_t>> edits;
        for (size_t i = parts.size(); i-- > 0;) {
            const auto& [over, piece, region] = parts[i];
            const uint64_t old_length = over.second - over.first;
            const uint64_t new_length = piece.front().size();
            const auto weight = new_length == old_length && crossfade > 0
                ? Kinesis::Discrete::trapezoid(old_length, crossfade)
                : std::vector<double> {};
            for (uint32_t channel = 0; channel < wanted; ++channel) {
                auto& one = out[channel];
                const auto at = static_cast<std::ptrdiff_t>(over.first);
                if (!weight.empty()) {
                    for (uint64_t k = 0; k < old_length; ++k) {
                        one[over.first + k] = one[over.first + k] * (1.0 - weight[k]) + piece[channel][k] * weight[k];
                    }
                } else {
                    one.erase(one.begin() + at, one.begin() + static_cast<std::ptrdiff_t>(over.second));
                    one.insert(one.begin() + at, piece[channel].begin(), piece[channel].end());
                }
            }
            edits.emplace_back(over, new_length);
        }
        std::ranges::reverse(edits);
        if (out.front().size() < 2) {
            return fail("nothing would be left");
        }

        const auto made = keep(from, out, what, false, std::nullopt);
        carry_groups(*from, *made, edits);
        redraw_active();
        return made;
    }

    /**
     * The regions of a group that lie in the source, as the operations are given them: over the channels
     * asked for, with the facets they carry and the source's own frames whatever coordinates they came with.
     */
    [[nodiscard]] static std::vector<Kakshya::Region> readable(const AudioSource& source, const Kakshya::RegionGroup& group, uint32_t channels)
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

    /**
     * Run the picked operations on the regions of a group of the active source. They are given a RegionGroupIO
     * over the source's own stream, so a class with a form for regions gets them as they are and any other the
     * samples of the regions joined, as in any chain. Channels answered are placed, regions answered become a
     * lane of the source, and anything else is shown where the operations are.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> apply_operation(const std::shared_ptr<Kakshya::RegionGroup>& over,
        const std::shared_ptr<Common::OperationsView>& view, bool each, bool in_place, bool overlap_add, uint32_t crossfade)
    {
        const auto here = active;
        if (!here || !view || view->picked().empty() || !over) {
            return nullptr;
        }
        const std::string what = view->picked().back();
        const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
        const bool first_only = view->takes_one_channel() && channels > 1;
        const auto fail = [&](const std::string& why) -> std::shared_ptr<AudioSource> {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: '{}': {}", here->name, why);
            view->say(why);
            return nullptr;
        };

        const auto regions = readable(*here, *over, first_only ? 1U : channels);
        if (regions.empty()) {
            return fail("the group has no regions in this stream");
        }
        std::vector<Stretch> stretches;
        for (const auto& region : regions) {
            stretches.emplace_back(region.start_coordinates[0], region.end_coordinates[0] + 1);
        }

        std::vector<Kakshya::RegionGroup> runs;
        for (size_t i = 0; i < (each ? regions.size() : 1); ++i) {
            auto run = *over;
            run.regions = each ? std::vector<Kakshya::Region> { regions[i] } : regions;
            run.current_region_index = 0;
            run.active_indices.clear();
            runs.push_back(std::move(run));
        }

        const std::shared_ptr<Kakshya::SignalSourceContainer> container = here->stream;
        std::vector<std::any> answers;
        for (const auto& run : runs) {
            try {
                answers.push_back(view->run(std::any(RegionGroupIO { run, container })));
            } catch (const std::exception& e) {
                return fail(e.what());
            }
        }

        const auto audio = [](const std::any& answer) -> std::optional<Planar> {
            if (const auto* data = std::any_cast<DataIO>(&answer)) {
                return planar_of(*data);
            }
            if (const auto* rows = std::any_cast<Datum<Planar>>(&answer)) {
                return rows->data;
            }
            return std::nullopt;
        };

        std::shared_ptr<AudioSource> made;
        if (audio(answers.front())) {
            std::vector<Planar> heard;
            for (const auto& answer : answers) {
                auto channels_given = audio(answer);
                if (!channels_given) {
                    return fail(what + " answered channels for one region and something else for another");
                }
                heard.push_back(std::move(*channels_given));
            }
            if (std::ranges::any_of(heard, [](const Planar& one) {
                    return std::ranges::all_of(one, [](const auto& channel) { return channel.empty(); });
                })) {
                return fail(what + " left nothing for a region");
            }
            try {
                made = place(here, answered(*here, stretches, heard, each, what), in_place, crossfade, what, overlap_add);
            } catch (const std::exception& e) {
                return fail(e.what());
            }
            uint64_t given = 0;
            for (const auto& stretch : stretches) {
                given += stretch.second - stretch.first;
            }
            uint64_t answered_frames = 0;
            for (const auto& one : heard) {
                answered_frames += one.empty() ? 0 : one.front().size();
            }
            view->say(made
                    ? std::format("added {}: {} frames of {} channels, from {} regions of {} frames, {} answered",
                          made->name, made->length, made->stream->get_num_channels(), stretches.size(), given, answered_frames)
                    : what + " was not placed, see the log");
            return made;
        }

        if (std::any_cast<RegionGroupIO>(&answers.front())) {
            auto found = std::make_shared<Kakshya::RegionGroup>(what);
            for (const auto& answer : answers) {
                const auto* group = std::any_cast<RegionGroupIO>(&answer);
                if (!group) {
                    return fail(what + " answered regions for one region and something else for another");
                }
                std::ranges::copy_if(group->data.regions, std::back_inserter(found->regions), [](const Kakshya::Region& region) {
                    return !region.start_coordinates.empty() && !region.end_coordinates.empty();
                });
            }
            view->say(std::format("{} found {} regions", what, found->regions.size()));
            if (!found->regions.empty()) {
                here->groups.push_back(std::move(found));
                redraw_active();
            }
            return nullptr;
        }

        const auto& last = answers.back();
        const bool numbers = std::any_cast<Datum<Eigen::MatrixXd>>(&last) != nullptr;
        const bool records = std::any_cast<Datum<Kakshya::CompositeArray>>(&last) != nullptr;
        std::string said = what + (numbers ? " is plotted in operations" : records ? " gave records, see results" : " gave something with no way to show it yet");
        if (answers.size() > 1) {
            said += std::format(", for the last of {} regions", answers.size());
        }
        view->say(said);
        return nullptr;
    }

    void mark()
    {
        const auto here = active;
        if (!here || !here->selected) {
            return;
        }
        const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
        if (!here->marked) {
            here->marked = std::make_shared<Kakshya::RegionGroup>("regions");
            here->groups.push_back(here->marked);
        }
        if (!here->chosen) {
            here->chosen = here->marked;
        }
        auto& regions = here->marked->regions;
        here->marked->add_region(Kakshya::Region::audio_span(here->selected->first, here->selected->second - 1, 0, channels - 1,
            std::format("region {}", regions.size() + 1)));
        here->taken.emplace(here->marked, regions.size() - 1);
        redraw_active();
    }

    void erase()
    {
        const auto here = active;
        if (!here || !here->taken) {
            return;
        }
        const auto [group, index] = *here->taken;
        here->taken.reset();
        if (index < group->regions.size()) {
            group->regions.erase(group->regions.begin() + static_cast<std::ptrdiff_t>(index));
        }
        if (group->regions.empty() && group != here->marked) {
            std::erase(here->groups, group);
            if (here->chosen == group) {
                here->chosen.reset();
            }
        }
        redraw_active();
    }

    /** A pipeline for each channel that has an output, channel n on output n, in place of what the source was auditioning. */
    [[nodiscard]] bool open_audition(AudioSource& source)
    {
        const auto on_scheduler = scheduler.lock();
        const auto manager = buffers.lock();
        if (!on_scheduler || !manager) {
            return false;
        }
        source.stop_audition();
        source.audition.clear();
        const uint32_t heard = std::min(std::max(source.stream->get_num_channels(), 1U), std::max(source.outputs, 1U));
        for (uint32_t channel = 0; channel < heard; ++channel) {
            auto made = std::make_shared<Kriya::SamplingPipeline>(source.stream, *manager, on_scheduler, channel,
                manager->get_buffer_size(Buffers::ProcessingToken::AUDIO_BACKEND));
            made->build();
            source.audition.push_back(std::move(made));
        }
        return true;
    }

    /**
     * From the position when there is one: to the end of the selection it lies in,
     * which a loop goes round, else to the end of the source. Otherwise the
     * selection, or what is shown.
     */
    void play()
    {
        const auto here = active;
        if (!here) {
            return;
        }
        Stretch stretch = here->selected.value_or(here->view);
        uint64_t from = stretch.first;
        if (const auto at = here->position) {
            if (!here->selected || *at < stretch.first || *at >= stretch.second) {
                stretch = { *at, here->length };
            }
            from = *at;
        }
        if (stretch.second <= from + 1) {
            return;
        }
        stop();
        if (!open_audition(*here)) {
            return;
        }
        for (size_t channel = 0; channel < here->audition.size(); ++channel) {
            auto slice = Kakshya::StreamSlice::from_frame_range(here->stream, from, stretch.second - 1);
            slice.source_channel = static_cast<uint32_t>(channel);
            slice.speed = here->speed;
            slice.scale = here->volume;
            const auto& pipeline = here->audition[channel];
            pipeline->load(0, std::move(slice));
            here->loop ? pipeline->play_continuous(0) : pipeline->play(0);
            pipeline->slice(0).region.start_coordinates[0] = stretch.first;
        }
    }

    /** Head for the source's position, heard on the way. What was playing plays again on release. */
    void scrub(const std::shared_ptr<AudioSource>& source)
    {
        if (!source->position) {
            return;
        }
        if (scrub_target && scrubbed.lock() == source) {
            *scrub_target = static_cast<double>(*source->position);
            return;
        }
        const bool resume = source->sounding();
        stop();
        if (!open_audition(*source)) {
            return;
        }
        resume_after_scrub = resume;
        scrubbed = source;
        scrub_target = std::make_shared<double>(static_cast<double>(*source->position));
        for (size_t channel = 0; channel < source->audition.size(); ++channel) {
            auto slice = Kakshya::StreamSlice::from_frame_range(source->stream, 0, source->length - 1);
            slice.source_channel = static_cast<uint32_t>(channel);
            slice.scale = source->volume;
            slice.with_time_map(scrub_map(scrub_target));
            source->audition[channel]->load(0, std::move(slice));
            source->audition[channel]->play(0);
        }
    }

    void release_scrub()
    {
        if (!scrub_target) {
            return;
        }
        const bool resume = resume_after_scrub;
        stop();
        if (resume) {
            play();
        }
    }

    void end_scrub()
    {
        if (const auto source = scrubbed.lock(); scrub_target && source) {
            source->stop_audition();
        }
        scrub_target.reset();
        resume_after_scrub = false;
    }

    void stop()
    {
        end_scrub();
        if (const auto here = active) {
            here->stop_audition();
        }
    }

    void stop_all()
    {
        end_scrub();
        for (const auto& source : sources) {
            source->stop_audition();
            source->stop_voices();
        }
    }

    void close()
    {
        if (closed) {
            return;
        }
        stop_all();
        stop_recording();
        closed = true;
        captures.clear();
        spawned.clear();
        records_window.reset();
        for (const auto& source : sources) {
            source->map_windows.clear();
        }
        if (!surface || !Forma::is_initialized()) {
            return;
        }
        for (const auto& one : views) {
            one->clear();
        }
        views.clear();
        release_removed();
        drop_menu();
        operations_window.reset();
        if (column) {
            column->clear();
            column.reset();
        }
        if (stack_view) {
            stack_view->clear();
            stack_view.reset();
        }
        if (analysis_view) {
            analysis_view->clear();
            analysis_view.reset();
        }
        if (render_view) {
            render_view->clear();
            render_view.reset();
        }
        if (edit_view) {
            edit_view->clear();
            edit_view.reset();
        }
        if (regions_view) {
            regions_view->clear();
            regions_view.reset();
        }
        if (panel_divider) {
            Forma::destroy(*surface, *std::exchange(panel_divider, std::nullopt));
        }
        regions_operations_window.reset();
        render_window.reset();
        if (regions_operations) {
            regions_operations->clear();
            regions_operations.reset();
        }
        for (const uint32_t id : fixed) {
            Forma::destroy(*surface, id);
        }
        fixed.clear();
        Forma::destroy(*surface, anchor);
    }
};

namespace {

    Forma::Surface open_window(const VoicedOptions& options)
    {
        if (!Forma::is_initialized()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "VoicedWorkflow needs Portal::Forma running");
        }
        static uint64_t next {};
        const uint64_t number = next++;
        const std::string title = number ? std::format("{} ({})", options.title, number + 1) : options.title;
        return Forma::create_surface(
            Core::WindowCreateInfo { .title = title, .width = options.width, .height = options.height },
            std::format("voiced_{}", number));
    }

}

VoicedWorkflow::VoicedWorkflow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    VoicedOptions options)
    : m_state(std::make_shared<State>(scheduler, buffer_manager, std::move(options)))
{
    m_state->self = m_state;
}

VoicedWorkflow::VoicedWorkflow(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    Portal::Forma::Surface surface,
    VoicedOptions options)
    : VoicedWorkflow(scheduler, buffer_manager, std::move(options))
{
    show(std::move(surface));
}

void VoicedWorkflow::show()
{
    if (!m_state->surface) {
        show(open_window(m_state->options));
    }
}

void VoicedWorkflow::show(Portal::Forma::Surface surface)
{
    if (!Forma::is_initialized()) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "VoicedWorkflow: a view needs Portal::Forma running");
    }
    if (m_state->surface) {
        return;
    }
    m_state->surface.emplace(std::move(surface));
    m_state->anchor = m_state->surface->layer().add(Forma::Element {}.with_name("voiced_view").non_interactive()).id();
    Forma::bridge().spawn_sync(m_state->surface->layer(), m_state->anchor,
        [weak = std::weak_ptr<State>(m_state)] {
            if (const auto state = weak.lock()) {
                state->tick();
            }
        });
}

bool VoicedWorkflow::has_view() const { return m_state->surface.has_value(); }

VoicedWorkflow::~VoicedWorkflow()
{
    m_state->close();
}

std::shared_ptr<Common::AudioSource> VoicedWorkflow::add(std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name)
{
    auto source = m_state->make_source(std::move(stream), std::move(name));
    if (!m_state->surface) {
        if (!m_state->active) {
            m_state->active = source;
        }
        m_state->sources.push_back(source);
        return source;
    }
    if (!m_state->incoming.push(std::shared_ptr<AudioSource>(source))) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: too many streams added within one frame, '{}' is lost", source->name);
        return nullptr;
    }
    return source;
}

bool VoicedWorkflow::remove(const std::shared_ptr<Common::AudioSource>& source) { return m_state->remove(source); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::add(const ContainerIO& answer, std::string name)
{
    return add(std::dynamic_pointer_cast<Kakshya::DynamicSoundStream>(answer.data), std::move(name));
}

DataIO VoicedWorkflow::samples(const std::shared_ptr<Common::AudioSource>& source, std::optional<Stretch> over) const
{
    if (!m_state->holds(source)) {
        return {};
    }
    const Stretch stretch = over.value_or(Stretch { 0, source->length });
    const uint64_t end = std::min(stretch.second, source->length);
    if (stretch.first >= end) {
        return {};
    }
    const auto channels = State::channels_of(*source, { stretch.first, end });
    std::shared_ptr<Kakshya::DynamicSoundStream> held = source->stream;
    if (stretch.first > 0 || end < source->length) {
        held = std::make_shared<Kakshya::DynamicSoundStream>(
            static_cast<uint32_t>(source->rate), static_cast<uint32_t>(channels.size()));
        held->write_frames(std::vector<std::span<const double>>(channels.begin(), channels.end()), 0);
    }
    return DataIO { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()),
        std::shared_ptr<Kakshya::SignalSourceContainer>(held) };
}

std::shared_ptr<Common::AudioSource> VoicedWorkflow::splice(const std::shared_ptr<Common::AudioSource>& from,
    const DataIO& answer, const std::string& name, std::optional<Stretch> over)
{
    if (!m_state->holds(from)) {
        return nullptr;
    }
    const Stretch stretch = over.value_or(Stretch { 0, from->length });
    const uint64_t end = std::min(stretch.second, from->length);
    std::vector<std::vector<double>> result;
    for (const auto& variant : answer.data) {
        const auto values = Kakshya::convert_variant<double>(variant);
        result.emplace_back(values.begin(), values.end());
    }
    if (stretch.first >= end || std::ranges::all_of(result, [](const auto& channel) { return channel.empty(); })) {
        return nullptr;
    }
    return m_state->splice(from, { stretch.first, end }, result, std::max(from->stream->get_num_channels(), 1U), name);
}

std::vector<DataIO> VoicedWorkflow::samples(const std::shared_ptr<Common::AudioSource>& source,
    const std::shared_ptr<Kakshya::RegionGroup>& group, bool each) const
{
    if (!m_state->holds(source) || !group) {
        return {};
    }
    const auto given = State::given_of(*source, *group);
    if (given.empty()) {
        return {};
    }
    const auto datum = [&source](const Planar& channels) {
        return DataIO { std::vector<Kakshya::DataVariant>(channels.begin(), channels.end()),
            std::shared_ptr<Kakshya::SignalSourceContainer>(State::stream_of(channels, source->rate)) };
    };
    std::vector<DataIO> out;
    if (each) {
        for (const auto& [stretch, piece] : given) {
            out.push_back(datum(piece));
        }
    } else {
        out.push_back(datum(State::joined(given)));
    }
    return out;
}

RegionGroupIO VoicedWorkflow::answered(const std::shared_ptr<Common::AudioSource>& source,
    const std::shared_ptr<Kakshya::RegionGroup>& group, const std::vector<DataIO>& answers,
    bool each, const std::string& name) const
{
    if (!m_state->holds(source) || !group) {
        return {};
    }
    std::vector<Stretch> over;
    for (const auto& region : group->regions) {
        if (const auto stretch = State::stretch_of(region, source->length)) {
            over.push_back(*stretch);
        }
    }
    std::vector<Planar> heard;
    for (const auto& answer : answers) {
        heard.push_back(State::planar_of(answer));
    }
    return State::answered(*source, over, heard, each, name);
}

std::shared_ptr<Common::AudioSource> VoicedWorkflow::place(const std::shared_ptr<Common::AudioSource>& source,
    const RegionGroupIO& answer, bool in_place, uint32_t crossfade, const std::string& name, bool overlap_add)
{
    return m_state->holds(source) ? m_state->place(source, answer, in_place, crossfade, name, overlap_add) : nullptr;
}

std::shared_ptr<Common::CaptureSubject> VoicedWorkflow::capture(const std::shared_ptr<Common::AudioSource>& replacing)
{
    return m_state->capture(replacing);
}

std::vector<std::shared_ptr<Common::AudioSource>> VoicedWorkflow::sources() const { return m_state->sources; }

void VoicedWorkflow::activate(const std::shared_ptr<Common::AudioSource>& source) { m_state->activate(source); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::active() const { return m_state->active; }

void VoicedWorkflow::set_editing(const std::shared_ptr<Common::AudioSource>& source, bool editing) { m_state->set_editing(source, editing); }

std::optional<VoicedWorkflow::Stretch> VoicedWorkflow::selection() const
{
    const auto here = m_state->active;
    return here ? here->selected : std::nullopt;
}

void VoicedWorkflow::select(uint64_t first, uint64_t end)
{
    const auto here = m_state->active;
    if (!here) {
        return;
    }
    end = std::min(end, here->length);
    here->selected = end > first ? std::optional<Stretch> { { first, end } } : std::nullopt;
    if (here->selected) {
        here->position.reset();
    }
    if (const auto view = m_state->view_of(here)) {
        view->show_selection();
    }
    m_state->describe();
}

VoicedWorkflow::Stretch VoicedWorkflow::shown() const
{
    const auto here = m_state->active;
    return here ? here->view : Stretch {};
}

void VoicedWorkflow::zoom_to_selection() { m_state->zoom_to_selection(); }

void VoicedWorkflow::show_all() { m_state->show_all(); }

void VoicedWorkflow::show_plot(VoicedPlot plot, bool shown) { m_state->show_plot(static_cast<size_t>(plot), shown); }

bool VoicedWorkflow::plot_shown(VoicedPlot plot) const { return m_state->plots[static_cast<size_t>(plot)]; }

void VoicedWorkflow::set_visible(const std::shared_ptr<Common::AudioSource>& source, VoicedPlot plot, bool visible)
{
    m_state->set_visible(source, static_cast<size_t>(plot), visible);
}

bool VoicedWorkflow::visible(const std::shared_ptr<Common::AudioSource>& source, VoicedPlot plot) const
{
    const auto index = static_cast<size_t>(plot);
    return m_state->holds(source) && source->editing && m_state->plots[index] && !source->hidden[index];
}

bool VoicedWorkflow::focus() { return m_state->focus(); }

void VoicedWorkflow::draw_level(uint64_t from, double from_gain, uint64_t to, double to_gain)
{
    if (const auto here = m_state->active) {
        here->level.stroke(from, std::clamp(from_gain, 0.0, 2.0), to, std::clamp(to_gain, 0.0, 2.0));
        here->reconcile_stack();
        m_state->redraw_active();
    }
}

void VoicedWorkflow::draw_pitch(uint64_t from, double from_hz, uint64_t to, double to_hz)
{
    if (const auto here = m_state->active; here && from_hz > 0.0 && to_hz > 0.0) {
        here->target.stroke(from, std::log2(from_hz), to, std::log2(to_hz));
        here->reconcile_stack();
        m_state->redraw_active();
    }
}

void VoicedWorkflow::revert() { m_state->revert(); }

std::optional<Stretch> VoicedWorkflow::band() const
{
    const auto here = m_state->active;
    return here ? here->band : std::nullopt;
}

void VoicedWorkflow::select_band(uint64_t first, uint64_t end) { m_state->select_band(first, end); }

std::vector<std::pair<Common::AudioAction, bool>> VoicedWorkflow::stack() const
{
    const auto here = m_state->active;
    if (!here) {
        return {};
    }
    here->reconcile_stack();
    return here->stack;
}

bool VoicedWorkflow::edit(double inside_gain, double outside_gain)
{
    return m_state->edit(inside_gain, outside_gain);
}

bool VoicedWorkflow::edit(std::vector<Common::EditConfig> configs)
{
    return m_state->edit(std::move(configs));
}

void VoicedWorkflow::show_edit(bool shown) { m_state->show_edit(shown); }

bool VoicedWorkflow::edit_shown() const { return m_state->edit_shown; }

std::shared_ptr<Common::AnalysisView> VoicedWorkflow::edit_panel() const
{
    return m_state->edit_shown && !m_state->column_shown ? m_state->edit_view : nullptr;
}

std::vector<std::string> VoicedWorkflow::render_regions(const std::shared_ptr<Kakshya::RegionGroup>& group,
    const Common::SoundRenderConfig& config)
{
    return m_state->render_regions(group, config);
}

std::vector<std::string> VoicedWorkflow::render_voices(const Common::SoundRenderConfig& config)
{
    return m_state->render_voices(config);
}

std::vector<std::string> VoicedWorkflow::render_lanes(const std::vector<std::shared_ptr<Common::AudioSource>>& lanes,
    const Common::SoundRenderConfig& config)
{
    return m_state->render_lanes(lanes, config);
}

bool VoicedWorkflow::record(const Common::SoundRenderConfig& config) { return m_state->start_recording(config); }

void VoicedWorkflow::stop_recording() { m_state->stop_recording(); }

bool VoicedWorkflow::recording() const { return m_state->recording.has_value(); }

std::shared_ptr<Common::SoundRenderConfig> VoicedWorkflow::render_config() const { return m_state->render_settings; }

void VoicedWorkflow::show_render(bool shown) { m_state->show_render(shown); }

bool VoicedWorkflow::render_shown() const { return m_state->render_shown; }

std::shared_ptr<Common::ConfigView> VoicedWorkflow::render_panel() const
{
    return m_state->render_shown && !m_state->column_shown ? m_state->render_view : nullptr;
}

std::optional<Kinesis::AABB2D> VoicedWorkflow::toolbar_area(std::string_view part) const
{
    for (const auto* parts : { &m_state->toolbar_parts, &m_state->menu_parts }) {
        for (const auto& [name, box] : *parts) {
            if (name == part) {
                return box;
            }
        }
    }
    return std::nullopt;
}

void VoicedWorkflow::show_stack(bool shown) { m_state->show_stack(shown); }

void VoicedWorkflow::show_analysis(bool shown) { m_state->show_analysis(shown); }

bool VoicedWorkflow::analysis_shown() const { return m_state->analysis_shown; }

std::shared_ptr<Common::AnalysisView> VoicedWorkflow::analysis_panel() const
{
    return m_state->analysis_shown && !m_state->stack_shown && !m_state->column_shown ? m_state->analysis_view : nullptr;
}

void VoicedWorkflow::show_regions(bool shown) { m_state->show_regions(shown); }

bool VoicedWorkflow::regions_shown() const { return m_state->regions_shown; }

std::shared_ptr<Common::ConfigView> VoicedWorkflow::regions_panel() const
{
    return m_state->regions_shown && !m_state->column_shown ? m_state->regions_view : nullptr;
}

bool VoicedWorkflow::stack_shown() const { return m_state->stack_shown; }

std::shared_ptr<Common::StackView> VoicedWorkflow::stack_panel() const
{
    return m_state->stack_shown && !m_state->column_shown ? m_state->stack_view : nullptr;
}

void VoicedWorkflow::remove_row(size_t row) { m_state->remove_row(row); }

void VoicedWorkflow::enable_row(size_t row, bool on) { m_state->enable_row(row, on); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply(size_t rows) { return m_state->apply(rows); }

std::vector<std::pair<std::string, std::string>> VoicedWorkflow::measures() const
{
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& measure : audio_measures()) {
        out.emplace_back(measure.analyzer, measure.method);
    }
    return out;
}

std::shared_ptr<Common::AudioCurves> VoicedWorkflow::add_measure(const std::shared_ptr<Common::AudioSource>& source, size_t index)
{
    return m_state->add_measure(source, index);
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::operations() { return m_state->open_operations(); }

void VoicedWorkflow::close_operations() { m_state->close_operations(); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply_operation() { return m_state->apply_operation(); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply_operation(const std::shared_ptr<Kakshya::RegionGroup>& over,
    bool each, bool in_place, uint32_t crossfade, bool overlap_add)
{
    return m_state->apply_operation(over, m_state->regions_picks(), each, in_place, overlap_add, crossfade);
}

std::shared_ptr<Common::OperationsView> VoicedWorkflow::regions_operations() const
{
    return m_state->regions_picks();
}

AccessorTree VoicedWorkflow::records() const { return m_state->records(); }

void VoicedWorkflow::mark() { m_state->mark(); }

void VoicedWorkflow::erase() { m_state->erase(); }

std::vector<std::pair<uint64_t, double>> VoicedWorkflow::pitch(const std::shared_ptr<Common::AudioSource>& source) const
{
    std::vector<std::pair<uint64_t, double>> out;
    if (m_state->holds(source)) {
        for (size_t i = 0; i < source->pitch_at.size(); ++i) {
            out.emplace_back(source->pitch_at[i], source->pitch_sure[i] >= Common::k_pitch_sure ? source->pitch_hz[i] : 0.0);
        }
    }
    return out;
}

void VoicedWorkflow::play() { m_state->play(); }

void VoicedWorkflow::stop() { m_state->stop(); }

void VoicedWorkflow::stop_all() { m_state->stop_all(); }

bool VoicedWorkflow::playing() const
{
    const auto here = m_state->active;
    return here && here->sounding();
}

std::shared_ptr<Common::AudioPlayer> VoicedWorkflow::view(const std::shared_ptr<Common::AudioSource>& source) const
{
    return m_state->view_of(source);
}

Portal::Forma::Surface& VoicedWorkflow::surface()
{
    if (!m_state->surface) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "VoicedWorkflow: there is no view, show() makes one");
    }
    return *m_state->surface;
}

} // namespace MayaFlux::Yantra::Voiced
