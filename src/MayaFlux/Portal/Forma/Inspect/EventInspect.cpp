#include "EventInspect.hpp"

#include "Listed.hpp"

#include "MayaFlux/Core/Backends/Windowing/Window.hpp"
#include "MayaFlux/Kriya/Listeners.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"

namespace MayaFlux::Portal::Forma {

namespace {

    using internal::add_row;
    using Kriya::SignalListener;
    using Kriya::WindowListener;
    using Vruta::Event;
    using Vruta::EventManager;

    using EventPtr = std::shared_ptr<Event>;

    std::string type_said(const WindowListener& on)
    {
        const auto& filter = on.filter;
        if (on.drags)
            return "drag";
        return filter.event_type ? std::string(Reflect::enum_to_string(*filter.event_type)) : std::string("every event");
    }

    /** The key or the button a handler waits for, after the modifiers it needs. Empty when it has neither. */
    std::string held_said(const WindowListener& on)
    {
        const auto& filter = on.filter;
        if (on.drags)
            return value_text(*on.drags);
        std::string out = filter.modifiers && *filter.modifiers != IO::Modifiers::None ? value_text(*filter.modifiers) + ' ' : std::string {};
        if (filter.key_code)
            out += value_text(*filter.key_code);
        if (filter.button)
            out += value_text(*filter.button);
        if (filter.modifiers == IO::Modifiers::None)
            out += " alone";
        return out;
    }

    std::string window_said(const Core::Window& window)
    {
        const std::string& title = window.get_create_info().title;
        return title.empty() ? Reflect::short_dynamic_type_name(window) : title;
    }

    std::string choice_said(const SignalListener& on) { return on.chooses ? "what it chooses" : "all of it"; }

    /** A row of @p said while an event runs, and "ended" after. */
    void add_listener(AccessorTree& tree, const EventPtr& event, std::string name, std::string said)
    {
        add_row<Event>(tree, event, std::move(name), [said = std::move(said)](const Event& of) {
            return of.is_active() && !of.get_should_terminate() ? said : std::string("ended");
        });
    }

    /** The tree known by @p of among those from @p first on, made with @p name when there is none. */
    AccessorTree& group_of(AccessorTree& tree, size_t first, const void* of, const std::function<std::string()>& name)
    {
        const auto groups = std::span(tree.trees).subspan(first);
        if (const auto found = std::ranges::find(groups, of, &AccessorTree::key); found != groups.end())
            return *found;
        return tree.trees.emplace_back(AccessorTree { .name = name(), .key = of });
    }

}

void internal::add_events(AccessorTree& tree, const std::vector<EventPtr>& events)
{
    const size_t first = tree.trees.size();
    std::map<std::string, size_t> seen;
    size_t silent = 0;
    for (const auto& event : events) {
        if (const auto* on = event->get_state<WindowListener>()) {
            const auto window = on->window.lock();
            if (!window)
                continue;
            auto& group = group_of(tree, first, window.get(), [&] { return numbered(seen, window_said(*window)); });
            add_listener(group, event, type_said(*on), held_said(*on));
        } else if (const auto* on = event->get_state<SignalListener>()) {
            const auto source = on->source.lock();
            if (!source)
                continue;
            auto& group = group_of(tree, first, source.get(), [&] { return numbered(seen, "source of " + name_of(on->type)); });
            add_listener(group, event, "listener", choice_said(*on));
        } else if (auto kept = event->described_states(); !kept.empty()) {
            tree.trees.push_back({ .name = numbered(seen, Reflect::short_dynamic_type_name(*event)), .key = event.get(), .trees = std::move(kept) });
        } else {
            ++silent;
        }
    }
    if (silent > 0)
        tree.add(accessor<size_t>([silent] { return std::optional(silent); }, {}, "events that say nothing"));
}

std::vector<std::pair<const void*, size_t>> internal::shape_of_events(const std::vector<EventPtr>& events)
{
    std::vector<std::pair<const void*, size_t>> out;
    for (const auto& event : events)
        out.emplace_back(event.get(), event->get_state<WindowListener>() || event->get_state<SignalListener>() ? 1 : event->described_states().size() + 2);
    return out;
}

AccessorTree event_tree(const EventPtr& event)
{
    if (!event)
        return {};

    AccessorTree tree { .name = Reflect::short_dynamic_type_name(*event) };
    if (const auto* on = event->get_state<WindowListener>()) {
        if (const auto window = on->window.lock())
            add_listener(tree, event, "window", window_said(*window));
        add_listener(tree, event, type_said(*on), held_said(*on));
    } else if (const auto* on = event->get_state<SignalListener>()) {
        add_listener(tree, event, "source of " + internal::name_of(on->type), choice_said(*on));
    } else {
        add_row<Event>(tree, event, "active", [](const Event& of) { return of.is_active() && !of.get_should_terminate(); });
        tree.trees = event->described_states();
    }

    const std::weak_ptr<Event> weak = event;
    tree.stale = [weak, made_of = internal::shape_of_events({ event })] {
        const auto held = weak.lock();
        return held && internal::shape_of_events({ held }) != made_of;
    };
    tree.remake = [weak] { return event_tree(weak.lock()); };
    return tree;
}

AccessorTree events_tree(const std::shared_ptr<EventManager>& manager)
{
    if (!manager)
        return {};

    const std::weak_ptr<EventManager> weak = manager;
    const auto events = manager->get_all_events();
    AccessorTree tree { .name = std::string(Reflect::short_type_name<EventManager>()) };
    add_row<EventManager>(tree, manager, "events", [](const EventManager& of) { return of.get_all_events().size(); });
    internal::add_events(tree, events);

    tree.stale = [weak, made_of = internal::shape_of_events(events)] {
        const auto held = weak.lock();
        return held && internal::shape_of_events(held->get_all_events()) != made_of;
    };
    tree.remake = [weak] { return events_tree(weak.lock()); };
    return tree;
}

} // namespace MayaFlux::Portal::Forma
