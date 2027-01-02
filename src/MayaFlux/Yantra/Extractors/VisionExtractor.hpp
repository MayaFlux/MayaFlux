#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Kinesis/Vision/Features.hpp"
#include "MayaFlux/Kinesis/Vision/VisionInsight.hpp"
#include "MayaFlux/Yantra/Executors/TextureExecutionContext.hpp"
#include "MayaFlux/Yantra/Executors/VisionGpuDispatch.hpp"
#include "Extractor.hpp"

/**
 * @file VisionExtractor.hpp
 * @brief GPU getter for what VisionAnalyzer found. Every method takes a
 *        Kinesis::Vision::VisionAnalysis and derives its geometry from
 *        whichever field is populated; an analysis with nothing in it
 *        extracts nothing. All pixel work runs on the GPU, the host only
 *        packs the analysis into buffers and dispatches.
 *
 * Extractor<shared_ptr<MeshAssemblyContainer>, shared_ptr<SignalSourceContainer>>.
 * extract_implementation reads the assembly VisionAnalyzer answers, with the
 * VisionAnalysis in its facets and the frame in its signal container, and runs
 * the method selected by VisionExtractMode, so a VisionAnalyzer ->
 * VisionExtractor chain needs no adapter. mask() alone stays outside that
 * path: it needs the VisionGpuExecutor that owns the label buffer.
 */

namespace MayaFlux::Kakshya {
class MeshAssemblyContainer;
class SignalSourceContainer;
class TextureContainer;
}

