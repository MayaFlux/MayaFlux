#pragma once

#include "FragmentRewrite.hpp"
#include "ImageTarget.hpp"
#include "RenderFlow.hpp"

#include "MayaFlux/Transitive/Memory/SnapshotCell.hpp"

namespace MayaFlux::Core {
class VKImage;
}

namespace MayaFlux::Portal::Graphics {

/** @brief Names a technique a PassMontage holds. */
using TechniqueID = uint32_t;

/**
 * @class PassMontage
 * @brief Composes a destination's draws: how each is varied, which images the
 *        destination needs and in what order everything is recorded.
 *
 * A technique is a description: images sized to a destination, what changes in
 * the draws enlisted in it, and steps ordered by rank. Steps ranked below
 * k_destination_rank are recorded ahead of the destination's scopes, the others
 * among its draws. A step runs when it selects a draw and everything it reads has
 * been filled, and one that only fills an image runs only when something reads
 * that image. A technique whose images cannot be made leaves its draws whole.
 *
 * Whoever records draws describes each pipeline once as a Draw, takes the main
 * pipeline's alterations from alter(), and hands every destination's draws to
 * arrange(). Transparency, transmission, the blended split and depth stamp are
 * held from the start.
 *
 * arrange(), alter() and release() belong to the thread that records draws.
 * add_technique() is safe from any thread.
 */
class MAYAFLUX_API PassMontage {
public:
    using Constants = std::unordered_map<uint32_t, uint32_t>;

    /** @brief The images a draw reads, each with its set 0 binding. */
    using Reads = std::vector<std::pair<uint32_t, std::shared_ptr<Core::VKImage>>>;

    /** @brief The specialization constant naming which surfaces of a draw are kept. */
    static constexpr uint32_t k_phase_constant = 17;

    /** @brief The specialization constant saying a draw writes linear colour. */
    static constexpr uint32_t k_linear_constant = 18;

    /** @brief The set 0 binding of what is seen through a surface that passes light. */
    static constexpr uint32_t k_backdrop_binding = 30;

    /** @brief The set 0 binding of the depth a depth split reads. */
    static constexpr uint32_t k_nearest_binding = 31;

    /** @brief The set 0 binding where a depth bounded draw samples its destination's depth. */
    static constexpr uint32_t k_scene_depth_binding = 29;

    /**
     * @brief The rank of depth bounded draws: over the destination's own draws and what is
     *        seen through them, under what is above the translucent band.
     */
    static constexpr uint32_t k_depth_bounded_rank = 150;

    /** @brief The rank of a destination's own draws. */
    static constexpr uint32_t k_destination_rank = 100;

    /** @brief The rank of draws above the translucent band that nothing claims. */
    static constexpr uint32_t k_above_rank = 160;

    /** @brief Surfaces with transparent parts, gathered and laid over what is behind them. */
    static constexpr TechniqueID k_transparency = 1;

    /** @brief Surfaces that pass light, drawn over a linear image of what is behind them. */
    static constexpr TechniqueID k_transmission = 2;

    /** @brief Blended, depth tested draws divided around the nearest transparent surface. */
    static constexpr TechniqueID k_blended_split = 3;

    /** @brief A second draw recording depth behind what the first drew. */
    static constexpr TechniqueID k_depth_stamp = 4;

    /** @brief Draws that read their destination's depth, to stop where it is. */
    static constexpr TechniqueID k_depth_bounded = 5;

    /** @brief One pipeline's draw of a destination. */
    class Draw {
    public:
        std::shared_ptr<const RenderPipelineConfig> config; ///< What the main pipeline is built from, unaltered.
        Constants constants;
        std::vector<TechniqueID> techniques; ///< Those it is enlisted in.
        bool depth {}; ///< Whether it declares the destination's depth.
        std::function<void(RenderPipelineID)> retire; ///< Takes back a pipeline made for it.

        [[nodiscard]] bool enlisted(TechniqueID technique) const
        {
            return std::ranges::find(techniques, technique) != techniques.end();
        }

