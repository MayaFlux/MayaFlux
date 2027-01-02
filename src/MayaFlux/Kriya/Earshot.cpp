#include "Earshot.hpp"


#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kriya/Awaiters/DelayAwaiters.hpp"
#include "MayaFlux/Portal/Graphics/CommandRelay.hpp"

namespace MayaFlux::Kriya {

const Facet<Kakshya::RegionGroup>& heard_regions()
{
    static const Facet<Kakshya::RegionGroup> key;
    return key;
}

const Facet<std::shared_ptr<Kakshya::DynamicSoundStream>>& heard_from()
{
    static const Facet<std::shared_ptr<Kakshya::DynamicSoundStream>> key;
    return key;
}

struct Earshot::State {
    struct Span {
        uint64_t first;
        uint64_t length;
    };

    std::vector<Consumer> consumers;
    std::vector<SpanFunction> span_handlers;
    std::vector<HeardFunction> span_streams;
    std::vector<std::pair<size_t, HeardFunction>> heard_handlers;
    bool wants_spans { false };
    uint32_t rate { 48000 };
    std::shared_ptr<Kakshya::DynamicSoundStream> record;
    double max_seconds { 30.0 };

    Memory::LockFreeQueue<Span, 64> closed;
    uint64_t position { 0 };
    uint64_t open_first { 0 };
    uint64_t open_length { 0 };
    uint64_t max_length { 0 };

    /** The channels of one cut, each delivery held until every channel has it. */
    struct Joined {
        std::vector<std::deque<std::vector<double>>> blocks;
        std::deque<std::vector<std::pair<uint64_t, uint64_t>>> stretches;
    };

    std::vector<std::shared_ptr<Joined>> joined;
    std::vector<std::vector<double>> heard;
    std::optional<Span> due;
    const BufferPipeline* pipeline { nullptr };
    std::weak_ptr<BufferPipeline> held_pipeline;
    std::shared_ptr<const std::vector<EarshotCut>> cuts;
    uint64_t lost { 0 };
    uint64_t dropped { 0 };
    /** Cuts whose consumers are given everything. */
    std::vector<size_t> keeping;
    uint32_t channel { 0 };
    bool stopped { false };
};

struct Earshot::Cut {
    /** One channel of a slice cut: its own buffer and voice. */
    struct Voice {
        std::shared_ptr<Buffers::AudioBuffer> buffer;
        std::shared_ptr<Buffers::StreamSliceProcessor> processor;
    };

    CaptureBuilder capture;
    std::vector<Voice> voices;
    std::shared_ptr<Kakshya::DynamicSoundStream> record;
    uint32_t record_channel { 0 };
    bool pooled { false };
};

namespace {

    std::shared_ptr<const Kakshya::RegionGroup> regions_of(
        std::span<const std::pair<uint64_t, uint64_t>> stretches, uint32_t channel, size_t count)
    {
        auto group = std::make_shared<Kakshya::RegionGroup>("heard");
        const auto last = channel + static_cast<uint32_t>(count) - 1;
        for (const auto& [first, end] : stretches) {
            if (end > first) {
                group->add_region(Kakshya::Region::audio_span(first, end - 1, channel, last));
            }
        }
        return group;
    }

    /** Whether what was heard at one place begins where the other ends. */
    bool follows_on(const Kakshya::RegionGroup& before, const Kakshya::RegionGroup& after)
    {
        return !before.regions.empty() && !after.regions.empty()
            && before.regions.back().end_coordinates.front() + 1 == after.regions.front().start_coordinates.front();
    }

    std::shared_ptr<Kakshya::DynamicSoundStream> stream_of(const std::vector<std::vector<double>>& channels, uint32_t rate)
    {
        auto stream = std::make_shared<Kakshya::DynamicSoundStream>(rate, static_cast<uint32_t>(channels.size()));
        stream->write_frames(std::vector<std::span<const double>>(channels.begin(), channels.end()), 0);
        return stream;
    }

}

Earshot::Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    uint32_t input_channel)
    : Earshot(buffer_manager, scheduler, std::vector<uint32_t> { input_channel })
{
}

Earshot::Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::vector<uint32_t>& input_channels)
    : Earshot(buffer_manager, scheduler, [&input_channels] {
        std::vector<std::shared_ptr<Buffers::AudioBuffer>> listeners;
        listeners.reserve(input_channels.size());
        for (const uint32_t channel : input_channels) {
            listeners.push_back(std::make_shared<Buffers::AudioBuffer>(channel));
        }
        return listeners;
    }())
{
    m_channels = input_channels;
}

