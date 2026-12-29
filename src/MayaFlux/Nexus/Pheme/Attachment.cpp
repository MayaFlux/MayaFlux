#include "Attachment.hpp"

#include "Survey.hpp"

#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Kinesis/MatrixTransforms.hpp"
#include "MayaFlux/Kinesis/Morphology.hpp"
#include "MayaFlux/Nexus/Principals/Agent.hpp"
#include "MayaFlux/Nexus/Principals/Emitter.hpp"

#include <glm/gtc/matrix_transform.hpp>

namespace MayaFlux::Nexus {

struct PlacementStack {
    std::function<glm::mat4()> base;
    std::vector<std::shared_ptr<glm::mat4>> layers;
};

namespace {

    struct StackedSource {
        std::shared_ptr<PlacementStack> stack;

        glm::mat4 operator()() const
        {
            glm::mat4 placed = stack->base ? stack->base() : glm::mat4(1.0F);
            for (const auto& layer : stack->layers) {
                placed = *layer * placed;
            }
            return placed;
        }
    };

    std::shared_ptr<PlacementStack> stack_of(const std::shared_ptr<Buffers::RenderProcessor>& proc)
    {
        const auto& source = proc->get_geometry_transform_source();
        const auto* stacked = source ? source.target<StackedSource>() : nullptr;
        return stacked ? stacked->stack : nullptr;
    }

    glm::quat frame(const std::optional<glm::quat>& orientation)
    {
        return orientation.value_or(glm::quat(1.0F, 0.0F, 0.0F, 0.0F));
    }

    /** The turn an attachment to a buffer gives it and its offset. */
    glm::quat frame(const AttachConfig& config, const std::optional<glm::quat>& orientation)
    {
        return frame(config.turns ? orientation : std::nullopt);
    }

    std::vector<std::shared_ptr<Buffers::RenderProcessor>> render_processors(
        const std::shared_ptr<Buffers::VKBuffer>& buf)
    {
        std::vector<std::shared_ptr<Buffers::RenderProcessor>> processors;
        if (auto primary = buf->get_render_processor()) {
            processors.push_back(std::move(primary));
        }
        for (auto& proc : buf->get_additional_render_processors()) {
            processors.push_back(std::move(proc));
        }
        return processors;
    }

    void read_pivot(Attachment& attachment)
    {
        const glm::vec4 at = read_inner_placement(attachment)
            * read_slot_placement(attachment.buf, attachment.config.slot)
            * glm::vec4(attachment.anchor, 1.0F);
        if (at.w != 0.0F && std::isfinite(at.x + at.y + at.z + at.w)) {
            attachment.pivot = glm::vec3(at);
        }
    }

    glm::vec3 placed_pivot(const Attachment& attachment)
    {
        return glm::vec3(*attachment.transform * glm::vec4(attachment.pivot, 1.0F));
    }

    /** Where the buffer of @p held is drawn, or will be once its first influence has placed it. */
    template <typename Entity>
    glm::mat4 drawn_by(const Entity& holder, const Attachment& held, const std::optional<uint32_t>& slot)
    {
        const glm::mat4 drawn = read_placement(held.buf, slot);
        const auto position = holder.position();
        if (!held.followed.empty() || !position) {
            return drawn;
        }
        const glm::quat rotation = frame(held.config, holder.orientation());
        return Kinesis::pivot_transform(held.pivot, *position - rotation * held.config.offset, rotation) * drawn;
    }

    template <typename Entity>
    void read_ground(Attachment& attachment, const Entity& holder)
    {
        const auto& held = holder.attachment();
        if (!held || !held->buf) {
            if (const auto position = holder.position()) {
                attachment.pivot = *position;
                attachment.turn = frame(holder.orientation());
            }
            return;
        }

        if (attachment.tracked.lock() != held->buf) {
            attachment.tracked = held->buf;
            attachment.track = track_anchor(held->buf, attachment.config.slot, attachment.config.index);
            if (!attachment.track()) {
                MF_WARN(Journal::Component::Nexus, Journal::Context::Runtime,
                    "Attachment anchors at the local origin of the holder's buffer: no geometry could be read from it");
            }
        }
        attachment.anchor = attachment.track().value_or(attachment.anchor);

        const glm::mat4 drawn = drawn_by(holder, *held, attachment.config.slot);
        const glm::vec4 at = drawn * glm::vec4(attachment.anchor, 1.0F);
        if (at.w == 0.0F || !std::isfinite(at.x + at.y + at.z + at.w)) {
            return;
        }
        attachment.pivot = glm::vec3(at);
        if (const auto parts = Kinesis::decompose_transform(drawn)) {
            attachment.turn = std::get<1>(*parts);
        }
    }

