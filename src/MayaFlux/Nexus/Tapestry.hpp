#pragma once

#include "Fabric.hpp"

namespace MayaFlux::Vruta {
class TaskScheduler;
class EventManager;
}

namespace MayaFlux::Nexus {

/**
 * @class Tapestry
 * @brief Owner of one or more Fabrics and the shared state they rely on.
 *
 * A Tapestry holds shared_ptrs to the TaskScheduler and EventManager each
 * Fabric needs, and serves as the authoring-surface layer above raw Fabric
 * construction. Fabrics woven through a Tapestry can be looked up by name
 * for state encoding, cross-fabric queries, and coordinated commits.
 *
 * Tapestry holds owning references to the scheduler and event manager so
 * that every Fabric it create_fabrics is guaranteed a valid backing for the
 * Tapestry's lifetime.
 */
class MAYAFLUX_API Tapestry {
public:
    /**
     * @brief Construct with shared scheduler and event manager.
     * @param buffers BufferManager handed to every Fabric, so removing an
     *                entity unregisters its audio and render sinks.
     */
    Tapestry(
        std::shared_ptr<Vruta::TaskScheduler> scheduler,
        std::shared_ptr<Vruta::EventManager> event_manager,
        std::shared_ptr<Buffers::BufferManager> buffers);

    ~Tapestry();

    /**
     * @brief Shut down every Fabric, drop the Expanses and refuse any more. Final.
     *
     * Each Fabric is released as Fabric::shutdown() describes, even if the caller
     * still holds it. The destructor calls this.
     */
    void shutdown();

    Tapestry(const Tapestry&) = delete;
    Tapestry& operator=(const Tapestry&) = delete;
    Tapestry(Tapestry&&) = delete;
    Tapestry& operator=(Tapestry&&) = delete;

    // =========================================================================
    // Fabric lifecycle
    // =========================================================================

    /**
     * @brief create_fabric a new unnamed Fabric into the Tapestry.
     * @param cell_size Grid cell edge length for the spatial index.
     */
    [[nodiscard]] std::shared_ptr<Fabric> create_fabric(float cell_size = 1.0F);

    /**
     * @brief create_fabric a new named Fabric into the Tapestry.
     * @param name      Identifier for lookup; must not collide with existing names.
     * @param cell_size Grid cell edge length for the spatial index.
     */
    [[nodiscard]] std::shared_ptr<Fabric> create_fabric(std::string name, float cell_size = 1.0F);

    /**
     * @brief Remove a Fabric by pointer. No-op if not owned by this Tapestry.
     *
     * The Fabric is shut down, so its entities are released and it takes no more,
     * even if the caller still holds it.
     */
    void remove_fabric(const std::shared_ptr<Fabric>& fabric);

    /**
     * @brief Remove a Fabric by name. No-op if name is not registered.
     * @see remove_fabric(const std::shared_ptr<Fabric>&)
     */
    void remove_fabric(std::string_view name);

    /**
     * @brief Look up a named Fabric.
     * @return The Fabric, or nullptr if name is not registered.
     */
    [[nodiscard]] std::shared_ptr<Fabric> get_fabric(std::string_view name) const;

    /**
     * @brief All woven Fabrics, named and unnamed.
     */
    [[nodiscard]] const std::vector<std::shared_ptr<Fabric>>& all_fabrics() const;

    /**
     * @brief Read-only view of all Expanses owned by this Tapestry.
     */
    [[nodiscard]] const std::unordered_map<std::string, std::shared_ptr<Expanse>>&
    all_expanses() const
    {
        return m_expanses;
    }

    // =========================================================================
    // Expanse
    // =========================================================================

    /**
     * @brief Create and register a named Expanse.
     *
     * The name also serves as the containment function's registry name for state
     * encoding, unless set_fn_name is called. A name already in use warns and
     * returns the existing Expanse, as create_fabric does.
     *
     * @return Shared pointer to the Expanse, for passing to Fabric::add_expanse.
     */
    [[nodiscard]] std::shared_ptr<Expanse> create_expanse(
        std::string name,
        Expanse::ContainsFn contains,
        Expanse::CrossingFn on_enter,
        Expanse::CrossingFn on_exit);

