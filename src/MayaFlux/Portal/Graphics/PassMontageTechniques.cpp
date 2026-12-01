#include "PassMontage.hpp"

#include "MayaFlux/Kinesis/Radiometry/ToneCurve.hpp"

namespace MayaFlux::Portal::Graphics {

namespace {

    using Draw = PassMontage::Draw;
    using DrawStep = PassMontage::DrawStep;
    using Depth = PassMontage::Depth;
    using Constants = PassMontage::Constants;

    constexpr uint32_t k_phase_solid = 1;
    constexpr uint32_t k_phase_through = 2;

    /** @brief The images transparency gathers into, whose depth the depth splits read. */
    PassMontage::Image layers_image()
    {
        ImageTarget::Config config;
        config.format = ImageFormat::RGBA16F;
        config.extra_formats = { ImageFormat::R16F };
        config.depth = true;
        config.sample_depth = true;
        return { .name = "layers", .config = config, .clear = {} };
    }

    /** @brief Weighted sum into the first attachment, coverage into the second, writing no depth. */
    void gathering(RenderPipelineConfig& config, size_t attachments)
    {
        config.blend_attachments.assign(attachments, {});
        for (auto& blend : config.blend_attachments)
            blend.blend_enable = true;

        auto& first = config.blend_attachments[0];
        auto& second = config.blend_attachments[1];
        first.src_color_factor = first.src_alpha_factor = BlendFactor::ONE;
        first.dst_color_factor = first.dst_alpha_factor = BlendFactor::ONE;
        second.src_color_factor = second.src_alpha_factor = BlendFactor::ONE;
        second.dst_color_factor = BlendFactor::ONE_MINUS_SRC_COLOR;
        second.dst_alpha_factor = BlendFactor::ONE_MINUS_SRC_ALPHA;
        config.depth_stencil.depth_write_enable = false;
    }

    /** @brief Record the nearest depth of what is drawn, leaving colour as it is. */
    void depth_only(RenderPipelineConfig& config, size_t attachments)
    {
        config.blend_attachments.assign(attachments, {});
        for (auto& blend : config.blend_attachments) {
            blend.blend_enable = true;
            blend.src_color_factor = blend.src_alpha_factor = BlendFactor::ZERO;
            blend.dst_color_factor = blend.dst_alpha_factor = BlendFactor::ONE;
        }
        config.depth_stencil.depth_test_enable = true;
        config.depth_stencil.depth_write_enable = true;
        config.depth_stencil.depth_compare_op = CompareOp::LESS;
    }

    PassMontage::Technique transparency()
    {
        PassMontage::Technique technique { .name = "transparency", .priority = 30 };
        technique.images = { layers_image() };

        technique.alteration = PassMontage::Alteration {
            .shader = [](ShaderID source) {
                const auto solid = PassMontage::rewritten(source, { FragmentPass::Solid });
                return solid != INVALID_SHADER ? solid : source;
            },
            .constants = {},
            .follow_up = {}
        };

        DrawStep gather;
        gather.rank = 120;
        gather.select = [](const Draw& draw, bool) { return draw.enlisted(PassMontage::k_transparency); };
        gather.shader = [](ShaderID source) { return PassMontage::rewritten(source, { FragmentPass::Accumulate }); };
        gather.state = gathering;
        gather.output = "layers";
        gather.depth = Depth::Borrowed;
        technique.draws = { gather };

        auto over = BlendAttachmentConfig::alpha_blend();
        over.dst_alpha_factor = BlendFactor::ONE_MINUS_SRC_ALPHA;
        technique.resolves = { { .rank = 130,
            .vertex = "transparency.vert.spv",
            .fragment = "transparency.frag.spv",
            .reads = { { .image = "layers", .binding = 1 },
                { .image = "layers", .binding = 2, .attachment = 1 } },
            .blend = over,
            .output = {} } };
        return technique;
    }