    void read_ground(Attachment& attachment)
    {
        std::visit([&attachment](const auto& held) {
            if (const auto holder = held.lock()) {
                read_ground(attachment, *holder);
            }
        },
            *attachment.holder);
    }

    void follow_holder(Attachment& attachment, std::optional<glm::vec3>& position)
    {
        if (position && *position != attachment.applied) {
            attachment.config.offset += glm::inverse(attachment.turn) * (*position - attachment.applied);
        }
        read_ground(attachment);
        position = attachment.pivot + attachment.turn * attachment.config.offset;
        attachment.applied = *position;
    }

    template <typename Entity>
    bool chain_reaches(AttachmentHolder holder, const Entity& entity)
    {
        while (true) {
            bool found = false;
            const auto next = std::visit([&found, &entity](const auto& held) -> std::optional<AttachmentHolder> {
                const auto live = held.lock();
                if (!live) {
                    return std::nullopt;
                }
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(*live)>, Entity>) {
                    found = live.get() == &entity;
                }
                return live->attachment() ? live->attachment()->holder : std::nullopt;
            },
                holder);
            if (found || !next) {
                return found;
            }
            holder = *next;
        }
    }

    void place(Attachment& attachment, const std::shared_ptr<Buffers::RenderProcessor>& proc)
    {
        const bool known = std::ranges::any_of(attachment.followed,
            [&proc](const auto& entry) { return entry.first == proc; });
        if (known) {
            return;
        }

        auto stack = stack_of(proc);
        if (!stack) {
            stack = std::make_shared<PlacementStack>();
            stack->base = proc->get_geometry_transform_source();
            if (!stack->base) {
                if (const auto& fixed = proc->get_geometry_transform()) {
                    stack->base = [m = *fixed] { return m; };
                }
            }
            proc->set_geometry_transform_source(StackedSource { stack });
        }

        stack->layers.push_back(attachment.transform);
        attachment.followed.emplace_back(proc, std::move(stack));
    }

}

Attachment make_attachment(
    std::shared_ptr<Buffers::VKBuffer> buf,
    const AttachConfig& config,
    const std::optional<glm::quat>& orientation)
{
    Attachment attachment {
        .buf = std::move(buf),
        .config = config,
        .transform = std::make_shared<glm::mat4>(1.0F),
    };

    if (const auto anchor = read_anchor(attachment.buf, config.index, config.slot)) {
        attachment.anchor = *anchor;
    } else {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Init,
            "Attachment anchors at the buffer's local origin: no geometry could be read from it");
    }

    attachment.pivot = attachment.anchor;
    read_pivot(attachment);
    attachment.applied = attachment.pivot + frame(config, orientation) * config.offset;
    return attachment;
}

Attachment make_attachment(const AttachmentHolder& holder, const AttachConfig& config)
{
    Attachment attachment {
        .config = config,
        .transform = std::make_shared<glm::mat4>(1.0F),
        .holder = holder,
    };
    read_ground(attachment);
    attachment.applied = attachment.pivot + attachment.turn * config.offset;
    return attachment;
}

bool leads_to(const AttachmentHolder& holder, const Agent& entity)
{
    return chain_reaches(holder, entity);
}

bool leads_to(const AttachmentHolder& holder, const Emitter& entity)
{
    return chain_reaches(holder, entity);
}

