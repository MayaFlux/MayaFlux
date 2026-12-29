#pragma once

#include "Event.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotMap.hpp"

namespace MayaFlux::Vruta {

/**
 * @class EventManager
 * @brief Keeps events running, by name or without one, until they are cancelled.
 *
 * The list of events may be read and changed from any thread, and no call waits for another.
 * Adding starts a handler and removing releases it, both on the calling thread. A source resumes
 * its handlers directly, so an event that fires does not pass through here.
 */
class MAYAFLUX_API EventManager {
public:
    EventManager() = default;

    /**
     * @brief Add a event to the manager
     * @param event Event to add
     * @param name Optional name for the event. An event that had the name is
     *             replaced in one step and its termination requested.
     */
    void add_event(const std::shared_ptr<Event>& event, const std::string& name = "");

    /**
     * @brief Remove an event by name
     *
     * Detaches the event, then requests its termination, so its completion
     * callback fires.
     */
    bool remove_event(const std::string& name);

    /**
     * @brief Get a named event
     * @param name event name
     * @return Shared pointer to event or nullptr
     */
    std::shared_ptr<Event> get_event(const std::string& name) const;

    /**
     * @brief Get all managed events, in the order they were added
     */
    std::vector<std::shared_ptr<Event>> get_all_events() const;

    /**
     * @brief Cancels and removes a event from the manager
     * @param event Shared pointer to the event to cancel
     * @return True if the event was found and cancelled, false otherwise
     *
     * This method removes a event from the manager, preventing it from
     * executing further. It's used to stop events that are no longer needed
     * or to clean up before shutting down the engine. The event is detached
     * from the manager before termination is requested.
     */
    bool cancel_event(const std::shared_ptr<Event>& event);

    /**
     * @brief Cancel a event by name
     * @param name event name to cancel
     * @return True if found and cancelled
     */
    bool cancel_event(const std::string& name);

    /**
     * @brief Update parameters of a named event
     * @tparam Args Parameter types
     * @param name event name
     * @param args New parameters
     * @return True if event found and updated
     */
    template <typename... Args>
    bool update_event_params(const std::string& name, Args&&... args)
    {
        if (auto event = find_event_by_name(name); event && event->is_active()) {
            event->update_params(std::forward<Args>(args)...);
            return true;
        }
        return false;
    }

    /**
     * @brief Get event state value by name and key
     * @tparam T State value type
     * @param name event name
     * @param state_key State key
     * @return Pointer to value or nullptr
     */
    template <typename T>
    T* get_event_state(const std::string& name, const std::string& state_key) const
    {
        if (auto event = find_event_by_name(name); event && event->is_active()) {
            return event->get_state<T>(state_key);
        }
        return nullptr;
    }

    /**
     * @brief Create value accessor function for named event
     * @tparam T Value type
     * @param name event name
     * @param state_key State key
     * @return Function returning current value
     */
    template <typename T>
    std::function<T()> create_value_accessor(const std::string& name, const std::string& state_key) const
    {
        return [this, name, state_key]() -> T {
            if (auto value = get_event_state<T>(name, state_key)) {
                return *value;
            }
            return T {};
        };
    }

    /**
     * @brief Generates a unique event ID for new events
     * @return A unique event ID
     */
    uint64_t get_next_event_id() const;

    /**
     * @brief Check if the manager has any active events
     * @return True if the manager has active events
     */
    bool has_active_events() const;

    /**
     * @brief Get all event names for debugging/inspection
     * @return Vector of all event names
     */
    std::vector<std::string> get_event_names() const;

    /**
     * @brief Terminate and clear all events
     *
     * Empties both the event list and the name map, then requests termination
     * of each event. Named lookups return null afterwards.
     */
    void terminate_all_events();

private:
    /** @brief The event of a name, or null. */
    std::shared_ptr<Event> find_event_by_name(const std::string& name) const;

    /** @brief One event kept. owner is touched only by the call that adds it and the one that removes it. */
    struct Entry {
        std::string name;
        uint64_t order {};
        std::weak_ptr<Event> event;
        std::shared_ptr<Event> owner;
    };
    using Entries = std::vector<std::shared_ptr<Entry>>;

    /** @brief Every entry, in the order they were added. */
    [[nodiscard]] Entries in_order() const;

    static void end(const std::shared_ptr<Event>& event);

    /**
     * @brief event ID counter for unique identification
     */
    mutable std::atomic<uint64_t> m_next_event_id { 1 };

    std::atomic<uint64_t> m_order { 0 };

    Memory::SnapshotMap<std::string, std::shared_ptr<Entry>> m_entries;
};

}
