#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "Analyzer.hpp"
#include "MayaFlux/Kinesis/Vision/VisionAssembly.hpp"
#include "MayaFlux/Kinesis/Vision/VisionInsight.hpp"
#include "MayaFlux/Kinesis/Vision/VisionQuery.hpp"
#include "MayaFlux/Yantra/Executors/ShaderExecutionContext.hpp"
#include "MayaFlux/Yantra/Executors/TextureExecutionContext.hpp"
#include "MayaFlux/Yantra/Inference/Models/DinoV2Model.hpp"
#include "MayaFlux/Yantra/Inference/Models/TrackOnModel.hpp"
#include "MayaFlux/Yantra/Executors/VisionGpuDispatch.hpp"

/**
 * @file VisionAnalyzer.hpp
 * @brief Analyzer<shared_ptr<SignalSourceContainer>, shared_ptr<MeshAssemblyContainer>>
 *        whose query and context are its config, not call arguments, and
 *        whose analyze_vision(source) takes only the data, the same shape as
 *        analyze_energy(data)/analyze_statistics(data).
 *
 * width/height are never passed in: VKImage and every container Vision
 * accepts (TextureContainer, VideoStreamContainer, WindowContainer) already
 * report their own get_width()/get_height().
 */

namespace MayaFlux::Kakshya {
class MeshAssemblyContainer;
class SignalSourceContainer;
class TextureContainer;
struct SpatialAttribute;
}

namespace MayaFlux::Yantra {

/**
 * @struct VisionAnalyzerConfig
 * @brief Settings of VisionAnalyzer, stored whole in the operation's facets.
 *
 * method is the set of VisionIntents to satisfy and is what a grammar selects
 * by. It overrides query.intents; the rest of query holds each intent's
 * parameters. Classify, Embed, EstimateDepth, DetectAnomaly and class masks run the learned
 * model lane, and TrackObjects with appearance parameters the learned tracker,
 * which read the weights below the first time one is asked for. Both run their
 * network on the compute queue where the device has one apart from graphics, so
 * drawing and rendering do not wait behind it; the tracker has a backbone of its
 * own. The frame is resampled on the graphics queue and handed to the compute
 * queue on the device, and the results are handed back the same way.
 */
struct VisionAnalyzerConfig : AnalyzerConfig {
    /** Intents to satisfy. */
    Kinesis::Vision::VisionIntent method { Kinesis::Vision::VisionIntent::NONE };
    /** Per-intent parameters. Its own intents field is ignored in favour of method. */
    Kinesis::Vision::VisionQuery query;
    /** Filtering applied to the subject tracks and keypoints. */
    Kinesis::Vision::VisionAnalysisContext context;
    /** Layer of a texture container the operation path analyzes. */
    size_t frame_index { 0 };
    /** Backbone weights of the learned model lane, read when it is first asked for anything. */
    std::string weights_path { "data/tensors/dinov2_vits14/dinov2_vits14.safetensors" };
    /** Head that names the frame, read with the backbone when Classify is asked for. */
    std::string classifier_path { "data/tensors/dinov2_vits14/dinov2_vits14_linear_head.pth" };
    /**
     * Head that labels each patch with an ADE20K class, read when a class mask names that vocabulary. The
     * multi-scale head scores better than the linear one, dinov2_vits14_ade20k_linear_head.pth.
     */
    std::string ade20k_head_path { "data/tensors/dinov2_vits14/dinov2_vits14_ade20k_ms_head.pth" };
    /**
     * Head that labels each patch with a VOC2012 class, read when a class mask names that vocabulary. The
     * multi-scale head scores better than the linear one, dinov2_vits14_voc2012_linear_head.pth.
     */
    std::string voc2012_head_path { "data/tensors/dinov2_vits14/dinov2_vits14_voc2012_ms_head.pth" };
    /**
     * Head that estimates depth, read when EstimateDepth is first asked for. The default was trained on indoor
     * scenes; dinov2_vits14_kitti_linear_head.pth was trained on driving, with max_depth 80.
     */
    std::string depth_head_path { "data/tensors/dinov2_vits14/dinov2_vits14_nyu_linear_head.pth" };
    /** Depth the first bin of the depth head stands for, in metres, read with the head. */
    float min_depth { 0.001F };
    /** Depth the last bin of the depth head stands for, in metres, read with the head. */
    float max_depth { 10.0F };
    /** Weights of the appearance tracker, read when TrackObjects carries appearance parameters. */
    std::string tracker_path { "data/tensors/trackon2_dinov2/trackon2_dinov2_checkpoint.pt" };
    /**
     * Pixels along the longer side of the frame as the learned model sees it, snapped to whole patches. The
     * appearance tracker has a size of its own and does not read this.
     */
    uint32_t model_side { 518 };

