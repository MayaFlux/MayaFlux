#pragma once

#include "BufferPipeline.hpp"
#include "Capture.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Graphics/ShaderUtils.hpp"
#include "MayaFlux/Transitive/Memory/PendingQueue.hpp"
#include "MayaFlux/Transitive/Memory/RingBuffer.hpp"
#include "MayaFlux/Transitive/Parallel/AsyncGroup.hpp"

namespace MayaFlux::Buffers {
class AudioBuffer;
class BufferManager;
}

namespace MayaFlux::Kriya {

/** @brief Consumer that runs in three calls and never waits, as IntervalExtractor does. */
template <typename C>
concept SubmittableConsumer = requires(C& c, const typename C::input_type& in) {
    { c.submit(in) } -> std::convertible_to<bool>;
    { c.ready() } -> std::convertible_to<bool>;
    { c.collect().has_value() } -> std::convertible_to<bool>;
};

/** @brief Compute context dispatched with a fence, as ShaderExecutionContext is. */
template <typename C>
concept DispatchableConsumer = !SubmittableConsumer<C> && requires(C& c, const typename C::input_type& in) {
    { c.dispatch_async(in) } -> std::convertible_to<Portal::Graphics::FenceID>;
    c.collect_result();
};

/** @brief Operation with only a blocking call, as analyzers have. */
template <typename C>
concept BlockingConsumer = !SubmittableConsumer<C> && !DispatchableConsumer<C>
    && requires(C& c, const typename C::input_type& in) { c.apply_operation(in); };

/** @brief Something Earshot can hand what it hears to. Its input_type is built from one channel of samples. */
template <typename C>
concept EarshotConsumer = (SubmittableConsumer<C> || DispatchableConsumer<C> || BlockingConsumer<C>)
    && std::constructible_from<typename C::input_type, std::vector<Kakshya::DataVariant>>;

/**
 * @class Earshot
 * @brief An audio buffer followed as it plays, and the place analysis plugs into it.
 *
 * Any AudioBuffer: an input listener, a node or stream buffer, a channel's mix. It
 * is read once every buffer cycle, so one that is updated at another pace is read
 * repeatedly, and one nothing processes needs capture().on_capture_processing().
 * Given an input channel instead, it makes and owns the listener.
 *
 * It owns a pipeline run with execute_capture_to_frame:
 * captured every buffer cycle, everything else at frames. capture() and
 * pipeline() are the ordinary CaptureBuilder and BufferPipeline, so every capture
 * setting and operation applies. What Earshot adds is hook(), which hands what is
 * captured to a Yantra context or operation and brings the result back on a
 * later frame, and on_span(), which gives whole gated stretches.
 *
 * A hooked consumer has one run in flight. What arrives meanwhile waits in order,
 * k_backlog deliveries at most, after which the oldest are dropped and counted. A
 * SubmittableConsumer and a DispatchableConsumer run on the frame; a
 * BlockingConsumer runs on another thread through std::async.
 *
 * Set everything up before start(). One Earshot hears one way; make another for
 * another.
 *
 * @code
 * auto earshot = MayaFlux::create_earshot(0);
 * earshot->capture().with_window(1024, 0.75F);
 * earshot->hook(analyzer, [](const auto& spectrum) { });
 * earshot->start();
 * @endcode
 */
class MAYAFLUX_API Earshot {
public:
    /** @brief A whole span and the position of its first sample, counted from start(). */
    using SpanFunction = std::function<void(std::span<const double>, uint64_t)>;

    /** @brief Deliveries a busy consumer holds before the oldest is dropped. */
    static constexpr size_t k_backlog = 8;

    /** @brief Listen to an input channel. The listener is registered by start() and let go by stop(). */
    Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        uint32_t input_channel);

    /** @brief Follow an audio buffer something else processes. */
    Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::AudioBuffer>& source);

    /** @brief Stops, and waits for a run still in flight on another thread. */
    ~Earshot();

    Earshot(const Earshot&) = delete;
    Earshot& operator=(const Earshot&) = delete;
    Earshot(Earshot&&) = delete;
    Earshot& operator=(Earshot&&) = delete;

    /** @brief How the source is captured. See execute_capture_to_frame for what each setting means. */
    [[nodiscard]] CaptureBuilder& capture() { return m_capture; }

    /** @brief Operations added here run after the capture, each pipeline cycle. */
    [[nodiscard]] BufferPipeline& pipeline() { return *m_pipeline; }

    /** @brief Hand each captured delivery to @p consumer and its result to @p handler. */
    template <EarshotConsumer C, typename Handler>
    void hook(std::shared_ptr<C> consumer, Handler handler)
    {
        add_consumer(adapt(std::move(consumer), std::move(handler)), false);
    }

    /**
     * @brief Everything captured while the capture's condition held, once, after it stops holding.
     *
     * Needs capture().until_condition. A span about to pass @p max_seconds is
     * handed on and the next begins.
     */
    void on_span(SpanFunction handler, double max_seconds = 30.0);

    /** @brief As on_span, handing each span to a consumer and its result to @p handler. */
    template <EarshotConsumer C, typename Handler>
    void on_span(std::shared_ptr<C> consumer, Handler handler, double max_seconds = 30.0)
    {
        set_span_limit(max_seconds);
        add_consumer(adapt(std::move(consumer), std::move(handler)), true);
    }

    /**
     * @brief Begin listening.
     * @throws std::invalid_argument When a span is asked of a capture with no condition, or the pipeline refuses to run.
     * @throws std::logic_error When already started.
     */
    void start();

    /** @brief End listening. Results not yet delivered are discarded. An Earshot does not start again. */
    void stop();

    [[nodiscard]] bool is_listening() const;

    /** @brief Deliveries and spans consumers could not take. */
    [[nodiscard]] uint64_t dropped() const;

