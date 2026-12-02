#include "Earshot.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferManager.hpp"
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
    bool stopped { false };
};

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
    , m_capture(m_source)
    , m_state(std::make_shared<State>())
{
    if (!m_buffer_manager || !m_scheduler || !m_source) {
        error<std::invalid_argument>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot needs a buffer manager, a scheduler and a source");
    }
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

void Earshot::add_consumer(Consumer consumer, bool spans)
{
    if (m_started) {
        error<std::logic_error>(Journal::Component::Kriya, Journal::Context::Configuration,
            std::source_location::current(), "Earshot: hook before start");
    }
    consumer.spans = spans;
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

    CaptureBuilder configured = m_capture;
    BufferOperation capture = configured;

    const auto state = m_state;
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
    leading.push_back(std::move(capture));
    leading.push_back(BufferOperation::dispatch_to([state](Kakshya::DataVariant& data, uint32_t) {
        const auto* samples = std::get_if<std::vector<double>>(&data);
        if (!samples || samples->empty() || state->stopped) {
            return;
        }
        if (state->wants_spans) {
            state->heard.insert(state->heard.end(), samples->begin(), samples->end());
        }
        if (!state->consumers.empty()) {
            deliver(*state, std::make_shared<const std::vector<double>>(*samples), false);
        }
    }));
    operations.insert(operations.begin(),
        std::make_move_iterator(leading.begin()), std::make_move_iterator(leading.end()));

    if (m_channel) {
        m_buffer_manager->register_input_listener(m_source, *m_channel);
    }

    try {
        m_pipeline->execute_capture_to_frame();
    } catch (...) {
        operations.erase(operations.begin(), operations.begin() + 2);
        if (m_channel) {
            m_buffer_manager->unregister_input_listener(m_source, *m_channel);
        }
        throw;
    }

    state->pipeline = m_pipeline.get();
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

void Earshot::deliver(State& state, const Delivery& samples, bool spans)
{
    for (auto& consumer : state.consumers) {
        if (consumer.spans != spans) {
            continue;
        }
        if (consumer.backlog.size() >= k_backlog) {
            static_cast<void>(consumer.backlog.pop());
            ++state.dropped;
        }
        static_cast<void>(consumer.backlog.push(samples));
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
            deliver(*state, whole, true);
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
                consumer.running = consumer.begin(*next);
                if (!consumer.running) {
                    ++state->dropped;
                }
            }
        }

        co_await FrameDelay { .frames_to_wait = 1 };
    }
}

} // namespace MayaFlux::Kriya
