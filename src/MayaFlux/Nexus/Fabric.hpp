#pragma once

#include "Expanse.hpp"
#include "Principals/Emitter.hpp"
#include "Principals/Presence.hpp"
#include "Principals/Sensor.hpp"
#include "Wiring.hpp"

#include "MayaFlux/Kriya/Chain.hpp"

namespace MayaFlux::Vruta {
class TaskScheduler;
class EventManager;
}

namespace MayaFlux::Buffers {
class BufferManager;
}

namespace MayaFlux::Kriya {
class Timer;
}

namespace MayaFlux::Nexus {

class StateEncoder;
class StateDecoder;

/**
 * @class Fabric
 * @brief Orchestrates spatial indexing and scheduling for Nexus objects.
 *
 * Plain object, not a subsystem. Constructed with references to the engine's
 * scheduler and event manager. Owns a @c Kinesis::SpatialIndex3D populated
 * only for objects that have a position set.
 *
 * Objects are registered via @c wire(), which returns a @c Wiring builder.
 * The builder describes when and how the object's function is invoked.
 * All coroutines and events are owned by the scheduler and event manager
 * respectively. Fabric holds only the names needed to cancel them.
 *
 * @c commit() updates all positions in the index, publishes the snapshot,
 * and fires all registered objects. @c fire(id) fires a single object
 * against the current snapshot without republishing.
 *
 * Spatial queries read the last published snapshot and are safe from any
 * thread.
 *
 * Any callback the Fabric runs may remove entities, expanses or the Fabric's own
 * wirings, including its own. The removal is seen at once, and what the entity
 * holds is released when its last running callback returns.
 */
class MAYAFLUX_API Fabric : public std::enable_shared_from_this<Fabric> {
public:
    enum class Kind : uint8_t {
        Emitter,
        Sensor,
        Agent,
    };

    /** @brief Any one of the principals a Fabric holds. */
    using Member = std::variant<
        std::shared_ptr<Emitter>,
        std::shared_ptr<Sensor>,
        std::shared_ptr<Agent>>;

    /**
     * @brief Construct with scheduler and event manager from the engine.
     * @param scheduler     Used to register coroutines created by Wiring.
     * @param event_manager Used to register event-driven coroutines.
     * @param buffer_manager Manager the entities' sinks are registered with. Removing an
     *                      entity unregisters them from it.
     * @param cell_size     Grid cell edge length for the spatial index.
     */
    Fabric(
        std::shared_ptr<Vruta::TaskScheduler> scheduler,
        std::shared_ptr<Vruta::EventManager> event_manager,
        std::shared_ptr<Buffers::BufferManager> buffer_manager,
        float cell_size = 1.0F);

    /**
     * @brief Construct from references the caller keeps alive for the Fabric's life.
     * @deprecated Pass shared_ptrs; this overload is removed next release.
     */
    [[deprecated("pass shared_ptr scheduler, event manager and buffer manager")]]
    Fabric(
        Vruta::TaskScheduler& scheduler,
        Vruta::EventManager& event_manager,
        Buffers::BufferManager& buffer_manager,
        float cell_size = 1.0F);

    ~Fabric();

    /**
     * @brief Release everything the Fabric holds and refuse any more. Final.
     *
     * Stops the commit schedule, fires the exits of every Expanse, then removes
     * every entity as remove() does. Afterwards wire() yields a Wiring that does
     * nothing, and expanses and commit schedules are ignored. The destructor
     * calls this.
     */
    void shutdown();

    Fabric(const Fabric&) = delete;
    Fabric& operator=(const Fabric&) = delete;
    Fabric(Fabric&&) = delete;
    Fabric& operator=(Fabric&&) = delete;

    /**
     * @brief Assigned name, empty if the Fabric was constructed outside a Tapestry.
     */
    [[nodiscard]] const std::string& name() const { return m_name; }

    /**
     * @brief Set or replace the Fabric's name. Typically called by Tapestry.
     */
    void set_name(std::string name) { m_name = std::move(name); }

    /**
     * @brief Id of this Fabric, no other's in the process unless set_id() makes it so.
     */
    [[nodiscard]] uint32_t id() const { return m_fabric_id; }

