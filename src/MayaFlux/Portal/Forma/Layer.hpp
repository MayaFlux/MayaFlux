#pragma once

#include "Element.hpp"

#include "MayaFlux/Kinesis/Viewport/ViewTransform.hpp"

namespace MayaFlux::Portal::Graphics {
class ImageTarget;
}

namespace MayaFlux::Portal::Forma {

namespace internal {
    class Atelier;
}

struct Scrollable;

/**
 * @class Layer
 * @brief Flat registry of Elements on a surface.
 *
 * Owns a collection of Elements and provides spatial queries against them
 * in NDC space. Does not drive rendering, scheduling, or event wiring.
 *
 * Elements are stored and traversed back-to-front so later-added elements
 * are considered on top during hit testing, matching typical draw order.
 *
 * Pixel-space query overloads accept window dimensions and convert to NDC
 * internally using the same convention as Kinesis::to_ndc: top-left origin,
 * +Y down in pixel space, +Y up in NDC.
 *
 * Element ids are unique only within one Layer. A Layer used with Bridge
 * must be owned by a shared_ptr, which Bridge uses to tell layers apart.
 */
class MAYAFLUX_API Layer : public std::enable_shared_from_this<Layer> {
public:
    // =========================================================================
    // Slot
    // =========================================================================

    /**
     * @class Slot
     * @brief Handle returned by Layer::add, carrying the assigned element id.
     *
     * Provides chained post-registration mutations — relation, visibility,
     * z-order — without requiring the caller to keep the id in a separate
     * variable before acting on it.
     *
     * Slot holds a non-owning reference to its Layer. It must not outlive
     * the Layer. The recommended pattern is to extract the id immediately
     * after configuration is complete and store that instead:
     *
     * @code
     * const uint32_t id = layer.add(std::move(el))
     *     .relate_to(parent_id)
     *     .hidden()
     *     .id();
     * @endcode
     *
     * When the id is not needed, Slot converts implicitly to uint32_t so
     * existing callsites (el.element.id = layer.add(...)) compile unchanged.
     */
    class Slot {
    public:
        Slot(Layer& layer, uint32_t id) noexcept
            : m_layer(layer)
            , m_id(id)
        {
        }

        /**
         * @brief Implicit conversion to the element id.
         *
         * Allows Slot to substitute for uint32_t in existing call sites:
         * @code
         * mapped.element.id = layer.add(mapped.element);
         * @endcode
         */
        operator uint32_t() const noexcept { return m_id; }

        /**
         * @brief Explicit id accessor, for clarity in chained expressions.
         */
        [[nodiscard]] uint32_t id() const noexcept { return m_id; }

        // =====================================================================
        // Post-registration mutations — each returns Slot& for chaining
        // =====================================================================

        /**
         * @brief Record that this element belongs with @p primary_id.
         *
         * Visibility, z-order, and remove operations on @p primary_id cascade
         * to this element. Used to group body elements under a collapsible
         * header or to tie a label element to its controller.
         */
        Slot& relate_to(uint32_t primary_id)
        {
            m_layer.relate(primary_id, m_id);
            return *this;
        }

        /**
         * @brief Hide this element immediately after registration.
         *
         * Equivalent to layer.set_visible(id, false). Use when the element
         * starts hidden and should be revealed by a relation cascade or
         * an explicit state change.
         */
        Slot& hidden()
        {
            m_layer.set_visible(m_id, false);
            return *this;
        }

        /**
         * @brief Disable hit testing for this element immediately.
         *
         * Equivalent to layer.set_interactive(id, false).
         */
        Slot& non_interactive()
        {
            m_layer.set_interactive(m_id, false);
            return *this;
        }

        /**
         * @brief Move to the top of the hit-test order (drawn last, hit first).
         */
        Slot& to_front()
        {
            m_layer.bring_to_front(m_id);
            return *this;
        }

