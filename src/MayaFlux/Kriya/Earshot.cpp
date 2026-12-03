#include "Earshot.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kriya/Awaiters/DelayAwaiters.hpp"
#include "MayaFlux/Portal/Graphics/ShaderFoundry.hpp"

namespace MayaFlux::Kriya {

struct Earshot::State {
    struct Span {
        uint64_t first;
        uint64_t length;
    };

    std::vector<Consumer> consumers;
    std::vector<SpanFunction> span_handlers;
    bool wants_spans { false };
    double max_seconds { 30.0 };

    Memory::LockFreeQueue<Span, 64> closed;
    uint64_t position { 0 };
    uint64_t open_first { 0 };
    uint64_t open_length { 0 };
    uint64_t max_length { 0 };

    std::vector<double> heard;
    std::optional<Span> due;
    const BufferPipeline* pipeline { nullptr };
    uint64_t lost { 0 };
    uint64_t dropped { 0 };
    uint32_t channel { 0 };
    bool stopped { false };
};

struct Earshot::Cut {
    CaptureBuilder capture;
    std::shared_ptr<Buffers::AudioBuffer> buffer;
    std::shared_ptr<Buffers::StreamSliceProcessor> voice;
};

namespace {

    std::shared_ptr<const Kakshya::RegionGroup> regions_of(
        std::span<const std::pair<uint64_t, uint64_t>> stretches, uint32_t channel)
    {
        auto group = std::make_shared<Kakshya::RegionGroup>("heard");
        for (const auto& [first, end] : stretches) {
            if (end > first) {
                group->add_region(Kakshya::Region::audio_span(first, end - 1, channel, channel));
            }
        }
        return group;
    }

}

Earshot::Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    uint32_t input_channel)
    : Earshot(buffer_manager, scheduler, std::make_shared<Buffers::AudioBuffer>(input_channel))
{
    m_channel = input_channel;
}

Earshot::Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::AudioBuffer>& source)
    : m_buffer_manager(buffer_manager)
    , m_scheduler(scheduler)
    , m_source(source)
    , m_state(std::make_shared<State>())
{
    if (!m_buffer_manager || !m_scheduler || !m_source) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot needs a buffer manager, a scheduler and a source");
    }
    m_cuts.push_back(std::make_unique<Cut>(Cut { .capture = CaptureBuilder(m_source), .buffer = {}, .voice = {} }));
    m_pipeline = BufferPipeline::create(m_scheduler, m_buffer_manager);
}

Earshot::~Earshot()
{
    stop();
}

bool Earshot::fence_signaled(Portal::Graphics::FenceID fence)
{
    return Portal::Graphics::get_shader_foundry().is_fence_signaled(fence);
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
        m_cuts.push_back(std::make_unique<Cut>(Cut { .capture = CaptureBuilder(m_source), .buffer = {}, .voice = {} }));
    }
    return m_cuts[cut]->capture;
}

CaptureBuilder& Earshot::capture(size_t cut, Kakshya::StreamSlice slice)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: make cuts before start");
    }
    if (cut != m_cuts.size() || !slice.stream) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: a slice cut takes the next number, {}, and a slice with a stream", m_cuts.size());
    }

    auto buffer = std::make_shared<Buffers::AudioBuffer>(0, static_cast<uint32_t>(m_source->get_data().size()));
    auto voice = std::make_shared<Buffers::StreamSliceProcessor>();
    buffer->set_default_processor(voice);
    if (!slice.source_channel) {
        slice.source_channel = 0;
    }
    voice->load(0, std::move(slice));

    CaptureBuilder builder(buffer);
    m_cuts.push_back(std::make_unique<Cut>(Cut { .capture = std::move(builder), .buffer = buffer, .voice = voice }));
    return m_cuts.back()->capture;
}

Earshot::Cut& Earshot::voiced_cut(size_t cut) const
{
    if (cut >= m_cuts.size() || !m_cuts[cut]->voice) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: cut {} was not made over a slice", cut);
    }
    return *m_cuts[cut];
}

Kakshya::StreamSlice& Earshot::slice(size_t cut)
{
    return voiced_cut(cut).voice->slice(0);
}

void Earshot::trigger(size_t cut)
{
    voiced_cut(cut).voice->bind(0);
}

void Earshot::record_to(std::shared_ptr<Kakshya::DynamicSoundStream> stream, uint32_t channel)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: ask for a record before start");
    }
    if (!stream || channel >= stream->get_num_channels()) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: a record needs a stream that has channel {}", channel);
    }
    m_record = std::move(stream);
    m_record_channel = channel;
}

void Earshot::add_consumer(Consumer consumer, bool spans, size_t cut)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: hook before start");
    }
    consumer.spans = spans;
    consumer.cut = cut;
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

