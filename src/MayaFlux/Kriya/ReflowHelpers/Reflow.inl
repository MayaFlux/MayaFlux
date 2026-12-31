#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kriya/ReflowHelpers/ReflowSelect.hpp"
#include "MayaFlux/Kriya/Tasks.hpp"
#include "MayaFlux/Vruta/ChronUtils.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Kriya {

template <typename Frame>
Reflow<Frame>::Reflow(std::shared_ptr<const Kakshya::FrameSource<Frame>> source,
    std::shared_ptr<const Kakshya::SampledFrames<Frame>> sampled, Sink sink,
    std::vector<FrameOperation<Frame>> operations, FrameSelection selection, Rewrite rewrite, double cycle_rate)
    : m_source(std::move(source))
    , m_sampled(std::move(sampled))
    , m_sink(std::move(sink))
    , m_selection(selection)
    , m_rewrite(rewrite)
    , m_cycle_rate(cycle_rate)
    , m_actions(std::vector<std::shared_ptr<const Action>> {})
    , m_listeners(std::vector<Listener> {})
    , m_lanes(std::vector<std::shared_ptr<Lane>> {})
    , m_current(std::shared_ptr<const Frame> {})
{
    for (auto& operation : operations) {
        if (operation.kind() == FrameOperation<Frame>::Kind::Mix) {
            m_mix = operation.mix_fn();
        } else {
            m_operations.push_back(std::move(operation));
        }
    }
}

template <typename Frame>
Reflow<Frame>::~Reflow()
{
    stop();
}

template <typename Frame>
std::shared_ptr<Course> Reflow<Frame>::add_course(const CourseSetting& setting, bool paused)
{
    return add_route(CourseRoute<Frame> { .course = setting, .paused = paused });
}

template <typename Frame>
std::shared_ptr<Course> Reflow<Frame>::add_route(const CourseRoute<Frame>& route)
{
    if (route.every == 0 || !std::isfinite(route.enters_after) || route.enters_after < 0.0) {
        return nullptr;
    }
    if (route.source && route.sampled) {
        return nullptr;
    }
    if (route.selector && (route.source || route.sampled)) {
        return nullptr;
    }
    for (const auto& operation : route.operations) {
        if (!operation.valid() || operation.kind() == FrameOperation<Frame>::Kind::Mix) {
            return nullptr;
        }
    }

    auto lane = std::make_shared<Lane>();
    Input input;
    input.selector = route.selector;
    if (!route.selector) {
        if (route.sampled) {
            input.sampled = route.sampled;
        } else if (route.source) {
            input.source = route.source;
        } else {
            input.sampled = m_sampled;
            input.source = m_source;
        }
        if (!input.source && !input.sampled) {
            return nullptr;
        }
        if (input.source && input.source->count() == 0) {
            return nullptr;
        }
    }
    lane->input.publish(std::move(input));

    lane->sink = route.sink ? route.sink : Sink {};
    if (!lane->sink && !m_sink) {
        return nullptr;
    }

    CourseSetting setting = route.course;
    if (route.selector && !setting.usable()) {
        setting = CourseSetting { .in = 0.0, .out = 1.0, .edge = CourseEdge::Hold };
    }
    auto course = Course::create(m_cycle_rate, setting, route.paused);
    if (!course) {
        return nullptr;
    }

    lane->course = course;
    lane->operations = route.operations;
    lane->every = route.every;
    lane->selection = route.selection;
    lane->enter_cycle = m_cycle_cell.load(std::memory_order_relaxed)
        + static_cast<uint64_t>(std::ceil(route.enters_after * m_cycle_rate));

    m_lanes.update([&lane](std::vector<std::shared_ptr<Lane>>& all) { all.push_back(lane); });
    return course;
}

template <typename Frame>
bool Reflow<Frame>::remove_course(const std::shared_ptr<Course>& course)
{
    bool removed = false;
    m_lanes.update([&](std::vector<std::shared_ptr<Lane>>& all) {
        const auto it = std::ranges::find_if(all, [&course](const auto& lane) { return lane->course == course; });
        removed = it != all.end();
        if (removed) {
            all.erase(it);
        }
        return removed;
    });
    return removed;
}