        /**
         * @brief Move to the bottom of the hit-test order (drawn first, hit last).
         */
        Slot& to_back()
        {
            m_layer.send_to_back(m_id);
            return *this;
        }

    private:
        Layer& m_layer;
        uint32_t m_id;
    };

    // =========================================================================
    // Lifecycle
    // =========================================================================

    Layer() = default;
    ~Layer();

    Layer(const Layer&) = delete;
    Layer& operator=(const Layer&) = delete;
    Layer(Layer&&) = default;
    Layer& operator=(Layer&&) = default;

    // =========================================================================
    // Element registration
    // =========================================================================

    /**
     * @brief Add an element to the layer.
     *
     * Assigns a stable id and returns a Slot carrying that id. The Slot
     * supports chained post-registration mutations (relate_to, hidden,
     * non_interactive, to_front, to_back) and converts implicitly to
     * uint32_t, preserving all existing callsites.
     *
     * @return Slot for the registered element.
     */
    [[nodiscard]] Slot add(Element element);

    /**
     * @brief Remove an element by id, cascading to every related id.
     *        Marks each removed element's buffer for removal.
     * @return True if @p id was found.
     */
    bool remove(uint32_t id);

    /**
     * @brief Remove all elements and release the buffer they drew into.
     *        Each element's slice is retired, so nothing stays drawn.
     */
    void clear();

    /**
     * @brief The buffer elements placed without a buffer of their own draw
     *        into, or null before the first one. Made and replaced by Forma.
     */
    [[nodiscard]] const std::shared_ptr<Buffers::FormaBuffer>& batch() const noexcept { return m_batch; }

    /**
     * @brief The buffer elements placed for @p target draw into, or null before
     *        the first one. Made and replaced by Forma.
     */
    [[nodiscard]] std::shared_ptr<Buffers::FormaBuffer> batch(const std::shared_ptr<Graphics::ImageTarget>& target) const
    {
        for (const auto& [image, buffer] : m_image_batches) {
            if (image == target)
                return buffer;
        }
        return nullptr;
    }

    // =========================================================================
    // Pictures
    // =========================================================================

    /**
     * @brief Put an image where the shapes of this layer can show it.
     *
     * Every batch of the layer, and every one made for it later, has four picture
     * slots after its glyph atlases. This takes the first free one and binds @p image
     * there; the shapes that draw it name the index returned, as
     * Geometry::pictured_boxes does. The slots are the layer's, so one image serves
     * every shape of the layer, and no more than four are held at once. A batch made
     * with Forma::create_buffer is not the layer's and has no picture slots.
     *
     * The layer holds the image, retained through the TextureLoom, until
     * release_picture() or its own end. The image must be in shader read layout, as
     * one made by the TextureLoom from data is, and is sampled at its first level.
     *
     * @param image Image to show.
     * @return Index 0 to 3, or nullopt for a null image or when all four slots hold one.
     */
    [[nodiscard]] std::optional<uint32_t> bind_picture(const std::shared_ptr<Core::VKImage>& image);

    /**
     * @brief Free a picture slot, which shows nothing until it is bound again.
     *
     * Drops the layer's hold on the image. An index with no image is ignored.
     */
    void release_picture(uint32_t index);

    // =========================================================================
    // Element mutation
    // =========================================================================

    /**
     * @brief Replace the bounds_hint on an existing element.
     * @return True if found.
     */
    bool set_bounds(uint32_t id, Kinesis::AABB2D bounds);

    /**
     * @brief Replace the contains callable on an existing element.
     * @return True if found.
     */
    bool set_contains(uint32_t id, std::function<bool(glm::vec2)> fn);

    /**
     * @brief Confine hit testing of an element to a region, or lift the
     *        confinement with std::nullopt.
     *
     * The clip survives set_bounds, set_contains and Mapped::sync, which
     * rewrite the element's own shape but not where it may be hit.
     * @return True if found.
     */
    bool set_clip(uint32_t id, std::optional<Kinesis::AABB2D> clip);