        /** @brief Whether it blends and tests depth. */
        [[nodiscard]] bool blends() const
        {
            return depth && config && config->depth_stencil.depth_test_enable
                && !config->blend_attachments.empty() && config->blend_attachments.front().blend_enable;
        }

    private:
        friend class PassMontage;
        using Key = std::tuple<TechniqueID, size_t, vk::Format, std::vector<vk::Format>>;
        std::map<Key, std::vector<RenderPipelineID>> m_variants;
    };

    /** @brief A target a technique needs at each destination's size. Names are shared by all techniques. */
    struct Image {
        std::string name;
        ImageTarget::Config config; ///< Width and height are the destination's.
        std::function<std::array<float, 4>(const std::array<float, 4>&)> clear; ///< From the destination's, or empty.
    };

    /** @brief What changes in an enlisted draw wherever its colour is drawn. */
    struct Alteration {
        std::function<ShaderID(ShaderID)> shader;
        Constants constants;
        /** @brief Edits a copy of the draw's pipeline into one drawn after it, or returns false for none. */
        std::function<bool(const Draw&, RenderPipelineConfig&, Constants&)> follow_up;
    };

    /**
     * @brief An image a step reads at a set 0 binding.
     *
     * An empty name with depth set is the destination's own depth, for a draw step into the
     * destination that attaches none. Where the destination has none, the draw keeps what it
     * binds there itself.
     */
    struct Read {
        std::string image;
        uint32_t binding {};
        bool depth {};
        size_t attachment {};
    };

    /** @brief Which depth a draw step attaches. */
    enum class Depth : uint8_t {
        Draw, ///< The output's, where the draw declares depth.
        Always, ///< The output's.
        Borrowed, ///< That of DrawStep::borrowed, where a selected draw declares depth. Colour starts cleared.
        Unattached ///< None.
    };

    /** @brief Draws recorded again in a varied form. */
    struct DrawStep {
        uint32_t rank {};
        std::function<bool(const Draw&, bool above)> select;
        bool altered {}; ///< Whether the draw's alterations apply.
        std::function<ShaderID(ShaderID)> shader; ///< From the fragment shader so far, or empty.
        Constants constants;
        std::function<void(RenderPipelineConfig&, size_t attachments)> state; ///< Edits blend and depth, or empty.
        bool followed {}; ///< Whether alteration follow ups are drawn after it.
        std::string output; ///< Empty for the destination.
        bool fills_depth {}; ///< Whether what it fills is the output's depth.
        Depth depth { Depth::Draw };
        std::string borrowed; ///< The image whose depth is borrowed, empty for the destination.
        std::vector<Read> reads;
        bool claim {}; ///< Whether it stands in for the whole draw.
    };

    /** @brief One triangle over an output, reading images. */
    struct ResolveStep {
        uint32_t rank {};
        std::string vertex;
        std::string fragment;
        std::vector<Read> reads;
        BlendAttachmentConfig blend; ///< Of the first attachment; others are left as they are.
        std::string output; ///< Empty for the destination.
    };

    /** @brief Copy one image's first colour into another and rebuild its mips. */
    struct CopyStep {
        uint32_t rank {};
        std::string from;
        std::string to;
    };

    struct Technique {
        std::string name;
        int priority {}; ///< The lowest claims a draw first.
        std::vector<Image> images;
        std::optional<Alteration> alteration;
        std::vector<DrawStep> draws;
        std::vector<ResolveStep> resolves;
        std::vector<CopyStep> copies;
    };

    /** @brief A draw as it arrives for one arrangement. */
    struct Placed {
        std::shared_ptr<Draw> draw; ///< Null for a command that is drawn as it is.
        CommandBufferID command { INVALID_COMMAND_BUFFER };
        bool depth {};
        bool above {}; ///< Above the translucent band.
        /** @brief Record the draw through other pipelines, into a new secondary. */
        std::function<CommandBufferID(std::span<const RenderPipelineID>, std::span<const vk::Format>,
            vk::Format depth, const Reads&)>
            record;
    };