    /**
     * @brief Replace the Fabric's id. Call before it takes an Expanse.
     *
     * An Expanse keeps its occupants by Fabric id, so two Fabrics that share both an
     * id and an Expanse take each other's occupants for their own.
     */
    void set_id(uint32_t id) { m_fabric_id = id; }

    // =========================================================================
    // Registration
    // =========================================================================

    /**
     * @brief Begin wiring an Emitter into the Fabric.
     * @param emitter Object to register.
     * @return Wiring builder. Call @c Wiring::finalise() to apply.
     */
    [[nodiscard]] Wiring wire(std::shared_ptr<Emitter> emitter);

    /**
     * @brief Begin wiring a Sensor into the Fabric.
     * @param sensor Object to register.
     * @return Wiring builder. Call @c Wiring::finalise() to apply.
     */
    [[nodiscard]] Wiring wire(std::shared_ptr<Sensor> sensor);

    /**
     * @brief Begin wiring an Agent into the Fabric.
     * @param agent Object to register.
     * @return Wiring builder. Call @c Wiring::finalise() to apply.
     */
    [[nodiscard]] Wiring wire(std::shared_ptr<Agent> agent);

    /**
     * @brief Remove a registered object by id, cancelling any associated tasks.
     *
     * Fires the exits of the Expanses it was inside, runs the wiring's detach
     * callbacks and releases what the object holds: an attached buffer gets its
     * placement back, its audio and render sinks are unregistered and its id
     * returns to zero.
     *
     * @param id Stable id assigned at registration.
     */
    void remove(uint32_t id);

    /**
     * @brief Stop a finalised wiring without removing the entity.
     *
     * Cancels the wiring's task, event or chain, stops commit from firing the
     * entity and runs its detach callbacks once. The entity stays registered and
     * can still be fired by id. Does nothing if @p id is not registered or has no
     * finalised wiring.
     *
     * @param id Stable id assigned at registration.
     */
    void cancel_wiring(uint32_t id);

    /**
     * @brief Register an Expanse for per-commit crossing detection.
     *
     * On each commit, after the snapshot publishes, the Expanse's predicate is
     * evaluated against every indexed position and membership is diffed against
     * the previous commit. Entry and exit actions fire for the difference.
     *
     * The Expanse's named predicate and crossing callables are added to the
     * function registry, keeping any entry already under the same name.
     *
     * @param expanse Expanse to register.
     * @return The Expanse's own id, the same on every Fabric it is registered on.
     */
    uint32_t add_expanse(std::shared_ptr<Expanse> expanse);

    /**
     * @brief Remove a registered Expanse, firing its exit actions for everything inside it here.
     * @param id Id assigned at registration.
     */
    void remove_expanse(uint32_t id);

    // =========================================================================
    // Population controls
    // =========================================================================

    /**
     * @brief Apply one controls struct to every entity of this Fabric.
     * @tparam C PlacementControls, EmitterControls, SensorControls, AgentControls,
     *         PresenceControls, LocusControls or any struct an entity holds through extend().
     *
     * Every entity holds PlacementControls. One that does not hold C is left alone, so
     * `set_all(PresenceControls { ... })` reaches only the Presences. Members of @p incoming that are empty are untouched, as
     * for the entity's own set().
     */
    template <typename C>
    void set_all(const C& incoming)
    {
        for (auto& [id, reg] : m_registrations) {
            std::visit([&incoming](const auto& ptr) { ptr->set(incoming); }, reg->member);
        }
    }

    /**
     * @brief Give each entity its own value of a controls struct.
     * @tparam C Controls struct, as for set_all().
     * @param make Called with each entity id, returns the struct that entity takes, or
     *             nullopt to leave it alone.
     */
    template <typename C, typename Make>
    void set_each(const Make& make)
    {
        for (const uint32_t id : all_ids()) {
            const std::optional<C> incoming = make(id);
            if (const auto it = m_registrations.find(id); incoming && it != m_registrations.end()) {
                std::visit([&incoming](const auto& ptr) { ptr->set(*incoming); }, it->second->member);
            }
        }
    }

