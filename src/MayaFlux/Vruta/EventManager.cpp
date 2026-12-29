#include "EventManager.hpp"

namespace MayaFlux::Vruta {

void EventManager::end(const std::shared_ptr<Event>& event)
{
    if (event && event->is_active()) {
        event->set_should_terminate(true);
    }
}

void EventManager::add_event(const std::shared_ptr<Event>& event, const std::string& name)
{
    if (!event)
        return;

    const uint64_t order = m_order.fetch_add(1);
    const std::string key = name.empty() ? std::string(1, '\0') + std::to_string(order) : name;

    if (const auto replaced = m_entries.put(key, std::make_shared<Entry>(name, order, event, event))) {
        end(std::exchange((*replaced)->owner, nullptr));
    }

    if (event->is_active()) {
        event->resume();
    }
}

bool EventManager::cancel_event(const std::string& name)
{
    const auto taken = m_entries.take(name);
    if (!taken)
        return false;

    end(std::exchange((*taken)->owner, nullptr));
    return true;
}

bool EventManager::cancel_event(const std::shared_ptr<Event>& event)
{
    if (!event)
        return false;

    const auto holds = [&event](const std::shared_ptr<Entry>& entry) {
        return !entry->event.owner_before(event) && !event.owner_before(entry->event);
    };

    std::vector<std::string> keys;
    m_entries.for_each([&](const std::string& key, const std::shared_ptr<Entry>& entry) {
        if (holds(entry)) {
            keys.push_back(key);
        }
    });

    bool cancelled = false;
    for (const auto& key : keys) {
        if (const auto taken = m_entries.take(key, holds)) {
            end(std::exchange((*taken)->owner, nullptr));
            cancelled = true;
        }
    }
    return cancelled;
}

bool EventManager::remove_event(const std::string& name)
{
    return cancel_event(name);
}

std::shared_ptr<Event> EventManager::get_event(const std::string& name) const
{
    return find_event_by_name(name);
}

EventManager::Entries EventManager::in_order() const
{
    Entries entries;
    m_entries.for_each([&entries](const std::string&, const std::shared_ptr<Entry>& entry) {
        entries.push_back(entry);
    });
    std::ranges::sort(entries, {}, &Entry::order);
    return entries;
}

std::vector<std::shared_ptr<Event>> EventManager::get_all_events() const
{
    std::vector<std::shared_ptr<Event>> events;
    for (const auto& entry : in_order()) {
        if (auto event = entry->event.lock()) {
            events.push_back(std::move(event));
        }
    }
    return events;
}

bool EventManager::has_active_events() const
{
    return std::ranges::any_of(get_all_events(), [](const auto& event) { return event->is_active(); });
}

uint64_t EventManager::get_next_event_id() const
{
    return m_next_event_id.fetch_add(1);
}

std::shared_ptr<Event> EventManager::find_event_by_name(const std::string& name) const
{
    const auto entry = m_entries.find(name);
    return entry ? (*entry)->event.lock() : nullptr;
}

std::vector<std::string> EventManager::get_event_names() const
{
    std::vector<std::string> names;
    for (const auto& entry : in_order()) {
        if (!entry->name.empty()) {
            names.push_back(entry->name);
        }
    }
    return names;
}

void EventManager::terminate_all_events()
{
    Entries removed;
    m_entries.drain([&removed](const std::string&, const std::shared_ptr<Entry>& entry) {
        removed.push_back(entry);
    });
    std::ranges::sort(removed, {}, &Entry::order);

    std::vector<std::shared_ptr<Event>> ended;
    ended.reserve(removed.size());
    for (const auto& entry : removed) {
        end(ended.emplace_back(std::exchange(entry->owner, nullptr)));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

}