Earshot::Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::AudioBuffer>& source)
    : Earshot(buffer_manager, scheduler, std::vector<std::shared_ptr<Buffers::AudioBuffer>> { source })
{
}

Earshot::Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::vector<std::shared_ptr<Buffers::AudioBuffer>>& sources)
    : m_buffer_manager(buffer_manager)
    , m_scheduler(scheduler)
    , m_sources(sources)
    , m_state(std::make_shared<State>())
{
    const bool whole = !m_sources.empty() && std::ranges::all_of(m_sources, [this](const auto& source) {
        return source && m_sources.front() && source->get_data().size() == m_sources.front()->get_data().size();
    });
    if (!m_buffer_manager || !scheduler || !whole) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot needs a buffer manager, a scheduler and sources of one block size");
    }
    m_cuts.push_back(std::make_unique<Cut>(Cut { .capture = CaptureBuilder(m_sources.front()), .voices = {} }));
    m_pipeline = BufferPipeline::create(scheduler, m_buffer_manager);
}

Earshot::~Earshot()
{
    stop();
}

bool Earshot::has_completed(Core::TimelinePoint point)
{
    return Portal::Graphics::get_command_relay().is_complete(point);
}

CaptureBuilder& Earshot::capture(size_t cut)
{
    if (cut > m_cuts.size()) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: cut {} asked for while there are {}", cut, m_cuts.size());
    }
    if (cut == m_cuts.size()) {
        if (m_started) {
            error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
                std::source_location::current(), "Earshot: make cuts before start");
        }
        m_cuts.push_back(std::make_unique<Cut>(Cut { .capture = CaptureBuilder(m_sources.front()), .voices = {} }));
    }
    return m_cuts[cut]->capture;
}

CaptureBuilder& Earshot::capture(size_t cut, Kakshya::StreamSlice slice)
{
    return capture(cut, std::vector<Kakshya::StreamSlice> { std::move(slice) });
}

CaptureBuilder& Earshot::capture(size_t cut, std::vector<Kakshya::StreamSlice> pool)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: make cuts before start");
    }
    const bool streams = !pool.empty() && std::ranges::all_of(pool, [](const Kakshya::StreamSlice& one) { return one.stream != nullptr; });
    if (cut != m_cuts.size() || !streams) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: a slice cut takes the next number, {}, and slices that each have a stream", m_cuts.size());
    }

    std::vector<Cut::Voice> voices;
    const auto buffer_size = static_cast<uint32_t>(m_sources.front()->get_data().size());
    for (const auto& slice : pool) {
        const uint32_t held = std::max<uint32_t>(slice.stream->get_num_channels(), 1);
        uint32_t first = 0;
        uint32_t last = held - 1;
        if (slice.source_channel) {
            first = last = *slice.source_channel;
        } else if (slice.region.start_coordinates.size() > 1 && slice.region.end_coordinates.size() > 1) {
            first = std::min<uint32_t>(slice.start_channel(), held - 1);
            last = std::clamp<uint32_t>(slice.end_channel(), first, held - 1);
        }
        for (uint32_t channel = first; channel <= last; ++channel) {
            Cut::Voice voice {
                .buffer = std::make_shared<Buffers::AudioBuffer>(0, buffer_size),
                .processor = std::make_shared<Buffers::StreamSliceProcessor>(),
            };
            voice.buffer->set_default_processor(voice.processor);
            auto own = slice;
            own.source_channel = channel;
            voice.processor->load(0, std::move(own));
            voices.push_back(std::move(voice));
        }
    }

    const bool pooled = pool.size() > 1;
    CaptureBuilder builder(voices.front().buffer);
    m_cuts.push_back(std::make_unique<Cut>(Cut { .capture = std::move(builder), .voices = std::move(voices), .pooled = pooled }));
    return m_cuts.back()->capture;
}

Earshot::Cut& Earshot::voiced_cut(size_t cut) const
{
    if (cut >= m_cuts.size() || m_cuts[cut]->voices.empty()) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: cut {} was not made over a slice", cut);
    }
    return *m_cuts[cut];
}

