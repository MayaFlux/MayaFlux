#include "CourseInspect.hpp"

#include "Rows.hpp"

#include "MayaFlux/Kriya/Reflow.hpp"
#include "MayaFlux/Transitive/Facet/AccessorSources.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

#if (defined(MAYAFLUX_COMPILER_CLANG) || defined(MAYAFLUX_COMPILER_GCC)) && !defined(MAYAFLUX_PLATFORM_WINDOWS)
#include <cxxabi.h>
#endif

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_row;
    using internal::numbered;
    using internal::opening;
    using internal::Seen;
    using Kriya::Course;
    using Kriya::ReflowState;

    using CoursePtr = std::shared_ptr<Course>;
    using ReadReflow = std::function<std::optional<ReflowState>()>;

    std::string does(const Course& course)
    {
        const auto at = course.playback();
        if (at.finished)
            return "finished";
        if (at.paused)
            return "paused";
        const double speed = course.setting().speed;
        if (speed == 0.0)
            return "held";
        return at.reversed != (speed < 0.0) ? "runs backwards" : "runs";
    }

    std::string offset_said(double seconds) { return std::format("{:+.4g} s", seconds); }

    /** What the tree of a course is made of: its markers, and whether it follows another. */
    std::pair<std::vector<uint64_t>, bool> shape_of(const Course& course)
    {
        std::pair<std::vector<uint64_t>, bool> out { {}, course.following().has_value() };
        for (const auto& marker : course.markers())
            out.first.push_back(marker.id);
        return out;
    }

    /** The times seen of a course, noted as they are read. */
    auto times_of(const std::weak_ptr<const Course>& course)
    {
        return [course, seen = std::make_shared<Seen>()] {
            const auto held = course.lock();
            return held ? seen->note(held->steps(), held->time()) : std::vector<double> {};
        };
    }

    size_t add_box(Diagram& diagram, const std::shared_ptr<const Course>& course, std::string name)
    {
        return diagram.box({
            .of = course.get(),
            .name = std::move(name),
            .values = times_of(course),
            .marked = [weak = std::weak_ptr<const Course>(course)] {
                const auto held = weak.lock();
                return held && !held->paused() && !held->finished() && held->weight() > 0.0;
            },
        });
    }

    /** What a course follows, what that follows in turn, and the wires between them. */
    void add_leaders(Diagram& diagram, std::shared_ptr<const Course> course)
    {
        while (const auto leader = course->following()) {
            const size_t wires = diagram.wires.size();
            const size_t to = add_box(diagram, course, {});
            const size_t from = add_box(diagram, leader->first, std::string(Reflect::short_type_name<Course>()));
            diagram.join(from, to, offset_said(leader->second));
            if (diagram.wires.size() == wires)
                return;
            course = leader->first;
        }
    }

    /** The name of each course, numbered from the second on. */
    std::vector<std::string> names_of(const std::vector<CoursePtr>& courses)
    {
        std::map<std::string, size_t> seen;
        std::vector<std::string> out;
        for (size_t i = 0; i < courses.size(); ++i)
            out.push_back(numbered(seen, std::string(Reflect::short_type_name<Course>())));
        return out;
    }

    /** The name of a type without its namespaces and arguments, as Reflect::short_dynamic_type_name() has that of an object. */
    std::string name_of(const std::type_index& type)
    {
        std::string full = type.name();
#if (defined(MAYAFLUX_COMPILER_CLANG) || defined(MAYAFLUX_COMPILER_GCC)) && !defined(MAYAFLUX_PLATFORM_WINDOWS)
        int status {};
        if (char* readable = abi::__cxa_demangle(type.name(), nullptr, nullptr, &status)) {
            full = readable;
            std::free(readable);
        }
#endif
        const auto name = Reflect::unqualified(std::string_view(full).substr(0, full.find('<')));
        return std::string(name.substr(name.rfind(' ') + 1));
    }

    /** What a reflow is called: by its frames, where they are known. */
    std::string name_of(const ReflowState& state)
    {
        const auto reflow = Reflect::short_type_name<Kriya::Reflow<int>>('<');
        return state.frame == typeid(void) ? std::string(reflow) : std::format("{} of {}", reflow, name_of(state.frame));
    }

    void add_count(AccessorTree& tree, const ReadReflow& read, std::string name, uint64_t ReflowState::* count)
    {
        tree.add(accessor<uint64_t>(
            [read, count]() -> std::optional<uint64_t> {
                const auto now = read();
                return now ? std::optional((*now).*count) : std::nullopt;
            },
            {}, std::move(name)));
    }

    /** The tree of a course below its reflow, with the way to a window of its own. */
    AccessorTree listed_tree(const CoursePtr& course, const std::string& name)
    {
        auto tree = course_tree(course);
        if (!course)
            return tree;
        tree.name = name;
        tree.key = course.get();
        tree.add(opening(course));
        tree.remake = [weak = std::weak_ptr<Course>(course), name] { return listed_tree(weak.lock(), name); };
        return tree;
    }

}