    struct Destination {
        std::shared_ptr<void> identity; ///< Images are held while it lives.
        uint32_t width {};
        uint32_t height {};
        std::vector<vk::Format> colors;
        vk::Format depth {};
        vk::ImageView depth_view;
        std::shared_ptr<Core::VKImage> depth_image; ///< The image depth_view is of, or null.
        std::array<float, 4> clear {};
    };

    /** @brief What to record for a destination, as RenderFlow::draw_image_target_split() takes it. */
    struct Arrangement {
        std::vector<std::pair<CommandBufferID, bool>> draws;
        std::function<void(CommandBufferID)> before;
        std::vector<RenderFlow::Break> breaks;
        std::vector<CommandBufferID> recorded; ///< Made here, for the caller to retire.
    };

    static PassMontage& instance()
    {
        static PassMontage montage;
        return montage;
    }

    PassMontage(const PassMontage&) = delete;
    PassMontage& operator=(const PassMontage&) = delete;
    PassMontage(PassMontage&&) = delete;
    PassMontage& operator=(PassMontage&&) = delete;

    bool initialize() { return true; }

    /** @brief Release the images held for destinations. Techniques stay. */
    void shutdown();

    /**
     * @brief Hold a technique.
     * @param describe Gives the description, told the ID it will have so that its
     *                 steps can select the draws enlisted in it.
     * @return The ID, which draws enlist in.
     */
    TechniqueID add_technique(const std::function<Technique(TechniqueID)>& describe);

    /** @brief A fragment shader with passes applied in turn, or INVALID_SHADER when it cannot take one. */
    [[nodiscard]] static ShaderID rewritten(ShaderID source, std::initializer_list<FragmentPass> passes);

    /**
     * @brief Apply a draw's alterations to its main pipeline.
     * @return The pipelines to draw after it, each with its constants.
     */
    [[nodiscard]] std::vector<std::pair<RenderPipelineConfig, Constants>> alter(
        const Draw& draw, RenderPipelineConfig& config, Constants& constants) const;

    /**
     * @brief A one texel depth at the far plane, which a depth bounded draw binds for a
     *        destination without depth. Null when it cannot be made.
     */
    [[nodiscard]] std::shared_ptr<Core::VKImage> far_depth();

    /** @brief Arrange a destination's draws, given in draw order. */
    [[nodiscard]] Arrangement arrange(const Destination& destination, std::span<const Placed> placed);

    /** @brief Hand every pipeline made for a draw to its retire function. */
    void release(const std::shared_ptr<Draw>& draw);

private:
    PassMontage();
    ~PassMontage() = default;

    using Registry = std::vector<std::pair<TechniqueID, std::shared_ptr<const Technique>>>;
    using Held = std::map<std::string, std::shared_ptr<ImageTarget>, std::less<>>;

    [[nodiscard]] static Registry built_in();
    static void apply(const Registry& registry, const Draw& draw, RenderPipelineConfig& config, Constants& constants);
    static void follow(const Registry& registry, const Draw& draw, const RenderPipelineConfig& config,
        const Constants& constants, std::vector<std::pair<RenderPipelineConfig, Constants>>& after);

    [[nodiscard]] std::vector<RenderPipelineID> variant(const Registry& registry, Draw& draw,
        TechniqueID technique, size_t index, const DrawStep& step,
        const std::vector<vk::Format>& colors, vk::Format depth);

    [[nodiscard]] std::shared_ptr<ImageTarget> image(
        const Registry& registry, const Destination& destination, std::string_view name);

    Memory::SnapshotCell<Registry> m_techniques;
    std::atomic<TechniqueID> m_next_technique { k_depth_bounded + 1 };
    std::shared_ptr<Core::VKImage> m_far_depth;
    std::vector<std::pair<std::weak_ptr<void>, Held>> m_images;
};

/** @brief Get the global pass montage instance. */
inline MAYAFLUX_API PassMontage& get_pass_montage()
{
    return PassMontage::instance();
}

} // namespace MayaFlux::Portal::Graphics