size_t Earshot::channels(size_t cut) const
{
    if (cut >= m_cuts.size()) {
        return 0;
    }
    return m_cuts[cut]->voices.empty() ? m_sources.size() : m_cuts[cut]->voices.size();
}

Kakshya::StreamSlice& Earshot::slice(size_t cut, size_t channel)
{
    auto& voices = voiced_cut(cut).voices;
    if (channel >= voices.size()) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: cut {} has {} channels, not a channel {}", cut, voices.size(), channel);
    }
    return voices[channel].processor->slice(0);
}

void Earshot::trigger(size_t cut)
{
    for (auto& voice : voiced_cut(cut).voices) {
        voice.processor->bind(0);
    }
}

void Earshot::record_to(std::shared_ptr<Kakshya::DynamicSoundStream> stream, uint32_t channel, size_t cut)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: ask for a record before start");
    }
    if (cut >= m_cuts.size()) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: a record of cut {}, which was never made", cut);
    }
    if (!stream || channel + channels(cut) > stream->get_num_channels()) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: a record needs a stream with {} channels from channel {}", channels(cut), channel);
    }
    m_cuts[cut]->record = std::move(stream);
    m_cuts[cut]->record_channel = channel;
}

std::shared_ptr<Kakshya::DynamicSoundStream> Earshot::record(size_t cut) const
{
    return cut < m_cuts.size() ? m_cuts[cut]->record : nullptr;
}

void Earshot::on_heard(HeardFunction handler, size_t cut)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: ask for what is heard before start");
    }
    m_state->heard_handlers.emplace_back(cut, std::move(handler));
}

void Earshot::add_consumer(Consumer consumer, bool spans, size_t cut, std::type_index type)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: hook before start");
    }
    consumer.spans = spans;
    consumer.cut = cut;
    consumer.type = type;
    m_state->wants_spans = m_state->wants_spans || spans;
    m_state->consumers.push_back(std::move(consumer));
}

void Earshot::set_span_limit(double max_seconds)
{
    if (max_seconds <= 0.0) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: a span limit of {} seconds holds nothing", max_seconds);
    }
    m_state->max_seconds = max_seconds;
}

void Earshot::on_span(SpanFunction handler, double max_seconds)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: ask for spans before start");
    }
    set_span_limit(max_seconds);
    m_state->wants_spans = true;
    m_state->span_handlers.push_back(std::move(handler));
}

void Earshot::on_span(HeardFunction handler, double max_seconds)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: ask for spans before start");
    }
    set_span_limit(max_seconds);
    m_state->wants_spans = true;
    m_state->span_streams.push_back(std::move(handler));
}

