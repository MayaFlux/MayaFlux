#pragma once

#include "BufferPipeline.hpp"
#include "Capture.hpp"
#include "PipelineHelpers/EarshotConsumer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Transitive/Memory/PendingQueue.hpp"
#include "MayaFlux/Transitive/Memory/RingBuffer.hpp"
#include "MayaFlux/Transitive/Parallel/AsyncGroup.hpp"

#include <deque>

namespace MayaFlux::Buffers {
class AudioBuffer;
class BufferManager;
}

namespace MayaFlux::Kakshya {
struct StreamSlice;
}

namespace MayaFlux::Kriya {

/** @brief One cut of an Earshot: what it hears and how. */
struct EarshotCut {
    std::vector<std::shared_ptr<Buffers::AudioBuffer>> buffers; ///< One for each channel: the source, or the voices of its slices.
    BufferOperation capture; ///< How it is captured, as get_capture() has it.
    std::shared_ptr<Kakshya::DynamicSoundStream> record; ///< What keeps all it hears, or null.
    bool sliced {}; ///< It hears slices of a stream and not the source.
};

/** @brief One consumer or handler of an Earshot. */
struct EarshotHook {
    std::type_index type { typeid(void) }; ///< The consumer or the matrix. void for a function of on_heard() or on_span().
    size_t cut {}; ///< The cut it is given.
    bool spans {}; ///< It is given whole spans and not deliveries.
    bool running {}; ///< It has not finished the last it was given.
    size_t waiting {}; ///< Deliveries that wait for it, k_backlog at most unless its cut keeps all.
};

/** @brief Where an Earshot is. */
struct EarshotState {
    bool listening {};
    uint64_t dropped {}; ///< Deliveries and spans that were not taken.
    uint64_t lost {}; ///< Samples the frame side came too late for.
    double open_seconds {}; ///< Length so far of the span that is open, 0 for none.
    std::shared_ptr<const std::vector<EarshotCut>> cuts;
    std::vector<EarshotHook> hooks;
    std::weak_ptr<BufferPipeline> pipeline;
};

/** @brief Kept by the routine of a started Earshot, to get from a task to what it hears. */
struct RunningEarshot {
    std::function<std::optional<EarshotState>()> state; ///< Nothing once the Earshot and its run are gone.
};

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
 * captured to Yantra (a context, an operation, a pipeline, a grammar or a matrix
 * chain) and brings the result back on a later frame; on_span(), which gives
 * whole gated stretches; further cuts through capture(n), of the source or of a
 * stream through a slice; and record_to(), which keeps what a cut hears.
 *
 * Every delivery is a container: a stream holding exactly what was heard, at the
 * scheduler's sample rate, with a channel for each the cut hears: one for each
 * source buffer or input channel, or for each channel of a slice. A condition is
 * asked once a cycle and holds for all of them. A consumer is given it in whichever of the HeardAs forms
 * it takes, and an on_heard() handler is given the stream itself. It also knows
 * where it was heard, as heard_regions, and the stream those index, as
 * heard_from, when there is one. A handler of a consumer takes the result,
 * the result and the regions, or the result, the regions and the stream.
 *
 * A hooked consumer has one run in flight. What arrives meanwhile waits in order,
 * k_backlog deliveries at most, after which the oldest are dropped and counted, or
 * all of it with keep_all(). A
 * SubmittableConsumer and a DispatchableConsumer run on the frame; a
 * BlockingConsumer and a matrix chain run on another thread through std::async,
 * and a tensor they leave on the device is complete when the handler gets it.
 * An operation that keeps state between runs belongs to one hook.
 *
 * Set everything up before start(). One Earshot hears one way; make another for
 * another.
 *
 * @code
 * auto earshot = MayaFlux::create_earshot(0);
 * earshot->capture().with_window(1024, 0.75F);
 * earshot->hook(analyzer, [](const auto& spectrum) { });
 *
 * auto kept = std::make_shared<Kakshya::DynamicSoundStream>(48000, 1);
 * kept->enable_circular_buffer(48000 * 8);
 * earshot->record_to(kept);
 *
 * earshot->capture(1, Kakshya::StreamSlice::from_stream(kept).with_looping(true).with_speed(0.5))
 *     .with_window(4096, 0.5F);
 * earshot->hook(
 *     matrix, [](auto chain) { return chain.template then<Shape>("shape").to_io(); },
 *     [](const auto& shaped, const Kakshya::RegionGroup& from) { }, 1);
 * earshot->start();
 * @endcode
 */
class MAYAFLUX_API Earshot {
public:
    /** @brief A whole span of channel 0 and the position of its first sample, counted from start(). */
    using SpanFunction = std::function<void(std::span<const double>, uint64_t)>;