namespace MayaFlux::Yantra {

/**
 * @enum VisionExtractMode
 * @brief Which method the operation path dispatches to.
 */
enum class VisionExtractMode : uint8_t {
    Crop,
    Sample,
    Patches,
    Crops,
    SampleRegions,
    SamplePoints,
    Silhouettes,
    Equalize,
    Expose,
    Edges,
    MotionMask,
    Annotate,
    SelectElement,
};

/**
 * @enum ElementCriterion
 * @brief Per-element measure select_element() ranks find_elements by, taken
 *        from what the analyzer already computed: contour area, shape
 *        compactness, aspect ratio, nearest-neighbour distance (isolation),
 *        distance from a point, or the class a learned model gave it.
 */
enum class ElementCriterion : uint8_t {
    Area,
    Compactness,
    AspectRatio,
    Isolation,
    Proximity,
    Label,
};

/**
 * @brief How the extractor chooses among several found elements: rank by
 *        criterion, highest first when largest, lowest first otherwise.
 *        Proximity ignores largest and picks the element whose centre is
 *        closest to point. Label picks, among the elements whose class is
 *        label, the one of the largest contour area, or the smallest when largest
 *        is off; it finds none when the analysis carries no classes
 *        (the "class_id" box values) or no element has that class.
 */
struct ElementFocus {
    ElementCriterion criterion { ElementCriterion::Area };
    bool largest { true };
    glm::vec2 point { 0.5F, 0.5F };
    uint32_t label { 0 };
};

/**
 * @struct VisionExtraction
 * @brief What one VisionExtractor run produced, stored on the output's facets.
 *
 * mode names the mode the run executed. Only the members that mode produces
 * are filled; the rest stay empty. A present but empty samples or points
 * means the run found nothing to sample.
 */
struct VisionExtraction {
    VisionExtractMode mode {};
    std::shared_ptr<Core::VKImage> image;
    std::optional<Kinesis::Vision::FieldSample> sample;
    std::optional<std::vector<Kinesis::Vision::FieldSample>> samples;
    std::optional<std::vector<glm::vec4>> points;
    std::optional<size_t> element;
};

MF_DESCRIBE(VisionExtraction)

/**
 * @struct VisionExtractorConfig
 * @brief Settings of VisionExtractor, stored whole in the operation's facets.
 *
 * method selects what the operation extracts and is what a grammar selects by.
 * The rest are the thresholds and sizes the operation path uses; the direct
 * methods take only the data and the dimensions of what they read or write.
 */
struct VisionExtractorConfig : ExtractorConfig {
    /** Which method the operation path dispatches to. */
    Reflect::EnumByte<VisionExtractMode> method { VisionExtractMode::Crop };
    /** Element the single-element methods use when no focus is set: index into contours, else boxes. */
    size_t element_index { 0 };
    /** Rank elements by shape instead of using a fixed index; empty keeps the index. */
    std::optional<ElementFocus> focus;
    /**
     * Joints of a pose the methods act on, as indices into a person's points, the first 17 being those of
     * Kinesis::Vision::joint_names; an index the poses do not have is ignored.
     * With any set and a pose in the analysis, they come ahead of elements, tracks and keypoints: patches() and
     * sample_points() take them from every pose, pose after pose in the order given here, hidden ones in their
     * place; crop() and sample() take the box around those of the first pose, and nothing when it has no area.
     */
    std::vector<uint32_t> joints;
    /** Size crop() draws at; 0 on either side takes the region's own size there. */
    uint32_t output_width { 0 };
    uint32_t output_height { 0 };
    /** Size of each patch of patches(). It has none until this is set. */
    uint32_t patch_width { 0 };
    uint32_t patch_height { 0 };
    /** Size of each tile of crops() and silhouettes(). They have none until this is set. */
    uint32_t tile_width { 0 };
    uint32_t tile_height { 0 };
    /** Window radius sample_points() averages over. */
    uint32_t sample_radius { 1 };
    /** Edge value edges() keeps a pixel at. */
    float edge_threshold { 0.5F };
    /** motion_mask() limits: minimum flow speed in pixels of the flow image. */
    float min_speed { 0.5F };
    /** motion_mask() limit: minimum solver confidence. */
    float min_confidence { 0.1F };
    /** motion_mask() limit: minimum motion_activity below which nothing is dispatched. */
    float min_activity { 0.0F };
    /** Mean brightness expose() scales the frame to. */
    float exposure_target { 0.5F };
};

MF_DESCRIBE(VisionExtractorConfig)

/**
 * @class VisionExtractor
 * @brief Extraction from each VisionAnalysis field.
 *
 * The geometry is read from VisionAnalysis::assembly.
 *
 * people: annotate() draws the bones between visible joints; joints picks the
 * points and regions the other methods take, and with none picked crop() and
 * sample() fall back to the first pose's box.
 *
 * components: crop() one element, crops() all, mask() by label buffer,
 * silhouettes() by contour polygon (no executor), sample_regions(), and
 * select_element() to rank by shape. tracks and keypoints: patches() and
 * sample_points(). measure_appearance: equalize() and expose(). detect_edges:
 * edges(). estimate_motion: motion_mask(). Any field: annotate() draws
 * everything found onto the frame.
 *
 * Which component the single-element methods use comes from
 * the config focus when set (GPU-ranked by shape), otherwise from
 * element_index into contours (sorted by area when max_contours was
 * set) or, with no contours, into boxes.
 *
 * Thresholds and sizes used by the operation path are in VisionExtractorConfig;
 * the direct methods take only the data and the dimensions of what they read or write.
 *
 * In a chain, a mode that makes an image answers it as the data: a
 * TextureContainer holding it on the GPU, so the next operation reads that image
 * and not the frame it was made from. The analysis in the facets still describes
 * the frame it was taken on, without a layer. When there is nothing to make an
 * image from, the data is empty. A mode that reads numbers back answers the
 * frame. Either way VisionExtraction in the facets says what was made. To
 * extract again from the same assembly, take(&VisionAnalysis::assembly) first.
 *
 * Image-producing methods share one output slot, so a returned image stays
 * valid only until the next call that produces an image of the same size.
 * Hold on to a result by using it (display, copy) before extracting again.
 *
 * A crop of the region's own size is kept apart: one such image is alive at a
 * time, plus the one it was cropped from. A region that changes size replaces
 * the image, which costs an allocation, so set a size for a region that moves.
 * TextureLoom::retain_image keeps one past the next crop.
 */
class VisionExtractor
    : public Extractor<std::shared_ptr<Kakshya::MeshAssemblyContainer>, std::shared_ptr<Kakshya::SignalSourceContainer>> {
public:
    using supports = Supports<VisionExtractorConfig>;

    /** @brief Runs on the GPU through Vulkan compute. */
    static constexpr Target target = targets::vulkan;

    MAYAFLUX_API explicit VisionExtractor(VisionExtractorConfig config = {});

    MAYAFLUX_API ~VisionExtractor() override;

    VisionExtractor(const VisionExtractor&) = delete;
    VisionExtractor& operator=(const VisionExtractor&) = delete;

    /** @brief The stored settings, or defaults when none were set. */
    [[nodiscard]] ConfigRefs configs() const override
    {
        return stored_configs(supports {});
    }

    [[nodiscard]] ExtractionType get_extraction_type() const override
    {
        return ExtractionType::FEATURE_GUIDED;
    }

    /**
     * @brief Crop of source at the focused element, or track/keypoint bounds.
     *
     * A zero out_w or out_h takes the region's own size on that side, in source
     * pixels and never more than the source. Null with nothing to crop, or when
     * a side taken from the region has no extent.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> crop(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t out_w, uint32_t out_h);

    /**
     * @brief Every component box resampled to tile_w x tile_h, side by
     *        side in one atlas (tile_w * count, tile_h), in box order.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> crops(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t tile_w, uint32_t tile_h);

    /**
     * @brief Pixel-precise silhouette of the focused element from the
     *        executor's label buffer. The executor must be the one that ran
     *        the analysis, with export_label_buffer set.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> mask(
        VisionGpuExecutor& executor,
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t w, uint32_t h);

    /**
     * @brief Silhouette of every element cut from its contour polygons: the
     *        outer contour and its holes, even-odd filled. Needs no executor
     *        and no label buffer, so it works on any analysis kept from
     *        earlier. Same atlas layout as crops(). Contours truncated by
     *        max_points_per_contour fill wrongly.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> silhouettes(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t tile_w, uint32_t tile_h);

    /** @brief silhouettes() for the focused element only. */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> silhouette(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t tile_w, uint32_t tile_h);

    /** @brief Mean, min and max over the focused element or track/keypoint bounds. */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::FieldSample sample(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t source_w, uint32_t source_h);

    /** @brief sample() for every component box in one dispatch, in box order. */
    [[nodiscard]] MAYAFLUX_API std::vector<Kinesis::Vision::FieldSample> sample_regions(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t source_w, uint32_t source_h);

    /**
     * @brief Mean over a (2 * radius + 1) squared window at every keypoint,
     *        else every track, in one dispatch, in point order. With flow as
     *        the source this is the motion under each point, with the frame
     *        the colour under it.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<glm::vec4> sample_points(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t radius,
        uint32_t source_w, uint32_t source_h);

    /** @brief One fixed-size crop per keypoint, else per track, side by side in one atlas. */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> patches(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t patch_w, uint32_t patch_h,
        uint32_t source_w, uint32_t source_h);

    /**
     * @brief Index into the component boxes of the element ranked first by
     *        focus, chosen on the GPU from the analyzer's own area, shape and
     *        nearest-neighbour results. Empty without component boxes.
     */
    [[nodiscard]] MAYAFLUX_API std::optional<size_t> select_element(
        const Kinesis::Vision::VisionAnalysis& analysis,
        const ElementFocus& focus);

    /**
     * @brief Histogram equalisation of source from the histogram
     *        measure_appearance measured. Null without measure_appearance.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> equalize(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t source_w, uint32_t source_h);

    /**
     * @brief source scaled so its measured mean brightness reaches
     *        target. Null without measure_appearance.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> expose(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        float target,
        uint32_t source_w, uint32_t source_h);

    /** @brief source kept where analysis.detect_edges reaches the edge threshold, transparent elsewhere. */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> edges(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t source_w, uint32_t source_h);

    /**
     * @brief source kept where analysis.estimate_motion moves faster than
     *        the motion limits with enough confidence. Null when no flow was
     *        computed or motion_activity is below the activity limit.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> motion_mask(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t source_w, uint32_t source_h);

    /**
     * @brief source with everything the analysis found drawn on it: element
     *        boxes (yellow) and contours (cyan), track arrows from previous
     *        to current position (green tracked, red lost) with their bounds
     *        and centroid (white), keypoints (magenta) with their bounds.
     */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> annotate(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::VisionAnalysis& analysis,
        uint32_t source_w, uint32_t source_h);

private:
    MAYAFLUX_API output_type extract_implementation(const input_type& input) override;

    [[nodiscard]] const VisionExtractorConfig& settings() const { return config<VisionExtractorConfig>(); }

    /** @brief Box index of the element the single-element methods act on. */
    [[nodiscard]] MAYAFLUX_API std::optional<size_t> focus_box_index(const Kinesis::Vision::VisionAnalysis& analysis);

    [[nodiscard]] MAYAFLUX_API std::optional<Kinesis::AABB2D> region_for_analysis(
        const Kinesis::Vision::VisionAnalysis& analysis);

    [[nodiscard]] MAYAFLUX_API std::optional<uint32_t> label_for_analysis(
        const Kinesis::Vision::VisionAnalysis& analysis);

    [[nodiscard]] MAYAFLUX_API std::vector<glm::vec2> points_for_analysis(
        const Kinesis::Vision::VisionAnalysis& analysis) const;

    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> fill_elements(
        const std::shared_ptr<Core::VKImage>& source,
        std::span<const Kinesis::AABB2D> boxes,
        std::span<const Kinesis::Vision::Contour> contours,
        const std::vector<size_t>& indices,
        uint32_t tile_w, uint32_t tile_h);

    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> tone(
        const std::shared_ptr<Core::VKImage>& source,
        const Kinesis::Vision::MeasureAppearanceAnalysis& appearance,
        uint32_t mode, float gain,
        uint32_t source_w, uint32_t source_h);


    /** @brief The image the last image-producing chain step answered, as a container. */
    std::shared_ptr<Kakshya::TextureContainer> m_held;
    bool m_said_unsized { false };

    /** @brief Images of crops at the region's own size: two, so one can be cropped into the other. */
    std::array<Portal::Graphics::ImageCacheEntry, 2> m_region_images;

    /**
     * @brief The two contexts every method shares, one shader swapped in per
     *        call. All extractor shaders use one binding layout: 0 output
     *        image, 1 source image, 2 second image, 3 to 5 input buffers, 6
     *        output buffer. m_image_ctx serves the image-producing methods,
     *        m_reduce_ctx the ones that read back numbers.
     */
    [[nodiscard]] MAYAFLUX_API TextureExecutionContext& image_context();
    [[nodiscard]] MAYAFLUX_API TextureExecutionContext& reduce_context();

    /**
     * @brief The command buffer both contexts record into, created with the
     *        first context. Image methods submit it without waiting; methods
     *        that read numbers back submit and wait at the read.
     */
    [[nodiscard]] MAYAFLUX_API GpuDispatchRecorder& recording();

    std::shared_ptr<GpuDispatchRecorder> m_recording;
    std::shared_ptr<TextureExecutionContext> m_image_ctx;
    std::shared_ptr<TextureExecutionContext> m_reduce_ctx;
};

} // namespace MayaFlux::Yantra
#include "VisionExtractor.describe.hpp"