void Earshot::start()
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot has already started");
    }

    const auto scheduler = m_scheduler.lock();
    if (!scheduler) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: its scheduler is gone");
    }

    const auto state = m_state;
    for (const auto& consumer : state->consumers) {
        if (consumer.cut >= m_cuts.size()) {
            error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
                std::source_location::current(), "Earshot: a hook names cut {}, which was never made", consumer.cut);
        }
    }

    for (const auto& [cut, handler] : state->heard_handlers) {
        if (cut >= m_cuts.size()) {
            error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
                std::source_location::current(), "Earshot: a handler names cut {}, which was never made", cut);
        }
    }
    state->rate = scheduler->get_rate();
    state->record = m_cuts.front()->record;

    CaptureBuilder configured = m_cuts.front()->capture;
    BufferOperation capture = configured;
    const auto control = capture.m_capture.get_processing_control();

    if (state->wants_spans) {
        if (capture.m_capture.get_mode() != BufferCapture::CaptureMode::TRIGGERED) {
            error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
                std::source_location::current(), "Earshot: a span needs capture().until_condition");
        }
        state->max_length = std::max<uint64_t>(scheduler->seconds_to_samples(state->max_seconds), 1);

        capture.m_capture.m_stop_condition = [state, source = m_sources.front(), inner = capture.m_capture.m_stop_condition] {
            const auto close = [&] {
                if (state->closed.push({ .first = state->open_first, .length = state->open_length })) {
                    state->open_length = 0;
                }
            };
            const bool open = inner && inner();
            const uint64_t block = source->get_data().size();

            if (open) {
                if (state->open_length > 0 && state->open_length + block > state->max_length) {
                    close();
                }
                if (state->open_length == 0) {
                    state->open_first = state->position;
                }
                state->open_length += block;
            } else if (state->open_length > 0) {
                close();
            }
            state->position += block;
            return open;
        };
    }

    auto& operations = m_pipeline->m_operations;
    std::vector<BufferOperation> leading;
    bool source_taken = false;

    state->joined.assign(m_cuts.size(), nullptr);
    state->heard.assign(channels(0), {});

    /*
     * A capture for each channel of a cut, channel 0 last so that operations added
     * to the pipeline read it. The first of them asks the cut's condition, once a
     * cycle, and the rest are told its answer.
     */
    const auto add_cut = [&](size_t cut, const BufferOperation& configuration) {
        const auto& voices = m_cuts[cut]->voices;
        const size_t count = channels(cut);
        const auto record = m_cuts[cut]->record;
        const bool pooled = m_cuts[cut]->pooled;

        uint32_t base = record ? m_cuts[cut]->record_channel : m_cuts.front()->record_channel;
        if (pooled) {
            base = 0;
        } else if (!voices.empty()) {
            base = *voices.front().processor->slice(0).source_channel;
        }

        auto joined = std::make_shared<State::Joined>();
        joined->blocks.resize(count);
        state->joined[cut] = joined;
        const auto open = std::make_shared<bool>(false);

        for (size_t channel = count; channel-- > 0;) {
            BufferOperation op = configuration;
            const size_t index = leading.size();

            op.m_capture.m_audio_buffer = voices.empty() ? m_sources[channel] : voices[channel].buffer;
            op.m_capture.m_keep = record;
            op.m_capture.m_keep_channel = m_cuts[cut]->record_channel + static_cast<uint32_t>(channel);

            if (!voices.empty()) {
                op.m_capture.set_processing_control(BufferCapture::ProcessingControl::ON_CAPTURE);
                op.m_capture.m_origin = [processor = voices[channel].processor] { return processor->visited(0); };
            } else {
                op.m_capture.set_processing_control(source_taken ? BufferCapture::ProcessingControl::AUTOMATIC : control);
            }

            if (op.m_capture.m_stop_condition) {
                if (channel == count - 1) {
                    op.m_capture.m_stop_condition = [open, inner = op.m_capture.m_stop_condition] {
                        *open = inner();
                        return *open;
                    };
                } else {
                    op.m_capture.m_stop_condition = [open] { return *open; };
                }
            }
            if (channel != 0) {
                op.m_capture.m_data_ready_callback = {};
                op.m_capture.m_cycle_callback = {};
                op.m_capture.m_data_expired_callback = {};
            }

            leading.push_back(std::move(op));
            leading.push_back(BufferOperation::dispatch_to([state, joined, cut, channel, index, base, record, voices, pooled](Kakshya::DataVariant& data, uint32_t) {
                const auto stretches = state->pipeline->capture_stretches(index);
                const auto* samples = std::get_if<std::vector<double>>(&data);
                if (stretches.empty() || !samples || samples->empty() || state->stopped) {
                    return;
                }
                joined->blocks[channel].push_back(*samples);
                if (channel == 0) {
                    joined->stretches.push_back(stretches);
                }

                while (!state->stopped && !joined->stretches.empty()
                    && std::ranges::none_of(joined->blocks, [](const auto& queued) { return queued.empty(); })) {
                    auto whole = std::make_shared<std::vector<std::vector<double>>>();
                    size_t length = std::numeric_limits<size_t>::max();
                    for (auto& queued : joined->blocks) {
                        length = std::min(length, queued.front().size());
                        whole->push_back(std::move(queued.front()));
                        queued.pop_front();
                    }
                    for (auto& each : *whole) {
                        each.resize(length);
                    }
                    const auto where = std::move(joined->stretches.front());
                    joined->stretches.pop_front();

                    if (cut == 0 && state->wants_spans) {
                        for (size_t c = 0; c < whole->size(); ++c) {
                            state->heard[c].insert(state->heard[c].end(), (*whole)[c].begin(), (*whole)[c].end());
                        }
                    }
                    const bool consumed = std::ranges::any_of(state->consumers, [cut](const Consumer& c) { return !c.spans && c.cut == cut; });
                    const bool handled = std::ranges::any_of(state->heard_handlers, [cut](const auto& h) { return h.first == cut; });
                    if (!consumed && !handled) {
                        continue;
                    }
                    const Delivery heard {
                        .channels = whole,
                        .where = regions_of(where, base, whole->size()),
                        .stream = stream_of(*whole, state->rate),
                        .from = voices.empty() ? record : pooled ? nullptr : voices.front().processor->slice(0).stream,
                    };
                    deliver(*state, heard, false, cut);
                    for (const auto& [wanted, handler] : state->heard_handlers) {
                        if (wanted == cut && !state->stopped) {
                            handler(heard.stream, *heard.where);
                        }
                    }
                }
            }));
        }
        source_taken = source_taken || voices.empty();
    };

    for (size_t cut = m_cuts.size() - 1; cut > 0; --cut) {
        CaptureBuilder further = m_cuts[cut]->capture;
        add_cut(cut, further);
    }
    add_cut(0, capture);
    state->channel = m_cuts.front()->record_channel;

    const auto added = static_cast<std::ptrdiff_t>(leading.size());
    state->pipeline = m_pipeline.get();
    state->held_pipeline = m_pipeline;
    state->cuts = described_cuts();
    operations.insert(operations.begin(),
        std::make_move_iterator(leading.begin()), std::make_move_iterator(leading.end()));

    for (size_t i = 0; i < m_channels.size(); ++i) {
        m_buffer_manager->register_input_listener(m_sources[i], m_channels[i]);
    }

    for (const auto& cut : m_cuts) {
        for (const auto& voice : cut->voices) {
            voice.processor->bind(0);
        }
    }

    try {
        m_pipeline->execute_capture_to_frame();
    } catch (...) {
        operations.erase(operations.begin(), operations.begin() + added);
        for (size_t i = 0; i < m_channels.size(); ++i) {
            m_buffer_manager->unregister_input_listener(m_sources[i], m_channels[i]);
        }
        throw;
    }

    auto routine = std::make_shared<Vruta::GraphicsRoutine>(attend(state));
    m_routine = routine;
    routine->set_state(RunningEarshot { [weak = std::weak_ptr<State>(state)]() -> std::optional<EarshotState> {
        const auto running = weak.lock();
        return running ? std::optional(state_of(*running)) : std::nullopt;
    } });
    scheduler->add_task(std::move(routine));
    m_started = true;
}

