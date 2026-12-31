#include "AudioSubject.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Core/GlobalGraphicsInfo.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"
#include "MayaFlux/Kinesis/Viewport/ScrollState.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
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
#include "MayaFlux/Journal/Archivist.hpp"
#include <filesystem>

namespace MayaFlux::Yantra::Common {

namespace {

    constexpr uint32_t k_hop = 256;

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

    /** A measure over channel 0 of @p read, into @p curves. False, with the reason logged, when it fails or does not fit its windows. */
    bool measured(const AudioSource& read, const Measure& measure, AudioCurves& curves)
    {
        const auto samples = samples_of(read, 0);
        try {
            auto [positions, values] = measure.run(DataIO {
                std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { samples } }, read.stream });
            if (values.empty() || values.size() != positions.size()) {
                MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                    "VoicedWorkflow: {} of '{}' gave {} values for {} windows",
                    curves.name, read.name, values.size(), positions.size());
                return false;
            }
            curves.positions = std::move(positions);
            curves.lines.push_back(std::move(values));
            return true;
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
                "VoicedWorkflow: {} of '{}' failed: {}", curves.name, read.name, e.what());
            return false;
        }
    }

    /** What a failure of work done on another thread is told as. */
    void off_frame_failed(std::exception_ptr failed)
    {
        try {
            std::rethrow_exception(std::move(failed));
        } catch (const std::exception& e) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::AsyncIO, "VoicedWorkflow: work off the frame failed: {}", e.what());
        } catch (...) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::AsyncIO, "VoicedWorkflow: work off the frame failed");
        }
    }

    /** A copy of an edit region whose configs are its own, so a view editing them meanwhile changes nothing. */
    Kakshya::Region held_edit(const Kakshya::Region& region)
    {
        Kakshya::Region copy = region;
        if (const auto* configs = region.get<std::vector<EditConfig>>()) {
            std::vector<EditConfig> held;
            for (const auto& one : *configs) {
                held.push_back(std::visit([](const auto& pointer) -> EditConfig {
                    using Config = std::decay_t<decltype(*pointer)>;
                    return pointer ? std::make_shared<Config>(*pointer) : std::shared_ptr<Config> {};
                },
                    one));
            }
            copy.set(std::move(held));
        }
        return copy;
    }

    template <typename Record>
    void add_record(const Kakshya::Region& region, AccessorTree& into)
{
        if (const Record* held = region.get<Record>()) {
            auto kept = std::make_shared<Record>(*held);
            into.trees.push_back(members_at<Record>([kept] { return kept; }));
        }
    }

}

AudioSubject::AudioSubject(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    std::shared_ptr<IO::IOManager> io, std::string pitch_weights)
    : m_scheduler(scheduler)
    , m_buffers(buffer_manager)
    , m_io(std::move(io))
    , m_pitch_weights(std::move(pitch_weights))
    , m_measures(off_frame_failed)
    , m_work(off_frame_failed)
{
}

void AudioSubject::say(std::string message)
{
    if (events.said) {
        events.said(std::move(message));
    }
}

std::shared_ptr<Common::AudioCurves> AudioSubject::add_measure(const std::shared_ptr<AudioSource>& source, size_t index)
{
    if (!holds(source) || index >= audio_measures().size()) {
        return nullptr;
    }
    const Measure& measure = audio_measures()[index];
    auto curves = std::make_shared<Common::AudioCurves>();
    curves->name = std::format("{} {}", measure.analyzer, measure.method);
    if (!measured(*source, measure, *curves)) {
        return nullptr;
    }
    source->curves.push_back(curves);
    return curves;
}

AccessorTree AudioSubject::records() const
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

bool AudioSubject::holds(const std::shared_ptr<AudioSource>& source) const
{
    return source && std::ranges::find(sources, source) != sources.end();
}

void AudioSubject::measure(AudioSource& source)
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
            config.band_edges.push_back(static_cast<double>(bin) / static_cast<double>(k_audio_bins));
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