private:
    using Delivery = std::shared_ptr<const std::vector<double>>;

    struct Consumer {
        std::function<bool(const std::vector<double>&)> begin;
        std::function<bool()> finish;
        Memory::FixedQueue<Delivery, std::bit_ceil(k_backlog + 1)> backlog {};
        bool running { false };
        bool spans { false };
    };

    struct State;

    template <typename Input>
    static Input input_of(const std::vector<double>& samples)
    {
        return Input { std::vector<Kakshya::DataVariant> { Kakshya::DataVariant { samples } } };
    }

    [[nodiscard]] static bool fence_signaled(Portal::Graphics::FenceID fence);

    template <typename C, typename Handler>
    static Consumer adapt(std::shared_ptr<C> consumer, Handler handler)
    {
        using Input = typename C::input_type;
        Consumer out;

        if constexpr (SubmittableConsumer<C>) {
            out.begin = [consumer](const std::vector<double>& samples) {
                return static_cast<bool>(consumer->submit(input_of<Input>(samples)));
            };
            out.finish = [consumer, handler]() mutable {
                if (!consumer->ready()) {
                    return false;
                }
                if (auto result = consumer->collect()) {
                    handler(*result);
                }
                return true;
            };
        } else if constexpr (DispatchableConsumer<C>) {
            auto fence = std::make_shared<Portal::Graphics::FenceID>(Portal::Graphics::INVALID_FENCE);
            out.begin = [consumer, fence](const std::vector<double>& samples) {
                *fence = consumer->dispatch_async(input_of<Input>(samples));
                return *fence != Portal::Graphics::INVALID_FENCE;
            };
            out.finish = [consumer, fence, handler]() mutable {
                if (!fence_signaled(*fence)) {
                    return false;
                }
                handler(consumer->collect_result());
                return true;
            };
        } else {
            using Result = std::remove_cvref_t<decltype(consumer->apply_operation(std::declval<const Input&>()))>;
            auto done = std::make_shared<Memory::PendingQueue<std::optional<Result>, 2>>();
            auto running = std::make_shared<Parallel::AsyncGroup<void>>();
            out.begin = [consumer, done, running](const std::vector<double>& samples) {
                running->submit(std::async(std::launch::async, [consumer, done, input = input_of<Input>(samples)]() {
                    std::optional<Result> result;
                    try {
                        result = consumer->apply_operation(input);
                    } catch (const std::exception& e) {
                        MF_ERROR(Journal::Component::Kriya, Journal::Context::AsyncIO,
                            "Earshot: a hooked operation failed: {}", e.what());
                    }
                    static_cast<void>(done->push(std::move(result)));
                }));
                return true;
            };
            out.finish = [done, running, handler]() mutable {
                bool finished = false;
                done->drain([&](std::optional<Result>&& result) {
                    finished = true;
                    if (result) {
                        handler(*result);
                    }
                });
                return finished;
            };
        }
        return out;
    }

    void add_consumer(Consumer consumer, bool spans);
    void set_span_limit(double max_seconds);
    static void deliver(State& state, const Delivery& samples, bool spans);
    static Vruta::GraphicsRoutine attend(std::shared_ptr<State> state);

    std::shared_ptr<Buffers::BufferManager> m_buffer_manager;
    std::shared_ptr<Vruta::TaskScheduler> m_scheduler;
    std::shared_ptr<Buffers::AudioBuffer> m_source;
    std::optional<uint32_t> m_channel;
    CaptureBuilder m_capture;
    std::shared_ptr<BufferPipeline> m_pipeline;
    std::shared_ptr<State> m_state;
    std::shared_ptr<Vruta::Routine> m_routine;
    bool m_started { false };
    bool m_stopped { false };
};

} // namespace MayaFlux::Kriya
