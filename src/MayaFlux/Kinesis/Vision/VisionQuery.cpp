#include "VisionQuery.hpp"

#include "VisionInsight.hpp"

namespace MayaFlux::Kinesis::Vision {

namespace {

    VisionSequence find_elements_chain(const FindElementsParams& r)
    {
        auto components = r.components;
        components.export_boxes = true;

        VisionSequence::Builder builder;
        switch (r.segmentation.space) {
        case SegmentationSpace::Gray:
            builder.rgba_to_gray();
            break;
        case SegmentationSpace::Hsv:
            builder.rgba_to_hsv();
            break;
        case SegmentationSpace::Rgba:
        case SegmentationSpace::ClassMask:
            break;
        }

        std::visit([&builder](const auto& method) {
            using T = std::decay_t<decltype(method)>;
            if constexpr (std::is_same_v<T, OtsuParams>) {
                builder.threshold_otsu(method);
            } else if constexpr (std::is_same_v<T, ThresholdAdaptiveParams>) {
                builder.threshold_adaptive(method);
            } else {
                builder.threshold(method);
            }
        },
            r.segmentation.method);

        return builder
            .connected_components(components)
            .find_contours(r.contours)
            .build();
    }

    VisionSequence track_objects_chain(const TrackObjectsParams& r)
    {
        auto harris = r.harris;
        auto peaks = r.peaks;
        harris.region = r.region;
        peaks.region = r.region;

        return VisionSequence::Builder {}
            .rgba_to_gray()
            .harris_response(harris)
            .extract_peaks(peaks)
            .track_keypoints(r.track)
            .build();
    }

    VisionSequence detect_features_chain(const DetectFeaturesParams& r)
    {
        auto harris = r.harris;
        auto peaks = r.peaks;
        harris.region = r.region;
        peaks.region = r.region;

        return VisionSequence::Builder {}
            .rgba_to_gray()
            .harris_response(harris)
            .extract_peaks(peaks)
            .build();
    }

    VisionSequence detect_edges_chain(const DetectEdgesParams& r)
    {
        return VisionSequence::Builder {}
            .rgba_to_gray()
            .canny(r.canny)
            .build();
    }

    VisionSequence estimate_motion_chain(const EstimateMotionParams& r)
    {
        return VisionSequence::Builder {}
            .rgba_to_gray()
            .optical_flow_dense(r.flow)
            .build();
    }

    VisionSequence measure_appearance_chain(const MeasureAppearanceParams&)
    {
        return VisionSequence::Builder {}
            .rgba_to_gray()
            .sobel()
            .build();
    }

    /** @brief VisionResult field an op's output can be handed off through, or nullptr. */
    SeedAccessor class_map_accessor()
    {
        return [](const VisionResult& r) { return r.images.class_map; };
    }

    SeedAccessor seed_accessor_for(VisionOp op)
    {
        switch (op) {
        case VisionOp::RgbaToGray:
            return [](const VisionResult& r) { return r.gray; };
        case VisionOp::RgbaToHsv:
            return [](const VisionResult& r) { return r.images.rgba_to_hsv; };
        case VisionOp::Confine:
            return [](const VisionResult& r) { return r.images.confine; };
        case VisionOp::HarrisResponse:
            return [](const VisionResult& r) { return r.images.harris_response; };
        default:
            return nullptr;
        }
    }

    /**
     * @brief True when an op writes the executor's shared output images.
     *
     * Those images rotate between two per size, so anything a later op of this
     * kind writes can land on an image an earlier step handed out. Only the
     * ops below run on other contexts.
     */
    bool overwrites_shared_images(VisionOp op)
    {
        switch (op) {
        case VisionOp::ExtractPeaks:
        case VisionOp::TrackKeypoints:
        case VisionOp::OpticalFlowDense:
        case VisionOp::Snapshot:
            return false;
        default:
            return true;
        }
    }

    /** @brief True when no step from index from onward overwrites the shared output images. */
    bool preserves_shared_images(const std::vector<VisionStep>& steps, size_t from)
    {
        return std::none_of(steps.begin() + static_cast<std::ptrdiff_t>(std::min(from, steps.size())), steps.end(),
            [](const VisionStep& s) { return overwrites_shared_images(s.op); });
    }