void Earshot::start()
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot has already started");
    }

    const auto state = m_state;
    for (const auto& consumer : state->consumers) {
        if (consumer.cut >= m_cuts.size()) {
            error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
                std::source_location::current(), "Earshot: a hook names cut {}, which was never made", consumer.cut);
        }
    }

    CaptureBuilder configured = m_cuts.front()->capture;
    BufferOperation capture = configured;
    const auto control = capture.m_capture.get_processing_control();
    capture.m_capture.m_keep = m_record;
    capture.m_capture.m_keep_channel = m_record_channel;

    if (state->wants_spans) {
        if (capture.m_capture.get_mode() != BufferCapture::CaptureMode::TRIGGERED) {
            error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
                std::source_location::current(), "Earshot: a span needs capture().until_condition");
        }
        state->max_length = std::max<uint64_t>(m_scheduler->seconds_to_samples(state->max_seconds), 1);

        capture.m_capture.m_stop_condition = [state, source = m_source, inner = capture.m_capture.m_stop_condition] {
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

    const auto add_cut = [&](size_t cut, BufferOperation op) {
        const size_t index = leading.size();
        const auto& voice = m_cuts[cut]->voice;
        uint32_t channel = m_record_channel;

        if (voice) {
            channel = *voice->slice(0).source_channel;
            op.m_capture.set_processing_control(BufferCapture::ProcessingControl::ON_CAPTURE);
            op.m_capture.m_origin = [voice] { return voice->visited(0); };
        } else {
            op.m_capture.set_processing_control(source_taken ? BufferCapture::ProcessingControl::AUTOMATIC : control);
            source_taken = true;
        }

        leading.push_back(std::move(op));
        leading.push_back(BufferOperation::dispatch_to([state, cut, index, channel](Kakshya::DataVariant& data, uint32_t) {
            const auto stretches = state->pipeline->capture_stretches(index);
            const auto* samples = std::get_if<std::vector<double>>(&data);
            if (stretches.empty() || !samples || samples->empty() || state->stopped) {
                return;
            }
            if (cut == 0 && state->wants_spans) {
                state->heard.insert(state->heard.end(), samples->begin(), samples->end());
            }
            if (!state->consumers.empty()) {
                deliver(*state,
                    { .samples = std::make_shared<const std::vector<double>>(*samples), .where = regions_of(stretches, channel) },
                    false, cut);
            }
        }));
    };

    for (size_t cut = m_cuts.size() - 1; cut > 0; --cut) {
        CaptureBuilder further = m_cuts[cut]->capture;
        add_cut(cut, further);
    }
    add_cut(0, std::move(capture));
    state->channel = m_record_channel;

    const auto added = static_cast<std::ptrdiff_t>(leading.size());
    state->pipeline = m_pipeline.get();
    operations.insert(operations.begin(),
        std::make_move_iterator(leading.begin()), std::make_move_iterator(leading.end()));

    if (m_channel) {
        m_buffer_manager->register_input_listener(m_source, *m_channel);
    }

    for (const auto& cut : m_cuts) {
        if (cut->voice) {
            cut->voice->bind(0);
        }
    }

    try {
        m_pipeline->execute_capture_to_frame();
    } catch (...) {
        operations.erase(operations.begin(), operations.begin() + added);
        if (m_channel) {
            m_buffer_manager->unregister_input_listener(m_source, *m_channel);
        }
        throw;
    }

    auto routine = std::make_shared<Vruta::GraphicsRoutine>(attend(state));
    m_routine = routine;
    m_scheduler->add_task(std::move(routine));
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
    m_scheduler->cancel_task(m_routine);
    for (const auto& cut : m_cuts) {
        if (cut->voice) {
            cut->voice->unbind(0);
        }
    }
    if (m_channel) {
        m_buffer_manager->unregister_input_listener(m_source, *m_channel);
    }
}

bool Earshot::is_listening() const
{
    return m_started && !m_stopped;
}

uint64_t Earshot::dropped() const
{
    return m_state->dropped;
}

void Earshot::deliver(State& state, const Delivery& heard, bool spans, size_t cut)
{
    for (auto& consumer : state.consumers) {
        if (consumer.spans != spans || consumer.cut != cut) {
            continue;
        }
        if (consumer.backlog.size() >= k_backlog) {
            static_cast<void>(consumer.backlog.pop());
            ++state.dropped;
        }
        static_cast<void>(consumer.backlog.push(heard));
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
            state->heard.clear();
        }

        while (!state->stopped) {
            if (!state->due) {
                state->due = state->closed.pop();
            }
            if (!state->due || state->heard.size() < state->due->length) {
                break;
            }
            const auto span = *state->due;
            state->due.reset();
            const auto end = state->heard.begin() + static_cast<std::ptrdiff_t>(span.length);
            const auto whole = std::make_shared<const std::vector<double>>(state->heard.begin(), end);
            state->heard.erase(state->heard.begin(), end);

            for (const auto& handler : state->span_handlers) {
                handler(*whole, span.first);
            }
            const std::pair<uint64_t, uint64_t> stretch { span.first, span.first + span.length };
            deliver(*state, { .samples = whole, .where = regions_of({ &stretch, 1 }, state->channel) }, true, 0);
        }

        for (auto& consumer : state->consumers) {
            if (state->stopped) {
                break;
            }
            if (consumer.running && consumer.finish()) {
                consumer.running = false;
            }
            if (!state->stopped && !consumer.running && !consumer.backlog.empty()) {
                const auto next = *consumer.backlog.pop();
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
