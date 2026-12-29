#pragma once

namespace MayaFlux::Vruta {
class TaskScheduler;
class EventManager;
}

namespace MayaFlux::Buffers {
class BufferManager;
}

namespace MayaFlux::Nexus {

class Fabric;
class Tapestry;

/**
 * @class Gallery
 * @brief Creates Tapestries and Fabrics, lists the ones still alive and takes them down.
 *
 * A Gallery does not keep what it creates alive: a Tapestry or Fabric ends when its
 * last holder drops it, and leaves the lists by itself. One constructed directly is
 * not listed.
 *
 * Needs no Engine, only the managers it hands to what it creates. Create and remove
 * from one thread at a time.
 *
 * @code
 * Nexus::Gallery gallery(scheduler, event_manager, buffer_manager);
 *
 * auto tapestry = gallery.create_tapestry();
 * auto fabric = tapestry->create_fabric("main");
 *
 * gallery.remove_tapestry(tapestry);
 * @endcode
 */
class MAYAFLUX_API Gallery {
public:
    /**
     * @brief Construct with the managers every Tapestry and Fabric is built over.
     */
    Gallery(
        std::shared_ptr<Vruta::TaskScheduler> scheduler,
        std::shared_ptr<Vruta::EventManager> event_manager,
        std::shared_ptr<Buffers::BufferManager> buffers);

    /** @brief Calls shutdown(). */
    ~Gallery();

    Gallery(const Gallery&) = delete;
    Gallery& operator=(const Gallery&) = delete;
    Gallery(Gallery&&) = delete;
    Gallery& operator=(Gallery&&) = delete;

    /**
     * @brief Shut down every listed Tapestry and Fabric and refuse any more. Final.
     *
     * Each is released as its own shutdown() describes, even if the caller still holds it.
     */
    void shutdown();

    // =========================================================================
    // Tapestries
    // =========================================================================

    /**
     * @brief Create a Tapestry.
     * @return The Tapestry, for the caller to keep, or nullptr after shutdown().
     */
    [[nodiscard]] std::shared_ptr<Tapestry> create_tapestry();

    /**
     * @brief Shut a Tapestry down and take it off the list. No-op if not listed.
     *
     * Its Fabrics are shut down with it, even if the caller still holds them.
     */
    void remove_tapestry(const std::shared_ptr<Tapestry>& tapestry);

    /** @brief Every Tapestry still alive, in creation order. */
    [[nodiscard]] std::vector<std::shared_ptr<Tapestry>> all_tapestries() const;

    // =========================================================================
    // Fabrics outside a Tapestry
    // =========================================================================

    /**
     * @brief Create a Fabric that belongs to no Tapestry.
     * @param name      Name used when the Fabric is encoded. Need not be unique.
     * @param cell_size Grid cell edge length for the spatial index.
     * @return The Fabric, for the caller to keep, or nullptr after shutdown().
     */
    [[nodiscard]] std::shared_ptr<Fabric> create_fabric(std::string name, float cell_size = 1.0F);

    /**
     * @brief Shut a Fabric down and take it off the list. No-op if not listed.
     *
     * A Fabric made by a Tapestry is removed with Tapestry::remove_fabric().
     */
    void remove_fabric(const std::shared_ptr<Fabric>& fabric);

    /**
     * @brief Every Fabric still alive that create_fabric() made here, in creation order.
     *
     * Those of a Tapestry are listed by Tapestry::all_fabrics().
     */
    [[nodiscard]] std::vector<std::shared_ptr<Fabric>> loose_fabrics() const;

private:
    std::shared_ptr<Vruta::TaskScheduler> m_scheduler;
    std::shared_ptr<Vruta::EventManager> m_event_manager;
    std::shared_ptr<Buffers::BufferManager> m_buffers;

    std::vector<std::weak_ptr<Tapestry>> m_tapestries;
    std::vector<std::weak_ptr<Fabric>> m_fabrics;

    bool m_shut_down {};
};

} // namespace MayaFlux::Nexus
