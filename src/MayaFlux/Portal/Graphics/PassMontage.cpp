#include "PassMontage.hpp"

#include "ShaderFoundry.hpp"
#include "TextureLoom.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/ImageAccess.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKGraphicsPipeline.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"

namespace MayaFlux::Portal::Graphics {

PassMontage& PassMontage::instance()
{
    static PassMontage montage;
    return montage;
}

namespace {

    /** An image's colour or depth, by name. */
    using Aspect = std::pair<std::string, bool>;

    /** A step of a technique as one arrangement sees it. */
    struct Step {
        uint32_t rank {};
        TechniqueID technique {};
        size_t index {};
        const PassMontage::DrawStep* draw {};
        const PassMontage::ResolveStep* resolve {};
        const PassMontage::CopyStep* copy {};
        std::vector<size_t> selected;
        std::vector<std::pair<size_t, CommandBufferID>> commands;
        CommandBufferID resolved { INVALID_COMMAND_BUFFER };
        bool borrows {};
        bool ready {};
        bool active {};
    };

    /** Work on named images: one scope's worth of draws, a resolve or a copy. */
    struct Operation {
        uint32_t rank {};
        std::string output; ///< The image drawn into, or copied into.
        std::string from; ///< The image copied from.
        PassMontage::Depth depth { PassMontage::Depth::Draw };
        std::string borrowed;
        bool borrows {};
        std::vector<std::pair<size_t, std::pair<CommandBufferID, bool>>> commands; ///< By draw, with its depth flag.
        std::vector<Aspect> reads;
    };

    enum class NextUse : uint8_t {
        None,
        Attached,
        Read
    };

    void execute(CommandBufferID primary_id, const std::vector<CommandBufferID>& ids)
    {
        auto& foundry = get_shader_foundry();
        std::vector<vk::CommandBuffer> secondaries;
        for (const auto id : ids) {
            if (auto secondary = foundry.get_command_buffer(id))
                secondaries.push_back(secondary);
        }
        if (!secondaries.empty())
            foundry.get_command_buffer(primary_id).executeCommands(secondaries);
    }

