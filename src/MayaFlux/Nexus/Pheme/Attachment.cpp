#include "Attachment.hpp"

#include "Survey.hpp"

#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kinesis/GeometryPrimitives.hpp"
#include "MayaFlux/Kinesis/Morphology.hpp"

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

    /** What reaches the attachment's own transform on the primary processor. */
    glm::mat4 inner_placement(const Attachment& attachment)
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

    void read_pivot(Attachment& attachment)
    {
        const glm::vec4 at = inner_placement(attachment)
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
    attachment.applied = attachment.pivot + frame(orientation) * config.offset;
    return attachment;
}

void follow_attachment(
    Attachment& attachment,
    std::optional<glm::vec3>& position,
    const std::optional<glm::quat>& orientation)
{
    const glm::quat rotation = frame(orientation);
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
    const glm::quat rotation = frame(orientation);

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
    const glm::quat rotation = frame(ctx.orientation);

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