    /** @brief What was heard as a stream, and where it was heard. */
    using HeardFunction = std::function<void(const std::shared_ptr<Kakshya::DynamicSoundStream>&, const Kakshya::RegionGroup&)>;

    /** @brief Deliveries a busy consumer holds before the oldest is dropped, where its cut does not keep all. */
    static constexpr size_t k_backlog = 8;

    /** @brief Listen to an input channel. The listener is registered by start() and let go by stop(). */
    Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        uint32_t input_channel);

    /** @brief Listen to several input channels at once, each a channel of what is heard, in this order. */
    Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::vector<uint32_t>& input_channels);

    /** @brief Follow an audio buffer something else processes. */
    Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::AudioBuffer>& source);

    /**
     * @brief Follow several audio buffers of one block size at once, each a channel
     *        of what is heard, in this order.
     * @throws std::invalid_argument When there are none or their block sizes differ.
     */
    Earshot(const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::vector<std::shared_ptr<Buffers::AudioBuffer>>& sources);

    /** @brief Stops, and waits for a run still in flight on another thread. */
    ~Earshot();

    Earshot(const Earshot&) = delete;
    Earshot& operator=(const Earshot&) = delete;
    Earshot(Earshot&&) = delete;
    Earshot& operator=(Earshot&&) = delete;

    /**
     * @brief How a cut is captured. See execute_capture_to_frame for what each setting means.
     *
     * Cut 0 is the Earshot's own. Asking for the next number makes another cut of
     * the same source, with its own settings and hooks. Source processing and
     * on_span() follow cut 0. Operations added to pipeline() read
     * cut 0, or a later cut on a cycle where cut 0 has nothing.
     *
     * @throws std::invalid_argument When @p cut skips a number.
     * @throws std::logic_error When it would make a cut after start().
     */
    [[nodiscard]] CaptureBuilder& capture(size_t cut = 0);

    /**
     * @brief Make the next cut one that hears a stream through a slice, not the source.
     *
     * The cut hears the slice's source_channel, or when that is unset every channel
     * of its region, through a voice for each. The slice's region, speed, looping,
     * loop count, time map, repeat, level and envelope apply, as on a sampler voice,
     * and it is not sent to any output. It
     * starts with the Earshot and delivers nothing once it has ended. Over this
     * Earshot's own record it is a second reading of what was heard, and
     * tap_slice makes such a slice from the settings a TapSet tap takes. A stream's
     * length is read when the cut is made, so give a ring or a filled stream.
     *
     * @param cut The next unused number, 1 or more.
     * @return The cut's capture settings.
     * @throws std::invalid_argument When @p cut is not the next number or the slice has no stream.
     * @throws std::logic_error After start().
     */
    CaptureBuilder& capture(size_t cut, Kakshya::StreamSlice slice);

    /**
     * @brief Make the next cut one that hears a pool of voices: every slice of @p pool, each through voices of its own.
     *
     * The cut hears each slice as capture(cut, slice) hears one and delivers them side by side, the channels of the
     * first slice first, so a pool of n slices of one channel each is delivered as n channels. The slices may read
     * different streams and any regions of them. A pool of one is a slice cut. With more, heard_from is empty and the
     * regions heard index the channels delivered, from 0, as no one stream is read.
     *
     * @param cut The next unused number, 1 or more.
     * @param pool The slices, at least one, each with a stream.
     * @return The cut's capture settings.
     * @throws std::invalid_argument When @p cut is not the next number, or the pool is empty or a slice has no stream.
     * @throws std::logic_error When it would make a cut after start().
     */
    CaptureBuilder& capture(size_t cut, std::vector<Kakshya::StreamSlice> pool);

    /**
     * @brief The slice of one channel of a cut made over one. Edits take effect on its next block.
     * @throws std::invalid_argument When the cut was not made over a slice or has no such channel.
     */
    [[nodiscard]] Kakshya::StreamSlice& slice(size_t cut, size_t channel = 0);

    /** @brief How many channels a cut hears, 0 for no such cut. */
    [[nodiscard]] size_t channels(size_t cut = 0) const;

    /**
     * @brief Start a slice cut again from the beginning of its region, with its slice as it now is.
     * @throws std::invalid_argument When the cut was not made over a slice.
     */
    void trigger(size_t cut);

    /** @brief Operations added here run after the capture, each pipeline cycle. */
    [[nodiscard]] BufferPipeline& pipeline() { return *m_pipeline; }

    /** @brief Hand each delivery of a cut to @p consumer and its result to @p handler. */
    template <EarshotConsumer C, typename Handler>
    void hook(std::shared_ptr<C> consumer, Handler handler, size_t cut = 0)
    {
        add_consumer(adapt(std::move(consumer), std::move(handler)), false, cut, typeid(C));
    }

    /** @brief Run @p chain over @p matrix on each delivery of a cut and hand its result to @p handler. */
    template <typename M, typename Chain, typename Handler>
        requires HeardChain<M, Chain>
    void hook(std::shared_ptr<M> matrix, Chain chain, Handler handler, size_t cut = 0)
    {
        add_consumer(adapt_chain(std::move(matrix), std::move(chain), std::move(handler)), false, cut, typeid(M));
    }

    /**
     * @brief Drop nothing that waits for the consumers of a cut.
     *
     * For what carries something from one delivery to the next, such as a model over a stream, where a gap would be
     * heard as a cut. Waiting deliveries that follow on from each other are joined, so a consumer that fell behind is
     * given all it missed in one longer part, with a region in heard_regions for each. Any others, such as
     * windows that overlap, wait one by one. What a consumer itself refuses is still counted as dropped. One that
     * is slower than the sound for good waits for more and more.
     */
    void keep_all(size_t cut = 0);

    /**
     * @brief Give every delivery of a cut as a stream, on the frame and without waiting on anything.
     */
    void on_heard(HeardFunction handler, size_t cut = 0);

    /**
     * @brief Append everything a cut hears to a stream, a block at a time on the capture side.
     *
     * One record for each cut. Blocks a condition refuses are kept too, so frame n
     * of a stream that began empty is position n of the cut, modulo the capacity of
     * a ring. A linear stream grows on the capture side when it runs out, so give a
     * ring or one sized with ensure_capacity.
     *
     * @param stream Kept by the Earshot, and yours to read and maintain.
     * @param channel Channel of the stream to write first. The cut's further
     *        channels go to the ones after it.
     * @param cut A cut already made.
     * @throws std::invalid_argument When there is no such cut, or no stream with the channels it needs.
     * @throws std::logic_error When already started.
     */
    void record_to(std::shared_ptr<Kakshya::DynamicSoundStream> stream, uint32_t channel = 0, size_t cut = 0);

    /** @brief The record of a cut, or null. */
    [[nodiscard]] std::shared_ptr<Kakshya::DynamicSoundStream> record(size_t cut = 0) const;

    /**
     * @brief Everything captured while the capture's condition held, once, after it stops holding.
     *
     * Needs capture().until_condition. A span about to pass @p max_seconds is
     * handed on and the next begins.
     */
    void on_span(SpanFunction handler, double max_seconds = 30.0);

    /** @brief As on_span, giving each span as a stream. */
    void on_span(HeardFunction handler, double max_seconds = 30.0);

    /** @brief As on_span, handing each span to a consumer and its result to @p handler. */
    template <EarshotConsumer C, typename Handler>
    void on_span(std::shared_ptr<C> consumer, Handler handler, double max_seconds = 30.0)
    {
        set_span_limit(max_seconds);
        add_consumer(adapt(std::move(consumer), std::move(handler)), true, 0, typeid(C));
    }

    /** @brief As on_span, running @p chain over @p matrix on each span. */
    template <typename M, typename Chain, typename Handler>
        requires HeardChain<M, Chain>
    void on_span(std::shared_ptr<M> matrix, Chain chain, Handler handler, double max_seconds = 30.0)
    {
        set_span_limit(max_seconds);
        add_consumer(adapt_chain(std::move(matrix), std::move(chain), std::move(handler)), true, 0, typeid(M));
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

    /** @brief Its cuts, and what each consumer and handler is doing. */
    [[nodiscard]] EarshotState state() const;

    /** @brief Deliveries and spans consumers could not take. */
    [[nodiscard]] uint64_t dropped() const;

private:
    struct Delivery {
        std::shared_ptr<const std::vector<std::vector<double>>> channels;
        std::shared_ptr<const Kakshya::RegionGroup> where;
        std::shared_ptr<Kakshya::DynamicSoundStream> stream;
        std::shared_ptr<Kakshya::DynamicSoundStream> from;
    };

    struct Consumer {
        std::function<bool(const Delivery&)> begin;
        std::function<bool()> finish;
        std::deque<Delivery> backlog {};
        size_t cut { 0 };
        bool running { false };
        bool spans { false };
        std::type_index type { typeid(void) };
    };

    struct State;
    struct Cut;

    /** A delivery in the form a consumer takes. */
    template <typename Input>
    static Input input_of(const Delivery& heard)
    {
        auto input = [&] {
            if constexpr (std::same_as<Input, Yantra::ContainerIO>) {
                return Input { std::shared_ptr<Kakshya::SignalSourceContainer>(heard.stream), heard.stream };
            } else if constexpr (std::same_as<Input, Yantra::RegionGroupIO> || std::same_as<Input, Yantra::RegionIO>) {
                const auto whole = Kakshya::Region::audio_span(0, heard.stream->get_num_frames() - 1,
                    0, heard.stream->get_num_channels() - 1);
                if constexpr (std::same_as<Input, Yantra::RegionIO>) {
                    return Input { whole, heard.stream };
                } else {
                    Kakshya::RegionGroup group("heard");
                    group.add_region(whole);
                    return Input { std::move(group), heard.stream };
                }
            } else {
                std::vector<Kakshya::DataVariant> samples(heard.channels->begin(), heard.channels->end());
                Input made { std::move(samples) };
                if constexpr (requires { made.set_container(heard.stream); }) {
                    made.set_container(heard.stream);
                }
                return made;
            }
        }();
        if constexpr (requires { input.facets.set(heard_regions(), *heard.where); }) {
            input.facets.set(heard_regions(), *heard.where);
            if (heard.from) {
                input.facets.set(heard_from(), heard.from);
            }
        }
        return input;
    }

    [[nodiscard]] static bool has_completed(Core::TimelinePoint point);

    template <typename Handler, typename Result>
    static void hand(Handler& handler, Result&& result, const Delivery& heard)
    {
        if constexpr (std::invocable<Handler&, Result, const Kakshya::RegionGroup&, const std::shared_ptr<Kakshya::DynamicSoundStream>&>) {
            handler(std::forward<Result>(result), *heard.where, heard.stream);
        } else if constexpr (std::invocable<Handler&, Result, const Kakshya::RegionGroup&>) {
            handler(std::forward<Result>(result), *heard.where);
        } else {
            handler(std::forward<Result>(result));
        }
    }

    /** A consumer whose work blocks: one run at a time on another thread, its result handed back on the frame. */
    template <typename Input, typename Work, typename Handler>
    static Consumer adapt_work(Work work, Handler handler)
    {
        using Result = std::remove_cvref_t<std::invoke_result_t<Work&, const Input&>>;
        using Finished = std::pair<std::optional<Result>, Delivery>;

        auto done = std::make_shared<Memory::PendingQueue<Finished, 2>>();
        auto running = std::make_shared<Parallel::AsyncGroup<void>>();

        Consumer out;
        out.begin = [work, done, running](const Delivery& heard) {
            running->submit(std::async(std::launch::async,
                [work, done, input = input_of<Input>(heard), heard]() mutable {
                    Finished finished { std::nullopt, heard };
                    try {
                        finished.first = work(input);
                        if constexpr (requires { { finished.first->data->wait() } -> std::same_as<bool>; }) {
                            if (finished.first->data && !finished.first->data->wait()) {
                                MF_ERROR(Journal::Component::Kriya, Journal::Context::AsyncIO,
                                    "Earshot: the device could not finish the result of a hooked operation");
                                finished.first.reset();
                            }
                        }
                    } catch (const std::exception& e) {
                        MF_ERROR(Journal::Component::Kriya, Journal::Context::AsyncIO,
                            "Earshot: a hooked operation failed: {}", e.what());
                    }
                    static_cast<void>(done->push(std::move(finished)));
                }));
            return true;
        };
        out.finish = [done, running, handler]() mutable {
            bool finished = false;
            done->drain([&](Finished&& result) {
                finished = true;
                if (result.first) {
                    hand(handler, *result.first, result.second);
                }
            });
            return finished;
        };
        return out;
    }

    template <typename M, typename Chain, typename Handler>
    static Consumer adapt_chain(std::shared_ptr<M> matrix, Chain chain, Handler handler)
    {
        return adapt_work<HeardDatum>(
            [matrix = std::move(matrix), chain = std::move(chain)](const HeardDatum& input) mutable {
                return chain(matrix->with(input));
            },
            std::move(handler));
    }

    template <typename C, typename Handler>
    static Consumer adapt(std::shared_ptr<C> consumer, Handler handler)
    {
        using Input = heard_input_t<C>;
        Consumer out;

        auto given = std::make_shared<Delivery>();
        if constexpr (SubmittableConsumer<C>) {
            out.begin = [consumer, given](const Delivery& heard) {
                *given = heard;
                return static_cast<bool>(consumer->submit(input_of<Input>(heard)));
            };
            out.finish = [consumer, given, handler]() mutable {
                if (!consumer->ready()) {
                    return false;
                }
                if (auto result = consumer->collect()) {
                    hand(handler, *result, *given);
                }
                return true;
            };
        } else if constexpr (DispatchableConsumer<C>) {
            const auto pending = std::make_shared<Core::TimelinePoint>();
            out.begin = [consumer, pending, given](const Delivery& heard) {
                *given = heard;
                *pending = consumer->dispatch_async(input_of<Input>(heard));
                return static_cast<bool>(*pending);
            };
            out.finish = [consumer, pending, given, handler]() mutable {
                if (!has_completed(*pending)) {
                    return false;
                }
                hand(handler, consumer->collect_result(), *given);
                return true;
            };
        } else {
            return adapt_work<Input>(
                [consumer](const Input& input) {
                    if constexpr (OperationConsumer<C>) {
                        return consumer->apply_operation(input);
                    } else {
                        return consumer->process(input);
                    }
                },
                std::move(handler));
        }
        return out;
    }

    void add_consumer(Consumer consumer, bool spans, size_t cut, std::type_index type);
    static EarshotState state_of(const State& state);
    [[nodiscard]] std::shared_ptr<const std::vector<EarshotCut>> described_cuts() const;
    void set_span_limit(double max_seconds);
    static void deliver(State& state, const Delivery& heard, bool spans, size_t cut);
    static Vruta::GraphicsRoutine attend(std::shared_ptr<State> state);

    std::shared_ptr<Buffers::BufferManager> m_buffer_manager;
    std::weak_ptr<Vruta::TaskScheduler> m_scheduler; ///< Weak, since its tasks hold this
    std::vector<std::shared_ptr<Buffers::AudioBuffer>> m_sources;
    std::vector<uint32_t> m_channels;
    [[nodiscard]] Cut& voiced_cut(size_t cut) const;

    std::vector<std::unique_ptr<Cut>> m_cuts;
    std::shared_ptr<BufferPipeline> m_pipeline;
    std::shared_ptr<State> m_state;
    std::shared_ptr<Vruta::Routine> m_routine;
    bool m_started { false };
    bool m_stopped { false };
};

} // namespace MayaFlux::Kriya