void follow_attachment(
    Attachment& attachment,
    std::optional<glm::vec3>& position,
    const std::optional<glm::quat>& orientation)
{
    if (attachment.holder) {
        follow_holder(attachment, position);
        return;
    }

    const glm::quat rotation = frame(attachment.config, orientation);
    const glm::vec3 stood = placed_pivot(attachment);
    read_pivot(attachment);
    glm::vec3 placed = placed_pivot(attachment);

    if (position && *position != attachment.applied) {
        const glm::vec3 delta = *position - attachment.applied - (placed - stood);
        if (attachment.config.on_move == AttachConfig::OnMove::Carry) {
            *attachment.transform = glm::translate(glm::mat4(1.0F), delta) * *attachment.transform;
            placed += delta;
        } else {
            attachment.config.offset += glm::inverse(rotation) * delta;
        }
    }

    position = placed + rotation * attachment.config.offset;
    attachment.applied = *position;
}

void recenter_attachment(
    Attachment& attachment,
    std::optional<glm::vec3>& position,
    const std::optional<glm::quat>& orientation)
{
    if (attachment.holder) {
        attachment.tracked.reset();
        read_ground(attachment);
        const glm::vec3 kept = position.value_or(attachment.applied);
        attachment.config.offset = glm::inverse(attachment.turn) * (kept - attachment.pivot);
        attachment.applied = kept;
        position = kept;
        return;
    }

    const glm::quat rotation = frame(attachment.config, orientation);

    if (const auto anchor = read_anchor(attachment.buf, attachment.config.index, attachment.config.slot)) {
        attachment.anchor = *anchor;
    } else {
        MF_WARN(Journal::Component::Nexus, Journal::Context::Runtime,
            "recenter kept the previous anchor: no geometry could be read from the buffer");
    }

    read_pivot(attachment);
    const glm::vec3 placed = placed_pivot(attachment);

    if (position) {
        attachment.config.offset = glm::inverse(rotation) * (*position - placed);
    } else {
        position = placed + rotation * attachment.config.offset;
    }
    attachment.applied = *position;
}

void apply_attachment(Attachment& attachment, const InfluenceContext& ctx)
{
    if (attachment.holder) {
        return;
    }

    const glm::quat rotation = frame(attachment.config, ctx.orientation);

    *attachment.transform = Kinesis::pivot_transform(
        attachment.pivot,
        ctx.position - rotation * attachment.config.offset,
        rotation);

    place_attachment(attachment);
}

void place_attachment(Attachment& attachment)
{
    for (const auto& proc : render_processors(attachment.buf)) {
        place(attachment, proc);
    }
}

glm::mat4 read_inner_placement(const Attachment& attachment)
{
    const auto proc = attachment.buf->get_render_processor();
    const auto entry = std::ranges::find_if(attachment.followed,
        [&proc](const auto& followed) { return followed.first == proc; });
    if (!proc || entry == attachment.followed.end()) {
        return read_placement(attachment.buf);
    }

    const auto& stack = entry->second;
    const auto own = std::ranges::find(stack->layers, attachment.transform);

    const auto* source = &proc->get_geometry_transform_source();
    const auto* stacked = source->target<StackedSource>();
    while (stacked && stacked->stack != stack) {
        source = &stacked->stack->base;
        stacked = source->target<StackedSource>();
    }

    if (stacked || !*source) {
        glm::mat4 inner = stack->base ? stack->base() : glm::mat4(1.0F);
        for (auto layer = stack->layers.begin(); layer != own; ++layer) {
            inner = **layer * inner;
        }
        return inner;
    }

    glm::mat4 outer { 1.0F };
    for (auto layer = own; layer != stack->layers.end(); ++layer) {
        outer = **layer * outer;
    }
    return glm::inverse(outer) * (*source)();
}

void release_attachment(Attachment& attachment)
{
    for (auto& [proc, stack] : attachment.followed) {
        std::erase(stack->layers, attachment.transform);
        if (stack->layers.empty() && stack_of(proc) == stack) {
            proc->set_geometry_transform_source(std::move(stack->base));
        }
    }
    attachment.followed.clear();
    *attachment.transform = glm::mat4(1.0F);
}

} // namespace MayaFlux::Nexus