void Earshot::stop()
{
    if (!m_started || m_stopped) {
        return;
    }
    m_stopped = true;
    m_state->stopped = true;
    m_pipeline->end();
    if (const auto scheduler = m_scheduler.lock()) {
        scheduler->cancel_task(m_routine);
    }
    for (const auto& cut : m_cuts) {
        for (const auto& voice : cut->voices) {
            voice.processor->unbind(0);
        }
    }
    for (size_t i = 0; i < m_channels.size(); ++i) {
        m_buffer_manager->unregister_input_listener(m_sources[i], m_channels[i]);
    }
}

bool Earshot::is_listening() const
{
    return m_started && !m_stopped;
}

void Earshot::keep_all(size_t cut)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: say what a cut keeps before start");
    }
    if (!std::ranges::contains(m_state->keeping, cut)) {
        m_state->keeping.push_back(cut);
    }
}

uint64_t Earshot::dropped() const
{
    return m_state->dropped;
}

std::shared_ptr<const std::vector<EarshotCut>> Earshot::described_cuts() const
{
    auto cuts = std::make_shared<std::vector<EarshotCut>>();
    cuts->reserve(m_cuts.size());
    for (const auto& cut : m_cuts) {
        CaptureBuilder capture = cut->capture;
        std::vector<std::shared_ptr<Buffers::AudioBuffer>> buffers;
        for (const auto& voice : cut->voices) {
            buffers.push_back(voice.buffer);
        }
        cuts->push_back(EarshotCut {
            .buffers = cut->voices.empty() ? m_sources : std::move(buffers),
            .capture = capture,
            .record = cut->record,
            .sliced = !cut->voices.empty(),
        });
    }
    return cuts;
}

EarshotState Earshot::state_of(const State& state)
{
    EarshotState out {
        .listening = state.cuts && !state.stopped,
        .dropped = state.dropped,
        .lost = state.lost,
        .open_seconds = static_cast<double>(state.open_length) / static_cast<double>(std::max(state.rate, 1U)),
        .cuts = state.cuts,
        .hooks = {},
        .pipeline = state.held_pipeline,
    };
    for (const auto& consumer : state.consumers) {
        out.hooks.push_back({ .type = consumer.type, .cut = consumer.cut, .spans = consumer.spans, .running = consumer.running, .waiting = consumer.backlog.size() });
    }
    for (const auto& handler : state.heard_handlers) {
        out.hooks.push_back({ .cut = handler.first });
    }
    out.hooks.resize(out.hooks.size() + state.span_handlers.size() + state.span_streams.size(), EarshotHook { .spans = true });
    return out;
}