    bool set_interactive(uint32_t id, bool interactive);
    bool set_visible(uint32_t id, bool visible);

    /**
     * @brief Set every element in the layer visible or hidden.
     *
     * Same effect as calling set_visible(id, visible) for every element
     * currently registered. Each element's render processor changes visibility
     * and requests a presentation refresh. Buffers retain their processing state,
     * pipelines, and window associations while hidden.
     */
    void set_all_visible(bool visible);

    /**
     * @brief Move element to the top of the hit-test and paint order
     *        (drawn last), cascading to every related element.
     */
    bool bring_to_front(uint32_t id);

    /**
     * @brief Move element to the bottom of the hit-test and paint order
     *        (drawn first), cascading to every related element.
     */
    bool send_to_back(uint32_t id);

    // =========================================================================
    // View
    // =========================================================================

    /**
     * @brief The view the layer is drawn with, or std::nullopt for none.
     *
     * Elements stay placed in the z = 0 plane. The batches Forma draws them
     * into follow the view, and the pointer is mapped back through it, so hit
     * regions and callbacks keep working in the elements' own coordinates. An
     * element with its own to_local does not use the view.
     * A buffer made with create_buffer() takes its view from its own processor.
     * Image batches redraw. Surface::set_view also redraws a Surface's image.
     */
    void set_view(const std::optional<Kinesis::ViewTransform>& view);

    [[nodiscard]] const std::optional<Kinesis::ViewTransform>& view() const noexcept { return m_view; }

    /**
     * @brief The element coordinates that show at a screen NDC position under the view.
     *
     * The position itself with no view. A position that meets no element plane,
     * behind the eye or edge on, comes back far outside every element.
     */
    [[nodiscard]] glm::vec2 from_view(glm::vec2 screen) const;

    // =========================================================================
    // Placement
    // =========================================================================

    /**
     * @brief Draw and hit test the layer on a placed plane.
     *
     * Elements stay in the z = 0 plane in NDC units, which @p placement puts
     * where @p view sees it. Its batches follow both, are hidden by what was
     * drawn before them with depth, and draw nothing seen from behind. An
     * element without to_local is hit where the plane shows and carries its
     * distance along the pointer ray. Both are read for every draw and event.
     * Placed layers also hide each other and later geometry per pixel where
     * their alpha is at least one half. An empty function removes the
     * placement. Replaces set_view(), which likewise replaces this.
     */
    void set_placement(
        std::function<Kinesis::ViewTransform()> view,
        std::function<glm::mat4()> placement);

    [[nodiscard]] bool placed() const noexcept { return static_cast<bool>(m_placed_to_local); }

    /** @brief The view the layer's batches draw with now. Identity when it has none. */
    [[nodiscard]] Kinesis::ViewTransform drawn_view() const;

    /**
     * @brief The view an element placed by Surface::place() draws with now: the
     *        layer's, composed with the layer's placement and the element's.
     *
     * drawn_view() for an element with no placement or an id that is missing.
     */
    [[nodiscard]] Kinesis::ViewTransform drawn_view(uint32_t id) const;

    // =========================================================================
    // Spatial queries - NDC space
    // =========================================================================

    /**
     * @brief The distance of the element hit_test() finds at @p ndc.
     *
     * The lowest float for a flat element, which comes before every distance.
     * std::nullopt when nothing is hit.
     */
    [[nodiscard]] std::optional<float> hit_depth(glm::vec2 ndc) const;

    /**
     * @brief Return the topmost interactive, visible element under @p ndc.
     *
     * Each element tests the point mapped into its own coordinates, by its
     * to_local or else by the layer's view, with Element::hits. Elements without
     * to_local come first, the later added winning. Among the others the
     * smallest depth wins, then the later added.
     *
     * @param ndc Point on screen in NDC space (x, y in [-1, +1]).
     * @return Element id, or nullopt if no element hit.
     */
    [[nodiscard]] std::optional<uint32_t> hit_test(glm::vec2 ndc) const;

