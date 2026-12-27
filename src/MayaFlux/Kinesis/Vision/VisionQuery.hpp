#pragma once

#include "VisionContext.hpp"
#include "VisionIntent.hpp"
#include "VisionOp.hpp"

/**
 * @file VisionQuery.hpp
 * @brief Per-intent parameters and resolution into a set of VisionSequences.
 */

namespace MayaFlux::Kinesis::Vision {

/**
 * @brief Colour representation FindElements segments in, which decides the
 *        conversion its chain leads with.
 *
 * Gray leads with RgbaToGray, Hsv with RgbaToHsv (channels are then hue,
 * saturation, value), Rgba with no conversion at all. ClassMask segments not
 * the frame but what a learned model says of it: the chain starts from the
 * model lane's class map, whose channel 0 is the probability that a pixel
 * belongs to one of the chosen classes, so the method is best a fixed
 * ThresholdParams on that probability. Otsu has no two populations to split
 * when the classes are absent or fill the frame.
 */
enum class SegmentationSpace : uint8_t {
    Gray,
    Rgba,
    Hsv,
    ClassMask,
};

/**
 * @brief Which classes of a vocabulary a class mask keeps.
 *
 * classes names them by their index in the vocabulary. Empty keeps every class,
 * so the mask is everywhere one; an index beyond the vocabulary keeps nothing.
 */
struct ClassMaskParams {
    LabelVocabulary vocabulary { LabelVocabulary::Ade20k };
    std::vector<uint32_t> classes;
};

/**
 * @brief Threshold applied to the converted frame. Multichannel selection
 *        and bands live in the params themselves (ChannelMask, ChannelBand).
 */
using SegmentationMethod = std::variant<OtsuParams, ThresholdAdaptiveParams, ThresholdParams>;

/**
 * @brief How FindElements separates foreground from background. The default
 *        is grayscale Otsu.
 */
struct SegmentationParams {
    SegmentationSpace space { SegmentationSpace::Gray };
    SegmentationMethod method { OtsuParams {} };
    ClassMaskParams classes {};
};

/**
 * @brief Parameters for VisionIntent::FindElements.
 *
 * The chain always ends in FindContours, so what FindContoursParams says of its
 * cost and limits applies.
 */
struct FindElementsParams {
    ConnectedComponentsParams components {};
    FindContoursParams contours {};
    SegmentationParams segmentation {};
};

/**
 * @brief Tracking points by what they look like, with a learned model, in place of Lucas-Kanade.
 *
 * Each point is found again after being hidden, moving far or a change of
 * light. points are positions in normalised frame coordinates, a click or the
 * corners of a box, and are described by the frame they are first run on. The
 * list is the tracked set: points appended to it join the ones already
 * followed, and any other change starts tracking again from the new list. Left
 * empty, the points are the keypoints detected with TrackObjectsParams' harris,
 * peaks and region on the first frame, and again after a reset while none have
 * been found. At most 256 points are followed, the strongest keypoints when
 * more are detected; harris and peaks decide how they are spread.
 *
 * Detected points are on trial at first, since a camera's first frames are
 * often dim, still settling or not yet of the scene, and a point picked from
 * such a frame is never seen again. If at the end of the trial fewer than half
 * are visible, they are picked again and their ids start over. A pick that
 * holds is kept from then on, however long it is hidden. Named points are never
 * replaced.
 *
 * A point on its own, a single click, can settle on something alike when what
 * it was on leaves, and still count as visible. support_grid adds a grid of
 * points over the frame that are tracked with yours and not reported, which
 * lets the model see that the rest of the picture moved otherwise.
 */
struct AppearanceTrackParams {
    std::vector<glm::vec2> points;
    /** Least probability of being visible at which a point counts as tracked. */
    float visibility_threshold { 0.8F };
    /** Frames of the trial detected points are on. 0 keeps the first pick. */
    uint32_t confirm_after { 12 };
    /**
     * Side of the grid of support points, up to 20, which the network was
     * published with. Each costs the time of a point: 12 adds 144, about half
     * as much again as a frame of a few points. 0 adds none. Changing it while
     * points are held starts tracking again.
     */
    uint32_t support_grid { 12 };
};

/**
 * @brief Parameters for VisionIntent::TrackObjects.
 *
 * region, a normalised rectangle, restricts where new points are detected:
 * it is written into the chain's HarrisParams and ExtractPeaksParams. The
 * frame, pyramid and every result coordinate stay full-frame, and flow state
 * is unaffected by changing region between calls. Points already being
 * tracked keep being tracked wherever they move, including out of the
 * region; only detection is confined. EstimateMotion, when also active,
 * still covers the whole frame.
 *
 * With appearance set the points are followed by the learned tracker and track
 * is not used. Its results are the same TrackResult, a hidden point staying in
 * the list with tracked false and its estimated position.
 */
struct TrackObjectsParams {
    HarrisParams harris {};
    ExtractPeaksParams peaks {};
    TrackKeypointsParams track {};
    std::optional<AABB2D> region;
    std::optional<AppearanceTrackParams> appearance;
};

/**
 * @brief Parameters for VisionIntent::DetectFeatures.
 *
 * region, a normalised rectangle, restricts detection to it through the
 * chain's HarrisParams and ExtractPeaksParams. Keypoints stay in full-frame
 * coordinates.
 */
struct DetectFeaturesParams {
    HarrisParams harris {};
    ExtractPeaksParams peaks {};
    std::optional<AABB2D> region;
};

/**
 * @brief Parameters for VisionIntent::DetectEdges.
 */
struct DetectEdgesParams {
    CannyParams canny {};
};

/**
 * @brief Parameters for VisionIntent::EstimateMotion.
 */
struct EstimateMotionParams {
    OpticalFlowDenseParams flow {};
};

/**
 * @brief Parameters for VisionIntent::MeasureAppearance.
 *
 * Empty: its VisionOp (Sobel) takes no parameters. Present as a named type
 * rather than a bare flag so VisionQuery's per-intent fields stay uniform.
 */
struct MeasureAppearanceParams { };

/**
 * @brief Parameters for VisionIntent::Classify.
 *
 * Classification names the whole frame from a fixed vocabulary, so the weights
 * and the labels are the model's, not a parameter. top_k is how many of the
 * most likely labels the analysis keeps.
 */
struct ClassifyParams {
    uint32_t top_k { 5 };
};

/**
 * @brief Parameters for VisionIntent::Embed.
 *
 * keep_patches leaves the features of every patch on the device in the
 * analysis. Off keeps only the frame's own vector, which is all a caller
 * comparing frames needs.
 */
struct EmbedParams {
    bool keep_patches { true };
};

/**
 * @brief Parameters for VisionIntent::EstimateDepth.
 *
 * Empty: the head and the range it was trained over are settings of the model that
 * answers it, not of the query.
 */
struct EstimateDepthParams { };

/**
 * @brief Parameters for VisionIntent::DetectAnomaly.
 *
 * The baseline is learned from the first frames the query runs on, so keep out of view
 * anything that should count as new. Counts are runs of the model, not time.
 */
struct DetectAnomalyParams {
    /** Runs passed over before learning, while a camera settles. */
    uint32_t warmup_frames { 30 };
    /** Runs the baseline averages, at least 1. */
    uint32_t baseline_frames { 30 };
    /**
     * Patches along each axis a patch of the frame looks for its match in the baseline, 0 to 4.
     * 1 forgives a camera or an object shifting by up to a patch.
     */
    uint32_t reach { 1 };
};

/**
 * @brief Composed query: which VisionIntents are active, and each active
 *        one's parameters.
 *
 * A field is read by resolve() only when its VisionIntent bit is set in
 * intents; an unset bit's field is ignored even if populated, and a set bit
 * with no populated field resolves to nothing for that intent.
 */
struct VisionQuery {
    VisionIntent intents { VisionIntent::NONE };