EarshotState Earshot::state() const
{
    auto out = state_of(*m_state);
    out.listening = is_listening();
    out.pipeline = m_pipeline;
    if (!out.cuts) {
        out.cuts = described_cuts();
    }
    return out;
}

void Earshot::deliver(State& state, const Delivery& heard, bool spans, size_t cut)
{
    for (auto& consumer : state.consumers) {
        if (consumer.spans != spans || consumer.cut != cut) {
            continue;
        }
        const bool keeps = std::ranges::contains(state.keeping, cut);
        if (keeps && !consumer.backlog.empty() && follows_on(*consumer.backlog.back().where, *heard.where)
            && consumer.backlog.back().channels->size() == heard.channels->size()) {
            auto& last = consumer.backlog.back();
            auto channels = std::make_shared<std::vector<std::vector<double>>>(*last.channels);
            for (size_t channel = 0; channel < channels->size(); ++channel) {
                (*channels)[channel].insert((*channels)[channel].end(), (*heard.channels)[channel].begin(), (*heard.channels)[channel].end());
            }
            auto where = std::make_shared<Kakshya::RegionGroup>(*last.where);
            std::ranges::for_each(heard.where->regions, [&](const Kakshya::Region& region) { where->add_region(region); });
            last = Delivery { .channels = channels, .where = where, .stream = stream_of(*channels, state.rate), .from = heard.from };
            continue;
        }
        if (!keeps && consumer.backlog.size() >= k_backlog) {
            consumer.backlog.pop_front();
            ++state.dropped;
        }
        consumer.backlog.push_back(heard);
    }
}

Vruta::GraphicsRoutine Earshot::attend(std::shared_ptr<State> state)
{
    auto& promise = co_await Kriya::GetGraphicsPromise {};

    while (!promise.should_terminate && !state->stopped) {
        if (const uint64_t lost = state->pipeline->dropped_samples(); lost != state->lost) {
            state->lost = lost;
            state->due.reset();
            while (state->closed.pop()) {
                ++state->dropped;
            }
            for (auto& channel : state->heard) {
                channel.clear();
            }
            for (const auto& joined : state->joined) {
                if (joined) {
                    for (auto& queued : joined->blocks) {
                        queued.clear();
                    }
                    joined->stretches.clear();
                }
            }
        }

        while (!state->stopped) {
            if (!state->due) {
                state->due = state->closed.pop();
            }
            if (!state->due || state->heard.empty() || state->heard.front().size() < state->due->length) {
                break;
            }
            const auto span = *state->due;
            state->due.reset();

            auto whole = std::make_shared<std::vector<std::vector<double>>>();
            for (auto& channel : state->heard) {
                const auto end = channel.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(span.length, channel.size()));
                whole->emplace_back(channel.begin(), end);
                channel.erase(channel.begin(), end);
            }

            for (const auto& handler : state->span_handlers) {
                handler(whole->front(), span.first);
            }
            const std::pair<uint64_t, uint64_t> stretch { span.first, span.first + span.length };
            const Delivery heard {
                .channels = whole,
                .where = regions_of({ &stretch, 1 }, state->channel, whole->size()),
                .stream = stream_of(*whole, state->rate),
                .from = state->record,
            };
            for (const auto& handler : state->span_streams) {
                handler(heard.stream, *heard.where);
            }
            deliver(*state, heard, true, 0);
        }

        for (auto& consumer : state->consumers) {
            if (state->stopped) {
                break;
            }
            if (consumer.running && consumer.finish()) {
                consumer.running = false;
            }
            if (!state->stopped && !consumer.running && !consumer.backlog.empty()) {
                const auto next = std::move(consumer.backlog.front());
                consumer.backlog.pop_front();
                consumer.running = consumer.begin(next);
                if (!consumer.running) {
                    ++state->dropped;
                }
            }
        }

        co_await FrameDelay { .frames_to_wait = 1 };
    }
}

} // namespace MayaFlux::Kriya