    /**
     * @brief Return all interactive, visible elements under @p ndc, ordered
     *        front-to-back (topmost first, matching hit_test).
     */
    [[nodiscard]] std::vector<uint32_t> hit_test_all(glm::vec2 ndc) const;

    /**
     * @brief The screen position @p screen in the coordinates of element @p id.
     *
     * Containment, visibility and interactivity are not tested. std::nullopt
     * for an unknown id or a position that does not meet the element's surface.
     */
    [[nodiscard]] std::optional<glm::vec2> local_point(uint32_t id, glm::vec2 screen) const;

    // =========================================================================
    // Spatial queries - pixel space
    // =========================================================================

    /**
     * @brief hit_test with pixel-space input, converted to NDC internally.
     * @param px       Cursor x in pixels (top-left origin).
     * @param py       Cursor y in pixels (top-left origin).
     * @param win_w    Window width in pixels.
     * @param win_h    Window height in pixels.
     */
    [[nodiscard]] std::optional<uint32_t> hit_test(
        double px, double py, uint32_t win_w, uint32_t win_h) const;

    [[nodiscard]] std::vector<uint32_t> hit_test_all(
        double px, double py, uint32_t win_w, uint32_t win_h) const;

    // =========================================================================
    // Relations
    // =========================================================================

    /**
     * @brief Record that @p related_id belongs with @p primary_id.
     *
     * Cascaded lifecycle operations (remove, set_visible, bring_to_front,
     * send_to_back) on @p primary_id propagate to @p related_id.
     * Returns false if either id is not found or the ids are equal. Two
     * elements may be related to each other to form one group; every
     * cascade follows closure() and so terminates on such cycles.
     */
    bool relate(uint32_t primary_id, uint32_t related_id);

    /**
     * @brief Remove a specific relation between two elements.
     *        Does not remove either element from the layer.
     */
    bool unrelate(uint32_t primary_id, uint32_t related_id);

    /**
     * @brief Return the ids related to @p primary_id, or empty if none.
     */
    [[nodiscard]] std::vector<uint32_t> related_ids(uint32_t primary_id) const;

    /**
     * @brief Return @p id plus every id transitively related to it.
     */
    [[nodiscard]] std::vector<uint32_t> closure(uint32_t id) const;

    /**
     * @brief Make an element be removed with another, and nothing else.
     *
     * Unlike relate(), showing, hiding and raising the owner leave it alone. Use
     * it for what belongs to something whose visibility is decided separately.
     *
     * @return False when either id is missing or they are the same.
     */
    bool own(uint32_t owner_id, uint32_t owned_id);

    /** @brief Undo own(). The element stays. False when there was no such ownership. */
    bool disown(uint32_t owner_id, uint32_t owned_id);

    /**
     * @brief What removing an element removes: itself, then everything reached
     *        through relations and ownership.
     */
    [[nodiscard]] std::vector<uint32_t> lifetime(uint32_t id) const;

    // =========================================================================
    // Introspection
    // =========================================================================

    [[nodiscard]] const Element* get(uint32_t id) const;
    [[nodiscard]] Element* get(uint32_t id);

    /**
     * @brief The id of the first element with this name, or nullopt.
     *
     * Names are labels and are not required to be unique, so the first match
     * in registration order wins. An empty name never matches.
     */
    [[nodiscard]] std::optional<uint32_t> find(std::string_view name) const;

    [[nodiscard]] const std::vector<Element>& elements() const { return m_elements; }
    [[nodiscard]] size_t size() const { return m_elements.size(); }
    [[nodiscard]] bool empty() const { return m_elements.empty(); }

private:
    friend class internal::Atelier;
    friend struct Scrollable;