    PassMontage::Technique transmission()
    {
        constexpr auto phase = PassMontage::k_phase_constant;
        constexpr auto linear = PassMontage::k_linear_constant;
        constexpr auto backdrop_binding = PassMontage::k_backdrop_binding;
        constexpr auto nearest_binding = PassMontage::k_nearest_binding;

        PassMontage::Technique technique { .name = "transmission", .priority = 10 };

        ImageTarget::Config config;
        config.format = ImageFormat::RGBA16F;
        config.depth = true;
        PassMontage::Image scene { .name = "scene",
            .config = config,
            .clear = [](const std::array<float, 4>& clear) {
                const glm::vec3 held = Kinesis::inverse_pbr_neutral({ clear[0], clear[1], clear[2] });
                return std::array<float, 4> { held.x, held.y, held.z, clear[3] };
            } };
        config.mip_levels = 0;
        config.sample_depth = true;
        technique.images = { layers_image(), std::move(scene), { .name = "backdrop", .config = config, .clear = {} } };

        const auto through = [](const Draw& draw, bool above) {
            return !above && draw.enlisted(PassMontage::k_transmission);
        };
        const auto other = [](const Draw& draw, bool above) {
            return !above && !draw.enlisted(PassMontage::k_transmission);
        };

        DrawStep nearest;
        nearest.rank = 20;
        nearest.select = through;
        nearest.altered = true;
        nearest.constants = { { phase, k_phase_through } };
        nearest.state = depth_only;
        nearest.output = "backdrop";
        nearest.fills_depth = true;
        nearest.depth = Depth::Always;

        DrawStep solids;
        solids.rank = 30;
        solids.select = through;
        solids.altered = true;
        solids.constants = { { phase, k_phase_solid }, { linear, 1U } };
        solids.followed = true;
        solids.output = "scene";

        DrawStep rest = solids;
        rest.select = other;
        rest.constants = { { linear, 1U } };

        DrawStep behind;
        behind.rank = 40;
        behind.select = [](const Draw& draw, bool above) {
            return !above && draw.enlisted(PassMontage::k_transparency);
        };
        behind.shader = [](ShaderID source) {
            return PassMontage::rewritten(source, { FragmentPass::Beyond, FragmentPass::Accumulate });
        };
        behind.constants = { { linear, 1U } };
        behind.state = gathering;
        behind.output = "layers";
        behind.depth = Depth::Borrowed;
        behind.borrowed = "scene";
        behind.reads = { { .image = "backdrop", .binding = nearest_binding, .depth = true } };

        DrawStep farther;
        farther.rank = 70;
        farther.select = through;
        farther.altered = true;
        farther.shader = [](ShaderID source) { return PassMontage::rewritten(source, { FragmentPass::Behind }); };
        farther.constants = { { phase, k_phase_through }, { linear, 1U } };
        farther.state = [](RenderPipelineConfig& made, size_t attachments) {
            made.blend_attachments.resize(attachments);
            made.depth_stencil.depth_test_enable = true;
            made.depth_stencil.depth_write_enable = true;
            made.depth_stencil.depth_compare_op = CompareOp::LESS;
        };
        farther.output = "scene";
        farther.depth = Depth::Always;
        farther.reads = { { .image = "backdrop", .binding = backdrop_binding },
            { .image = "backdrop", .binding = nearest_binding, .depth = true } };

        DrawStep solid_part;
        solid_part.rank = PassMontage::k_destination_rank;
        solid_part.select = through;
        solid_part.altered = true;
        solid_part.constants = { { phase, k_phase_solid } };
        solid_part.followed = true;
        solid_part.claim = true;

        DrawStep through_part = solid_part;
        through_part.rank = 110;
        through_part.constants = { { phase, k_phase_through } };
        through_part.reads = { { .image = "backdrop", .binding = backdrop_binding } };

        technique.draws = { nearest, solids, rest, behind, farther, solid_part, through_part };

        auto over = BlendAttachmentConfig::alpha_blend();
        over.dst_alpha_factor = BlendFactor::ONE_MINUS_SRC_ALPHA;
        technique.resolves = { { .rank = 50,
            .vertex = "transparency.vert.spv",
            .fragment = "transparency.frag.spv",
            .reads = { { .image = "layers", .binding = 1 },
                { .image = "layers", .binding = 2, .attachment = 1 } },
            .blend = over,
            .output = "scene" } };

        technique.copies = { { .rank = 60, .from = "scene", .to = "backdrop" },
            { .rank = 80, .from = "scene", .to = "backdrop" } };
        return technique;
    }