template <typename Frame>
bool Reflow<Frame>::replace_input(const std::shared_ptr<Course>& course, Input input)
{
    const auto pinned = m_lanes.read();
    if (!pinned) {
        return false;
    }
    for (const auto& lane : *pinned) {
        if (lane->course == course) {
            lane->input.publish(std::move(input));
            return true;
        }
    }
    return false;
}

template <typename Frame>
bool Reflow<Frame>::set_source(const std::shared_ptr<Course>& course, std::shared_ptr<const Kakshya::FrameSource<Frame>> source)
{
    if (!source || source->count() == 0) {
        return false;
    }
    return replace_input(course, Input { .source = std::move(source), .sampled = nullptr, .selector = {} });
}

template <typename Frame>
bool Reflow<Frame>::set_sampled(const std::shared_ptr<Course>& course, std::shared_ptr<const Kakshya::SampledFrames<Frame>> sampled)
{
    if (!sampled) {
        return false;
    }
    return replace_input(course, Input { .source = nullptr, .sampled = std::move(sampled), .selector = {} });
}

template <typename Frame>
bool Reflow<Frame>::set_selector(const std::shared_ptr<Course>& course, FrameSelector<Frame> selector)
{
    if (!selector) {
        return false;
    }
    return replace_input(course, Input { .source = nullptr, .sampled = nullptr, .selector = std::move(selector) });
}

template <typename Frame>
std::vector<std::shared_ptr<Course>> Reflow<Frame>::courses() const
{
    std::vector<std::shared_ptr<Course>> result;
    if (const auto pinned = m_lanes.read()) {
        result.reserve(pinned->size());
        for (const auto& lane : *pinned) {
            result.push_back(lane->course);
        }
    }
    return result;
}

template <typename Frame>
ReflowState Reflow<Frame>::state() const
{
    return {
        .cycle = cycle(),
        .writes = writes(),
        .skips = skips(),
        .holds = holds(),
        .failures = failures(),
        .controls = get(),
        .courses = courses(),
        .frame = typeid(Frame),
    };
}

template <typename Frame>
std::shared_ptr<const Frame> Reflow<Frame>::current() const
{
    const auto pinned = m_current.read();
    return pinned ? *pinned : nullptr;
}

template <typename Frame>
std::shared_ptr<const Frame> Reflow<Frame>::current(const std::shared_ptr<Course>& course) const
{
    const auto pinned = m_lanes.read();
    if (!pinned) {
        return nullptr;
    }
    for (const auto& lane : *pinned) {
        if (lane->course == course) {
            const auto shown = lane->shown.read();
            return shown ? *shown : nullptr;
        }
    }
    return nullptr;
}

template <typename Frame>
bool Reflow<Frame>::every(double seconds, std::function<void(Reflow&)> action)
{
    if (!action || !std::isfinite(seconds)) {
        return false;
    }

    auto planned = std::make_shared<const Action>(Action {
        .cycles = static_cast<uint64_t>(std::max(std::round(seconds * m_cycle_rate), 1.0)),
        .from = cycle(),
        .run = std::move(action) });
    m_actions.update([&planned](std::vector<std::shared_ptr<const Action>>& all) { all.push_back(planned); });
    return true;
}

template <typename Frame>
std::shared_ptr<ReflowEvents> Reflow<Frame>::subscribe(ReflowEventKind kind)
{
    auto source = std::make_shared<ReflowEvents>();
    m_listeners.update([&](std::vector<Listener>& listeners) {
        listeners.push_back({ .kind = kind, .source = source });
    });
    return source;
}

template <typename Frame>
void Reflow<Frame>::announce(ReflowEventKind kind, uint64_t cycle, uint64_t value) const
{
    const auto listeners = m_listeners.read();
    if (!listeners) {
        return;
    }
    const ReflowEvent event { .kind = kind, .cycle = cycle, .value = value };
    for (const auto& listener : *listeners) {
        if (listener.kind == kind) {
            listener.source->signal(event);
        }
    }
}

