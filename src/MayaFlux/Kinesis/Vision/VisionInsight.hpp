#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "VisionContext.hpp"

#include "MayaFlux/Transitive/Facet/Facets.hpp"

/**
 * @file VisionInsight.hpp
 * @brief Caller-supplied context and GPU-derived output for turning a raw
 *        VisionResult into something a caller actually wants: analysis
 *        today (VisionAnalysisContext/VisionAnalysis and their per-intent
 *        pieces), extraction context to follow. Split out of
 *        VisionContext.hpp, which stays scoped to running a VisionSequence
 *        itself, not to interpreting what came out of it.
 */

namespace MayaFlux::Kakshya {
class MeshAssemblyContainer;
class TensorContainer;
class TextureContainer;
}

namespace MayaFlux::Kinesis::Vision {

/**
 * @brief Caller-supplied context for VisionIntent::TrackObjects.
 *
 * subject_bounds narrows which tracked points count as the subject when
 * more than one candidate is present in the raw TrackResult list, for the
 * frame that first identifies a subject. subject_track_id continues an
 * already-identified subject on later frames by its stable TrackResult::id
 * instead of re-filtering by region every call, which is the case
 * DetectFeaturesContext has no equivalent for: Keypoint carries no
 * persistent identity at all, only TrackResult does. Not derived either
 * way: the caller decides what the subject is, from whatever source (a
 * previous frame's result, a UI selection, another sensor).
 */
struct TrackObjectsContext {
    std::optional<AABB2D> subject_bounds;
    std::optional<uint32_t> subject_track_id;
};

/**
 * @brief Composed context: caller-supplied data for whichever intents need
 *        it, consulted after a VisionQuery's resolved sequences have run.
 *
 * detect_features_bounds stands alone rather than in its own named
 * struct like TrackObjectsContext: Keypoint has no persistent identity to
 * grow a second field around the way TrackResult does, so a bare bounds
 * value is the whole story.
 *
 * FindElements/DetectEdges/EstimateMotion/MeasureAppearance have no field
 * here: FindElements's contours are already complete with nothing left for
 * the caller to supply, and the other three have no concrete
 * caller-suppliable need identified yet.
 */
struct VisionAnalysisContext {
    std::optional<TrackObjectsContext> track_objects;
    std::optional<AABB2D> detect_features_bounds;
};

/**
 * @brief Track reduction, computed on GPU (Yantra's track_reduce.comp, or
 *        track_export_reduce.comp over an export) from the (context-filtered)
 *        subject tracks. Not a CPU loop over the downloaded track list. The
 *        tracks themselves are in VisionAnalysis::assembly.
 *
 * centroid, velocity, bounds and mean_speed_px are those of the tracks that
 * are tracked: a lost point sits where it was guessed and says nothing of
 * where the subject is. mean_speed_px is the mean of each track's own
 * movement in pixels, so opposite motions do not cancel as they do in
 * velocity, the mean displacement. mean_age, max_age and the two counts are
 * those of every track. All are zero without tracks, and the position
 * fields are zero while none is tracked.
 */
struct TrackObjectsAnalysis {
    glm::vec2 centroid {};
    glm::vec2 velocity {};
    AABB2D bounds {};