    /** Declare the set 0 bindings a variant reads that its draw does not have. */
    void declare_reads(RenderPipelineConfig& config, const std::vector<PassMontage::Read>& reads)
    {
        if (reads.empty())
            return;
        if (config.descriptor_sets.empty() || config.descriptor_sets.front().empty()
            || config.descriptor_sets.front().front().set != 0) {
            config.descriptor_sets.emplace(config.descriptor_sets.begin());
        }
        auto& set_zero = config.descriptor_sets.front();
        for (const auto& read : reads) {
            if (std::ranges::any_of(set_zero, [&read](const auto& held) { return held.binding == read.binding; }))
                continue;
            set_zero.push_back({ .set = 0,
                .binding = read.binding,
                .type = vk::DescriptorType::eCombinedImageSampler,
                .buffer_info = {},
                .name = "montageRead" + std::to_string(read.binding),
                .count = 1 });
        }
    }

}

PassMontage::PassMontage()
    : m_techniques(built_in())
{
}

void PassMontage::shutdown()
{
    m_images.clear();
    m_far_depth.reset();
}

std::shared_ptr<Core::VKImage> PassMontage::far_depth()
{
    if (!m_far_depth) {
        constexpr float far_plane = 1.0F;
        m_far_depth = get_texture_manager().create_2d(1, 1, ImageFormat::R32F, &far_plane);
    }
    return m_far_depth;
}

TechniqueID PassMontage::add_technique(const std::function<Technique(TechniqueID)>& describe)
{
    const TechniqueID id = m_next_technique.fetch_add(1);
    const auto held = std::make_shared<const Technique>(describe(id));
    m_techniques.update([&](Registry& registry) {
        const auto at = std::ranges::find_if(registry,
            [&held](const auto& other) { return other.second->priority > held->priority; });
        registry.insert(at, { id, held });
    });
    return id;
}

ShaderID PassMontage::rewritten(ShaderID source, std::initializer_list<FragmentPass> passes)
{
    for (const auto pass : passes) {
        if (source == INVALID_SHADER)
            break;
        source = get_shader_foundry().load_fragment_pass(source, pass, k_nearest_binding);
    }
    return source;
}

void PassMontage::apply(
    const Registry& registry, const Draw& draw, RenderPipelineConfig& config, Constants& constants)
{
    for (const auto& [id, technique] : registry) {
        if (!technique->alteration || !draw.enlisted(id))
            continue;
        const auto& alteration = *technique->alteration;
        if (alteration.shader)
            config.fragment_shader = alteration.shader(config.fragment_shader);
        for (const auto& [constant, value] : alteration.constants)
            constants[constant] = value;
    }
}

void PassMontage::follow(const Registry& registry, const Draw& draw, const RenderPipelineConfig& config,
    const Constants& constants, std::vector<std::pair<RenderPipelineConfig, Constants>>& after)
{
    for (const auto& [id, technique] : registry) {
        if (!technique->alteration || !technique->alteration->follow_up || !draw.enlisted(id))
            continue;
        std::pair next { config, constants };
        if (technique->alteration->follow_up(draw, next.first, next.second))
            after.push_back(std::move(next));
    }
}

std::vector<std::pair<RenderPipelineConfig, PassMontage::Constants>> PassMontage::alter(
    const Draw& draw, RenderPipelineConfig& config, Constants& constants) const
{
    const auto registry = m_techniques.read();
    apply(*registry, draw, config, constants);

    std::vector<std::pair<RenderPipelineConfig, Constants>> after;
    follow(*registry, draw, config, constants, after);
    return after;
}

void PassMontage::release(const std::shared_ptr<Draw>& draw)
{
    if (!draw)
        return;
    for (const auto& [key, pipelines] : draw->m_variants) {
        for (const auto pipeline : pipelines) {
            if (draw->retire)
                draw->retire(pipeline);
        }
    }
    draw->m_variants.clear();
}

std::vector<RenderPipelineID> PassMontage::variant(const Registry& registry, Draw& draw,
    TechniqueID technique, size_t index, const DrawStep& step,
    const std::vector<vk::Format>& colors, vk::Format depth)
{
    const Draw::Key key { technique, index, depth, colors };
    if (const auto found = draw.m_variants.find(key); found != draw.m_variants.end())
        return found->second;

    auto config = *draw.config;
    auto constants = draw.constants;
    if (step.altered)
        apply(registry, draw, config, constants);
    if (step.shader)
        config.fragment_shader = step.shader(config.fragment_shader);
    for (const auto& [constant, value] : step.constants)
        constants[constant] = value;

    if (step.state)
        step.state(config, colors.size());
    else if (!step.output.empty())
        config.blend_attachments.resize(colors.size());

    if (depth == vk::Format::eUndefined) {
        config.depth_stencil.depth_test_enable = false;
        config.depth_stencil.depth_write_enable = false;
    }
    declare_reads(config, step.reads);

    std::vector<std::pair<RenderPipelineConfig, Constants>> described { { config, constants } };
    if (step.followed)
        follow(registry, draw, config, constants, described);

    std::vector<RenderPipelineID> pipelines;
    if (config.fragment_shader != INVALID_SHADER) {
        for (const auto& [made, with] : described) {
            const auto pipeline = get_render_flow().create_pipeline(made, colors, depth, 0U, with);
            if (pipeline == INVALID_RENDER_PIPELINE) {
                for (const auto held : pipelines)
                    get_render_flow().destroy_pipeline(held);
                pipelines.clear();
                break;
            }
            pipelines.push_back(pipeline);
        }
    }
    draw.m_variants.emplace(key, pipelines);
    return pipelines;
}

std::shared_ptr<ImageTarget> PassMontage::image(
    const Registry& registry, const Destination& destination, std::string_view name)
{
    auto held = std::ranges::find_if(m_images, [&destination](const auto& entry) {
        return entry.first.lock() == destination.identity;
    });
    if (held == m_images.end())
        held = m_images.emplace(m_images.end(), destination.identity, Held {});

    const Image* declared = nullptr;
    for (const auto& [id, technique] : registry) {
        const auto found = std::ranges::find(technique->images, name, &Image::name);
        if (found != technique->images.end()) {
            declared = &*found;
            break;
        }
    }
    if (!declared)
        return nullptr;

    auto target = held->second.find(name);
    if (target == held->second.end()) {
        auto config = declared->config;
        config.width = destination.width;
        config.height = destination.height;
        auto made = get_texture_manager().create_image_target(config);
        if (!made)
            return nullptr;
        target = held->second.emplace(std::string(name), std::move(made)).first;
    } else if (!target->second->resize(destination.width, destination.height)) {
        return nullptr;
    }

    if (declared->clear) {
        const auto clear = declared->clear(destination.clear);
        if (target->second->clear_color() != clear)
            target->second->set_clear_color(clear);
    }
    return target->second;
}

PassMontage::Arrangement PassMontage::arrange(const Destination& destination, std::span<const Placed> placed)
{
    constexpr auto none = INVALID_COMMAND_BUFFER;

    std::erase_if(m_images, [](const auto& entry) { return entry.first.expired(); });

    const auto guard = m_techniques.read();
    const Registry& registry = *guard;
    Arrangement arranged;

    std::vector<Step> steps;
    for (const auto& [id, technique] : registry) {
        for (size_t i = 0; i < technique->draws.size(); ++i)
            steps.push_back({ .rank = technique->draws[i].rank, .technique = id, .index = i, .draw = &technique->draws[i] });
        for (const auto& resolve : technique->resolves)
            steps.push_back({ .rank = resolve.rank, .technique = id, .resolve = &resolve });
        for (const auto& copy : technique->copies)
            steps.push_back({ .rank = copy.rank, .technique = id, .copy = &copy });
    }
    std::ranges::stable_sort(steps, {}, &Step::rank);

    const auto reads_of = [](const Step& step) -> const std::vector<Read>* {
        if (step.draw)
            return &step.draw->reads;
        return step.resolve ? &step.resolve->reads : nullptr;
    };

    /** Whether a read is of the destination's own depth, which is there before any step. */
    const auto own_depth = [](const Read& read) { return read.depth && read.image.empty(); };

    std::set<Aspect> filled;
    const auto readable = [&filled, own_depth](const std::vector<Read>& reads) {
        return std::ranges::all_of(reads, [&filled, own_depth](const Read& read) {
            return own_depth(read) || filled.contains({ read.image, read.depth });
        });
    };
    for (auto& step : steps) {
        if (step.draw) {
            for (size_t i = 0; i < placed.size(); ++i) {
                const auto& entry = placed[i];
                if (entry.draw && entry.record && step.draw->select
                    && step.draw->select(*entry.draw, entry.above)) {
                    step.selected.push_back(i);
                }
            }
            step.ready = !step.selected.empty() && readable(step.draw->reads);
            step.borrows = step.draw->depth == Depth::Borrowed
                && (!step.draw->borrowed.empty() || destination.depth_view)
                && std::ranges::any_of(step.selected, [&placed](size_t i) { return placed[i].depth; });
            if (step.ready && !step.draw->claim && !step.draw->output.empty())
                filled.insert({ step.draw->output, step.draw->fills_depth });
        } else if (step.resolve) {
            step.ready = readable(step.resolve->reads);
            if (step.ready && !step.resolve->output.empty())
                filled.insert({ step.resolve->output, false });
        } else {
            step.ready = filled.contains({ step.copy->from, false });
            if (step.ready)
                filled.insert({ step.copy->to, false });
        }
    }

    const auto record = [&](const Step& step, size_t index) -> CommandBufferID {
        const auto& described = *step.draw;
        const auto& entry = placed[index];

        std::vector<vk::Format> colors = destination.colors;
        vk::Format own = destination.depth;
        if (!described.output.empty()) {
            const auto target = image(registry, destination, described.output);
            if (!target)
                return none;
            colors = target->color_formats();
            own = target->depth_format();
        }

        vk::Format depth = entry.depth && described.depth != Depth::Unattached ? own : vk::Format::eUndefined;
        if (described.depth == Depth::Always) {
            depth = own;
        } else if (described.depth == Depth::Borrowed) {
            depth = vk::Format::eUndefined;
            if (step.borrows) {
                if (described.borrowed.empty()) {
                    depth = destination.depth;
                } else if (const auto lender = image(registry, destination, described.borrowed)) {
                    depth = lender->depth_format();
                }
            }
        }

        Reads reads;
        for (const auto& read : described.reads) {
            if (own_depth(read)) {
                if (destination.depth_image)
                    reads.emplace_back(read.binding, destination.depth_image);
                continue;
            }
            const auto target = image(registry, destination, read.image);
            if (!target)
                return none;
            reads.emplace_back(read.binding, read.depth ? target->depth_image() : target->image(read.attachment));
        }

        const auto pipelines = variant(registry, *entry.draw, step.technique, step.index, described, colors, depth);
        if (pipelines.empty())
            return none;

        const auto command = entry.record(pipelines, colors, depth, reads);
        if (command != none)
            arranged.recorded.push_back(command);
        return command;
    };

    std::vector<bool> claimed(placed.size(), false);
    for (size_t i = 0; i < placed.size(); ++i) {
        for (const auto& [id, technique] : registry) {
            std::vector<Step*> claiming;
            for (auto& step : steps) {
                if (step.technique == id && step.draw && step.draw->claim
                    && std::ranges::find(step.selected, i) != step.selected.end()) {
                    claiming.push_back(&step);
                }
            }
            if (claiming.empty() || !std::ranges::all_of(claiming, [](const Step* step) { return step->ready; }))
                continue;

            std::vector<CommandBufferID> commands;
            for (const Step* step : claiming) {
                const auto command = record(*step, i);
                if (command == none)
                    break;
                commands.push_back(command);
            }
            if (commands.size() != claiming.size())
                continue;

            for (size_t at = 0; at < claiming.size(); ++at)
                claiming[at]->commands.emplace_back(i, commands[at]);
            claimed[i] = true;
            break;
        }
    }

    std::set<Aspect> needed;
    for (auto& step : steps | std::views::reverse) {
        if (step.draw && step.draw->claim) {
            step.active = !step.commands.empty();
        } else if (step.draw) {
            if (step.ready
                && (step.draw->output.empty() || needed.contains({ step.draw->output, step.draw->fills_depth }))) {
                for (const size_t i : step.selected) {
                    if (const auto command = record(step, i); command != none)
                        step.commands.emplace_back(i, command);
                }
                step.active = !step.commands.empty();
            }
        } else if (step.resolve) {
            const auto& resolve = *step.resolve;
            if (!step.ready || (!resolve.output.empty() && !needed.contains({ resolve.output, false })))
                continue;

            std::vector<vk::Format> colors = destination.colors;
            if (!resolve.output.empty()) {
                const auto target = image(registry, destination, resolve.output);
                if (!target)
                    continue;
                colors = target->color_formats();
            }
            Reads reads;
            for (const auto& read : resolve.reads) {
                if (const auto target = image(registry, destination, read.image))
                    reads.emplace_back(read.binding, read.depth ? target->depth_image() : target->image(read.attachment));
            }
            if (reads.size() != resolve.reads.size())
                continue;

            step.resolved = get_render_flow().record_resolve(resolve.vertex, resolve.fragment, reads,
                resolve.blend, colors, destination.width, destination.height);
            step.active = step.resolved != none;
            if (step.active)
                arranged.recorded.push_back(step.resolved);
        } else if (step.ready && needed.contains({ step.copy->to, false })
            && image(registry, destination, step.copy->from) && image(registry, destination, step.copy->to)) {
            step.active = true;
            needed.erase({ step.copy->to, false });
            needed.insert({ step.copy->from, false });
        }

        if (const auto* reads = reads_of(step); reads && step.active) {
            for (const auto& read : *reads)
                needed.insert({ read.image, read.depth });
        }
    }

    std::set<Aspect> produced;
    for (auto& step : steps) {
        if (!step.active || (step.draw && step.draw->claim))
            continue;
        if (step.copy) {
            step.active = produced.contains({ step.copy->from, false });
            if (step.active)
                produced.insert({ step.copy->to, false });
            continue;
        }
        step.active = std::ranges::all_of(*reads_of(step), [&produced, own_depth](const Read& read) {
            return own_depth(read) || produced.contains({ read.image, read.depth });
        });
        const std::string& output = step.draw ? step.draw->output : step.resolve->output;
        if (step.active && !output.empty())
            produced.insert({ output, step.draw && step.draw->fills_depth });
    }

    std::vector<Operation> operations;
    std::vector<std::pair<std::pair<uint32_t, size_t>, std::pair<CommandBufferID, bool>>> shown;
    std::set<Aspect> read_by_destination;

    for (size_t i = 0; i < placed.size(); ++i) {
        if (!claimed[i]) {
            const uint32_t rank = placed[i].above ? k_above_rank : k_destination_rank;
            shown.push_back({ { rank, i }, { placed[i].command, placed[i].depth } });
        }
    }

    for (const auto& step : steps) {
        if (!step.active)
            continue;

        const std::string output = step.draw ? step.draw->output
            : step.resolve                   ? step.resolve->output
                                             : step.copy->to;
        std::vector<Aspect> reads;
        if (const auto* held = reads_of(step)) {
            for (const auto& read : *held)
                reads.emplace_back(read.image, read.depth);
        }

        if (output.empty()) {
            read_by_destination.insert(reads.begin(), reads.end());
            if (step.resolve) {
                shown.push_back({ { step.rank, 0 }, { step.resolved, false } });
                continue;
            }
            for (const auto& [i, command] : step.commands) {
                const bool depth = step.draw->depth == Depth::Always
                    || (step.draw->depth != Depth::Unattached && placed[i].depth);
                shown.push_back({ { step.rank, i }, { command, depth } });
            }
            continue;
        }

        Operation operation { .rank = step.rank, .output = output, .reads = std::move(reads) };
        if (step.copy) {
            operation.from = step.copy->from;
        } else if (step.resolve) {
            operation.commands.push_back({ 0, { step.resolved, false } });
        } else {
            operation.depth = step.draw->depth;
            operation.borrowed = step.draw->borrowed;
            operation.borrows = step.borrows;
            for (const auto& [i, command] : step.commands) {
                const bool depth = step.draw->depth == Depth::Always
                    || (step.draw->depth == Depth::Draw && placed[i].depth);
                operation.commands.push_back({ i, { command, depth } });
            }

            auto* last = operations.empty() ? nullptr : &operations.back();
            if (last && last->from.empty() && last->rank == operation.rank && last->output == operation.output
                && last->depth == operation.depth && last->borrowed == operation.borrowed) {
                last->commands.insert(last->commands.end(), operation.commands.begin(), operation.commands.end());
                last->reads.insert(last->reads.end(), operation.reads.begin(), operation.reads.end());
                last->borrows = last->borrows || operation.borrows;
                std::ranges::stable_sort(last->commands, {}, [](const auto& entry) { return entry.first; });
                continue;
            }
        }
        operations.push_back(std::move(operation));
    }

    /** How an image's depth is next used after an operation. */
    const auto next_use = [&operations, &read_by_destination](size_t after, const std::string& name) {
        for (size_t at = after + 1; at < operations.size(); ++at) {
            const auto& operation = operations[at];
            if (std::ranges::find(operation.reads, Aspect { name, true }) != operation.reads.end())
                return NextUse::Read;
            const bool borrows = operation.borrows && operation.borrowed == name;
            const bool attaches = operation.output == name
                && std::ranges::any_of(operation.commands, [](const auto& entry) { return entry.second.second; });
            if (borrows || attaches)
                return NextUse::Attached;
        }
        return read_by_destination.contains({ name, true }) ? NextUse::Read : NextUse::None;
    };

    std::set<std::string> colored;
    std::set<std::string> deepened;
    std::vector<std::shared_ptr<ImageTarget>> used;
    std::vector<std::function<void(CommandBufferID)>> ahead;
    /** The lowest rank at which a break needs the destination's depth already drawn. */
    std::optional<uint32_t> needs_depth_by;
    std::vector<std::pair<uint32_t, std::function<bool(CommandBufferID, bool)>>> among;

    /** An empty depth scope, which clears an image's depth or leaves it readable. */
    const auto depth_scope = [](const std::shared_ptr<ImageTarget>& target, bool clear, bool load, bool keep) {
        return [target, clear, load, keep](CommandBufferID primary_id) {
            get_render_flow().begin_rendering(primary_id, *target, true, 0, clear, load, true);
            get_render_flow().end_rendering(primary_id, *target, 0, keep);
        };
    };

    for (size_t at = 0; at < operations.size(); ++at) {
        const auto& operation = operations[at];
        const auto target = image(registry, destination, operation.output);
        if (!target)
            continue;
        used.push_back(target);

        std::vector<std::function<void(CommandBufferID)>> work;
        const bool borrowed = operation.from.empty() && operation.depth == Depth::Borrowed;

        std::vector<CommandBufferID> commands;
        for (const auto& [index, command] : operation.commands)
            commands.push_back(command.first);

        if (!operation.from.empty()) {
            const auto source = image(registry, destination, operation.from);
            if (!source)
                continue;
            used.push_back(source);
            work.emplace_back([source, target](CommandBufferID primary_id) {
                get_render_flow().record_mipped_copy(
                    primary_id, source->image()->get_image(), Core::ImageAccess::SHADER_READ, *target);
            });
        } else if (borrowed && operation.borrows && operation.borrowed.empty()
            && operation.rank >= k_destination_rank) {
            needs_depth_by = std::min(needs_depth_by.value_or(operation.rank), operation.rank);
            among.emplace_back(operation.rank,
                [target, commands, view = destination.depth_view](CommandBufferID primary_id, bool drawn) {
                    get_render_flow().record_borrowed_scope(primary_id, *target, view, drawn, commands);
                    return true;
                });
            colored.insert(operation.output);
            continue;
        } else if (borrowed) {
            std::shared_ptr<ImageTarget> lender;
            if (operation.borrows && !operation.borrowed.empty())
                lender = image(registry, destination, operation.borrowed);
            if (lender) {
                used.push_back(lender);
                if (!deepened.contains(operation.borrowed)) {
                    work.emplace_back(depth_scope(lender, !colored.contains(operation.borrowed), false, false));
                    colored.insert(operation.borrowed);
                    deepened.insert(operation.borrowed);
                }
            }
            work.emplace_back([target, lender, commands](CommandBufferID primary_id) {
                const auto view = lender ? lender->depth_image()->get_image_view() : vk::ImageView {};
                get_render_flow().record_borrowed_scope(primary_id, *target, view, true, commands);
            });
            if (lender && next_use(at, operation.borrowed) == NextUse::Read)
                work.emplace_back(depth_scope(lender, false, true, true));
        } else {
            for (size_t first = 0; first < operation.commands.size();) {
                const bool depth = operation.commands[first].second.second;
                size_t last = first;
                std::vector<CommandBufferID> run;
                while (last < operation.commands.size() && operation.commands[last].second.second == depth)
                    run.push_back(operation.commands[last++].second.first);

                NextUse later = NextUse::None;
                if (depth) {
                    const bool again = std::any_of(
                        operation.commands.begin() + static_cast<std::ptrdiff_t>(last), operation.commands.end(),
                        [](const auto& entry) { return entry.second.second; });
                    later = again ? NextUse::Attached : next_use(at, operation.output);
                }
                const bool clear = !colored.contains(operation.output);
                const bool load = depth && deepened.contains(operation.output);
                const bool store = depth && later != NextUse::None;
                const bool keep = depth
                    && (later == NextUse::Read || (later == NextUse::None && target->sample_depth()));

                work.emplace_back([target, run, depth, clear, load, store, keep](CommandBufferID primary_id) {
                    auto& flow = get_render_flow();
                    flow.begin_rendering(primary_id, *target, depth, 0, clear, load, store);
                    execute(primary_id, run);
                    flow.end_rendering(primary_id, *target, 0, keep);
                });

                colored.insert(operation.output);
                if (depth)
                    deepened.insert(operation.output);
                first = last;
            }
        }
        colored.insert(operation.output);

        if (operation.rank < k_destination_rank) {
            ahead.insert(ahead.end(), work.begin(), work.end());
        } else {
            among.emplace_back(operation.rank, [work](CommandBufferID primary_id, bool) {
                for (const auto& step : work)
                    step(primary_id);
                return false;
            });
        }
    }

    std::ranges::stable_sort(shown, {}, [](const auto& entry) { return entry.first; });

    /** The ranks whose draws read the destination's depth, which is readable around them. */
    std::set<uint32_t> reading;
    for (const auto& step : steps) {
        if (step.active && step.draw && step.draw->output.empty() && destination.depth_image
            && std::ranges::any_of(step.draw->reads, own_depth)) {
            reading.insert(step.rank);
        }
    }
    if (!reading.empty()) {
        const uint32_t first = *reading.begin();
        const uint32_t last = *reading.rbegin();
        needs_depth_by = std::min(needs_depth_by.value_or(first), first);

        const auto turn = [](const std::shared_ptr<Core::VKImage>& held, Core::ImageAccess from,
                              Core::ImageAccess to, vk::ImageLayout layout) {
            return [held, from, to, layout](CommandBufferID primary_id, bool) {
                Core::record_image_barrier(get_shader_foundry().get_command_buffer(primary_id), held->get_image(),
                    { held->get_aspect_flags(), 0, 1, 0, 1 }, from, to);
                held->set_current_layout(layout);
                return false;
            };
        };

        const bool drawn_after = std::ranges::any_of(shown,
            [last](const auto& entry) { return entry.first.first > last && entry.second.second; });
        const bool rests_readable
            = destination.depth_image->get_current_layout() == vk::ImageLayout::eShaderReadOnlyOptimal;

        among.emplace_back(first, turn(destination.depth_image, Core::ImageAccess::DEPTH_ATTACHMENT,
                                      Core::ImageAccess::SHADER_READ, vk::ImageLayout::eShaderReadOnlyOptimal));
        if (drawn_after || !rests_readable) {
            among.emplace_back(last + 1, turn(destination.depth_image, Core::ImageAccess::SHADER_READ,
                                             Core::ImageAccess::DEPTH_ATTACHMENT,
                                             vk::ImageLayout::eDepthStencilAttachmentOptimal));
        }
        std::ranges::stable_sort(among, {}, [](const auto& entry) { return entry.first; });
    }

    size_t pending = 0;
    for (const auto& [order, draw] : shown) {
        for (; pending < among.size() && among[pending].first <= order.first; ++pending)
            arranged.breaks.emplace_back(arranged.draws.size(), among[pending].second);
        arranged.draws.push_back(draw);
    }
    for (; pending < among.size(); ++pending)
        arranged.breaks.emplace_back(arranged.draws.size(), among[pending].second);

    if (needs_depth_by
        && std::ranges::none_of(shown, [by = *needs_depth_by](const auto& entry) {
               return entry.first.first < by && entry.second.second;
           })) {
        arranged.draws.emplace(arranged.draws.begin(), none, true);
        for (auto& entry : arranged.breaks)
            ++entry.first;
    }

    if (!ahead.empty()) {
        arranged.before = [used, ahead](CommandBufferID primary_id) {
            for (const auto& target : used) {
                for (size_t index = 0; index < target->attachment_count(); ++index)
                    get_shader_foundry().hold_image(primary_id, target->image(index));
                if (target->depth_image())
                    get_shader_foundry().hold_image(primary_id, target->depth_image());
            }
            for (const auto& step : ahead)
                step(primary_id);
        };
    }
    return arranged;
}

} // namespace MayaFlux::Portal::Graphics