template <typename Frame>
void Reflow<Frame>::hold()
{
    m_holds.fetch_add(1, std::memory_order_relaxed);
    if (!m_holding) {
        m_holding = true;
        MF_RT_WARN(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
            "Reflow: no frame could be read; keeping the last frame written until one can");
    }
}

template <typename Frame>
bool Reflow<Frame>::operate(const std::vector<FrameOperation<Frame>>& operations,
    const FrameContext& context, std::shared_ptr<const Frame>& frame)
{
    for (const auto& operation : operations) {
        switch (operation.kind()) {
        case FrameOperation<Frame>::Kind::Transform:
            frame = operation.transform_fn()(context, std::move(frame));
            if (!frame) {
                return false;
            }
            break;
        case FrameOperation<Frame>::Kind::Derive:
            operation.derive_fn()(context, frame);
            break;
        case FrameOperation<Frame>::Kind::Condition:
            if (!operation.condition_fn()(context, frame)) {
                return false;
            }
            break;
        case FrameOperation<Frame>::Kind::Mix:
            break;
        }
    }
    return true;
}

template <typename Frame>
bool Reflow<Frame>::read_lane(Lane& lane, const FrameContext& context, const CourseStep& step,
    FrameSelection selection, std::vector<WeightedFrame<Frame>>& into)
{
    const double weight = lane.course->weight();
    const auto pinned = lane.input.read();
    if (!pinned) {
        return false;
    }
    const Input& input = *pinned;
    const size_t before = into.size();

    const auto hold_picks = [&lane, &into, before] {
        std::vector<std::shared_ptr<const Frame>> held;
        held.reserve(into.size() - before);
        for (size_t i = before; i < into.size(); ++i) {
            held.push_back(into[i].frame);
        }
        lane.held = std::move(held);
    };

    if (input.selector) {
        if (!(weight > 0.0)) {
            lane.held.clear();
            return false;
        }
        input.selector(context, into);

        auto kept = into.begin() + static_cast<std::ptrdiff_t>(before);
        for (auto it = kept; it != into.end(); ++it) {
            it->weight *= weight;
            if (it->frame && it->weight > 0.0 && std::isfinite(it->weight)) {
                if (it != kept) {
                    *kept = std::move(*it);
                }
                ++kept;
            }
        }
        into.erase(kept, into.end());
        hold_picks();

        if (into.size() == before) {
            lane.course->report_miss(0);
            return false;
        }
        const auto heaviest = std::max_element(into.begin() + static_cast<std::ptrdiff_t>(before), into.end(),
            [](const auto& a, const auto& b) { return a.weight < b.weight; });
        lane.course->report_frame(heaviest->index);
        return true;
    }

    const double time = step.time;

    if (input.sampled) {
        lane.held.clear();
        if (!(weight > 0.0)) {
            return false;
        }
        auto frame = input.sampled->sample(time);
        if (!frame) {
            lane.course->report_miss(0);
            return false;
        }
        into.push_back({ .frame = std::move(frame), .weight = weight, .index = 0 });
        return true;
    }

    if (!input.source) {
        return false;
    }
    const auto location = input.source->locate(time);
    if (!location) {
        lane.course->report_miss(0);
        return false;
    }

    const auto picks = Detail::select_frames(*location, lane.selection.value_or(selection), weight);
    bool read_any = false;
    for (size_t i = 0; i < picks.count; ++i) {
        const auto& pick = picks.items[i];
        auto frame = input.source->read(pick.index);
        if (!frame) {
            lane.course->report_miss(pick.index);
            continue;
        }
        into.push_back({ .frame = std::move(frame), .weight = pick.weight, .index = pick.index });
        read_any = true;
    }
    hold_picks();
    if (read_any) {
        lane.course->report_frame(Detail::nearest_frame(*location));
    }
    return read_any;
}

template <typename Frame>
std::shared_ptr<const Frame> Reflow<Frame>::reduce(
    const FrameContext& context, const std::vector<WeightedFrame<Frame>>& frames) const
{
    if (frames.size() == 1) {
        return frames.front().frame;
    }
    if (m_mix) {
        return (*m_mix)(context, std::span<const WeightedFrame<Frame>>(frames));
    }
    return std::ranges::max_element(frames, {}, &WeightedFrame<Frame>::weight)->frame;
}