AccessorTree course_tree(const CoursePtr& course)
{
    if (!course)
        return {};

    const std::weak_ptr<Course> weak = course;
    AccessorTree tree { .name = std::string(Reflect::short_type_name<Course>()) };
    add_row<Course>(tree, course, "now", [](Course& of) { return does(of); });
    add_row<Course>(tree, course, "time", [](Course& of) {
        const auto setting = of.setting();
        return std::format("{:.3f} s, from {:.4g} to {:.4g}", of.time(), setting.in, setting.out);
    });
    tree.add(accessor<std::vector<double>>(
                 [weak, times = times_of(weak)]() -> std::optional<std::vector<double>> {
                     return weak.expired() ? std::nullopt : std::optional(times());
                 },
                 {}, "times"))
        .facets.set(Live {});
    add_row<Course>(tree, course, "frame", [](Course& of) {
        const auto frame = of.frame();
        const auto missed = of.misses();
        return std::format("{}{}", frame ? std::to_string(*frame) : "none yet", missed > 0 ? std::format(", {} missed", missed) : "");
    });
    add_row<Course>(tree, course, "weight", [](Course& of) { return of.weight(); });
    if (course->following()) {
        add_row<Course>(tree, course, "follows", [](Course& of) {
            const auto leader = of.following();
            return leader ? std::format("{} {}", Reflect::short_type_name<Course>(), offset_said(leader->second)) : std::string("none");
        });
    }

    const auto markers = course->markers();
    if (!markers.empty()) {
        AccessorTree marked { .name = "markers" };
        for (const auto& marker : markers) {
            marked.add(accessor<std::string>(
                [weak, time = marker.time]() -> std::optional<std::string> {
                    return weak.expired() ? std::nullopt : std::optional(std::format("{:.4g} s", time));
                },
                {}, marker.name));
        }
        tree.trees.push_back(std::move(marked));
    }
    tree.trees.push_back(controls(course));
    tree.trees.push_back(members(Access<Kriya::CoursePlayback> {
                                     .read = [weak]() -> std::optional<Kriya::CoursePlayback> {
                                         const auto held = weak.lock();
                                         return held ? std::optional(held->playback()) : std::nullopt;
                                     },
                                     .write = {},
                                 },
        std::string(Reflect::short_type_name<Kriya::CoursePlayback>())));

    tree.stale = [weak, made_of = shape_of(*course)] {
        const auto held = weak.lock();
        return held && shape_of(*held) != made_of;
    };
    tree.remake = [weak] { return course_tree(weak.lock()); };
    return tree;
}

Diagram reflow_diagram(const ReflowState& state)
{
    Diagram diagram;
    const auto names = names_of(state.courses);
    for (size_t i = 0; i < state.courses.size(); ++i)
        add_box(diagram, state.courses[i], names[i]);
    for (const auto& course : state.courses)
        add_leaders(diagram, course);

    const size_t read = state.courses.size();
    const size_t into = diagram.box({ .name = name_of(state) });
    for (size_t i = 0; i < read; ++i)
        diagram.join(i, into);
    return diagram;
}

AccessorTree reflow_tree(ReadReflow read)
{
    const auto now = read ? read() : std::nullopt;
    if (!now)
        return {};

    AccessorTree tree { .name = name_of(*now) };
    add_count(tree, read, "cycle", &ReflowState::cycle);
    add_count(tree, read, "writes", &ReflowState::writes);
    add_count(tree, read, "skips", &ReflowState::skips);
    add_count(tree, read, "holds", &ReflowState::holds);
    add_count(tree, read, "failures", &ReflowState::failures);
    tree.add(accessor<Diagram>(
        [read]() -> std::optional<Diagram> {
            const auto held = read();
            return held ? std::optional(reflow_diagram(*held)) : std::nullopt;
        },
        {}, "courses"));

    tree.trees.push_back(members(Access<Kriya::ReflowControls> {
                                     .read = [read]() -> std::optional<Kriya::ReflowControls> {
                                         const auto held = read();
                                         return held ? std::optional(held->controls) : std::nullopt;
                                     },
                                     .write = {},
                                 },
        std::string(Reflect::short_type_name<Kriya::ReflowControls>())));

    const auto names = names_of(now->courses);
    std::vector<const void*> made_of;
    for (size_t i = 0; i < now->courses.size(); ++i) {
        tree.trees.push_back(listed_tree(now->courses[i], names[i]));
        made_of.push_back(now->courses[i].get());
    }

    tree.stale = [read, made_of] {
        const auto held = read();
        return held && !std::ranges::equal(held->courses, made_of, {}, [](const CoursePtr& course) -> const void* { return course.get(); });
    };
    tree.remake = [read] { return reflow_tree(read); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