    /** @brief query with its intents taken from method. */
    [[nodiscard]] Kinesis::Vision::VisionQuery effective_query() const
    {
        auto resolved = query;
        resolved.intents = method;
        return resolved;
    }
};

MF_DESCRIBE(VisionAnalyzerConfig)

/**
 * @class VisionAnalyzer
 * @brief Resolves its configured VisionQuery, runs every resolved
 *        VisionSequence against a persistent VisionGpuExecutor, then runs
 *        the GPU reductions (track_reduce.comp) over the (context-filtered)
 *        subject tracks/keypoints for centroid/velocity/bounds.
 *
 * As an operation it answers VisionAnalysis::assembly as the data, with the
 * frame's container still on the Datum and the VisionAnalysis in its facets.
 *
 * Owns its VisionGpuExecutor for the same reason VisionProcessor does:
 * cross-frame state (retained optical flow atlases and detections) lives
 * on the executor's contexts and must survive between calls.
 */
class VisionAnalyzer
    : public Analyzer<std::shared_ptr<Kakshya::SignalSourceContainer>, std::shared_ptr<Kakshya::MeshAssemblyContainer>> {
public:
    using supports = Supports<VisionAnalyzerConfig>;

    /** @brief Runs on the GPU through Vulkan compute. */
    static constexpr Target target = targets::vulkan;

    /** @brief Tracks and flow atlases persist between calls, so a grammar keeps this candidate. */
    static constexpr bool stateful = true;

    /**
     * @brief Construct from the settings, as EnergyAnalyzer does.
     * @param config Intents, their parameters and the filtering context.
     */
    MAYAFLUX_API explicit VisionAnalyzer(VisionAnalyzerConfig config = {});

    MAYAFLUX_API ~VisionAnalyzer() override;

    VisionAnalyzer(const VisionAnalyzer&) = delete;
    VisionAnalyzer& operator=(const VisionAnalyzer&) = delete;

    /** @brief The stored settings, or defaults when none were set. */
    [[nodiscard]] ConfigRefs configs() const override
    {
        return stored_configs(supports {});
    }

    [[nodiscard]] AnalysisType get_analysis_type() const override
    {
        return AnalysisType::SPATIAL;
    }

    /**
     * @brief Real entry point: resolve the configured query against
     *        source, run it, run the GPU analysis. Same shape as
     *        analyze_energy(data)/analyze_statistics(data): only the data
     *        is a call argument. To change what a later call does, call
     *        set_query()/set_context() first, the same way a caller
     *        changes EnergyAnalyzer's behaviour with set_method() before
     *        the next analyze_energy(), not by passing it alongside data.
     *
     * @param source Image-bearing container (VideoStreamContainer,
     *               WindowContainer, or TextureContainer; the same set
     *               VisionProcessor accepts). Anything else yields an
     *               empty VisionAnalysis.
     * @param index  Layer/frame index, used only for a TextureContainer's
     *               to_image(index); ignored for the other two, which have
     *               no multi-index concept and always give their current
     *               frame.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::VisionAnalysis analyze_vision(
        const std::shared_ptr<Kakshya::SignalSourceContainer>& source,
        size_t index = 0);

    /**
     * @brief analyze_vision(), for a caller that already has a resolved
     *        GPU image (e.g. VisionExtractor's own output) rather than a
     *        container. Skips container resolution entirely; otherwise
     *        identical.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::VisionAnalysis analyze_vision(
        const std::shared_ptr<Core::VKImage>& image);

    /**
     * @brief Advance an analysis of @p image by one sequence per call,
     *        without waiting on deferred GPU work.
     *
     * The first call copies @p image and starts a run on the copy. Later
     * calls continue that run and ignore @p image until it completes. The
     * flow steps of TrackObjects and EstimateMotion are submitted deferred
     * and polled on later calls; other steps still wait inline.
     *
     * @return The analysis once every sequence has completed, otherwise
     *         nullopt. When the frame cannot be copied the first failure is
     *         logged and nullopt is returned until a later copy succeeds.
     */
    [[nodiscard]] MAYAFLUX_API std::optional<Kinesis::Vision::VisionAnalysis> advance(
        const std::shared_ptr<Core::VKImage>& image);

    /**
     * @brief The copy of the frame the current or last advance() run
     *        analyzes, held where it is in a texture container. Replaced when the next run starts.
     *
     * Null before a run, and when the copy's format has no ImageFormat. to_image() of it is the image itself.
     */
    [[nodiscard]] const std::shared_ptr<Kakshya::TextureContainer>& get_frame() const { return m_frame_held; }

    /**
     * @brief The VisionResult of every sequence of the last completed
     *        analysis, in the order they ran. Empty before the first.
     *
     * The images in each result are named by the op that produced them and
     * belong to that sequence's executor: they are valid until the next
     * analysis runs. A sequence that failed leaves an empty result.
     */
    [[nodiscard]] const std::vector<Kinesis::Vision::VisionResult>& get_results() const { return *m_results; }

    /**
     * @brief The same results, owned: they stay valid after later analyses,
     *        which replace them with new ones.
     *
     * The images are the executors' own and are rewritten in place when
     * their sequence runs again.
     */
    [[nodiscard]] std::shared_ptr<const std::vector<Kinesis::Vision::VisionResult>> get_shared_results() const { return m_results; }

    /**
     * @brief Drop the run advance() is stepping through, so that the next call starts one on its own image.
     *
     * Waits for what is on the device. What carries from frame to frame stays, but for the motion
     * of a flow step that was under way. Does nothing between runs.
     */
    MAYAFLUX_API void abandon();

    /**
     * @brief Abandon outstanding work and clear retained executor state.
     *
     * Call when the pixel source changes (camera switch, video seek).
     */
    MAYAFLUX_API void reset();

    /**
     * @brief Learn what is usual again, from the next run of the model.
     *
     * For DetectAnomaly after the scene or the camera moved on. The query's DetectAnomalyParams are
     * read again. Everything else the analyzer carries between frames stays.
     */
    void reset_baseline() { m_forget_baseline = true; }

    /**
     * @brief The executor that ran the FindElements sequence, or the first
     *        executor when the query has none.
     *
     * Each sequence of a query runs on its own executor, so the images one
     * sequence leaves in its VisionResult are not overwritten by the next.
     * VisionExtractor::mask() needs the executor holding the label buffer
     * that VisionAnalysis::find_elements indexes into, which is this one.
     *
     * Valid after at least one analyze_vision() call; null before that.
     */
    [[nodiscard]] MAYAFLUX_API VisionGpuExecutor* get_executor() const;

private:
    /**
     * @brief Uses input.data as the source container, or a supplied frame
     *        facet, and calls analyze_vision(). The query and context come
     *        from this instance's config, not from the Datum, matching every
     *        other Analyzer-family operation.
     */
    MAYAFLUX_API output_type analyze_implementation(const input_type& input) override;

    /**
     * @brief Shared body of both analyze_vision() overloads, once a GPU
     *        image is in hand: resolve the configured query, run every
     *        resolved VisionSequence, apply context filtering, run the
     *        GPU reductions. w/h are the image's own dimensions.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::VisionAnalysis analyze_resolved(
        const std::shared_ptr<Core::VKImage>& image);

    /**
     * @brief Run or poll sequence @p lane of @p resolved on its executor.
     * @return False while the sequence is suspended on deferred work; true
     *         once its result is appended to @p results.
     */
    MAYAFLUX_API bool run_lane(
        size_t lane,
        const std::vector<Kinesis::Vision::ResolvedSequence>& resolved,
        std::vector<Kinesis::Vision::VisionResult>& results,
        const std::shared_ptr<Core::VKImage>& image,
        bool wait = true);

    /**
     * @brief Run or poll the learned model lane.
     *
     * The first call resamples @p image into the model's input, submits the
     * model and, when @p wait is false, returns at once. Later calls poll until
     * it completes. With @p wait the call returns when the result is in.
     *
     * @return False while the model has not completed; true once its result is appended to @p results.
     * @throws std::runtime_error When the weights the config names are not there.
     */
    MAYAFLUX_API bool run_model_lane(
        const Kinesis::Vision::ModelStep& step,
        std::vector<Kinesis::Vision::VisionResult>& results,
        const std::shared_ptr<Core::VKImage>& image,
        bool wait);

    /**
     * @brief Run or poll the appearance tracker's lane, as run_model_lane does.
     * @param seed The result of the lane that detected the points, read when the step names none and none are tracked.
     */
    MAYAFLUX_API bool run_track_lane(
        const Kinesis::Vision::AppearanceTrackParams& params,
        const Kinesis::Vision::VisionResult* seed,
        std::vector<Kinesis::Vision::VisionResult>& results,
        const std::shared_ptr<Core::VKImage>& image,
        bool wait);

    /** @brief The backbone, read from the config's weights the first time. */
    void ensure_model();

    /**
     * @brief Resample @p image into the input buffer of a learned model at width by height.
     * @param context Built on first use, appending to @p recording.
     */
    void write_model_input(std::shared_ptr<TextureExecutionContext>& context, const std::shared_ptr<GpuDispatchRecorder>& recording,
        const std::shared_ptr<Core::VKImage>& image, uint32_t width, uint32_t height);

    /**
     * @brief The class map of the model's latest image for a class mask: the head's scores resampled to the
     *        model's input size and turned into probabilities, as nn_class_image describes.
     */
    [[nodiscard]] std::shared_ptr<Core::VKImage> class_map_for(const Kinesis::Vision::ClassMaskParams& mask);

    /**
     * @brief A float plane of the model's latest image, resampled to the model's input size.
     * @param context Built on first use.
     * @param plane Device address of the plane, owned by the graphics recording.
     */
    [[nodiscard]] std::shared_ptr<Core::VKImage> plane_image(std::shared_ptr<TextureExecutionContext>& context,
        uint64_t plane, uint32_t width, uint32_t height);

    /** @brief Wait for an outstanding model run and drop its result. */
    void drain_model();

    /**
     * @brief Route every completed sequence result into one VisionAnalysis,
     *        apply context filtering and run the GPU reductions.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::VisionAnalysis assemble(
        const std::vector<Kinesis::Vision::ResolvedSequence>& resolved,
        const std::vector<Kinesis::Vision::VisionResult>& results,
        uint32_t w, uint32_t h);

    /** @brief Copy @p image into this analyzer's own frame image. Null on failure. */
    [[nodiscard]] MAYAFLUX_API std::shared_ptr<Core::VKImage> hold_frame(const std::shared_ptr<Core::VKImage>& image);

    /**
     * @brief State of the run advance() is stepping through.
     *
     * resolved is fixed for the whole run: a suspended executor keeps a
     * pointer to the sequence it is walking.
     */
    struct StepRun {
        std::vector<Kinesis::Vision::ResolvedSequence> resolved;
        std::vector<Kinesis::Vision::VisionResult> results;
        uint32_t w {};
        uint32_t h {};
        bool active {};
    };

    /**
     * @brief Dispatch track_reduce.comp over tracks and fill
     *        centroid/velocity/bounds/mean_speed_px/age stats on the
     *        result. The position, velocity, bounds and speed are those of the
     *        tracked tracks. No-op (default fields) when tracks is empty.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::TrackObjectsAnalysis reduce_tracks(
        const std::vector<Kinesis::Vision::TrackResult>& tracks, uint32_t w, uint32_t h);

    /**
     * @brief Dispatch track_reduce.comp over keypoint positions (fed as
     *        their own previous, so velocity reduces to zero and is simply
     *        not surfaced) and fill centroid/bounds/mean_response on the
     *        result. No-op (default fields) when keypoints is empty. Same
     *        shader as reduce_tracks, not a duplicate: a keypoint has no
     *        persistent identity or previous position of its own, but its
     *        bounds and centroid are the same min/max/sum reduction either
     *        way.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::DetectFeaturesAnalysis reduce_keypoints(
        const std::vector<Kinesis::Vision::Keypoint>& keypoints);

    /**
     * @brief The summary of lane @p lane's latest track export, reduced where it lies on the device
     *        (track_export_reduce.comp), with the subject filter of the config applied there.
     *
     * Nothing is downloaded, repacked or uploaded. The lane must have exported its tracks.
     *
     * @return Nothing when the lane has no export.
     */
    [[nodiscard]] MAYAFLUX_API std::optional<Kinesis::Vision::TrackObjectsAnalysis> reduce_exported_tracks(
        size_t lane, uint32_t w, uint32_t h);

    /**
     * @brief The summary of lane @p lane's latest keypoint export, reduced on the device as reduce_exported_tracks does,
     *        with the keypoint bounds of the config as the filter.
     * @return Nothing when the lane has no export.
     */
    [[nodiscard]] MAYAFLUX_API std::optional<Kinesis::Vision::DetectFeaturesAnalysis> reduce_exported_keypoints(size_t lane);

    /**
     * @brief Shape descriptors (element_shape.comp) and nearest-neighbour
     *        distances (nearest_neighbor.comp) of every box, as the per box
     *        values compactness, aspect_ratio and neighbor_distance_px. Empty
     *        without boxes.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<Kakshya::SpatialAttribute> compute_shapes(
        std::span<const Kinesis::AABB2D> boxes,
        std::span<const Kinesis::Vision::Contour> contours,
        uint32_t w, uint32_t h);

    /**
     * @brief The class and mean probability of each of @p count elements of a class mask, as the per box
     *        values class_id and class_confidence, from the class map and the labels of the FindElements
     *        lane. Empty without elements or when the lane has not run.
     */
    [[nodiscard]] MAYAFLUX_API std::vector<Kakshya::SpatialAttribute> compute_classes(size_t count,
        const std::shared_ptr<Core::VKImage>& class_map, Kinesis::Vision::LabelVocabulary vocabulary);

    /**
     * @brief MeasureAppearance's whole-frame gradient sample (region_sample.comp
     *        over result.images.sobel) and brightness histogram
     *        (otsu_histogram.comp over gray). gray is the frame's gray image,
     *        which a sequence seeded from another lane's RgbaToGray does not
     *        produce itself, so the caller supplies it. Empty fields for
     *        whichever input image is null.
     */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::MeasureAppearanceAnalysis measure_appearance(
        const Kinesis::Vision::VisionResult& result,
        const std::shared_ptr<Core::VKImage>& gray,
        uint32_t w, uint32_t h);

    /** @brief Dispatch region_sample.comp over the whole image (no region concept for MeasureAppearance). */
    [[nodiscard]] MAYAFLUX_API Kinesis::Vision::FieldSample sample_full_frame(
        const std::shared_ptr<Core::VKImage>& image, uint32_t w, uint32_t h);

    /** @brief Dispatch otsu_histogram.comp over image, zeroing the buffer first. */
    [[nodiscard]] MAYAFLUX_API std::array<uint32_t, 256> compute_histogram(
        const std::shared_ptr<Core::VKImage>& image, uint32_t w, uint32_t h);

    /** @brief Dispatch histogram_reduce.comp over an already-computed histogram. */
    [[nodiscard]] MAYAFLUX_API float compute_mean_brightness(const std::array<uint32_t, 256>& histogram);

    /**
     * @brief Run track_export_reduce.comp over lane @p lane's latest export.
     * @param tracks True for the track export, false for the keypoint export.
     * @param mode 0 keeps every record, 1 one track id, 2 the positions inside @p bounds.
     * @return The sixteen floats of the reduction, in the layout track_reduce.comp writes, or nothing without an export.
     */
    [[nodiscard]] std::vector<float> reduce_export(size_t lane, bool tracks, uint32_t mode, uint32_t id, const glm::vec4& bounds, uint32_t w, uint32_t h);

    std::vector<std::unique_ptr<VisionGpuExecutor>> m_executors;
    size_t m_label_lane { 0 };
    std::shared_ptr<ShaderExecutionContext<>> m_track_reducer;
    std::shared_ptr<GpuDispatchRecorder> m_reduce_recording;
    std::shared_ptr<ShaderExecutionContext<>> m_export_reducer;
    std::shared_ptr<ShaderExecutionContext<>> m_brightness_reducer;
    std::shared_ptr<ShaderExecutionContext<>> m_shape_ctx;
    std::shared_ptr<ShaderExecutionContext<>> m_neighbor_ctx;
    std::shared_ptr<TextureExecutionContext> m_gradient_sample_ctx;
    std::shared_ptr<TextureExecutionContext> m_histogram_ctx;

    std::shared_ptr<GpuDispatchRecorder> m_model_graphics;
    std::unique_ptr<DinoV2Model> m_model;
    std::shared_ptr<TextureExecutionContext> m_model_input;
    bool m_model_pending { false };
    uint32_t m_model_w { 0 };
    uint32_t m_model_h { 0 };
    std::array<std::shared_ptr<TextureExecutionContext>, 3> m_class_image;
    std::shared_ptr<TextureExecutionContext> m_depth_image;
    std::shared_ptr<TextureExecutionContext> m_anomaly_image;
    bool m_forget_baseline { false };

    std::unique_ptr<DinoV2Model> m_track_trunk;
    std::unique_ptr<TrackOnModel> m_tracker;
    std::shared_ptr<GpuDispatchRecorder> m_track_input_recording;
    std::shared_ptr<TextureExecutionContext> m_track_input;
    std::vector<glm::vec2> m_track_points;
    uint32_t m_track_trial { 0 };
    uint32_t m_track_support { 0 };
    bool m_track_pending { false };


    bool m_hold_failing { false };
    StepRun m_run;
    std::shared_ptr<const std::vector<Kinesis::Vision::VisionResult>> m_results {
        std::make_shared<const std::vector<Kinesis::Vision::VisionResult>>()
    };
    Portal::Graphics::ImageCacheEntry m_frame_cache;
    std::shared_ptr<Core::VKImage> m_frame;
    std::shared_ptr<Kakshya::TextureContainer> m_frame_held;
};

} // namespace MayaFlux::Yantra
#include "VisionAnalyzer.describe.hpp"
