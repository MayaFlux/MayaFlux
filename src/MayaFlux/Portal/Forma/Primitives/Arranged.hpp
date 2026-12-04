#pragma once

#include "Geometry.hpp"

#include "MayaFlux/Kinesis/Spatial/Partition.hpp"
#include "MayaFlux/Portal/Forma/Internal/Atelier.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"

/**
 * @file Arranged.hpp
 * @brief A tree that places elements, forms and composed primitives in boxes, and places them again.
 */

namespace MayaFlux::Portal::Forma {

/**
 * @struct Claim
 * @brief What something asks of the room it is placed in, per axis.
 */
struct Claim {
    /** @brief Size in NDC. */
    glm::vec2 size { 0.F };

    /** @brief Size in pixels, added to size once the pixel extent is known. */
    glm::vec2 pixels { 0.F };

    /** @brief Weight in sharing out whatever room is left. */
    glm::vec2 share { 0.F };

    /** @brief The claim as a partition measures it, on a target of @p extent pixels. A zero extent drops pixels. */
    [[nodiscard]] Kinesis::Extent resolved(glm::uvec2 extent) const noexcept
    {
        Kinesis::Extent out { .length = size, .weight = share };
        if (extent.x > 0 && extent.y > 0)
            out.length += pixels * 2.0F / glm::vec2(extent);
        return out;
    }
};

/** @brief Children one under another from the top. */
[[nodiscard]] inline Kinesis::BoxPartition column(float gap = 0.F)
{
    return Kinesis::axis_partition(1, gap, true);
}

/** @brief Children side by side from the left. */
[[nodiscard]] inline Kinesis::BoxPartition row(float gap = 0.F)
{
    return Kinesis::axis_partition(0, gap);
}

/**
 * @class Arranged
 * @brief One thing to place, or a Kinesis::BoxPartition over further ones.
 *
 * A leaf is anything that can be given a box and shown or hidden: an element, a
 * Form through arranged_form(), or a composed primitive through its reposition.
 * A group divides its box with the partition: column(), row(), those of
 * Kinesis or one of your own. A hidden node takes no room,
 * which is how a collapsed section closes up. arrange() on the root places
 * everything; call it again after changing hidden, a claim or the children.
 *
 * This computes boxes. It does not own what it places, draw anything or take
 * input, and nothing has to be placed through it.
 *
 * @code
 * auto root = Arranged::group(column(0.01F));
 * root->add(Arranged::element(layer, title_id, { .pixels = { 0, 24 } }));
 * auto knob = arranged_form<float>(surface, make_knob, 0.5F, { .size = { 0, 0.3F } });
 * root->add(knob.node);
 * root->arrange({ .min = { -1, -1 }, .max = { 1, 1 } }, surface.extent());
 * @endcode
 */
class MAYAFLUX_API Arranged : public std::enable_shared_from_this<Arranged> {
public:
    using Place = std::function<void(const Kinesis::AABB2D&)>;
    using Show = std::function<void(bool)>;

    /** @brief Something placed by a callable. show is told on every arrange whether it has a place. */
    [[nodiscard]] static std::shared_ptr<Arranged> leaf(Claim claim, Place place, Show show = {});

    /** @brief A box divided among children. */
    [[nodiscard]] static std::shared_ptr<Arranged> group(
        Kinesis::BoxPartition partition, std::vector<std::shared_ptr<Arranged>> children = {});

    /**
     * @brief A layer element and whatever is related to it.
     *
     * Without @p place the element's hit bounds follow the box, and its text,
     * laid out for the size given to arrange(), or its texture is drawn there. Geometry of its own needs a @p place that draws it,
     * such as a Dropdown's reposition, or use arranged_form(). Hiding it keeps
     * which of its related elements were showing and restores that.
     */
    [[nodiscard]] static std::shared_ptr<Arranged> element(
        const std::shared_ptr<Layer>& layer, uint32_t id, Claim claim, Place place = {});