    /**
     * @brief Apply one controls struct to the entities inside an Expanse.
     * @tparam C Controls struct, as for set_all().
     * @param expanse Region whose occupants, as of the last commit, take @p incoming.
     */
    template <typename C>
    void set_within(const Expanse& expanse, const C& incoming)
    {
        const auto* inside = expanse.occupants(m_fabric_id);
        if (!inside) {
            return;
        }
        for (const uint32_t id : *inside) {
            if (const auto it = m_registrations.find(id); it != m_registrations.end()) {
                std::visit([&incoming](const auto& ptr) { ptr->set(incoming); }, it->second->member);
            }
        }
    }

    // =========================================================================
    // Commit
    // =========================================================================

    /**
     * @brief Update all positions, publish the snapshot, fire all registered objects.
     *
     * For each object with a position, calls @c m_index->update() then
     * @c m_index->publish(). Then fires each object's function with a
     * context built from the new snapshot.
     *
     * What an Expanse measures in time goes by the clock of the commit schedule, and by
     * the frame clock while there has been none.
     */
    void commit();

    /**
     * @brief Commit on every cycle of a clock, replacing any earlier commit schedule.
     *
     * The audio and multi rate tokens cycle once per sample, and the conditional
     * token without pause. Give an interval to commit less often.
     *
     * @param token Clock the commits run on.
     */
    void commit_every(Vruta::ProcessingToken token = Vruta::ProcessingToken::FRAME_ACCURATE);

    /**
     * @brief Commit at a fixed interval, replacing any earlier commit schedule.
     * @param interval_seconds Time between commits; zero or less commits every cycle.
     * @param token            Clock the interval is measured on.
     */
    void commit_every(double interval_seconds, Vruta::ProcessingToken token = Vruta::ProcessingToken::FRAME_ACCURATE);

    /** @brief Stop the commits commit_every() scheduled. Wirings are unaffected. */
    void stop_commits();

    /**
     * @brief Fire a single object against the current snapshot without republishing.
     * @param id     Id assigned at registration.
     * @param cursor Cursor position the firing carries into the influence context. It
     *               belongs to this call alone, so firings from different threads never
     *               see each other's cursor.
     * @param input  Window event that caused the firing, passed to the influence context
     *               for the duration of the call.
     */
    void fire(uint32_t id, std::optional<glm::vec2> cursor = std::nullopt, const Core::WindowEvent* input = nullptr);

    // =========================================================================
    // Spatial queries
    // =========================================================================

    /**
     * @brief Find all objects within a radius of a point.
     * @param center Query origin.
     * @param radius Search radius in world-space units.
     * @return Unsorted results with squared distances.
     */
    [[nodiscard]] std::vector<Kinesis::QueryResult> within_radius(
        const glm::vec3& center, float radius) const;

    /**
     * @brief Find the k nearest objects to a point.
     * @param center Query origin.
     * @param k      Maximum number of results.
     * @return Results sorted by ascending squared distance.
     */
    [[nodiscard]] std::vector<Kinesis::QueryResult> k_nearest(
        const glm::vec3& center, uint32_t k) const;

    /**
     * @brief Find the registered Expanse a ray reaches first.
     * @param ray World-space ray.
     * @return The Expanse's id and the distance along the ray, or nullopt when
     *         none answers Expanse::intersect.
     */
    [[nodiscard]] std::optional<std::pair<uint32_t, float>> nearest_hit(
        const Kinesis::Ray& ray) const;

    /**
     * @brief Access the finalised wiring for an entity for introspection.
     * @param id Entity id assigned at registration.
     * @return Pointer to the wiring, or nullptr if id is not registered
     *         or @c finalise() has not yet been called.
     */
    [[nodiscard]] const Wiring* wiring_for(uint32_t id) const;

    /**
     * @brief List all registered entity ids in insertion order.
     */
    [[nodiscard]] std::vector<uint32_t> all_ids() const;

    /**
     * @brief Return the kind of entity registered under @p id.
     * @throws std::out_of_range if id is not registered.
     */
    [[nodiscard]] Kind kind(uint32_t id) const;

    /**
     * @brief Get the Emitter registered under @p id.
     * @return The Emitter, or nullptr if id is not an Emitter or not registered.
     */
    [[nodiscard]] std::shared_ptr<Emitter> get_emitter(uint32_t id) const;