    float mean_speed_px { 0.0F };
    float mean_age { 0.0F };
    uint32_t max_age { 0 };
    uint32_t tracked_count { 0 };
    uint32_t lost_count { 0 };
};

/**
 * @brief Keypoint reduction, computed on GPU by the same reduction shader
 *        as TrackObjectsAnalysis (track_reduce.comp, fed previous = position
 *        so the velocity output is always zero and simply not surfaced
 *        here): centroid and bounds over every detected keypoint. Not a CPU
 *        min/max loop over the downloaded keypoint list. The keypoints
 *        themselves are in VisionAnalysis::assembly.
 */
struct DetectFeaturesAnalysis {
    glm::vec2 centroid {};
    AABB2D bounds {};
    float mean_response { 0.0F };
};

/**
 * @brief Per-channel mean/min/max over a sampled image region, computed on
 *        GPU (Yantra's region_sample.comp) rather than downloaded and
 *        reduced on the caller's side.
 *
 * The channel semantics depend entirely on what image was sampled: rgb for
 * a colour frame, r/g = flow vector with b = confidence and a = residual
 * for VisionAnalysis::estimate_motion, and so on. VisionExtractor does not
 * interpret the channels, only reduces them.
 */
struct FieldSample {
    glm::vec4 mean {};
    glm::vec4 min_val {};
    glm::vec4 max_val {};
};

/**
 * @brief MeasureAppearance output: whole-frame photometric characterisation,
 *        computed on GPU (region_sample.comp over VisionResult::images.sobel,
 *        and a 256-bin brightness histogram over VisionResult::gray).
 *
 * mean_brightness is the histogram's own weighted mean, in [0, 1].
 */
struct MeasureAppearanceAnalysis {
    FieldSample gradient;
    std::array<uint32_t, 256> histogram {};
    float mean_brightness { 0.0F };
};

/**
 * @brief Composed analysis output: one populated field per active intent
 *        that produced a result this call.
 *
 * assembly holds the geometry: component boxes and contours, keypoints,
 * tracks and people, laid out as VisionAssembly.hpp says and read
 * back with its vision_boxes() and the rest.
 *
 * detect_edges/estimate_motion are VisionResult::images.canny/flow, class_map the class
 * mask's map, depth the depth map and anomaly the departure map, each held where it was drawn in a texture container of its own, so they pass
 * between operations as data. Drawing into the image again changes what the container holds.
 *
 * Contours arrive already sorted by area, largest first, when the caller set
 * FindContoursParams::max_contours > 0 on the query: that cap is driven by
 * contour_topk_select.comp, a real GPU top-K-by-area reduction already in the
 * FindContours pipeline.
 *
 * track_objects/detect_features carry GPU-computed centroid/bounds: both are
 * real reduction shader dispatches, not CPU loops.
 *
 * classify/embed/depth/anomaly come from the learned model lane: see ClassifyAnalysis and
 * EmbedAnalysis in VisionContext.hpp. They are empty without weights.
 *
 * detect_edges/estimate_motion have no derived field of their own beyond
 * motion_activity: VisionExtractor::sample() answers "what is it like here"
 * for a region a caller supplies, on demand.
 */
struct VisionAnalysis {
    /** @brief The frame's geometry. Null when no frame was analyzed. */
    std::shared_ptr<Kakshya::MeshAssemblyContainer> assembly;
    std::optional<TrackObjectsAnalysis> track_objects;
    std::optional<DetectFeaturesAnalysis> detect_features;
    std::optional<MeasureAppearanceAnalysis> measure_appearance;
    std::optional<ClassifyAnalysis> classify;
    std::optional<EmbedAnalysis> embed;
    /** @brief Set by a pose operation, which adds the people to the assembly. */
    std::optional<PoseAnalysis> pose;
    std::shared_ptr<Kakshya::TextureContainer> detect_edges;
    std::shared_ptr<Kakshya::TextureContainer> estimate_motion;
    /** @brief VisionResult::images.class_map of a FindElements class mask, valid until the model lane runs again. */
    std::shared_ptr<Kakshya::TextureContainer> class_map;
    /**
     * @brief VisionResult::images.depth, one float channel at the model's input size, valid until the model
     *        lane runs again.
     *
     * With the default head a value is metres from the camera, estimated from the one frame by a network
     * trained on indoor scenes. A pixel covers the same share of the frame wherever the frame is resized to.
     */
    std::shared_ptr<Kakshya::TextureContainer> depth;
    /**
     * @brief VisionResult::images.anomaly, one float channel at the model's input size, valid until the
     *        model lane runs again.
     *
     * 0 where a place looks as it did while the baseline was learned, rising to 1 where what is there
     * is unrelated to it. Its edges follow the patch grid. Null while the baseline is being learned.
     */
    std::shared_ptr<Kakshya::TextureContainer> anomaly;
    /** @brief The greatest value of anomaly, empty while there is none. */
    std::optional<float> anomaly_peak;
    /**
     * @brief The scores of a class mask's head, a float32 tensor named "class_scores" of shape
     *        [label count, tokens]: one row for each class, one value for each token, token 0 being the
     *        class token and patch i of the grid token i + 1.
     *
     * Held on the device and read when first used. It belongs to the model lane, so a later run
     * overwrites it. Null without a class mask.
     */
    std::shared_ptr<Kakshya::TensorContainer> class_scores;
    /**
     * @brief The component of every pixel, a uint32 tensor named "labels" of shape [rows, columns]: 0xFFFFFFFF
     *        for background and i + 1 for the i-th box of the elements.
     *
     * Held on the device and read when first used. It is the label map of the picture the components were
     * found in, which is the class map's size for a class mask, and the executor overwrites it on its next run.
     * Null unless the query set ConnectedComponentsParams::export_label_buffer.
     */
    std::shared_ptr<Kakshya::TensorContainer> label_map;
    /**
     * @brief The latest track export, a float32 tensor named "track_export" of shape [rows, 4]: row 0 is a header whose
     *        x holds the number of tracks as uint32 bits, and each track is then two rows.
     *
     * The first row of a track is its position and its previous position, the second its error, whether it is tracked
     * as 0 or 1, and its id and age as uint32 bits. The shape is that of the buffer, which holds more rows than it has
     * tracks, so the count in the header says how many are real. Held on the device and read when first used; the
     * executor writes the other of its two buffers next, so it stays as it is for one more frame. Null unless the
     * query set TrackKeypointsParams::export_tracks.
     */
    std::shared_ptr<Kakshya::TensorContainer> track_export;
    /**
     * @brief The latest keypoint export, a float32 tensor named "keypoint_export" of shape [rows, 4]: row 0 is a header
     *        whose x holds the number of keypoints as uint32 bits, and each keypoint is then one row, its position and
     *        its response.
     *
     * Held on the device and read when first used; the next peak step overwrites it. Null unless the query set
     * ExtractPeaksParams::export_keypoints.
     */
    std::shared_ptr<Kakshya::TensorContainer> keypoint_export;
    /**
     * @brief The five feature planes of the appearance tracker's latest frame, each a float32 tensor named
     *        "features_" and its number, of shape [256, rows, columns]: strides 4, 8, 16 and 32, then the merged
     *        stride 4 plane the points are described by.
     *
     * Held on the device and read when first used; the next frame overwrites them. Empty without the appearance tracker.
     */
    std::vector<std::shared_ptr<Kakshya::TensorContainer>> track_features;

    /** @brief VisionResult::motion_energy from an active EstimateMotion sequence. */
    std::optional<float> motion_activity;

    /** @brief Container layer the analysis was taken from; empty when no layer was used. */
    std::optional<size_t> layer;
};

MF_DESCRIBE(VisionAnalysis)

} // namespace MayaFlux::Kinesis::Vision
#include "VisionInsight.describe.hpp"