void AudioSubject::measure_pitch(AudioSource& source, const std::vector<double>& samples)
{
    if (!std::filesystem::exists(IO::FileReader::resolve_path(m_pitch_weights))) {
        MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime,
            "VoicedWorkflow: no pitch weights at '{}', the pitch plot stays empty", m_pitch_weights);
        return;
    }
    try {
        PitchAnalyzerConfig config;
        config.weights_path = m_pitch_weights;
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

std::shared_ptr<AudioSource> AudioSubject::make_source(std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name)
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
    if (const auto manager = m_buffers.lock()) {
        source->outputs = std::max(manager->get_num_channels(Buffers::ProcessingToken::AUDIO_BACKEND), 1U);
    }
    source->open_output = [on = m_scheduler, with = m_buffers, held = source->stream](uint32_t output)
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
    return source;
}

void AudioSubject::take_in(std::function<std::shared_ptr<AudioSource>()> make, Arrived then)
{
    if (!then) {
        then = [this](std::shared_ptr<AudioSource> made) {
            if (!active) {
                active = made;
            }
            sources.push_back(std::move(made));
        };
    }
    if (!adopting) {
        if (auto made = make()) {
            measure(*made);
            then(std::move(made));
        }
        return;
    }
    auto failed = std::make_shared<std::string>();
    m_work.submit(std::async(std::launch::async, [this, make = std::move(make), failed]() -> std::shared_ptr<AudioSource> {
        try {
            auto made = make();
            if (made) {
                measure(*made);
            }
            return made;
        } catch (const std::exception& e) {
            *failed = e.what();
        } catch (...) {
            *failed = "an unknown failure";
        }
        return nullptr;
    }),
        [this, then = std::move(then), failed](std::shared_ptr<AudioSource>&& made) {
            if (made) {
                then(std::move(made));
            } else if (!failed->empty()) {
                MF_ERROR(Journal::Component::Yantra, Journal::Context::AsyncIO, "VoicedWorkflow: a source was not made: {}", *failed);
                say("a source was not made: " + *failed);
            }
        });
}

void AudioSubject::take_in(std::shared_ptr<AudioSource> made, Arrived then)
{
    take_in([made = std::move(made)] { return made; }, std::move(then));
}

bool AudioSubject::adopt(bool wait)
{
    const bool made = m_work.hand_back(wait) > 0;
    static_cast<void>(m_measures.hand_back(wait));
    return made;
}

std::vector<std::pair<std::string, std::string>> AudioSubject::offered_measures()
{
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& measure : audio_measures()) {
        out.emplace_back(std::string(measure.analyzer), std::string(measure.method));
    }
    return out;
}

void AudioSubject::toggle_measure(size_t index)
{
    const auto here = active;
    if (!here || index >= audio_measures().size()) {
        return;
    }
    const Measure& measure = audio_measures()[index];
    const std::string name = std::format("{} {}", measure.analyzer, measure.method);
    const auto waiting = [this, &name](const std::shared_ptr<AudioSource>& of) {
        return std::ranges::find_if(m_measuring, [&](const auto& one) { return one.second == name && one.first.lock() == of; });
    };
    if (const auto pending = waiting(here); pending != m_measuring.end()) {
        m_measuring.erase(pending);
    } else if (const auto found = std::ranges::find_if(here->curves, [&](const auto& curves) { return curves->name == name; });
               found != here->curves.end()) {
        here->curves.erase(found);
    } else if (!adopting) {
        static_cast<void>(add_measure(here, index));
    } else {
        auto read = std::make_shared<AudioSource>();
        read->name = here->name;
        read->stream = here->stream;
        read->length = here->length;
        auto curves = std::make_shared<Common::AudioCurves>();
        curves->name = name;
        m_measuring.emplace_back(here, name);
        m_measures.submit(std::async(std::launch::async, [read, index, curves]() -> std::shared_ptr<Common::AudioCurves> {
            return measured(*read, audio_measures()[index], *curves) ? curves : nullptr;
        }),
            [this, held = std::weak_ptr<AudioSource>(here), name](std::shared_ptr<Common::AudioCurves>&& made) {
                const auto source = held.lock();
                const auto pending = std::ranges::find_if(m_measuring,
                    [&](const auto& one) { return one.second == name && one.first.lock() == source; });
                if (pending == m_measuring.end()) {
                    return;
                }
                m_measuring.erase(pending);
                if (!made) {
                    return;
                }
                if (!source || !holds(source)) {
                    MF_WARN(Journal::Component::Yantra, Journal::Context::Runtime,
                        "VoicedWorkflow: {} was measured for a source that went away, and is dropped", name);
                    return;
                }
                source->curves.push_back(std::move(made));
                if (events.redraw) {
                    events.redraw();
                }
            });
        return;
    }
    if (events.redraw) {
        events.redraw();
    }
}

