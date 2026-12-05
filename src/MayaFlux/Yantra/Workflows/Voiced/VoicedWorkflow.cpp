#include "VoicedWorkflow.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/GlobalGraphicsInfo.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Paper.hpp"
#include "MayaFlux/Portal/Forma/Tend.hpp"
#include "MayaFlux/Transitive/Memory/PendingQueue.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"
#include "MayaFlux/Yantra/Analyzers/EnergyAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PhonemeAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/SpectralAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/StatisticalAnalyzer.hpp"
#include "MayaFlux/Yantra/Analyzers/WaveformAnalyzer.hpp"
#include "MayaFlux/Yantra/Extractors/SpeechSegmenter.hpp"
#include "MayaFlux/Yantra/Transformers/TemporalTransformer.hpp"
#include "MayaFlux/Yantra/Workflows/Common/AudioEditor.hpp"
#include "MayaFlux/Yantra/Workflows/Common/CaptureView.hpp"
#include "MayaFlux/Yantra/Workflows/Common/OperationsView.hpp"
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
    constexpr size_t k_plots = 3;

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

    /** A rising line, for the button that adds a plot. */
    constexpr std::array<glm::vec2, 8> k_plot_shape { {
        { -0.9F, -0.8F },
        { -0.35F, 0.2F },
        { 0.1F, -0.2F },
        { 0.9F, 0.85F },
        { 0.9F, 0.3F },
        { 0.12F, -0.72F },
        { -0.33F, -0.32F },
        { -0.6F, -0.8F },
    } };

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

    std::unique_ptr<Common::OperationsWindow> operations_window;
    std::shared_ptr<Common::OperationsView> column; ///< The operations on a surface with no window
    bool column_shown { false };

    /** Each with the source it was opened to capture again, if any. */
    std::vector<std::pair<std::weak_ptr<AudioSource>, std::unique_ptr<Common::CaptureWindow>>> captures;
    std::vector<std::shared_ptr<AudioSource>> removed; ///< Released once no view draws them
    std::vector<std::unique_ptr<VoicedWorkflow>> spawned; ///< Made by "new Voiced"
    std::unique_ptr<Common::TreeWindow> records_window; ///< Of the region pressed last
    std::shared_ptr<double> scrub_target; ///< The frame a scrub heads for, while a plot is held
    std::weak_ptr<AudioSource> scrubbed;
    bool resume_after_scrub { false };

    std::vector<uint32_t> picker; ///< The list of what can be plotted, while it is open
    bool picking { false };
    float picker_left { 0.0F };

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

    void drop_picker()
    {
        for (const uint32_t id : picker) {
            Forma::destroy(*surface, id);
        }
        picker.clear();
    }

    /** A column for each analyzer, its methods under its name, over the views. */
    void build_picker()
    {
        drop_picker();
        const auto& offered = audio_measures();
        std::vector<std::pair<size_t, size_t>> columns;
        std::vector<float> wide;
        for (size_t i = 0; i < offered.size(); ++i) {
            if (offered[i].column >= columns.size()) {
                columns.emplace_back(i, i);
                wide.push_back(metrics.width_of(std::string(offered[i].analyzer)));
            }
            columns.back().second = i + 1;
            wide.back() = std::max(wide.back(), metrics.width_of(std::string(offered[i].method)));
        }
        if (columns.empty()) {
            return;
        }
        size_t rows = 0;
        float across = 0.0F;
        for (size_t c = 0; c < columns.size(); ++c) {
            rows = std::max(rows, columns[c].second - columns[c].first);
            across += wide[c] + metrics.gap.x;
        }

        const float top = toolbar_box(0.0F, 0.0F).min.y - metrics.gap.y;
        float left = std::max(std::min(picker_left, 1.0F - metrics.margin.x - across), -1.0F + metrics.margin.x);
        const float tall = static_cast<float>(rows + 1) * metrics.row;
        const uint32_t ground = AudioPlayer::dress(*surface, picker,
            { .min = { left - metrics.gap.x, top - tall - metrics.gap.y }, .max = { left + across, top } },
            Common::palette().mottle, 8.0F);
        surface->layer().set_interactive(ground, true);

        for (size_t c = 0; c < columns.size(); ++c) {
            float at = top;
            const auto row = [&] {
                const Kinesis::AABB2D box { .min = { left, at - metrics.row }, .max = { left + wide[c], at } };
                at -= metrics.row;
                return box;
            };
            AudioPlayer::label(*surface, metrics, picker, row(), std::string(offered[columns[c].first].analyzer),
                Common::palette().heading);
            for (size_t i = columns[c].first; i < columns[c].second; ++i) {
                AudioPlayer::button(*surface, metrics, picker, row(), std::string(offered[i].method), [weak = self, i] {
                    if (const auto state = weak.lock(); state && !state->closed) {
                        state->picking = false;
                        static_cast<void>(state->add_measure(state->active, i));
                    }
                });
            }
            left += wide[c] + metrics.gap.x;
        }
        for (const uint32_t id : picker) {
            surface->layer().bring_to_front(id);
        }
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

        if (old->audition) {
            old->audition->stop(0);
        }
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
        if (gone->audition) {
            gone->audition->stop(0);
        }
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
        for (const uint32_t id : fixed) {
            Forma::destroy(*surface, id);
        }
        fixed.clear();
        built_extent = surface->extent();
        editor_tools = editing_active();
        metrics = AudioPlayer::Metrics::of(*surface);
        const float beside = editor_tools && column_shown
            ? std::min(k_column_pixels * metrics.pixel.x, 0.95F) + metrics.gap.x
            : 0.0F;
        edge = 1.0F - metrics.margin.x - beside;

        const auto& look = Common::palette();
        fixed.push_back(Forma::Pastelle::ground(*surface,
            Forma::Pastelle::Paper { .base = look.ground, .shade = look.mottle, .thread = look.control }));

        float at = -1.0F + metrics.margin.x;
        const auto icon = [this, &at](std::span<const glm::vec2> shape, void (*act)(State&)) {
            const float wide = 1.6F * metrics.row * metrics.pixel.x / metrics.pixel.y;
            const auto box = toolbar_box(at, at + wide);
            button(box, "", act);
            AudioPlayer::glyph(*surface, fixed, box, shape);
            at += wide + metrics.gap.x;
        };
        icon(Common::k_play_shape, [](State& state) { state.play(); });
        icon(Common::k_stop_shape, [](State& state) { state.stop_all(); });
        icon(Common::k_up_shape, [](State& state) { state.scroll(-1); });
        icon(Common::k_down_shape, [](State& state) { state.scroll(1); });

        using Act = void (*)(State&);
        std::vector<std::pair<std::string_view, Act>> buttons {
            { "+", [](State& state) { static_cast<void>(state.capture({})); } },
            { "-", [](State& state) { static_cast<void>(state.remove(state.active)); } },
            { "Mark", [](State& state) { state.mark(); } },
            { "Delete Mark", [](State& state) { state.erase(); } },
        };
        if (editor_tools) {
            buttons.insert(buttons.end(), {
                                              { "Focus", [](State& state) { static_cast<void>(state.focus()); } },
                                              { "Apply", [](State& state) { static_cast<void>(state.apply()); } },
                                              { "Revert", [](State& state) { state.revert(); } },
                                          });
        }

        for (const auto& [name, act] : buttons) {
            const float wide = metrics.width_of(std::string(name));
            button(toolbar_box(at, at + wide), std::string(name), act);
            at += wide + metrics.gap.x;
        }

        if (editor_tools) {
            at += metrics.gap.x;
            for (size_t plot = 0; plot < plots.size(); ++plot) {
                const std::string name(k_plot_names[plot]);
                const auto box = toolbar_box(at, at + metrics.width_of(name));
                button(box, name, [plot](State& state) { state.show_plot(plot, !state.plots[plot]); }, plots[plot] ? Common::palette().chosen_edge : Common::palette().control);
                at = box.max.x + metrics.gap.x;
            }

            at += metrics.gap.x;
            const auto operations_box = toolbar_box(at, at + metrics.width_of("operations"));
            button(operations_box, "operations", [](State& state) {
                if (state.column_shown) {
                    state.close_operations();
                } else {
                    static_cast<void>(state.open_operations());
                } }, column_shown ? Common::palette().chosen_edge : Common::palette().control);
            at = operations_box.max.x + metrics.gap.x;

            picker_left = at;
            const float square = metrics.row * metrics.pixel.x / metrics.pixel.y;
            const auto plot_box = toolbar_box(at, at + square + metrics.width_of("plot"));
            button(plot_box, "", [](State& state) { state.picking = !state.picking; });
            AudioPlayer::glyph(*surface, fixed, toolbar_box(at, at + square), k_plot_shape);
            AudioPlayer::label(*surface, metrics, fixed, toolbar_box(at + square, plot_box.max.x), "plot");
            at = plot_box.max.x;
        }

        status_left = at + metrics.gap.x;
        status = AudioPlayer::label(*surface, metrics, fixed, toolbar_box(status_left, 1.0F - metrics.margin.x), " ");
        if (editor_tools && column_shown && column) {
            const float highest = toolbar_box(0.0F, 0.0F).min.y - metrics.margin.y;
            column->build({ .min = { edge + metrics.gap.x, -1.0F + metrics.margin.y },
                .max = { 1.0F - metrics.margin.x, highest } });
        }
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
            .pressed = on([](State& state, const std::shared_ptr<AudioSource>& source) { state.activate(source); }),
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
        const bool added = adopt();
        const auto extent = surface->extent();
        const bool resized = extent != built_extent && extent.x > 0 && extent.y > 0;
        if (std::exchange(rechrome, false) || resized || editor_tools != editing_active()) {
            chrome();
            rearrange = true;
        }
        const bool arranged = std::exchange(rearrange, false) || added;
        if (arranged) {
            arrange();
        }
        release_removed();
        picking = picking && editor_tools;
        if (!picking) {
            drop_picker();
        } else if (picker.empty() || arranged) {
            build_picker();
        }
        if (column) {
            column->follow();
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
            redraw_active();
        }
    }

    [[nodiscard]] std::shared_ptr<AudioSource> apply()
    {
        const auto here = active;
        if (!here || (!here->level.drawn && !here->target.drawn)) {
            return nullptr;
        }

        const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
        std::vector<std::vector<double>> out;
        for (uint32_t channel = 0; channel < channels; ++channel) {
            out.push_back(samples_of(*here, channel));
        }

        if (here->target.drawn && !here->pitch_at.empty()) {
            TemporalTransformerConfig config;
            config.operation = TemporalOperation::PITCH_SYNCHRONOUS;
            config.sample_rate = here->rate;
            for (size_t i = 0; i < here->pitch_at.size(); ++i) {
                config.contour_positions.push_back(here->pitch_at[i]);
                config.contour_frequencies.push_back(here->pitch_hz[i]);
                config.contour_confidence.push_back(here->pitch_sure[i]);
                const auto wanted = here->target.at(here->pitch_at[i]);
                config.contour_targets.push_back(wanted ? std::exp2(*wanted) : 0.0);
            }
            TemporalTransformer<> shift(config);
            const auto moved = shift.apply_operation(DataIO {
                std::vector<Kakshya::DataVariant>(out.begin(), out.end()), here->stream });
            for (size_t channel = 0; channel < out.size() && channel < moved.data.size(); ++channel) {
                out[channel] = std::get<std::vector<double>>(moved.data[channel]);
            }
        }

        if (here->level.drawn) {
            for (auto& channel : out) {
                for (size_t i = 0; i < channel.size(); ++i) {
                    if (const auto gain = here->level.at(i)) {
                        channel[i] *= *gain;
                    }
                }
            }
        }

        return keep(here, out, "edit", true, std::nullopt);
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
            auto copy = std::make_shared<Kakshya::RegionGroup>(*group);
            if (cut) {
                std::erase_if(copy->regions, [&](const Kakshya::Region& region) {
                    return region.end_coordinates[0] >= *cut;
                });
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

    void mark()
    {
        const auto here = active;
        if (!here || !here->selected) {
            return;
        }
        const uint32_t channels = std::max(here->stream->get_num_channels(), 1U);
        if (!here->marked) {
            here->marked = std::make_shared<Kakshya::RegionGroup>("marks");
            here->groups.push_back(here->marked);
        }
        auto& regions = here->marked->regions;
        here->marked->add_region(Kakshya::Region::audio_span(here->selected->first, here->selected->second - 1, 0, channels - 1,
            std::format("mark {}", regions.size() + 1)));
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
        }
        redraw_active();
    }

    /** A pipeline of its own on the first output, in place of what the source was auditioning. */
    [[nodiscard]] bool open_audition(AudioSource& source)
    {
        const auto on_scheduler = scheduler.lock();
        const auto manager = buffers.lock();
        if (!on_scheduler || !manager) {
            return false;
        }
        source.audition = std::make_shared<Kriya::SamplingPipeline>(source.stream, *manager, on_scheduler, 0,
            manager->get_buffer_size(Buffers::ProcessingToken::AUDIO_BACKEND));
        source.audition->build();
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
        auto slice = Kakshya::StreamSlice::from_frame_range(here->stream, from, stretch.second - 1);
        slice.source_channel = 0;
        slice.speed = here->speed;
        slice.scale = here->volume;
        here->audition->load(0, std::move(slice));
        here->loop ? here->audition->play_continuous(0) : here->audition->play(0);
        here->audition->slice(0).region.start_coordinates[0] = stretch.first;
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
        auto slice = Kakshya::StreamSlice::from_frame_range(source->stream, 0, source->length - 1);
        slice.source_channel = 0;
        slice.scale = source->volume;
        slice.with_time_map(scrub_map(scrub_target));
        source->audition->load(0, std::move(slice));
        source->audition->play(0);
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
        if (const auto source = scrubbed.lock(); scrub_target && source && source->audition) {
            source->audition->stop(0);
        }
        scrub_target.reset();
        resume_after_scrub = false;
    }

    void stop()
    {
        end_scrub();
        if (const auto here = active; here && here->audition) {
            here->audition->stop(0);
        }
    }

    void stop_all()
    {
        end_scrub();
        for (const auto& source : sources) {
            if (source->audition) {
                source->audition->stop(0);
            }
            source->stop_voices();
        }
    }

    void close()
    {
        if (closed) {
            return;
        }
        stop_all();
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
        drop_picker();
        operations_window.reset();
        if (column) {
            column->clear();
            column.reset();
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
        m_state->redraw_active();
    }
}

void VoicedWorkflow::draw_pitch(uint64_t from, double from_hz, uint64_t to, double to_hz)
{
    if (const auto here = m_state->active; here && from_hz > 0.0 && to_hz > 0.0) {
        here->target.stroke(from, std::log2(from_hz), to, std::log2(to_hz));
        m_state->redraw_active();
    }
}

void VoicedWorkflow::revert() { m_state->revert(); }

std::shared_ptr<Common::AudioSource> VoicedWorkflow::apply() { return m_state->apply(); }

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