    /**
     * @brief Leading steps identical to reference's own, up to the first
     *        divergence or unseedable step.
     *
     * Sharing hands a later sequence the image the reference produced at the
     * end of the prefix, so it is only allowed when that image survives:
     * neither sequence may run a step that overwrites the shared images after
     * the prefix, or the seed would already be gone. Otherwise nothing is
     * shared and the candidate recomputes its own prefix.
     */
    size_t shared_prefix_length(
        const std::vector<VisionStep>& reference,
        const std::vector<VisionStep>& candidate)
    {
        size_t n = 0;
        while (n < reference.size() && n < candidate.size()) {
            if (!seed_accessor_for(candidate[n].op))
                break;
            if (hash_vision_step(reference[n].op, reference[n].params)
                != hash_vision_step(candidate[n].op, candidate[n].params))
                break;
            ++n;
        }

        if (n > 0 && !(preserves_shared_images(reference, n) && preserves_shared_images(candidate, n)))
            return 0;
        return n;
    }

} // namespace

std::vector<ResolvedSequence> resolve(const VisionQuery& query)
{
    std::vector<VisionStep> flow_lane;
    std::vector<std::vector<VisionStep>> other_chains;

    ModelStep model;
    if (has_flag(query.intents, VisionIntent::Classify) && query.classify)
        model.classify = *query.classify;
    if (has_flag(query.intents, VisionIntent::Embed) && query.embed)
        model.embed = *query.embed;
    if (has_flag(query.intents, VisionIntent::EstimateDepth) && query.estimate_depth)
        model.depth = *query.estimate_depth;
    if (has_flag(query.intents, VisionIntent::DetectAnomaly) && query.detect_anomaly)
        model.anomaly = *query.detect_anomaly;

    const bool find_elements_active = has_flag(query.intents, VisionIntent::FindElements) && query.find_elements;
    const bool class_mask_first = find_elements_active
        && query.find_elements->segmentation.space == SegmentationSpace::ClassMask;
    std::optional<std::vector<VisionStep>> class_mask_chain;
    if (class_mask_first)
        model.class_mask = query.find_elements->segmentation.classes;

    auto append_to_flow_lane = [&](VisionSequence chain) {
        auto steps = std::move(chain.steps);
        if (!flow_lane.empty() && !steps.empty() && steps.front().op == VisionOp::RgbaToGray)
            steps.erase(steps.begin());
        flow_lane.insert(flow_lane.end(),
            std::make_move_iterator(steps.begin()),
            std::make_move_iterator(steps.end()));
    };

    const TrackObjectsParams* appearance = nullptr;
    if (has_flag(query.intents, VisionIntent::TrackObjects) && query.track_objects) {
        if (query.track_objects->appearance)
            appearance = &*query.track_objects;
        else
            append_to_flow_lane(track_objects_chain(*query.track_objects));
    }

    if (has_flag(query.intents, VisionIntent::EstimateMotion) && query.estimate_motion)
        append_to_flow_lane(estimate_motion_chain(*query.estimate_motion));

    if (find_elements_active) {
        if (class_mask_first)
            class_mask_chain = find_elements_chain(*query.find_elements).steps;
        else
            other_chains.push_back(find_elements_chain(*query.find_elements).steps);
    }

    if (has_flag(query.intents, VisionIntent::DetectFeatures) && query.detect_features)
        other_chains.push_back(detect_features_chain(*query.detect_features).steps);

    if (has_flag(query.intents, VisionIntent::MeasureAppearance) && query.measure_appearance)
        other_chains.push_back(measure_appearance_chain(*query.measure_appearance).steps);

    if (has_flag(query.intents, VisionIntent::DetectEdges) && query.detect_edges)
        other_chains.push_back(detect_edges_chain(*query.detect_edges).steps);

    std::vector<ResolvedSequence> sequences;
    sequences.reserve(2 + other_chains.size());
    std::optional<size_t> reference_index;

    if (class_mask_first)
        sequences.push_back({ .model = model });

    if (!flow_lane.empty()) {
        sequences.push_back({ .sequence = VisionSequence { .steps = std::move(flow_lane) } });
        reference_index = sequences.size() - 1;
    }

    std::vector<ResolvedSequence> seeded;
    std::vector<ResolvedSequence> unseeded;

    if (class_mask_chain) {
        seeded.push_back({
            .sequence = VisionSequence { .steps = std::move(*class_mask_chain) },
            .seed_lane = 0,
            .seed_field = class_map_accessor(),
        });
    }

    for (auto& steps : other_chains) {
        if (!reference_index) {
            sequences.push_back({ .sequence = VisionSequence { .steps = std::move(steps) } });
            reference_index = sequences.size() - 1;
            continue;
        }

        const auto& reference = sequences[*reference_index].sequence.steps;
        ResolvedSequence resolved;
        const size_t shared = shared_prefix_length(reference, steps);
        if (shared > 0) {
            resolved.seed_lane = *reference_index;
            resolved.seed_field = seed_accessor_for(reference[shared - 1].op);
            steps.erase(steps.begin(), steps.begin() + static_cast<std::ptrdiff_t>(shared));
        }
        resolved.sequence = VisionSequence { .steps = std::move(steps) };
        (resolved.seed_field ? seeded : unseeded).push_back(std::move(resolved));
    }

    sequences.insert(sequences.end(), std::make_move_iterator(seeded.begin()), std::make_move_iterator(seeded.end()));
    sequences.insert(sequences.end(), std::make_move_iterator(unseeded.begin()), std::make_move_iterator(unseeded.end()));

    if (!class_mask_first && (model.classify || model.embed || model.depth || model.anomaly))
        sequences.push_back({ .model = std::move(model) });

    if (appearance) {
        ResolvedSequence tracker { .model = ModelStep { .track = appearance->appearance } };
        if (appearance->appearance->points.empty()) {
            const DetectFeaturesParams detect { .harris = appearance->harris, .peaks = appearance->peaks, .region = appearance->region };
            sequences.push_back({ .sequence = detect_features_chain(detect), .seed_only = true });
            tracker.seed_lane = sequences.size() - 1;
        }
        sequences.push_back(std::move(tracker));
    }

    return sequences;
}

} // namespace MayaFlux::Kinesis::Vision