std::vector<std::string> AudioSubject::write_files(std::vector<RenderFile> files, const Common::SoundRenderConfig& config)
{
    std::vector<std::string> paths;
    if (!m_io) {
        say("there is no IOManager to write with");
        return paths;
    }
    for (auto& [path, channels, rate] : files) {
        if (channels.empty() || channels.front().empty()) {
            continue;
        }
        Common::shape(channels, rate, config);
        m_io->write(std::shared_ptr<Kakshya::SoundStreamContainer>(stream_of(channels, rate)), path, Common::write_options(config));
        paths.push_back(path);
    }
    say(paths.empty() ? std::string("nothing was written")
                      : std::format("rendering {} file{}, the first {}", paths.size(), paths.size() == 1 ? "" : "s", paths.front()));
    return paths;
}

std::vector<std::string> AudioSubject::render_regions(const std::shared_ptr<Kakshya::RegionGroup>& group, const Common::SoundRenderConfig& config)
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

std::vector<std::string> AudioSubject::render_lanes(const std::vector<std::shared_ptr<AudioSource>>& asked, const Common::SoundRenderConfig& config)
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

std::vector<std::string> AudioSubject::render_taps(const Common::SoundRenderConfig& config)
{
    if (config.path.empty()) {
        say("set a path to render to");
        return {};
    }
    if (!active || active->taps.empty()) {
        say("there is no tap to render");
        return {};
    }
    std::vector<RenderFile> files;
    Planar whole;
    const size_t count = active->taps.size();
    for (size_t i = 0; i < count; ++i) {
        auto heard = active->render_tap(i, std::max(config.loop_count, 1U));
        if (!heard) {
            continue;
        }
        if (config.separate || count == 1) {
            files.emplace_back(count == 1 ? config.path : Common::render_name(config.path, std::format("tap {}", i + 1), i),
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
        say("no tap has an output to render");
        return {};
    }
    Common::SoundRenderConfig shaped = config;
    shaped.loop_count = 1;
    return write_files(std::move(files), shaped);
}

void AudioSubject::revert()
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
        if (events.redraw) {
            events.redraw();
        }
    }
}

std::shared_ptr<AudioSource> AudioSubject::apply(size_t rows)
{
    const auto here = active;
    if (!here) {
        return nullptr;
    }
    here->reconcile_stack();
    const size_t last = std::min(rows, here->stack.size());

    std::vector<std::pair<Common::AudioAction, std::optional<Kakshya::Region>>> steps;
    size_t edits = 0;
    for (size_t row = 0; row < last; ++row) {
        const auto [kind, on] = here->stack[row];
        const size_t edit = kind == Common::AudioAction::Edit ? edits++ : 0;
        if (!on) {
            continue;
        }
        steps.emplace_back(kind, kind == Common::AudioAction::Edit
                ? std::optional(held_edit(here->queued->regions[edit]))
                : std::nullopt);
    }
    if (steps.empty()) {
        return nullptr;
    }

    auto read = std::make_shared<AudioSource>();
    read->name = here->name;
    read->stream = here->stream;
    read->length = here->length;
    read->rate = here->rate;
    read->pitch_at = here->pitch_at;
    read->pitch_hz = here->pitch_hz;
    read->pitch_sure = here->pitch_sure;
    read->level = here->level;
    read->target = here->target;

    auto made = std::make_shared<AudioSource>();
    take_in([this, made, read = std::move(read), steps = std::move(steps)] {
        const uint32_t channels = std::max(read->stream->get_num_channels(), 1U);
        Planar out;
        for (uint32_t channel = 0; channel < channels; ++channel) {
            out.push_back(samples_of(*read, channel));
        }
        for (const auto& [kind, region] : steps) {
            switch (kind) {
            case Common::AudioAction::Edit:
                out = edited(std::move(out), *read, std::span<const Kakshya::Region>(&*region, 1));
                break;
            case Common::AudioAction::Pitch:
                out = pitch_moved(std::move(out), *read);
                break;
            case Common::AudioAction::Level:
                out = level_applied(std::move(out), *read);
                break;
            }
        }
        *made = std::move(*make_source(stream_of(out, read->rate), read->name + " edit"));
        return made;
    },
        kept(here, true, std::nullopt));
    return made;
}