template <typename Frame>
void Reflow<Frame>::run_actions(uint64_t cycle) noexcept
{
    const auto pinned = m_actions.read();
    if (!pinned) {
        return;
    }
    for (const auto& action : *pinned) {
        if (cycle <= action->from || (cycle - action->from) % action->cycles != 0) {
            continue;
        }
        try {
            action->run(*this);
        } catch (const std::exception& error) {
            MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
                "Reflow: an action threw: {}", error.what());
        } catch (...) {
            MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
                "Reflow: an action threw");
        }
    }
}

template <typename Frame>
void Reflow<Frame>::advance()
{
    if (m_controls.enabled.has_value() && m_controls.enabled.value() == 0.0) {
        return;
    }

    struct AfterCycle {
        Reflow& reflow;
        uint64_t cycle;
        ~AfterCycle() { reflow.run_actions(cycle); }
    } after { *this, m_cycle };
    const FrameSelection selection = m_controls.selection.has_value()
        ? m_controls.selection.value<FrameSelection>()
        : m_selection;
    const Rewrite rewrite = m_controls.rewrite.has_value()
        ? m_controls.rewrite.value<Rewrite>()
        : m_rewrite;

    const auto pinned = m_lanes.read();
    std::span<const std::shared_ptr<Lane>> lanes;
    if (pinned) {
        lanes = std::span<const std::shared_ptr<Lane>>(*pinned);
    }

    m_course_scratch.clear();
    for (const auto& lane : lanes) {
        m_course_scratch.push_back(lane->course);
    }

    const uint64_t cycle = m_cycle;
    const FrameContext context {
        .courses = m_course_scratch,
        .cycle = cycle,
        .time = static_cast<double>(cycle) / m_cycle_rate,
    };
    m_cycle_cell.store(++m_cycle, std::memory_order_relaxed);

    try {
        m_gathered.clear();
        size_t shared_due = 0;
        bool all_finished = !lanes.empty();

        for (const auto& lane : lanes) {
            if (cycle < lane->enter_cycle) {
                all_finished = false;
                continue;
            }

            const auto step = lane->course->advance(lane->course->advanced());
            all_finished = all_finished && lane->course->finished();
            const bool due = lane->every <= 1 || (cycle - lane->enter_cycle) % lane->every == 0;
            if (!due) {
                continue;
            }

            const bool own = static_cast<bool>(lane->sink);
            if (!own) {
                ++shared_due;
            }
            if (!step) {
                continue;
            }

            FrameContext lane_context = context;
            lane_context.course = lane->course.get();
            lane_context.elapsed = static_cast<double>(cycle - lane->enter_cycle) / m_cycle_rate;

            const bool reduced = own || !lane->operations.empty();
            m_lane_frames.clear();
            if (!read_lane(*lane, lane_context, *step, selection, reduced ? m_lane_frames : m_gathered) || !reduced) {
                continue;
            }

            auto frame = reduce(lane_context, m_lane_frames);
            if (!frame || !operate(lane->operations, lane_context, frame)) {
                m_skips.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            if (!own) {
                m_gathered.push_back({ .frame = std::move(frame), .weight = lane->course->weight(), .index = 0 });
                continue;
            }

            if (rewrite == Rewrite::OnChange && frame == lane->last_written) {
                m_skips.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            lane->sink(frame, lane_context);
            lane->shown.publish(frame);
            lane->last_written = std::move(frame);
            announce(ReflowEventKind::Written, cycle, m_writes.fetch_add(1, std::memory_order_relaxed) + 1);
        }

        if (all_finished != m_was_finished) {
            m_was_finished = all_finished;
            if (all_finished) {
                announce(ReflowEventKind::Finished, cycle, 0);
            }
        }

        if (m_gathered.empty()) {
            if (shared_due > 0) {
                hold();
                announce(ReflowEventKind::Held, cycle, m_holds.load(std::memory_order_relaxed));
            }
            return;
        }
        m_holding = false;

        auto frame = reduce(context, m_gathered);
        if (!frame || !operate(m_operations, context, frame)) {
            m_skips.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (rewrite == Rewrite::OnChange && frame == m_last_written) {
            m_skips.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        m_sink(frame, context);
        m_last_written = frame;
        m_current.publish(frame);
        announce(ReflowEventKind::Written, cycle, m_writes.fetch_add(1, std::memory_order_relaxed) + 1);
    } catch (const std::exception& error) {
        const auto failures = m_failures.fetch_add(1, std::memory_order_relaxed) + 1;
        MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
            "Reflow: a source, operation or sink threw: {}", error.what());
        announce(ReflowEventKind::Failed, cycle, failures);
    } catch (...) {
        const auto failures = m_failures.fetch_add(1, std::memory_order_relaxed) + 1;
        MF_RT_ERROR(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
            "Reflow: a source, operation or sink threw");
        announce(ReflowEventKind::Failed, cycle, failures);
    }
}

template <typename Frame>
void Reflow<Frame>::stop()
{
    if (!m_routine) {
        return;
    }
    m_routine->set_should_terminate(true);
    if (const auto scheduler = m_scheduler.lock()) {
        scheduler->cancel_task(m_routine);
    }
    m_routine.reset();
}

template <typename Frame>
ReflowBuilder<Frame>::ReflowBuilder(
    std::shared_ptr<const Kakshya::FrameSource<Frame>> source, Sink sink, double cycle_rate,
    std::shared_ptr<Vruta::TaskScheduler> scheduler)
    : m_source(std::move(source))
    , m_sink(std::move(sink))
    , m_cycle_rate(cycle_rate > 0.0 ? cycle_rate : static_cast<double>(Vruta::s_registered_frame_rate))
    , m_scheduler(std::move(scheduler))
{
}

template <typename Frame>
ReflowBuilder<Frame> ReflowBuilder<Frame>::sampling(
    const std::shared_ptr<const Kakshya::SampledFrames<Frame>>& sampled, Sink sink, double cycle_rate,
    std::shared_ptr<Vruta::TaskScheduler> scheduler)
{
    ReflowBuilder builder(nullptr, std::move(sink), cycle_rate, std::move(scheduler));
    builder.m_sampled = sampled;
    return builder;
}

template <typename Frame>
ReflowBuilder<Frame>& ReflowBuilder<Frame>::course(const CourseSetting& setting, bool paused)
{
    m_courses.push_back({ .setting = setting, .paused = paused });
    return *this;
}

template <typename Frame>
ReflowBuilder<Frame>& ReflowBuilder<Frame>::route(CourseRoute<Frame> route)
{
    m_routes.push_back(std::move(route));
    return *this;
}

template <typename Frame>
ReflowBuilder<Frame>& ReflowBuilder<Frame>::configure(const ReflowConfig<Frame>& config)
{
    for (const auto& setting : config.courses) {
        course(setting, config.paused);
    }
    for (const auto& route : config.routes) {
        m_routes.push_back(route);
    }
    for (const auto& operation : config.operations) {
        m_operations.push_back(operation);
    }
    m_selection = config.selection;
    m_rewrite = config.rewrite;
    return *this;
}

template <typename Frame>
ReflowBuilder<Frame>& ReflowBuilder<Frame>::operation(FrameOperation<Frame> operation)
{
    m_operations.push_back(std::move(operation));
    return *this;
}

template <typename Frame>
ReflowBuilder<Frame>& ReflowBuilder<Frame>::every(double seconds, std::function<void(Reflow<Frame>&)> action)
{
    m_actions.push_back({ .seconds = seconds, .run = std::move(action) });
    return *this;
}

template <typename Frame>
ReflowBuilder<Frame>& ReflowBuilder<Frame>::selection(FrameSelection selection)
{
    m_selection = selection;
    return *this;
}

template <typename Frame>
ReflowBuilder<Frame>& ReflowBuilder<Frame>::rewrite(Rewrite rewrite)
{
    m_rewrite = rewrite;
    return *this;
}

template <typename Frame>
std::shared_ptr<Reflow<Frame>> ReflowBuilder<Frame>::build()
{
    const auto refuse = [](const char* reason) -> std::shared_ptr<Reflow<Frame>> {
        MF_ERROR(Journal::Component::Kriya, Journal::Context::Configuration, "ReflowBuilder: {}", reason);
        return nullptr;
    };

    const bool shared_source = m_source || m_sampled;
    if (m_source && m_source->count() == 0) {
        return refuse("the source has no frames");
    }

    size_t mixes = 0;
    for (const auto& operation : m_operations) {
        if (!operation.valid()) {
            return refuse("an operation has no callable");
        }
        if (operation.kind() == FrameOperation<Frame>::Kind::Mix) {
            ++mixes;
        }
    }
    if (mixes > 1) {
        return refuse("at most one mix operation is allowed");
    }

    bool needs_shared_source = !m_courses.empty();
    bool needs_shared_sink = !m_courses.empty();
    for (const auto& route : m_routes) {
        needs_shared_source = needs_shared_source || (!route.source && !route.sampled && !route.selector);
        needs_shared_sink = needs_shared_sink || !route.sink;
    }

    auto planned = m_courses;
    if (planned.empty() && m_routes.empty()) {
        needs_shared_source = true;
        needs_shared_sink = true;

        double first = 0.0;
        double last = 0.0;
        bool single = false;
        if (m_source) {
            const auto& times = m_source->time_sampling();
            const auto from = times.time(0);
            const auto to = times.time(m_source->count() - 1);
            if (!from || !to) {
                return refuse("the source cannot time its first and last frame");
            }
            first = *from;
            last = *to;
            single = m_source->count() == 1;
        } else if (m_sampled) {
            const auto extent = m_sampled->extent();
            first = extent.first;
            last = extent.second;
        }

        CourseSetting whole;
        whole.in = first;
        whole.out = last > first ? last : first + 1.0;
        whole.edge = single || !(last > first) ? CourseEdge::Hold : CourseEdge::Once;
        planned.push_back({ .setting = whole, .paused = false });
    }

    if (needs_shared_source && !shared_source) {
        return refuse("a source and a sink are required");
    }
    if (needs_shared_sink && !m_sink) {
        return refuse("a source and a sink are required");
    }

    std::shared_ptr<Reflow<Frame>> reflow(
        new Reflow<Frame>(m_source, m_sampled, m_sink, m_operations, m_selection, m_rewrite, m_cycle_rate));
    for (const auto& plan : planned) {
        if (!reflow->add_course(plan.setting, plan.paused)) {
            return refuse("a course setting is unusable or the cycle rate is not above zero");
        }
    }
    for (const auto& route : m_routes) {
        if (!reflow->add_route(route)) {
            return refuse("a route is unusable: its course, its source, its operations, its entry or its cadence");
        }
    }
    for (const auto& action : m_actions) {
        if (!reflow->every(action.seconds, action.run)) {
            return refuse("an action has no callable or no finite interval");
        }
    }
    return reflow;
}

template <typename Frame>
std::shared_ptr<Reflow<Frame>> ReflowBuilder<Frame>::start()
{
    if (!m_scheduler) {
        MF_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
            "ReflowBuilder: start needs a scheduler, given to the builder");
        return nullptr;
    }

    auto reflow = build();
    if (!reflow) {
        return nullptr;
    }

    const std::weak_ptr<Reflow<Frame>> weak = reflow;
    auto routine = metro(
        1.0 / reflow->cycle_rate(),
        [weak] {
            if (const auto running = weak.lock()) {
                running->advance();
            }
        },
        Vruta::ProcessingToken::FRAME_ACCURATE);
    routine->set_state(RunningReflow { [weak]() -> std::optional<ReflowState> {
        const auto running = weak.lock();
        return running ? std::optional(running->state()) : std::nullopt;
    } });

    reflow->m_scheduler = m_scheduler;
    reflow->m_routine = routine;
    m_scheduler->add_task(std::move(routine), { .subject = reflow });
    return reflow;
}

} // namespace MayaFlux::Kriya
