#include "RoutineInspect.hpp"

#include "ChimeraInspect.hpp"
#include "CourseInspect.hpp"
#include "EarshotInspect.hpp"
#include "PipelineInspect.hpp"
#include "Rows.hpp"

#include "MayaFlux/Kriya/BufferPipeline.hpp"
#include "MayaFlux/Kriya/Chain.hpp"
#include "MayaFlux/Kriya/Chimera.hpp"
#include "MayaFlux/Kriya/Earshot.hpp"
#include "MayaFlux/Kriya/Pattern.hpp"
#include "MayaFlux/Kriya/Reflow.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_row;
    using internal::opening;
    using Kriya::ChainLanes;
    using Kriya::ChainState;
    using Kriya::PatternState;
    using Vruta::Routine;
    using Vruta::TaskScheduler;

    using RoutinePtr = std::shared_ptr<Routine>;

    constexpr size_t k_drawn_steps = 64;
    constexpr size_t k_listed_tasks = 64;
    constexpr size_t k_across = 8; ///< Steps side by side before they go from the top down

    bool runs(const Routine& routine) { return routine.is_active() && !routine.get_should_terminate(); }

    std::string step_said(const Kriya::ChainStep& step)
    {
        if (step.waits)
            return "waits";
        return step.delay_seconds > 0.0 ? std::format("{:.4g} s", step.delay_seconds) : "at once";
    }

    struct Ends {
        size_t first {};
        size_t last {};
    };

    /** The steps of the chain that @p now finds, in a row, with its lanes. The boxes are known by @p of. */
    std::optional<Ends> add_chain(Diagram& diagram, const void* of, const std::function<RoutinePtr()>& now)
    {
        const auto routine = now();
        const auto* state = routine ? routine->get_state<ChainState>() : nullptr;
        if (!state)
            return std::nullopt;

        const auto* lanes = routine->get_state<ChainLanes>();
        std::optional<Ends> ends;
        std::vector<size_t> before;
        for (size_t i = 0; i < state->steps.size() && diagram.boxes.size() < k_drawn_steps; ++i) {
            const size_t box = diagram.box({
                .of = of,
                .at = i,
                .name = step_said(state->steps[i]),
                .marked = [now, i] {
                    const auto held = now();
                    const auto* at = held && runs(*held) ? held->get_state<ChainState>() : nullptr;
                    return at && at->step == i;
                },
            });
            for (const size_t from : before)
                diagram.join(from, box);
            before = { box };
            ends = Ends { .first = ends ? ends->first : box, .last = box };

            const auto* set = lanes ? lanes->of_step(i) : nullptr;
            if (!set)
                continue;
            std::vector<size_t> arriving;
            for (const auto& lane : *set->lanes) {
                const auto inner = add_chain(diagram, lane.get(),
                    [weak = std::weak_ptr<Kriya::EventChain>(lane)] {
                        const auto held = weak.lock();
                        return held ? held->routine() : nullptr;
                    });
                if (!inner)
                    continue;
                diagram.join(box, inner->first);
                arriving.push_back(inner->last);
            }
            if (set->joined && !arriving.empty())
                before = std::move(arriving);
        }
        return ends;
    }

    void add_gaps(Diagram& diagram, const RoutinePtr& routine, const PatternState& state)
    {
        std::optional<size_t> before;
        for (size_t i = 0; i < std::min(state.gaps.size(), k_drawn_steps); ++i) {
            const size_t box = diagram.box({
                .of = routine.get(),
                .at = i,
                .name = std::format("{:.4g} s", state.gaps[i]),
                .marked = [weak = std::weak_ptr<Routine>(routine), i] {
                    const auto held = weak.lock();
                    const auto* at = held && runs(*held) ? held->get_state<PatternState>() : nullptr;
                    return at && at->step > 0 && at->gap == i;
                },
            });
            if (before)
                diagram.join(*before, box);
            before = box;
        }
    }

    /** A row of @p say of the State a routine keeps, or "ended" once the routine has. */
    template <typename State, typename Say>
    void add_said(AccessorTree& tree, const RoutinePtr& routine, std::string name, Say say)
    {
        add_row<Routine>(tree, routine, std::move(name), [say](Routine& of) -> std::string {
            if (!runs(of))
                return "ended";
            const auto* state = of.get_state<State>();
            return state ? say(*state) : std::string {};
        });
    }

    void add_diagram(AccessorTree& tree, const RoutinePtr& routine, std::string name)
    {
        add_row<Routine>(tree, routine, std::move(name), [weak = std::weak_ptr<Routine>(routine)](Routine&) { return routine_diagram(weak.lock()); });
    }

    std::string numbers_said(const std::vector<double>& numbers)
    {
        std::string out;
        for (const double number : numbers)
            out += std::format("{}{:.6g}", out.empty() ? "" : " ", number);
        return out;
    }

    AccessorTree chain_tree(const RoutinePtr& routine)
    {
        AccessorTree tree { .name = std::string(Reflect::short_type_name<Kriya::EventChain>()) };
        add_said<ChainState>(tree, routine, "step", [](const ChainState& at) { return std::format("{} of {}", at.step + 1, at.steps.size()); });
        add_said<ChainState>(tree, routine, "pass", [](const ChainState& at) {
            return at.endless ? std::format("{}, without end", at.pass + 1) : std::format("{} of {}", at.pass + 1, at.passes);
        });
        add_diagram(tree, routine, "steps");
        return tree;
    }

    /** Whether a pattern gives single numbers, and whether it has gaps to draw. */
    std::pair<bool, bool> shape_of(const PatternState& at) { return { at.value.size() == 1, !at.gaps.empty() }; }

    AccessorTree pattern_tree(const RoutinePtr& routine)
    {
        const auto [numbers, gaps] = shape_of(*routine->get_state<PatternState>());
        AccessorTree tree { .name = std::string(Reflect::short_type_name<PatternState>()) };
        add_said<PatternState>(tree, routine, "step", [](const PatternState& at) { return std::to_string(at.step); });
        add_said<PatternState>(tree, routine, "value", [](const PatternState& at) { return at.value.empty() ? "none to show" : numbers_said(at.value); });
        add_said<PatternState>(tree, routine, "wait", [](const PatternState& at) -> std::string {
            if (at.wait > 0.0)
                return std::format("{:.4g} s", at.wait);
            return at.step == 0 ? "not begun" : at.gaps.empty() ? "for its condition"
                                                                : "at once";
        });

        if (numbers) {
            add_row<Routine>(tree, routine, "values", [seen = std::make_shared<internal::Seen>()](Routine& of) -> std::optional<std::vector<double>> {
                const auto* at = of.get_state<PatternState>();
                return at && at->value.size() == 1 ? std::optional(seen->note(at->step, at->value.front())) : std::nullopt;
            });
            tree.values.back().facets.set(Live {});
        }
        if (gaps)
            add_diagram(tree, routine, "gaps");

        const std::weak_ptr<Routine> weak = routine;
        tree.stale = [weak, made_of = std::pair(numbers, gaps)] {
            const auto held = weak.lock();
            return held && shape_of(*held->get_state<PatternState>()) != made_of;
        };
        tree.remake = [weak] { return routine_tree(weak.lock()); };
        return tree;
    }

    bool keeps_something(const Routine& routine)
    {
        return routine.get_state<ChainState>() || routine.get_state<PatternState>() || routine.get_state<Kriya::RunningReflow>()
            || routine.get_state<Kriya::RunningPipeline>() || routine.get_state<Kriya::RunningEarshot>()
            || !routine.described_states().empty();
    }

    /** The tasks to list: those that keep something and are not the lane of another. */
    std::vector<RoutinePtr> listed_on(const TaskScheduler& scheduler)
    {
        auto tasks = scheduler.get_added_tasks();
        std::vector<const Routine*> lanes;
        for (const auto& task : tasks) {
            const auto* sets = task->get_state<ChainLanes>();
            if (!sets)
                continue;
            for (const auto& set : sets->sets) {
                for (const auto& lane : *set.lanes)
                    lanes.push_back(lane->routine().get());
            }
        }
        std::erase_if(tasks, [&lanes](const auto& task) { return std::ranges::contains(lanes, task.get()) || !keeps_something(*task); });
        std::ranges::sort(tasks, {}, &RoutinePtr::get);
        if (tasks.size() > k_listed_tasks)
            tasks.resize(k_listed_tasks);
        return tasks;
    }

    /** The tree of a task in the list of a scheduler, with the way to a window of its own. */
    AccessorTree listed_tree(const RoutinePtr& task)
    {
        auto tree = routine_tree(task);
        if (!task)
            return tree;
        tree.key = task.get();
        tree.add(opening(task));
        if (tree.remake)
            tree.remake = [weak = std::weak_ptr<Routine>(task)] { return listed_tree(weak.lock()); };
        return tree;
    }

    std::vector<const void*> shape_of(const TaskScheduler& scheduler)
    {
        std::vector<const void*> out;
        for (const auto& task : listed_on(scheduler))
            out.push_back(task.get());
        return out;
    }

}