    struct Batch {
        std::weak_ptr<Buffers::FormaBuffer> buffer;
        std::optional<Kinesis::AABB2D> clip;
        std::optional<Graphics::DrawBand> flat_band;
        bool on_plane {};
        std::optional<uint32_t> element; ///< The placed element it draws, whose plane it follows
    };

    /**
     * An element placed by Surface::place(): the buffers it, and what goes with
     * it, draw into, one per destination (the window's under a null target), and
     * each member with the buffer its slice was moved out of.
     */
    struct Placed {
        uint32_t root {};
        std::function<glm::mat4()> placement;
        std::vector<std::pair<std::shared_ptr<Graphics::ImageTarget>, std::shared_ptr<Buffers::FormaBuffer>>> batches;
        std::vector<std::pair<uint32_t, std::weak_ptr<Buffers::FormaBuffer>>> origins;
    };

    std::vector<Batch> m_batches;
    std::array<std::shared_ptr<Core::VKImage>, 4> m_pictures; ///< The images of the picture slots; internal::k_picture_slots of them
    std::vector<Placed> m_placed;
    std::function<Kinesis::ViewTransform()> m_place_view;
    std::function<glm::mat4()> m_placement;
    std::function<std::optional<glm::vec3>(glm::vec2)> m_placed_to_local;

    void follow(const std::shared_ptr<Buffers::FormaBuffer>& batch, std::optional<uint32_t> element = std::nullopt);
    void clip_batch(const std::shared_ptr<Buffers::FormaBuffer>& batch, const Kinesis::AABB2D& rect);
    void configure(Batch& batch) const;

    /** @brief Bind picture slot @p index in every batch of the layer to its image, or to a transparent one. */
    void show_picture(uint32_t index) const;

    /** @brief Draw rank of the layer's placement now, farther being lower. */
    [[nodiscard]] int64_t placed_rank() const;

    /** @brief Draw rank of a placed element's plane now, farther being lower. */
    [[nodiscard]] int64_t placed_rank(uint32_t id) const;

    /** @brief The view the layer is seen with and the placement of its plane, identity for either it lacks. */
    [[nodiscard]] std::pair<Kinesis::ViewTransform, glm::mat4> seen() const;

    /** @brief The placement of an element's own plane relative to the layer's, or nothing for an element with none. */
    [[nodiscard]] std::optional<glm::mat4> placement_of(uint32_t id) const;

    [[nodiscard]] std::optional<std::pair<uint32_t, float>> topmost(glm::vec2 screen) const;

    std::vector<Element> m_elements;
    mutable std::unordered_map<uint32_t, size_t> m_index;
    mutable bool m_index_stale {};
    uint32_t m_next_id { 1 };

    int64_t m_next_front_priority {};
    int64_t m_next_back_priority {};

    std::optional<Kinesis::ViewTransform> m_view;
    std::shared_ptr<Buffers::FormaBuffer> m_batch;
    std::vector<std::pair<std::shared_ptr<Graphics::ImageTarget>, std::shared_ptr<Buffers::FormaBuffer>>> m_image_batches;

    [[nodiscard]] int64_t claim_front_priority() noexcept { return ++m_next_front_priority; }

    std::unordered_map<uint32_t, std::vector<uint32_t>> m_relations;
    std::unordered_map<uint32_t, std::vector<uint32_t>> m_owned;

    void reindex() const;

    [[nodiscard]] static glm::vec2 to_ndc(
        double px, double py,
        uint32_t win_w, uint32_t win_h) noexcept;

    [[nodiscard]] std::optional<glm::vec3> unprojected(glm::vec2 screen) const;

    [[nodiscard]] std::optional<glm::vec3> map_to_local(
        const Element& el, glm::vec2 screen, const std::optional<glm::vec3>& viewed) const;

    [[nodiscard]] std::optional<float> test_element(
        const Element& el, glm::vec2 screen, const std::optional<glm::vec3>& viewed) const;
};

} // namespace MayaFlux::Portal::Forma