    /**
     * @brief Create and register a named Expanse from a containment predicate alone.
     * @return Shared pointer to the new Expanse, for passing to Fabric::add_expanse.
     */
    [[nodiscard]] std::shared_ptr<Expanse> create_expanse(
        std::string name,
        Expanse::ContainsFn contains);

    /**
     * @brief Create and register a named Expanse that is a box.
     * @return Shared pointer to the new Expanse, for passing to Fabric::add_expanse.
     */
    [[nodiscard]] std::shared_ptr<Expanse> create_expanse(
        std::string name,
        const Kinesis::AABB3D& bounds);

    /**
     * @brief Create and register a named Expanse of a derived type.
     * @tparam T Expanse subclass, for example Hull.
     * @param args Forwarded to T's constructor.
     * @return Shared pointer to the Expanse, for passing to Fabric::add_expanse. A name
     *         already in use warns and returns the existing Expanse, or null if that
     *         one is not a T.
     */
    template <typename T, typename... Args>
    [[nodiscard]] std::shared_ptr<T> create_expanse(std::string name, Args&&... args)
    {
        static_assert(std::is_base_of_v<Expanse, T>, "T must derive from Expanse");
        return std::dynamic_pointer_cast<T>(
            claim(std::move(name), std::make_shared<T>(std::forward<Args>(args)...)));
    }

    /**
     * @brief Register an Expanse built elsewhere under a name.
     * @return The Expanse for that name; a name already in use warns and returns the existing one.
     */
    std::shared_ptr<Expanse> adopt_expanse(std::string name, std::shared_ptr<Expanse> expanse)
    {
        return claim(std::move(name), std::move(expanse));
    }

    /**
     * @brief Look up a named Expanse.
     * @return The Expanse, or nullptr if name is not registered.
     */
    [[nodiscard]] std::shared_ptr<Expanse> get_expanse(std::string_view name) const;

    /**
     * @brief Remove a named Expanse from the Tapestry and from its Fabrics. No-op for an unknown name.
     *
     * Each Fabric fires the exits for what is inside, as Fabric::remove_expanse does. A
     * Fabric of another Tapestry or of none keeps it. An Expanse registered under a second
     * name only loses this one.
     */
    void remove_expanse(std::string_view name);

    // =========================================================================
    // Commit
    // =========================================================================

    /**
     * @brief Commit all woven Fabrics in insertion order.
     */
    void commit_all();

    /**
     * @brief Run commit_all() on every cycle of a clock, replacing any earlier commit schedule.
     *
     * Covers Fabrics created afterwards. A Fabric with its own schedule is committed
     * by both. The schedule ends with the Tapestry.
     *
     * @param token Clock the commits run on. The audio and multi rate tokens cycle
     *              once per sample, and the conditional token without pause.
     */
    void commit_every(Vruta::ProcessingToken token = Vruta::ProcessingToken::FRAME_ACCURATE);

    /**
     * @brief Run commit_all() at a fixed interval, replacing any earlier commit schedule.
     * @param interval_seconds Time between commits; zero or less commits every cycle.
     * @param token            Clock the interval is measured on.
     */
    void commit_every(double interval_seconds, Vruta::ProcessingToken token = Vruta::ProcessingToken::FRAME_ACCURATE);

    /** @brief Stop the commits commit_every() scheduled, leaving each Fabric's own. */
    void stop_commits();

private:
    friend class StateDecoder;

    std::shared_ptr<Expanse> claim(std::string name, std::shared_ptr<Expanse> expanse);

    std::shared_ptr<Vruta::TaskScheduler> m_scheduler;
    std::shared_ptr<Vruta::EventManager> m_event_manager;
    std::shared_ptr<Buffers::BufferManager> m_buffers;

    std::vector<std::shared_ptr<Fabric>> m_fabrics;
    std::unordered_map<std::string, std::weak_ptr<Fabric>> m_named_fabrics;
    std::unordered_map<std::string, std::shared_ptr<Expanse>> m_expanses;

    Fabric::CommitTask m_commits;
    bool m_shut_down {};
};

} // namespace MayaFlux::Nexus