Diagram routine_diagram(const RoutinePtr& routine)
{
    Diagram diagram;
    if (!routine)
        return diagram;

    size_t along = 0;
    if (const auto* chain = routine->get_state<ChainState>()) {
        along = chain->steps.size();
        add_chain(diagram, routine.get(), [weak = std::weak_ptr<Routine>(routine)] { return weak.lock(); });
    } else if (const auto* pattern = routine->get_state<PatternState>()) {
        along = pattern->gaps.size();
        add_gaps(diagram, routine, *pattern);
    }
    diagram.down = along > k_across;
    return diagram;
}

AccessorTree routine_tree(const RoutinePtr& routine)
{
    if (!routine)
        return {};
    if (routine->get_state<ChainState>())
        return chain_tree(routine);
    if (routine->get_state<PatternState>())
        return pattern_tree(routine);
    if (const auto* reflow = routine->get_state<Kriya::RunningReflow>())
        return reflow_tree(reflow->state);
    if (const auto* running = routine->get_state<Kriya::RunningEarshot>())
        return earshot_tree(running->state);
    if (const auto* running = routine->get_state<Kriya::RunningChimera>())
        return chimera_tree(running->state);
    if (const auto* running = routine->get_state<Kriya::RunningPipeline>())
        return pipeline_tree(running->pipeline.lock());

    AccessorTree tree { .name = Reflect::short_dynamic_type_name(*routine) };
    tree.trees = routine->described_states();
    return tree;
}

AccessorTree tasks_tree(const std::shared_ptr<TaskScheduler>& scheduler)
{
    if (!scheduler)
        return {};

    const std::weak_ptr<TaskScheduler> weak = scheduler;
    AccessorTree tree { .name = std::string(Reflect::short_type_name<TaskScheduler>()) };
    for (const auto token : { Vruta::ProcessingToken::SAMPLE_ACCURATE, Vruta::ProcessingToken::FRAME_ACCURATE,
             Vruta::ProcessingToken::MULTI_RATE, Vruta::ProcessingToken::CONDITIONAL }) {
        add_row<TaskScheduler>(tree, scheduler, std::string(Reflect::enum_to_string(token)), [token](TaskScheduler& of) {
            return static_cast<size_t>(std::ranges::count(of.get_added_tasks(), token, [](const auto& task) { return task->get_processing_token(); }));
        });
    }

    for (const auto& task : listed_on(*scheduler))
        tree.trees.push_back(listed_tree(task));

    tree.stale = [weak, made_of = shape_of(*scheduler)] {
        const auto held = weak.lock();
        return held && shape_of(*held) != made_of;
    };
    tree.remake = [weak] { return tasks_tree(weak.lock()); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