    PassMontage::Technique blended_split()
    {
        PassMontage::Technique technique { .name = "blended split", .priority = 20 };
        technique.images = { layers_image() };

        DrawStep nearest;
        nearest.rank = 10;
        nearest.select = [](const Draw& draw, bool) { return draw.enlisted(PassMontage::k_transparency); };
        nearest.shader = [](ShaderID source) { return PassMontage::rewritten(source, { FragmentPass::NearestDepth }); };
        nearest.state = depth_only;
        nearest.output = "layers";
        nearest.fills_depth = true;
        nearest.depth = Depth::Always;

        DrawStep behind;
        behind.rank = PassMontage::k_destination_rank;
        behind.select = [](const Draw& draw, bool above) {
            return !above && !draw.enlisted(PassMontage::k_transparency) && draw.blends();
        };
        behind.shader = [](ShaderID source) { return PassMontage::rewritten(source, { FragmentPass::Behind }); };
        behind.followed = true;
        behind.depth = Depth::Always;
        behind.reads = { { .image = "layers", .binding = PassMontage::k_nearest_binding, .depth = true } };
        behind.claim = true;

        DrawStep front = behind;
        front.rank = 140;
        front.shader = [](ShaderID source) { return PassMontage::rewritten(source, { FragmentPass::Front }); };

        technique.draws = { nearest, behind, front };
        return technique;
    }

    PassMontage::Technique depth_stamp()
    {
        PassMontage::Technique technique { .name = "depth stamp", .priority = 40 };
        technique.alteration = PassMontage::Alteration {
            .shader = {},
            .constants = {},
            .follow_up = [](const Draw& draw, RenderPipelineConfig& config, Constants& constants) {
                constexpr uint32_t k_alpha_cutoff_constant = 6;
                constexpr uint32_t k_depth_offset_constant = 7;
                constexpr float k_alpha_cutoff = 0.5F;
                constexpr float k_depth_offset = 2.0e-6F;

                if (!draw.depth || !config.depth_stencil.depth_test_enable)
                    return false;

                config.depth_stencil.depth_write_enable = true;
                config.depth_stencil.depth_compare_op = CompareOp::LESS_OR_EQUAL;
                for (auto& blend : config.blend_attachments) {
                    blend.blend_enable = true;
                    blend.src_color_factor = blend.src_alpha_factor = BlendFactor::ZERO;
                    blend.dst_color_factor = blend.dst_alpha_factor = BlendFactor::ONE;
                }
                constants[k_alpha_cutoff_constant] = std::bit_cast<uint32_t>(k_alpha_cutoff);
                constants[k_depth_offset_constant] = std::bit_cast<uint32_t>(k_depth_offset);
                return true;
            }
        };
        return technique;
    }

}

namespace {

    /** @brief Draw enlisted draws with no depth attached, reading the destination's. */
    PassMontage::Technique depth_bounded()
    {
        PassMontage::Technique technique { .name = "depth bounded", .priority = 40 };

        PassMontage::DrawStep through;
        through.rank = PassMontage::k_depth_bounded_rank;
        through.select = [](const PassMontage::Draw& draw, bool above) {
            return !above && draw.enlisted(PassMontage::k_depth_bounded);
        };
        through.claim = true;
        through.depth = PassMontage::Depth::Unattached;
        through.reads = { { .image = {}, .binding = PassMontage::k_scene_depth_binding, .depth = true } };
        technique.draws = { through };
        return technique;
    }

}

PassMontage::Registry PassMontage::built_in()
{
    Registry registry {
        { k_transparency, std::make_shared<const Technique>(transparency()) },
        { k_transmission, std::make_shared<const Technique>(transmission()) },
        { k_blended_split, std::make_shared<const Technique>(blended_split()) },
        { k_depth_stamp, std::make_shared<const Technique>(depth_stamp()) },
        { k_depth_bounded, std::make_shared<const Technique>(depth_bounded()) }
    };
    std::ranges::stable_sort(registry, {}, [](const auto& entry) { return entry.second->priority; });
    return registry;
}

} // namespace MayaFlux::Portal::Graphics