    std::optional<FindElementsParams> find_elements;
    std::optional<TrackObjectsParams> track_objects;
    std::optional<DetectFeaturesParams> detect_features;
    std::optional<DetectEdgesParams> detect_edges;
    std::optional<EstimateMotionParams> estimate_motion;
    std::optional<MeasureAppearanceParams> measure_appearance;
    std::optional<ClassifyParams> classify;
    std::optional<EmbedParams> embed;
    std::optional<EstimateDepthParams> estimate_depth;
    std::optional<DetectAnomalyParams> detect_anomaly;
};

/**
 * @brief Picks a VisionResult field to seed a later sequence's image
 *        argument with, instead of the query's own raw frame.
 */
using SeedAccessor = std::shared_ptr<Core::VKImage> (*)(const VisionResult&);

/**
 * @brief What a learned model lane is asked for. A lane runs its model once
 *        and answers every member that is set. track is a model of its own
 *        and is never set beside the others.
 */
struct ModelStep {
    std::optional<ClassifyParams> classify;
    std::optional<EmbedParams> embed;
    std::optional<ClassMaskParams> class_mask;
    std::optional<EstimateDepthParams> depth;
    std::optional<DetectAnomalyParams> anomaly;
    std::optional<AppearanceTrackParams> track;
};

/**
 * @brief One lane to run, and where its image argument comes from.
 *
 * A lane is either a VisionSequence or, when model is set, the learned model
 * lane, whose sequence has no steps. seed_field null means seed from the
 * query's own raw frame. Otherwise, run sequences[seed_lane] first and pass
 * seed_field(its result) as the image argument in place of the raw frame.
 */
struct ResolvedSequence {
    VisionSequence sequence;
    size_t seed_lane { 0 };
    SeedAccessor seed_field { nullptr };
    std::optional<ModelStep> model;
    /** The lane only feeds a later one, so its result is no part of the analysis. */
    bool seed_only { false };
};

/**
 * @brief Resolve a VisionQuery into the ResolvedSequences needed to
 *        satisfy every active intent.
 *
 * TrackObjects and EstimateMotion, when both active, resolve into one
 * sequence sharing a tail; neither can be split back apart afterward.
 * Every other active intent gets its own sequence, seeded from whichever
 * leading steps it has in common with the first sequence (matched by
 * VisionOp and params) instead of recomputing them. Sharing happens only
 * when neither sequence runs a step that overwrites the executor's shared
 * output images after the shared prefix, because such a step would already
 * have destroyed the seed. Seeded sequences are returned right after the
 * first, unseeded ones last, and DetectEdges last of all so the edge image
 * it hands back is not overwritten by a later sequence. Classify, Embed,
 * EstimateDepth, DetectAnomaly and a FindElements class mask together make one model lane: the model runs once
 * and reads the raw frame, so it is never seeded. The lane is last, unless a
 * class mask seeds the FindElements sequence from the lane's class map, in
 * which case it is first and every other lane follows it. TrackObjects with
 * appearance set is not part of the flow sequence: it is a model lane of its
 * own, last of all. When it has no points it is preceded by a seed_only
 * sequence that detects them, named by the lane's seed_lane.
 *
 * @param query Active intents and their parameters.
 * @return Ordered ResolvedSequences to run against the same frame; empty
 *         when no intent in query.intents has a populated parameter
 *         field.
 */
[[nodiscard]] MAYAFLUX_API std::vector<ResolvedSequence> resolve(const VisionQuery& query);

} // namespace MayaFlux::Kinesis::Vision