std::optional<Kakshya::Region> AudioSubject::selection_region() const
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

bool AudioSubject::add_edit(Kakshya::Region region, std::vector<Common::EditConfig> configs)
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
    if (events.redraw) {
        events.redraw();
    }
    return true;
}

bool AudioSubject::edit(double inside, double outside)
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

bool AudioSubject::edit(std::vector<Common::EditConfig> configs)
{
    auto region = selection_region();
    return region && add_edit(std::move(*region), std::move(configs));
}

void AudioSubject::remove_row(size_t row)
{
    if (const auto here = active) {
        here->drop_row(row);
        if (events.redraw) {
            events.redraw();
        }
    }
}

void AudioSubject::enable_row(size_t row, bool on)
{
    if (const auto here = active) {
        here->reconcile_stack();
        if (row < here->stack.size()) {
            here->stack[row].second = on;
            if (events.redraw) {
                events.redraw();
            }
        }
    }
}

void AudioSubject::select_band(uint64_t first, uint64_t end)
{
    if (const auto here = active) {
        here->band.reset();
        if (end > first && end <= Common::k_audio_window / 2 + 1) {
            here->band = Stretch { first, end };
        }
        if (events.described) {
            events.described();
        }
    }
}

std::shared_ptr<AudioSource> AudioSubject::splice(const std::shared_ptr<AudioSource>& here, const Stretch& stretch,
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

std::shared_ptr<AudioSource> AudioSubject::keep(const std::shared_ptr<AudioSource>& here, const std::vector<std::vector<double>>& out,
    const std::string& what, bool carry, std::optional<uint64_t> cut)
{
    auto source = make_source(stream_of(out, here->rate), here->name + " " + what);
    take_in(source, kept(here, carry, cut));
    return source;
}

AudioSubject::Arrived AudioSubject::kept(std::shared_ptr<AudioSource> here, bool carry, std::optional<uint64_t> cut)
{
    return [this, here = std::move(here), carry, cut](std::shared_ptr<AudioSource> made) {
        if (carry) {
            hand_over(*here, *made, cut);
        }
        made->peak = here->peak;
        made->spectrum_peak = here->spectrum_peak;
        made->hidden = here->hidden;
        made->editing = here->editing;
        sources.push_back(made);
        active = std::move(made);
        if (events.added) {
            events.added();
        }
    };
}

std::shared_ptr<AudioSource> AudioSubject::place(const std::shared_ptr<AudioSource>& from, const RegionGroupIO& answer,
    bool in_place, uint32_t crossfade, const std::string& what, bool overlap_add)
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
        if (events.redraw) {
            events.redraw();
        }
        return made;
    }

    const uint32_t heard = std::max(pieces->get_num_channels(), 1U);
    std::vector<std::tuple<Stretch, Planar, Kakshya::Region>> parts;
    for (const auto& region : answer.data.regions) {
        const auto inside = stretch_of(region, held);
        if (!inside) {
            continue;
        }
        const auto* over = region.get(replaces());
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
        if (events.redraw) {
            events.redraw();
        }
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
    if (events.redraw) {
        events.redraw();
    }
    return made;
}

void AudioSubject::mark()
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
    if (events.redraw) {
        events.redraw();
    }
}

void AudioSubject::erase()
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
    if (events.redraw) {
        events.redraw();
    }
}

bool AudioSubject::open_audition(AudioSource& source)
{
    const auto on_scheduler = m_scheduler.lock();
    const auto manager = m_buffers.lock();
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

void AudioSubject::play()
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

void AudioSubject::scrub(const std::shared_ptr<AudioSource>& source)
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

void AudioSubject::release_scrub()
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

void AudioSubject::end_scrub()
{
    if (const auto source = scrubbed.lock(); scrub_target && source) {
        source->stop_audition();
    }
    scrub_target.reset();
    resume_after_scrub = false;
}

void AudioSubject::stop()
{
    end_scrub();
    if (const auto here = active) {
        here->stop_audition();
    }
}

void AudioSubject::stop_all()
{
    end_scrub();
    for (const auto& source : sources) {
        source->stop_audition();
        source->stop_taps();
    }
}

} // namespace MayaFlux::Yantra::Common