    /** @brief Append a child to a group. @return The child. */
    std::shared_ptr<Arranged> add(std::shared_ptr<Arranged> child);

    /**
     * @brief What this node asks for. On a group, a size or share set here
     *        replaces what its partition measures.
     */
    Claim claim;

    /** @brief Take no room and show nothing, this node and all under it. */
    bool hidden {};

    std::vector<std::shared_ptr<Arranged>> children;

    /** @brief The room needed, with pixel claims resolved against @p extent. */
    [[nodiscard]] Kinesis::Extent measure(glm::uvec2 extent = {}) const;

    /**
     * @brief Place this node and all under it.
     * @param area The box.
     * @param extent Pixel size of the target, for claims in pixels.
     */
    void arrange(const Kinesis::AABB2D& area, glm::uvec2 extent = {});

    /** @brief arrange() with the area and extent last given. */
    void rearrange();

    /** @brief The box last given. */
    [[nodiscard]] const Kinesis::AABB2D& box() const noexcept { return m_box; }

    /**
     * @brief Arrange again when the surface changes size.
     * @return Id of the element that listens. Destroy it to stop.
     */
    uint32_t follow(Surface& surface);

private:
    void conceal();

    Kinesis::BoxPartition m_partition;
    Place m_place;
    std::function<void(const Kinesis::AABB2D&, glm::uvec2)> m_fit;
    Show m_show;
    Kinesis::AABB2D m_box {};
    glm::uvec2 m_extent {};
};

/** @brief A Form placed in an arrangement: its node, and the element and state it draws. */
template <typename S>
struct Formed {
    std::shared_ptr<Arranged> node;
    Mapped<S> mapped;
};

/**
 * @brief Put any Form in an arrangement.
 *
 * The Form is made for the box it is given, and made again when the box changes,
 * with the same element and state. Context::unwire drops the old interaction
 * first, so what was subscribed on the element stays. Placing does not write
 * the state, so a version change always means its value was written.
 *
 * @param surface Surface drawn on. Needs Forma running.
 * @param make Returns the Form for a box, such as a FormFactory call. The
 *        topology must not depend on the box.
 * @param initial Starting state.
 * @param claim Room asked for.
 */
template <typename S>
[[nodiscard]] Formed<S> arranged_form(Surface& surface,
    std::type_identity_t<std::function<Geometry::Form<S>(const Kinesis::AABB2D&)>> make,
    S initial, Claim claim)
{
    const Kinesis::AABB2D first { .min = glm::vec2(0.F), .max = glm::max(claim.size, glm::vec2(0.1F)) };
    auto current = std::make_shared<Geometry::Form<S>>(make(first));

    auto mapped = internal::atelier().create_element<S>(
        surface,
        [current](S value, std::vector<uint8_t>& out, Element& element) {
            if (current->geometry)
                current->geometry(std::move(value), out, element);
        },
        std::move(initial), current->topology);

    const uint32_t id = mapped.element.id;
    if (current->wire)
        current->wire(surface.ctx(), id, mapped.state);

    auto node = Arranged::element(surface.layer_ptr(), id, claim,
        [make = std::move(make), current, drawn = std::make_shared<Mapped<S>>(mapped),
            layer = std::weak_ptr<Layer>(surface.layer_ptr()),
            ctx = std::weak_ptr<Context>(surface.ctx_ptr()), id](const Kinesis::AABB2D& box) {
            const auto held = layer.lock();
            const auto context = ctx.lock();
            if (!held || !context || !held->get(id))
                return;

            *current = make(box);
            context->unwire(id);
            if (current->wire)
                current->wire(*context, id, drawn->state);
            drawn->force_redraw_on_sync = true;
            drawn->sync(held.get());
        });

    return { .node = std::move(node), .mapped = std::move(mapped) };
}

} // namespace MayaFlux::Portal::Forma