    /**
     * @brief Get the Sensor registered under @p id.
     * @return The Sensor, or nullptr if id is not a Sensor or not registered.
     */
    [[nodiscard]] std::shared_ptr<Sensor> get_sensor(uint32_t id) const;

    /**
     * @brief Get the Agent registered under @p id.
     * @return The Agent, or nullptr if id is not an Agent or not registered.
     */
    [[nodiscard]] std::shared_ptr<Agent> get_agent(uint32_t id) const;

    // =========================================================================
    // Function registry
    // =========================================================================

    /**
     * @brief Register an influence function under @p name for state decoding.
     *
     * Wiring registers the named functions of the entities it finalises and
     * add_expanse those of the Expanse, keeping an existing entry. These calls
     * are for functions no live object carries, such as a Fabric that decodes
     * a snapshot into fresh objects. A name already in use warns and is replaced.
     * An empty name is ignored.
     */
    void register_influence(std::string name, Emitter::InfluenceFn fn);

    /** @brief Register a perception function under @p name. See register_influence(). */
    void register_perception(std::string name, Sensor::PerceptionFn fn);

    /** @brief Register an Expanse containment predicate under @p name. See register_influence(). */
    void register_contains(std::string name, Expanse::ContainsFn fn);

    /**
     * @brief Register an Expanse crossing callable under @p name.
     *
     * Shared by on_enter and on_exit. See register_influence().
     */
    void register_crossing(std::string name, Expanse::CrossingFn fn);

    /** @brief Register a Presence radiation function under @p name. See register_influence(). */
    void register_radiate(std::string name, Presence::RadiateFn fn);

    /**
     * @brief Look up a registered influence function by name.
     * @return Shared pointer to the stored function, or nullptr if not found.
     */
    [[nodiscard]] std::shared_ptr<Emitter::InfluenceFn> resolve_influence_fn(std::string_view name) const;

    /**
     * @brief Look up a registered perception function by name.
     * @return Shared pointer to the stored function, or nullptr if not found.
     */
    [[nodiscard]] std::shared_ptr<Sensor::PerceptionFn> resolve_perception_fn(std::string_view name) const;

    /**
     * @brief Look up a registered Expanse containment function by name.
     * @return Shared pointer to the stored function, or nullptr if not found.
     */
    [[nodiscard]] std::shared_ptr<Expanse::ContainsFn> resolve_expanse_fn(std::string_view name) const;

    /**
     * @brief Look up a registered radiation function by name.
     * @return Shared pointer to the stored function, or nullptr if not found.
     */
    [[nodiscard]] std::shared_ptr<Presence::RadiateFn> resolve_radiate_fn(std::string_view name) const;

    /**
     * @brief Look up a registered Expanse crossing function by name.
     *
     * Used for both on_enter and on_exit callables; both share the same
     * registry since CrossingFn has a uniform signature.
     *
     * @return Shared pointer to the stored function, or nullptr if not found.
     */
    [[nodiscard]] std::shared_ptr<Expanse::CrossingFn> resolve_crossing_fn(std::string_view name) const;

    // =========================================================================
    // Expanse introspection
    // =========================================================================

    /**
     * @brief Stable ids of all registered Expanses in insertion order.
     */
    [[nodiscard]] std::vector<uint32_t> all_expanse_ids() const;

    /**
     * @brief Look up a registered Expanse by id.
     * @return The Expanse, or nullptr if id is not registered.
     */
    [[nodiscard]] std::shared_ptr<Expanse> get_expanse(uint32_t id) const;

private:
    friend class Wiring;
    friend class Tapestry;
    friend class StateEncoder;
    friend class StateDecoder;

    /** Drop the wiring of a registered entity and answer a new one to finalise under the same id. */
    [[nodiscard]] Wiring rewire(uint32_t id);

    /** @brief A scheduled commit: its task name and the flag its routine checks. */
    using CommitTask = std::pair<std::string, std::shared_ptr<bool>>;

    static void schedule_commits(Vruta::TaskScheduler& scheduler, CommitTask& task,
        double interval_seconds, Vruta::ProcessingToken token, std::function<void()> commit);

    static void cancel_commits(Vruta::TaskScheduler& scheduler, CommitTask& task);

    /** Commit from a schedule that is not this Fabric's own, going by its clock unless there is one. */
    void commit_by(Vruta::ProcessingToken token);

    std::string m_name;

    struct Registration {
        Member member;
        std::vector<std::string> task_names;
        std::vector<std::string> event_names;
        std::string chain_name;
        std::function<void()> stop_script; ///< Cancels a script and its lanes.
        bool commit_driven { false };
        std::optional<uint32_t> spatial_id;
        std::optional<Wiring> wiring;
        Wiring::PlacementFn placement;
        std::shared_ptr<WiringEnding> ending;
        uint32_t id {};
        std::atomic<uint32_t> running {}; ///< Callbacks of this registration now on the stack of any thread.
        std::atomic<bool> removed {};
        std::atomic<bool> settled {};
        bool foreign_events {}; ///< Has events whose callbacks are not all counted.
        std::shared_ptr<Kriya::Timer> duration; ///< Ends the wiring after for_duration().
    };

    /** @brief Holds a registration, and its Fabric, while one of its callbacks runs. */
    class Visit {
    public:
        Visit(Fabric& fabric, std::shared_ptr<Registration> reg);
        ~Visit();

        Visit(const Visit&) = delete;
        Visit& operator=(const Visit&) = delete;
        Visit(Visit&&) = delete;
        Visit& operator=(Visit&&) = delete;

    private:
        std::shared_ptr<Fabric> m_keep;
        std::shared_ptr<Buffers::BufferManager> m_buffers;
        std::shared_ptr<Registration> m_reg;
    };

    /** Releases what a removed entity holds, once none of its callbacks is running. */
    static void settle(Registration& reg, Buffers::BufferManager& buffers);

    static uint32_t allocate_id();
    uint32_t assign_id(Member& m);
    void fire(const std::shared_ptr<Registration>& reg, std::optional<glm::vec2> cursor, const Core::WindowEvent* input);
    /** Applies the placement source, then fires, unless that removed the entity. */
    void place_and_fire(const std::shared_ptr<Registration>& reg, std::optional<glm::vec2> cursor, const Core::WindowEvent* input);
    static void apply_placement(const Registration& reg);
    void track(uint32_t id, Registration& reg, const glm::vec3& position);
    void untrack(Registration& reg);
    void withdraw(Registration& reg);
    void cancel_events(Registration& reg);
    void collect_retired();
    void depart(uint32_t id);
    void evaluate_expanses();
    void translate(std::vector<Kinesis::QueryResult>& results) const;

    std::shared_ptr<Vruta::TaskScheduler> m_scheduler;
    std::shared_ptr<Vruta::EventManager> m_event_manager;
    std::shared_ptr<Buffers::BufferManager> m_buffers;

    std::unique_ptr<Kinesis::SpatialIndex3D> m_index;
    std::map<uint32_t, std::shared_ptr<Registration>> m_registrations;
    std::map<uint32_t, std::shared_ptr<Expanse>> m_expanses;
    std::unordered_map<uint32_t, uint32_t> m_entity_of_spatial;

    float m_cell_size;
    CommitTask m_commits;
    Vruta::ProcessingToken m_commit_clock { Vruta::ProcessingToken::FRAME_ACCURATE };
    std::vector<std::string> m_retired; ///< Events told to stop, cancelled once finished.
    std::vector<uint32_t> m_departed; ///< Removed while expanses were being evaluated.
    std::vector<std::shared_ptr<Expanse>> m_dropped; ///< Expanses removed during evaluation.
    bool m_committing {};
    bool m_evaluating {};
    bool m_shut_down {};
    uint32_t m_fabric_id { allocate_id() };
    uint32_t m_next_id { 1 };

    std::unordered_map<std::string, std::shared_ptr<Emitter::InfluenceFn>> m_influence_fns;
    std::unordered_map<std::string, std::shared_ptr<Sensor::PerceptionFn>> m_perception_fns;
    std::unordered_map<std::string, std::shared_ptr<Expanse::ContainsFn>> m_expanse_fns;
    std::unordered_map<std::string, std::shared_ptr<Expanse::CrossingFn>> m_crossing_fns;
    std::unordered_map<std::string, std::shared_ptr<Presence::RadiateFn>> m_radiate_fns;
};

} // namespace MayaFlux::Nexus
