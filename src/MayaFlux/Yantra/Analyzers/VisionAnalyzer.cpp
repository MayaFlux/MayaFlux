#include "VisionAnalyzer.hpp"

#include "MayaFlux/Kinesis/Vision/VisionAssembly.hpp"
#include "MayaFlux/Yantra/Inference/WeightFile.hpp"

#include "MayaFlux/Kakshya/Source/TextureContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Kakshya/Utils/DataUtils.hpp"
#include "MayaFlux/Yantra/Executors/SharedSeries.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

namespace MayaFlux::Yantra {

namespace {

    struct TrackReducePC {
        uint32_t count;
        uint32_t tracked_only;
        uint32_t width;
        uint32_t height;
    };

    struct ExportReducePC {
        uint64_t records;
        uint32_t kind;
        uint32_t capacity;
        uint32_t filter_mode;
        uint32_t filter_id;
        uint32_t width;
        uint32_t height;
        glm::vec4 filter_bounds;
    };
    static_assert(sizeof(ExportReducePC) == 48);

    /**
     * @brief What track_reduce.comp and track_export_reduce.comp leave, as a summary.
     *
     * The position, velocity, bounds and speed are those of the tracks that are tracked, and the ages and the counts
     * those of every track.
     */
    [[nodiscard]] Kinesis::Vision::TrackObjectsAnalysis summarize_tracks(std::span<const float> raw)
    {
        Kinesis::Vision::TrackObjectsAnalysis result;
        if (raw.size() < 16 || raw[12] <= 0.0F)
            return result;

        const auto kept = static_cast<size_t>(std::lround(raw[12]));
        const auto moving = raw[13];
        if (moving > 0.0F) {
            result.centroid = { raw[0] / moving, raw[1] / moving };
            result.velocity = { raw[2] / moving, raw[3] / moving };
            result.bounds = { .min = { raw[4], raw[5] }, .max = { raw[6], raw[7] } };
            result.mean_speed_px = raw[11] / moving;
        }
        result.mean_age = raw[8] / raw[12];
        result.max_age = static_cast<uint32_t>(std::lround(raw[9]));
        result.tracked_count = static_cast<uint32_t>(std::lround(raw[10]));
        result.lost_count = static_cast<uint32_t>(kept) - result.tracked_count;
        return result;
    }

    /** @brief As summarize_tracks, for keypoints, which all count. */
    [[nodiscard]] Kinesis::Vision::DetectFeaturesAnalysis summarize_keypoints(std::span<const float> raw)
    {
        Kinesis::Vision::DetectFeaturesAnalysis result;
        if (raw.size() < 16 || raw[13] <= 0.0F)
            return result;

        const auto count = raw[13];
        result.centroid = { raw[0] / count, raw[1] / count };
        result.mean_response = raw[8] / count;
        result.bounds = { .min = { raw[4], raw[5] }, .max = { raw[6], raw[7] } };
        return result;
    }


    struct HistogramPC {
        uint32_t width;
        uint32_t height;
        uint32_t channels;
    };

    struct RegionSamplePC {
        uint32_t px, py, pw, ph;
    };

    struct ImageInputPC {
        uint32_t width;
        uint32_t height;
    };

    struct ClassImagePC {
        uint64_t scores;
        uint32_t out_w;
        uint32_t out_h;
        uint32_t grid_w;
        uint32_t grid_h;
        uint32_t tokens;
        uint32_t classes;
    };

    struct PlaneImagePC {
        uint64_t plane;
        uint32_t width;
        uint32_t height;
        uint32_t out_width;
        uint32_t out_height;
    };

    constexpr uint32_t k_model_input_binding = 2;
    constexpr uint32_t k_class_selection_binding = 3;

    /**
     * The size the learned model sees a frame at: the longer side near side pixels, each side a whole number
     * of patches, shrunk until the token count is one the model accepts.
     */
    [[nodiscard]] std::pair<uint32_t, uint32_t> fit_model_size(uint32_t width, uint32_t height, uint32_t side)
    {
        constexpr uint32_t patch = DinoV2Model::patch_size;
        const double scale = static_cast<double>(std::max<uint32_t>(side, patch)) / static_cast<double>(std::max(width, height));
        const auto snap = [&](uint32_t extent) {
            return std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(static_cast<double>(extent) * scale / patch))) * patch;
        };
        uint32_t out_w = snap(width);
        uint32_t out_h = snap(height);
        while (DinoV2Model::tokens(out_w, out_h) == 0 && (out_w > patch || out_h > patch)) {
            if (out_w >= out_h) {
                out_w -= patch;
            } else {
                out_h -= patch;
            }
        }
        return { out_w, out_h };
    }

    /** The best top_k classes of the scores, most likely first, with the probabilities a softmax over every class gives. */
    [[nodiscard]] Kinesis::Vision::ClassifyAnalysis classify_from(const std::vector<float>& scores, uint32_t top_k)
    {
        Kinesis::Vision::ClassifyAnalysis out;
        out.vocabulary = Kinesis::Vision::LabelVocabulary::ImageNet1k;
        if (scores.empty()) {
            return out;
        }
        const float peak = *std::ranges::max_element(scores);
        double total = 0.0;
        for (const float score : scores) {
            total += std::exp(static_cast<double>(score - peak));
        }
        std::vector<uint32_t> order(scores.size());
        std::iota(order.begin(), order.end(), 0U);
        const auto keep = static_cast<std::ptrdiff_t>(std::min<size_t>(top_k, order.size()));
        std::partial_sort(order.begin(), order.begin() + keep, order.end(),
            [&](uint32_t a, uint32_t b) { return scores[a] > scores[b] || (scores[a] == scores[b] && a < b); });
        for (std::ptrdiff_t i = 0; i < keep; ++i) {
            out.top.emplace_back(order[static_cast<size_t>(i)],
                static_cast<float>(std::exp(static_cast<double>(scores[order[static_cast<size_t>(i)]] - peak)) / total));
        }
        return out;
    }

    /** @brief An export buffer as a tensor of vec4 rows, held on the device. */
    [[nodiscard]] std::shared_ptr<Kakshya::TensorContainer> export_tensor(const SharedSlot& slot, std::string name)
    {
        const auto info = slot.info();
        if (!info)
            return nullptr;
        return shared_tensor(slot, { static_cast<uint64_t>(info->element_count / 4U), 4U }, std::move(name));
    }

    /** @brief Route one VisionResult into its matching VisionAnalysis field. */
    void collect_into(
        std::optional<std::vector<Kinesis::Vision::TrackResult>>& raw_tracks,
        std::optional<std::vector<Kinesis::Vision::Keypoint>>& raw_keypoints,
        std::optional<std::vector<Kinesis::Vision::Contour>>& raw_contours,
        std::vector<Kinesis::AABB2D>& raw_boxes,
        Kinesis::Vision::VisionAnalysis& analysis,
        const Kinesis::Vision::VisionResult& result)
    {
        if (const auto* found = std::get_if<std::shared_ptr<Kakshya::MeshAssemblyContainer>>(&result.structured)) {
            if (Kinesis::Vision::has_vision_source(*found, "tracks"))
                raw_tracks = Kinesis::Vision::vision_tracks(*found);

            if (Kinesis::Vision::has_vision_source(*found, "keypoints"))
                raw_keypoints = Kinesis::Vision::vision_keypoints(*found);

            if (Kinesis::Vision::has_vision_source(*found, "contours")) {
                raw_contours = Kinesis::Vision::vision_contours(*found);
                raw_boxes = result.component_boxes;
            }
        }

        if (result.flow) {
            analysis.estimate_motion = Kakshya::TextureContainer::holding(result.flow);
            analysis.motion_activity = result.motion_energy;
        }

        if (result.images.canny)
            analysis.detect_edges = Kakshya::TextureContainer::holding(result.images.canny);

        if (result.images.class_map)
            analysis.class_map = Kakshya::TextureContainer::holding(result.images.class_map);

        if (result.images.depth)
            analysis.depth = Kakshya::TextureContainer::holding(result.images.depth);

        if (result.images.anomaly) {
            analysis.anomaly = Kakshya::TextureContainer::holding(result.images.anomaly);
            analysis.anomaly_peak = result.anomaly_peak;
        }

        if (result.class_scores)
            analysis.class_scores = result.class_scores;

        if (result.classify)
            analysis.classify = result.classify;

        if (result.embed)
            analysis.embed = result.embed;
    }

} // namespace

VisionAnalyzer::VisionAnalyzer(VisionAnalyzerConfig config)
{
    set_config(std::move(config));
}

VisionAnalyzer::~VisionAnalyzer()
{
    drain_model();
    auto& loom = Portal::Graphics::get_texture_manager();
    loom.release_image(m_frame_cache.image);
}

void VisionAnalyzer::drain_model()
{
    if (m_track_pending) {
        while (!m_tracker->ready()) {
            std::this_thread::yield();
        }
        static_cast<void>(m_tracker->collect());
        m_track_pending = false;
    }
    if (!m_model_pending) {
        return;
    }
    while (!m_model->ready()) {
        std::this_thread::yield();
    }
    static_cast<void>(m_model->finish());
    m_model_pending = false;
}

void VisionAnalyzer::abandon()
{
    if (!m_run.active)
        return;
    drain_model();
    for (const auto& executor : m_executors) {
        if (executor && executor->is_suspended())
            executor->reset();
    }
    m_run = {};
}

void VisionAnalyzer::reset()
{
    drain_model();
    for (const auto& executor : m_executors) {
        if (executor)
            executor->reset();
    }
    if (m_tracker) {
        m_tracker->reset();
    }
    m_forget_baseline = true;
    m_track_points.clear();
    m_track_trial = 0;
    m_run = {};
    m_results = std::make_shared<const std::vector<Kinesis::Vision::VisionResult>>();
}

VisionGpuExecutor* VisionAnalyzer::get_executor() const
{
    if (m_label_lane < m_executors.size() && m_executors[m_label_lane])
        return m_executors[m_label_lane].get();
    return m_executors.empty() ? nullptr : m_executors.front().get();
}

Kinesis::Vision::TrackObjectsAnalysis VisionAnalyzer::reduce_tracks(
    const std::vector<Kinesis::Vision::TrackResult>& tracks, uint32_t w, uint32_t h)
{
    Kinesis::Vision::TrackObjectsAnalysis result;

    if (tracks.empty())
        return result;

    std::vector<float> track_data;
    track_data.reserve(tracks.size() * 4);
    std::vector<float> extra_data;
    extra_data.reserve(tracks.size() * 2);
    for (const auto& t : tracks) {
        track_data.push_back(t.position.x);
        track_data.push_back(t.position.y);
        track_data.push_back(t.previous.x);
        track_data.push_back(t.previous.y);
        extra_data.push_back(static_cast<float>(t.age));
        extra_data.push_back(t.tracked ? 1.0F : 0.0F);
    }

    if (!m_track_reducer) {
        m_track_reducer = std::make_shared<ShaderExecutionContext<>>(
            GpuComputeConfig {
                .shader_path = "track_reduce.comp.spv",
                .workgroup_size = { 256, 1, 1 },
                .push_constant_size = sizeof(TrackReducePC) });
    }

    m_track_reducer->input(0, track_data)
        .output(1, 4 * sizeof(glm::vec4))
        .input(2, extra_data)
        .push(TrackReducePC { .count = static_cast<uint32_t>(tracks.size()), .tracked_only = 1U, .width = w, .height = h });

    const auto output = m_track_reducer->execute(Datum<std::vector<Kakshya::DataVariant>> {}, ExecutionContext {});
    const auto raw = ShaderExecutionContext<>::read_output<float>(output, 1);

    return summarize_tracks(raw);
}

std::vector<float> VisionAnalyzer::reduce_export(
    size_t lane, bool tracks, uint32_t mode, uint32_t id, const glm::vec4& bounds, uint32_t w, uint32_t h)
{
    if (lane >= m_executors.size() || !m_executors[lane])
        return {};
    auto& executor = *m_executors[lane];
    const auto info = (tracks ? executor.track_export() : executor.keypoint_export()).info();
    if (!info)
        return {};

    if (!m_export_reducer) {
        m_reduce_recording = std::make_shared<GpuDispatchRecorder>(true);
        m_export_reducer = std::make_shared<ShaderExecutionContext<>>(
            GpuComputeConfig {
                .shader_path = "track_export_reduce.comp.spv",
                .workgroup_size = { 256, 1, 1 },
                .push_constant_size = sizeof(ExportReducePC) });
        m_export_reducer->set_recording(m_reduce_recording);
    }

    const uint64_t address = tracks
        ? executor.hand_over_track_export(*m_reduce_recording)
        : executor.hand_over_keypoint_export(*m_reduce_recording);
    if (address == 0)
        return {};

    const size_t rows = info->element_count / 4U;
    const auto capacity = static_cast<uint32_t>(rows == 0 ? 0 : (tracks ? (rows - 1U) / 2U : rows - 1U));

    const std::vector<uint32_t> one_group(256, 0U);
    m_export_reducer->input(0, one_group, GpuBufferBinding::ElementType::UINT32)
        .output(1, 4 * sizeof(glm::vec4))
        .push(ExportReducePC { .records = address, .kind = tracks ? 0U : 1U, .capacity = capacity, .filter_mode = mode, .filter_id = id, .width = w, .height = h, .filter_bounds = bounds });

    const auto output = m_export_reducer->execute(Datum<std::vector<Kakshya::DataVariant>> {}, ExecutionContext {});
    return ShaderExecutionContext<>::read_output<float>(output, 1);
}

std::optional<Kinesis::Vision::TrackObjectsAnalysis> VisionAnalyzer::reduce_exported_tracks(size_t lane, uint32_t w, uint32_t h)
{
    const auto& subject = config<VisionAnalyzerConfig>().context.track_objects;
    uint32_t mode = 0;
    uint32_t id = 0;
    glm::vec4 bounds { 0.0F };
    if (subject && subject->subject_track_id) {
        mode = 1;
        id = *subject->subject_track_id;
    } else if (subject && subject->subject_bounds) {
        const auto& box = *subject->subject_bounds;
        mode = 2;
        bounds = { box.min, box.max };
    }

    const auto raw = reduce_export(lane, true, mode, id, bounds, w, h);
    if (raw.size() < 16)
        return std::nullopt;
    return summarize_tracks(raw);
}

std::optional<Kinesis::Vision::DetectFeaturesAnalysis> VisionAnalyzer::reduce_exported_keypoints(size_t lane)
{
    const auto& box = config<VisionAnalyzerConfig>().context.detect_features_bounds;
    const auto raw = reduce_export(lane, false, box ? 2U : 0U, 0, box ? glm::vec4 { box->min, box->max } : glm::vec4 { 0.0F }, 1U, 1U);
    if (raw.size() < 16)
        return std::nullopt;
    return summarize_keypoints(raw);
}

Kinesis::Vision::DetectFeaturesAnalysis VisionAnalyzer::reduce_keypoints(
    const std::vector<Kinesis::Vision::Keypoint>& keypoints)
{
    Kinesis::Vision::DetectFeaturesAnalysis result;

    if (keypoints.empty())
        return result;

    std::vector<float> point_data;
    point_data.reserve(keypoints.size() * 4);
    std::vector<float> extra_data;
    extra_data.reserve(keypoints.size() * 2);
    for (const auto& k : keypoints) {
        point_data.push_back(k.position.x);
        point_data.push_back(k.position.y);
        point_data.push_back(k.position.x);
        point_data.push_back(k.position.y);
        extra_data.push_back(k.response);
        extra_data.push_back(0.0F);
    }

    if (!m_track_reducer) {
        m_track_reducer = std::make_shared<ShaderExecutionContext<>>(
            GpuComputeConfig {
                .shader_path = "track_reduce.comp.spv",
                .workgroup_size = { 256, 1, 1 },
                .push_constant_size = sizeof(TrackReducePC) });
    }

    m_track_reducer->input(0, point_data)
        .output(1, 4 * sizeof(glm::vec4))
        .input(2, extra_data)
        .push(TrackReducePC { .count = static_cast<uint32_t>(keypoints.size()), .tracked_only = 0U, .width = 1U, .height = 1U });

    const auto output = m_track_reducer->execute(Datum<std::vector<Kakshya::DataVariant>> {}, ExecutionContext {});
    const auto raw = ShaderExecutionContext<>::read_output<float>(output, 1);

    return summarize_keypoints(raw);
}

std::vector<Kakshya::SpatialAttribute> VisionAnalyzer::compute_shapes(
    std::span<const Kinesis::AABB2D> boxes,
    std::span<const Kinesis::Vision::Contour> contours,
    uint32_t w, uint32_t h)
{
    const auto n = boxes.size();
    if (n == 0)
        return {};

    std::vector<float> compactness(n, 0.0F);
    std::vector<float> aspect(n, 0.0F);
    std::vector<float> distance(n, 0.0F);
    const auto values = [&] {
        return std::vector<Kakshya::SpatialAttribute> {
            { .name = "compactness", .scope = Kakshya::SpatialScope::Uniform, .values = std::move(compactness) },
            { .name = "aspect_ratio", .scope = Kakshya::SpatialScope::Uniform, .values = std::move(aspect) },
            { .name = "neighbor_distance_px", .scope = Kakshya::SpatialScope::Uniform, .values = std::move(distance) },
        };
    };

    const auto fw = static_cast<float>(w);
    const auto fh = static_cast<float>(h);

    std::vector<float> element_data;
    element_data.reserve(n * 4);
    std::vector<float> centroid_data;
    centroid_data.reserve(n * 2);

    for (size_t i = 0; i < n; ++i) {
        const auto& b = boxes[i];
        const auto it = std::ranges::find_if(contours,
            [label = static_cast<uint32_t>(i + 1)](const auto& c) { return c.label_id == label; });
        const float area_px = (it != contours.end()) ? it->area * fw * fh : 0.0F;
        const float perimeter_px = (it != contours.end()) ? it->perimeter : 0.0F;
        element_data.push_back(area_px);
        element_data.push_back(perimeter_px);
        element_data.push_back(b.width() * fw);
        element_data.push_back(b.height() * fh);

        centroid_data.push_back(b.center().x * fw);
        centroid_data.push_back(b.center().y * fh);
    }

    if (!m_shape_ctx) {
        m_shape_ctx = std::make_shared<ShaderExecutionContext<>>(
            GpuComputeConfig {
                .shader_path = "element_shape.comp.spv",
                .workgroup_size = { 256, 1, 1 },
                .push_constant_size = sizeof(TrackReducePC) });
    }
    m_shape_ctx->input(0, element_data)
        .output(1, n * sizeof(glm::vec2))
        .push(TrackReducePC { .count = static_cast<uint32_t>(n) });

    const auto shape_output = m_shape_ctx->execute(Datum<std::vector<Kakshya::DataVariant>> {}, ExecutionContext {});
    const auto shape_raw = ShaderExecutionContext<>::read_output<float>(shape_output, 1);
    for (size_t i = 0; i < n && (i + 1) * 2 <= shape_raw.size(); ++i) {
        compactness[i] = shape_raw[i * 2];
        aspect[i] = shape_raw[i * 2 + 1];
    }

    if (n < 2)
        return values();

    if (!m_neighbor_ctx) {
        m_neighbor_ctx = std::make_shared<ShaderExecutionContext<>>(
            GpuComputeConfig {
                .shader_path = "nearest_neighbor.comp.spv",
                .workgroup_size = { 256, 1, 1 },
                .push_constant_size = sizeof(TrackReducePC) });
    }
    m_neighbor_ctx->input(0, centroid_data)
        .output(1, n * sizeof(float))
        .push(TrackReducePC { .count = static_cast<uint32_t>(n) });

    const auto dist_output = m_neighbor_ctx->execute(Datum<std::vector<Kakshya::DataVariant>> {}, ExecutionContext {});
    const auto dist_raw = ShaderExecutionContext<>::read_output<float>(dist_output, 1);
    for (size_t i = 0; i < n && i < dist_raw.size(); ++i)
        distance[i] = dist_raw[i];

    return values();
}

Kinesis::Vision::MeasureAppearanceAnalysis VisionAnalyzer::measure_appearance(
    const Kinesis::Vision::VisionResult& result,
    const std::shared_ptr<Core::VKImage>& gray,
    uint32_t w, uint32_t h)
{
    Kinesis::Vision::MeasureAppearanceAnalysis out;

    if (result.images.sobel)
        out.gradient = sample_full_frame(result.images.sobel, w, h);

    if (gray) {
        out.histogram = compute_histogram(gray, w, h);
        out.mean_brightness = compute_mean_brightness(out.histogram);
    }

    return out;
}

std::vector<Kakshya::SpatialAttribute> VisionAnalyzer::compute_classes(
    size_t count,
    const std::shared_ptr<Core::VKImage>& class_map,
    Kinesis::Vision::LabelVocabulary vocabulary)
{
    auto* executor = get_executor();
    if (!executor || !class_map || count == 0)
        return {};

    const auto found = executor->label_classes(class_map, static_cast<uint32_t>(count),
        Kinesis::Vision::label_count(vocabulary), class_map->get_width(), class_map->get_height());
    if (found.size() != count)
        return {};

    std::vector<uint32_t> ids;
    std::vector<float> confidences;
    ids.reserve(found.size());
    confidences.reserve(found.size());
    for (const auto& [label, confidence] : found) {
        ids.push_back(label);
        confidences.push_back(confidence);
    }

    return {
        { .name = "class_id", .scope = Kakshya::SpatialScope::Uniform, .values = std::move(ids) },
        { .name = "class_confidence", .scope = Kakshya::SpatialScope::Uniform, .values = std::move(confidences) },
    };
}

Kinesis::Vision::FieldSample VisionAnalyzer::sample_full_frame(
    const std::shared_ptr<Core::VKImage>& image, uint32_t w, uint32_t h)
{
    if (!m_gradient_sample_ctx) {
        m_gradient_sample_ctx = std::make_shared<TextureExecutionContext>(
            GpuComputeConfig {
                .shader_path = "region_sample.comp.spv",
                .workgroup_size = { 256, 1, 1 },
                .push_constant_size = sizeof(RegionSamplePC) },
            Portal::Graphics::ImageFormat::RGBA8,
            TextureExecutionContext::OutputMode::SCALAR,
            1,
            std::vector<GpuBufferBinding> {
                { .set = 0, .binding = 2, .direction = GpuBufferBinding::Direction::OUTPUT, .element_type = GpuBufferBinding::ElementType::FLOAT32 } });
    }

    auto& relay = Portal::Graphics::get_command_relay();

    m_gradient_sample_ctx->stage_image(image);
    m_gradient_sample_ctx->set_push_constants(RegionSamplePC { .px = 0, .py = 0, .pw = w, .ph = h });
    m_gradient_sample_ctx->set_output_size(2, 3 * sizeof(glm::vec4));
    m_gradient_sample_ctx->set_output_dimensions(1, 1);

    const auto point = m_gradient_sample_ctx->dispatch_async({});
    m_gradient_sample_ctx->clear_output_dimensions();
    relay.wait_for(point);

    const auto gpu_result = m_gradient_sample_ctx->collect_result();

    Kinesis::Vision::FieldSample out;
    if (auto it = gpu_result.aux.find(2); it != gpu_result.aux.end() && it->second.size() >= 3 * sizeof(glm::vec4)) {
        std::array<glm::vec4, 3> raw {};
        std::memcpy(raw.data(), it->second.data(), sizeof(raw));
        out.mean = raw[0];
        out.min_val = raw[1];
        out.max_val = raw[2];
    }
    return out;
}

std::array<uint32_t, 256> VisionAnalyzer::compute_histogram(
    const std::shared_ptr<Core::VKImage>& image, uint32_t w, uint32_t h)
{
    if (!m_histogram_ctx) {
        m_histogram_ctx = std::make_shared<TextureExecutionContext>(
            GpuComputeConfig {
                .shader_path = "otsu_histogram.comp.spv",
                .workgroup_size = { 8, 8, 1 },
                .push_constant_size = sizeof(HistogramPC) },
            Portal::Graphics::ImageFormat::RGBA8,
            TextureExecutionContext::OutputMode::SCALAR,
            1,
            std::vector<GpuBufferBinding> {
                { .set = 0, .binding = 3, .direction = GpuBufferBinding::Direction::INPUT_OUTPUT, .element_type = GpuBufferBinding::ElementType::UINT32 } },
            GpuBufferBinding::ElementType::IMAGE_STORAGE);
    }

    m_histogram_ctx->ensure_shared_buffer(0, 3, 768, GpuBufferBinding::ElementType::UINT32,
        Portal::Graphics::BufferUsageHint::COMPUTE);

    const std::array<uint32_t, 768> zero {};
    m_histogram_ctx->upload_shared_raw(0, 3, reinterpret_cast<const uint8_t*>(zero.data()), sizeof(zero));

    m_histogram_ctx->stage_image(image);
    m_histogram_ctx->set_push_constants(HistogramPC { .width = w, .height = h, .channels = 0 });
    m_histogram_ctx->set_output_dimensions(w, h);

    auto& relay = Portal::Graphics::get_command_relay();
    const auto point = m_histogram_ctx->dispatch_async({});
    m_histogram_ctx->clear_output_dimensions();
    relay.wait_for(point);

    std::array<uint32_t, 256> histogram {};
    m_histogram_ctx->download_shared(0, 3, histogram.data(), sizeof(histogram));
    return histogram;
}

float VisionAnalyzer::compute_mean_brightness(const std::array<uint32_t, 256>& histogram)
{
    if (!m_brightness_reducer) {
        m_brightness_reducer = std::make_shared<ShaderExecutionContext<>>(
            GpuComputeConfig {
                .shader_path = "histogram_reduce.comp.spv",
                .workgroup_size = { 256, 1, 1 },
                .push_constant_size = 0 });
    }

    const std::vector<uint32_t> hist_vec(histogram.begin(), histogram.end());
    m_brightness_reducer->input(0, hist_vec, GpuBufferBinding::ElementType::UINT32)
        .output(1, sizeof(float));

    const auto output = m_brightness_reducer->execute(Datum<std::vector<Kakshya::DataVariant>> {}, ExecutionContext {});
    const auto raw = ShaderExecutionContext<>::read_output<float>(output, 1);
    return raw.empty() ? 0.0F : raw[0];
}

Kinesis::Vision::VisionAnalysis VisionAnalyzer::analyze_vision(
    const std::shared_ptr<Kakshya::SignalSourceContainer>& source,
    size_t index)
{
    const auto texture = std::dynamic_pointer_cast<Kakshya::TextureContainer>(source);
    const size_t layer = texture && texture->get_layer_count() > 1 ? index : 0;
    const auto image = Kakshya::to_image(source, layer);
    if (!image)
        return {};

    auto analysis = analyze_resolved(image);
    if (texture)
        analysis.layer = layer;
    return analysis;
}

Kinesis::Vision::VisionAnalysis VisionAnalyzer::analyze_vision(
    const std::shared_ptr<Core::VKImage>& image)
{
    if (!image)
        return {};
    return analyze_resolved(image);
}

std::optional<Kinesis::Vision::VisionAnalysis> VisionAnalyzer::advance(
    const std::shared_ptr<Core::VKImage>& image)
{
    if (!m_run.active) {
        if (!image)
            return std::nullopt;

        m_frame = hold_frame(image);
        if (!m_frame)
            return std::nullopt;
        m_frame_held = Kakshya::TextureContainer::holding(m_frame, std::move(m_frame_held));

        m_run.resolved = Kinesis::Vision::resolve(config<VisionAnalyzerConfig>().effective_query());
        for (auto& entry : m_run.resolved) {
            for (auto& step : entry.sequence.steps) {
                if (step.op == Kinesis::Vision::VisionOp::TrackKeypoints
                    || step.op == Kinesis::Vision::VisionOp::OpticalFlowDense)
                    step.deferred = true;
            }
        }

        m_run.results.clear();
        m_run.results.reserve(m_run.resolved.size());
        m_run.w = m_frame->get_width();
        m_run.h = m_frame->get_height();
        m_run.active = true;
        m_label_lane = 0;
    }

    while (m_run.results.size() < m_run.resolved.size()) {
        const size_t lane = m_run.results.size();
        if (!run_lane(lane, m_run.resolved, m_run.results, m_frame, false))
            return std::nullopt;
        const bool skipped = m_run.resolved[lane].seed_only
            && std::holds_alternative<std::monostate>(m_run.results[lane].structured);
        if (!skipped)
            break;
    }

    if (m_run.results.size() < m_run.resolved.size())
        return std::nullopt;

    m_run.active = false;
    auto analysis = assemble(m_run.resolved, m_run.results, m_run.w, m_run.h);
    m_results = std::make_shared<const std::vector<Kinesis::Vision::VisionResult>>(std::move(m_run.results));
    return analysis;
}

std::shared_ptr<Core::VKImage> VisionAnalyzer::hold_frame(const std::shared_ptr<Core::VKImage>& image)
{
    auto& loom = Portal::Graphics::TextureLoom::instance();
    auto held = loom.acquire_cached_image(m_frame_cache, {
                                                             .width = image->get_width(),
                                                             .height = image->get_height(),
                                                             .format = Portal::Graphics::ImageFormat::RGBA32F,
                                                             .kind = Portal::Graphics::ImageKey::Kind::STORAGE_2D,
                                                         });

    constexpr auto filter = Portal::Graphics::FilterMode::NEAREST;
    const auto fail = [this, &image](const char* reason) -> std::shared_ptr<Core::VKImage> {
        if (!m_hold_failing) {
            MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                "VisionAnalyzer: advance() cannot copy a {}x{} frame: {}",
                image->get_width(), image->get_height(), reason);
            m_hold_failing = true;
        }
        return nullptr;
    };

    if (!held)
        return fail("no cached image for the frame's size");
    if (!loom.can_blit(image, held, filter))
        return fail("the device cannot blit the frame");
    if (!loom.blit_layer(image, held, { .filter = filter }))
        return fail("the copy failed");

    m_hold_failing = false;
    return held;
}

Kinesis::Vision::VisionAnalysis VisionAnalyzer::analyze_resolved(
    const std::shared_ptr<Core::VKImage>& image)
{
    const auto resolved = Kinesis::Vision::resolve(config<VisionAnalyzerConfig>().effective_query());

    std::vector<Kinesis::Vision::VisionResult> results;
    results.reserve(resolved.size());
    m_label_lane = 0;

    for (size_t lane = 0; lane < resolved.size(); ++lane) {
        if (!run_lane(lane, resolved, results, image))
            results.emplace_back();
    }

    auto analysis = assemble(resolved, results, image->get_width(), image->get_height());
    m_results = std::make_shared<const std::vector<Kinesis::Vision::VisionResult>>(std::move(results));
    return analysis;
}

bool VisionAnalyzer::run_model_lane(
    const Kinesis::Vision::ModelStep& step,
    std::vector<Kinesis::Vision::VisionResult>& results,
    const std::shared_ptr<Core::VKImage>& image,
    bool wait)
{
    using Kinesis::Vision::LabelVocabulary;
    const auto& settings = config<VisionAnalyzerConfig>();

    if (!m_model_pending) {
        ensure_model();
        if (step.classify && !m_model->has_head(LabelVocabulary::ImageNet1k))
            m_model->attach_head(LabelVocabulary::ImageNet1k, read_weight_file(settings.classifier_path, "VisionAnalyzer"));
        if (step.class_mask) {
            const auto vocabulary = step.class_mask->vocabulary;
            if (vocabulary == LabelVocabulary::ImageNet1k) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
                    std::source_location::current(), "VisionAnalyzer: a class mask needs a vocabulary of patch labels, Ade20k or Voc2012");
            }
            if (!m_model->has_head(vocabulary)) {
                m_model->attach_head(vocabulary,
                    read_weight_file(vocabulary == LabelVocabulary::Ade20k ? settings.ade20k_head_path : settings.voc2012_head_path, "VisionAnalyzer"));
            }
        }

        if (m_forget_baseline) {
            m_model->forget_baseline();
            m_forget_baseline = false;
        }
        if (step.anomaly && !m_model->learns_baseline()) {
            m_model->learn_baseline(step.anomaly->baseline_frames, step.anomaly->warmup_frames, step.anomaly->reach);
        }
        if (step.depth && !m_model->has_depth_head()) {
            m_model->attach_depth_head(read_weight_file(settings.depth_head_path, "VisionAnalyzer"),
                settings.min_depth, settings.max_depth);
        }

        const auto [model_w, model_h] = fit_model_size(image->get_width(), image->get_height(), settings.model_side);
        write_model_input(m_model_input, m_model_graphics, image, model_w, model_h);
        m_model_input->hand_over_shared(0, k_model_input_binding, *m_model->recording());

        if (!m_model->submit_resident(m_model_input->shared_buffer_address(0, k_model_input_binding), model_w, model_h))
            return false;
        m_model_w = model_w;
        m_model_h = model_h;
        m_model_pending = true;
    }

    if (!wait && !m_model->ready())
        return false;
    while (!m_model->ready())
        std::this_thread::yield();
    static_cast<void>(m_model->finish());
    m_model_pending = false;
    const auto departures = step.anomaly ? m_model->departures() : std::vector<float> {};
    m_model->hand_over_results(*m_model_graphics);

    Kinesis::Vision::VisionResult result;
    result.w = image->get_width();
    result.h = image->get_height();
    if (step.classify) {
        result.classify = classify_from(m_model->class_scores(), step.classify->top_k);
        result.classify->scores = shared_tensor(m_model->score_buffer(LabelVocabulary::ImageNet1k),
            { Kinesis::Vision::label_count(LabelVocabulary::ImageNet1k) }, "class_scores");
    }
    if (step.embed) {
        Kinesis::Vision::EmbedAnalysis embed;
        embed.embedding = Kakshya::TensorData::from_values<float>(m_model->embedding(), { 2ULL * m_model->width() }, "embedding");
        if (step.embed->keep_patches)
            embed.patches = shared_tensor(m_model->token_buffer(),
                { m_model->width(), DinoV2Model::tokens(m_model_w, m_model_h) }, "patches");
        embed.width = m_model->width();
        embed.grid_w = m_model->grid_width();
        embed.grid_h = m_model->grid_height();
        result.embed = std::move(embed);
    }
    if (step.class_mask) {
        const auto vocabulary = step.class_mask->vocabulary;
        result.images.class_map = class_map_for(*step.class_mask);
        result.class_scores = shared_tensor(m_model->score_buffer(vocabulary),
            { Kinesis::Vision::label_count(vocabulary), DinoV2Model::tokens(m_model_w, m_model_h) }, "class_scores");
    }
    if (step.depth) {
        result.images.depth = plane_image(m_depth_image, m_model->depth_buffer().address(),
            m_model->grid_width() * DinoV2Model::depth_upsample, m_model->grid_height() * DinoV2Model::depth_upsample);
    }
    if (!departures.empty()) {
        result.images.anomaly = plane_image(m_anomaly_image, m_model->departure_buffer().address(),
            m_model->grid_width(), m_model->grid_height());
        result.anomaly_peak = *std::ranges::max_element(departures);
    }
    if (step.class_mask || step.depth || !departures.empty()) {
        m_model_graphics->wait();
    } else {
        static_cast<void>(m_model_graphics->submit());
    }
    results.push_back(std::move(result));
    return true;
}

void VisionAnalyzer::ensure_model()
{
    if (!m_model_graphics)
        m_model_graphics = std::make_shared<GpuDispatchRecorder>(false);
    if (!m_model) {
        m_model = std::make_unique<DinoV2Model>(
            read_weight_file(config<VisionAnalyzerConfig>().weights_path, "VisionAnalyzer"));
        m_model->recording()->set_host_consumed();
    }
}

void VisionAnalyzer::write_model_input(std::shared_ptr<TextureExecutionContext>& context,
    const std::shared_ptr<GpuDispatchRecorder>& recording, const std::shared_ptr<Core::VKImage>& image,
    uint32_t width, uint32_t height)
{
    if (!context) {
        context = std::make_shared<TextureExecutionContext>(
            GpuComputeConfig {
                .shader_path = "nn_image_input.comp.spv",
                .workgroup_size = { 8, 8, 1 },
                .push_constant_size = sizeof(ImageInputPC) },
            Portal::Graphics::ImageFormat::RGBA8,
            TextureExecutionContext::OutputMode::SCALAR,
            1,
            std::vector<GpuBufferBinding> {
                { .set = 0, .binding = k_model_input_binding, .direction = GpuBufferBinding::Direction::INPUT_OUTPUT, .element_type = GpuBufferBinding::ElementType::FLOAT32 } });
        context->set_recording(recording);
    }
    context->ensure_shared_buffer(0, k_model_input_binding, 3ULL * width * height,
        GpuBufferBinding::ElementType::FLOAT32, Portal::Graphics::BufferUsageHint::COMPUTE);

    context->stage_image(image);
    context->set_push_constants(ImageInputPC { .width = width, .height = height });
    context->set_output_dimensions(width, height);

    static_cast<void>(context->dispatch_async({}));
    context->clear_output_dimensions();
}

bool VisionAnalyzer::run_track_lane(
    const Kinesis::Vision::AppearanceTrackParams& params,
    const Kinesis::Vision::VisionResult* seed,
    std::vector<Kinesis::Vision::VisionResult>& results,
    const std::shared_ptr<Core::VKImage>& image,
    bool wait)
{
    std::vector<Kinesis::Vision::TrackResult> tracks;

    if (!m_track_pending) {
        if (!m_tracker) {
            const auto& settings = config<VisionAnalyzerConfig>();
            m_track_trunk = std::make_unique<DinoV2Model>(read_weight_file(settings.weights_path, "VisionAnalyzer"));
            m_track_trunk->recording()->set_host_consumed();
            m_tracker = std::make_unique<TrackOnModel>(*m_track_trunk, read_weight_file(settings.tracker_path, "VisionAnalyzer"));
            m_track_points.clear();
        }

        const bool extends = params.points.size() >= m_track_points.size()
            && std::equal(m_track_points.begin(), m_track_points.end(), params.points.begin());
        const bool changed = params.points.empty()
            ? !m_track_points.empty()
            : !extends || (m_track_points.empty() && m_tracker->point_count() > 0);
        if (changed || (m_tracker->point_count() > 0 && params.support_grid != m_track_support)) {
            m_tracker->reset();
            m_track_points.clear();
            m_track_trial = 0;
        }
        if (m_tracker->point_count() == 0) {
            m_tracker->set_support_grid(params.support_grid);
            m_track_support = params.support_grid;
        }

        if (params.points.size() > m_track_points.size()) {
            const auto added = std::span(params.points).subspan(m_track_points.size());
            m_tracker->add_points(added);
            m_track_points.insert(m_track_points.end(), added.begin(), added.end());
        } else if (params.points.empty() && m_tracker->point_count() == 0 && seed) {
            const auto* held = std::get_if<std::shared_ptr<Kakshya::MeshAssemblyContainer>>(&seed->structured);
            if (held && Kinesis::Vision::has_vision_source(*held, "keypoints")) {
                auto strongest = Kinesis::Vision::vision_keypoints(*held);
                const auto kept = std::min<size_t>(strongest.size(), TrackOnModel::max_points);
                std::ranges::partial_sort(strongest, strongest.begin() + static_cast<std::ptrdiff_t>(kept),
                    std::ranges::greater {}, &Kinesis::Vision::Keypoint::response);
                std::vector<glm::vec2> found;
                found.reserve(kept);
                for (size_t i = 0; i < kept; ++i) {
                    found.push_back(strongest[i].position);
                }
                m_tracker->add_points(found);
                m_track_trial = params.confirm_after;
            }
        }

        if (m_tracker->point_count() > 0) {
            if (!m_track_input_recording)
                m_track_input_recording = std::make_shared<GpuDispatchRecorder>(false);
            write_model_input(m_track_input, m_track_input_recording, image,
                TrackOnModel::image_width, TrackOnModel::image_height);
            m_track_input->hand_over_shared(0, k_model_input_binding, *m_track_trunk->recording());
            m_track_pending = m_tracker->submit_resident(m_track_input->shared_buffer_address(0, k_model_input_binding));
        }
    }

    if (m_track_pending) {
        if (!wait && !m_tracker->ready())
            return false;
        while (!m_tracker->ready())
            std::this_thread::yield();
        tracks = m_tracker->collect(params.visibility_threshold).value_or(std::vector<Kinesis::Vision::TrackResult> {});
        m_track_pending = false;
        if (m_track_trial > 0 && !tracks.empty() && --m_track_trial == 0) {
            const auto visible = std::ranges::count_if(tracks, [](const auto& track) { return track.tracked; });
            if (static_cast<size_t>(visible) * 2 < tracks.size())
                m_tracker->reset();
        }
    }

    Kinesis::Vision::VisionResult result;
    result.w = image->get_width();
    result.h = image->get_height();
    auto found = Kinesis::Vision::make_vision_assembly();
    Kinesis::Vision::add_vision_tracks(*found, tracks);
    result.structured = std::move(found);
    results.push_back(std::move(result));
    return true;
}

std::shared_ptr<Core::VKImage> VisionAnalyzer::class_map_for(const Kinesis::Vision::ClassMaskParams& mask)
{
    const uint32_t classes = Kinesis::Vision::label_count(mask.vocabulary);
    auto& context = m_class_image[static_cast<size_t>(mask.vocabulary)];
    if (!context) {
        context = std::make_shared<TextureExecutionContext>(
            GpuComputeConfig {
                .shader_path = "nn_class_image.comp.spv",
                .workgroup_size = { 8, 8, 1 },
                .push_constant_size = sizeof(ClassImagePC) },
            std::vector<GpuBufferBinding> {
                { .set = 0, .binding = 0, .direction = GpuBufferBinding::Direction::OUTPUT, .element_type = GpuBufferBinding::ElementType::IMAGE_STORAGE },
                { .set = 0, .binding = k_class_selection_binding, .direction = GpuBufferBinding::Direction::INPUT, .element_type = GpuBufferBinding::ElementType::UINT32 } },
            TextureExecutionContext::OutputMode::IMAGE,
            Portal::Graphics::ImageFormat::RGBA32F);
        context->set_recording(m_model_graphics);
        context->ensure_shared_buffer(0, k_class_selection_binding, classes, GpuBufferBinding::ElementType::UINT32,
            Portal::Graphics::BufferUsageHint::COMPUTE);
    }

    std::vector<uint32_t> selected(classes, mask.classes.empty() ? 1U : 0U);
    for (const uint32_t chosen : mask.classes) {
        if (chosen < classes)
            selected[chosen] = 1U;
    }
    context->upload_shared_raw(0, k_class_selection_binding, reinterpret_cast<const uint8_t*>(selected.data()), selected.size() * sizeof(uint32_t));

    const uint32_t grid_w = m_model->grid_width();
    const uint32_t grid_h = m_model->grid_height();
    context->prepare_output_image(m_model_w, m_model_h);
    context->set_push_constants(ClassImagePC {
        .scores = m_model->score_buffer(mask.vocabulary).address(),
        .out_w = m_model_w,
        .out_h = m_model_h,
        .grid_w = grid_w,
        .grid_h = grid_h,
        .tokens = 1 + grid_w * grid_h,
        .classes = classes });
    context->set_output_dimensions(m_model_w, m_model_h);

    static_cast<void>(context->dispatch_async({}));
    context->clear_output_dimensions();

    return context->get_output_image(0);
}

std::shared_ptr<Core::VKImage> VisionAnalyzer::plane_image(std::shared_ptr<TextureExecutionContext>& context,
    uint64_t plane, uint32_t width, uint32_t height)
{
    if (!context) {
        context = std::make_shared<TextureExecutionContext>(
            GpuComputeConfig {
                .shader_path = "nn_plane_image.comp.spv",
                .workgroup_size = { 8, 8, 1 },
                .push_constant_size = sizeof(PlaneImagePC) },
            std::vector<GpuBufferBinding> {
                { .set = 0, .binding = 0, .direction = GpuBufferBinding::Direction::OUTPUT, .element_type = GpuBufferBinding::ElementType::IMAGE_STORAGE } },
            TextureExecutionContext::OutputMode::IMAGE,
            Portal::Graphics::ImageFormat::R32F);
        context->set_recording(m_model_graphics);
    }

    context->prepare_output_image(m_model_w, m_model_h);
    context->set_push_constants(PlaneImagePC {
        .plane = plane,
        .width = width,
        .height = height,
        .out_width = m_model_w,
        .out_height = m_model_h });
    context->set_output_dimensions(m_model_w, m_model_h);

    static_cast<void>(context->dispatch_async({}));
    context->clear_output_dimensions();

    return context->get_output_image(0);
}

bool VisionAnalyzer::run_lane(
    size_t lane,
    const std::vector<Kinesis::Vision::ResolvedSequence>& resolved,
    std::vector<Kinesis::Vision::VisionResult>& results,
    const std::shared_ptr<Core::VKImage>& image,
    bool wait)
{
    if (m_executors.size() < resolved.size())
        m_executors.resize(resolved.size());

    const auto& entry = resolved[lane];
    if (entry.seed_only && m_tracker && m_track_points.empty() && m_tracker->point_count() > 0) {
        results.emplace_back();
        return true;
    }
    if (entry.model && entry.model->track) {
        const auto* seed = entry.seed_lane < results.size() ? &results[entry.seed_lane] : nullptr;
        return run_track_lane(*entry.model->track, seed, results, image, wait);
    }
    if (entry.model)
        return run_model_lane(*entry.model, results, image, wait);

    auto& executor = m_executors[lane];
    if (!executor)
        executor = std::make_unique<VisionGpuExecutor>();

    if (std::ranges::any_of(entry.sequence.steps,
            [](const auto& step) { return step.op == Kinesis::Vision::VisionOp::ConnectedComponents; }))
        m_label_lane = lane;

    const auto seeded = entry.seed_field ? entry.seed_field(results[entry.seed_lane]) : nullptr;
    const auto& source = seeded ? seeded : image;
    auto result = executor->run(entry.sequence, source, source->get_width(), source->get_height());

    if (result.status != Kinesis::Vision::VisionStatus::COMPLETE)
        return false;

    results.push_back(std::move(result));
    return true;
}

Kinesis::Vision::VisionAnalysis VisionAnalyzer::assemble(
    const std::vector<Kinesis::Vision::ResolvedSequence>& resolved,
    const std::vector<Kinesis::Vision::VisionResult>& results,
    uint32_t w, uint32_t h)
{
    Kinesis::Vision::VisionAnalysis analysis;
    analysis.assembly = Kinesis::Vision::make_vision_assembly();
    std::optional<std::vector<Kinesis::Vision::TrackResult>> raw_tracks;
    std::optional<std::vector<Kinesis::Vision::Keypoint>> raw_keypoints;
    std::optional<std::vector<Kinesis::Vision::Contour>> raw_contours;
    std::vector<Kinesis::AABB2D> raw_boxes;

    for (size_t lane = 0; lane < results.size(); ++lane) {
        const auto& result = results[lane];
        const auto& entry = resolved[lane];
        if (entry.seed_only)
            continue;

        collect_into(raw_tracks, raw_keypoints, raw_contours, raw_boxes, analysis, result);

        if (result.images.sobel) {
            const auto& gray = result.gray || !entry.seed_field ? result.gray : results[entry.seed_lane].gray;
            analysis.measure_appearance = measure_appearance(result, gray, w, h);
        }
    }

    for (size_t lane = 0; lane < results.size() && lane < m_executors.size(); ++lane) {
        const auto& exported = results[lane].buffers;
        if (resolved[lane].seed_only || !exported.labels || !m_executors[lane])
            continue;
        analysis.label_map = shared_tensor(m_executors[lane]->label_buffer(),
            { exported.label_extent.y, exported.label_extent.x }, "labels");
    }

    std::optional<Kinesis::Vision::TrackObjectsAnalysis> exported_tracks;
    std::optional<Kinesis::Vision::DetectFeaturesAnalysis> exported_keypoints;
    for (size_t lane = 0; lane < results.size() && lane < m_executors.size(); ++lane) {
        if (resolved[lane].seed_only || !m_executors[lane])
            continue;
        const auto& exported = results[lane].buffers;
        if (exported.tracks) {
            analysis.track_export = export_tensor(m_executors[lane]->track_export(), "track_export");
            exported_tracks = reduce_exported_tracks(lane, w, h);
        }
        if (exported.keypoints) {
            analysis.keypoint_export = export_tensor(m_executors[lane]->keypoint_export(), "keypoint_export");
            exported_keypoints = reduce_exported_keypoints(lane);
        }
    }

    if (m_tracker && std::ranges::any_of(resolved, [](const auto& entry) { return entry.model && entry.model->track && !entry.seed_only; })) {
        for (uint32_t plane = 0; plane < TrackOnModel::feature_planes; ++plane) {
            if (auto features = m_tracker->feature_plane(plane))
                analysis.track_features.push_back(std::move(features));
        }
    }

    const auto& filtering = config<VisionAnalyzerConfig>().context;

    const auto latest = [&](std::string_view name) {
        for (size_t lane = results.size(); lane-- > 0;) {
            if (resolved[lane].seed_only)
                continue;
            const auto* found = std::get_if<std::shared_ptr<Kakshya::MeshAssemblyContainer>>(&results[lane].structured);
            if (found && Kinesis::Vision::has_vision_source(*found, name))
                return *found;
        }
        return std::shared_ptr<Kakshya::MeshAssemblyContainer> {};
    };

    if (raw_contours) {
        auto values = compute_shapes(raw_boxes, *raw_contours, w, h);

        const auto& find = config<VisionAnalyzerConfig>().query.find_elements;
        if (analysis.class_map && find && find->segmentation.space == Kinesis::Vision::SegmentationSpace::ClassMask) {
            auto classes = compute_classes(raw_boxes.size(), analysis.class_map->to_image(0), find->segmentation.classes.vocabulary);
            std::ranges::move(classes, std::back_inserter(values));
        }

        Kinesis::Vision::add_vision_boxes(*analysis.assembly, raw_boxes, std::move(values));
        Kinesis::Vision::add_vision_sources(*analysis.assembly, latest("contours"));
    }

    if (raw_keypoints) {
        if (filtering.detect_features_bounds) {
            const auto& bounds = *filtering.detect_features_bounds;
            std::erase_if(*raw_keypoints, [&](const auto& k) { return !bounds.contains(k.position); });
            Kinesis::Vision::add_vision_keypoints(*analysis.assembly, *raw_keypoints);
        } else {
            Kinesis::Vision::add_vision_sources(*analysis.assembly, latest("keypoints"));
        }
        analysis.detect_features = exported_keypoints ? *exported_keypoints : reduce_keypoints(*raw_keypoints);
    }

    if (raw_tracks) {
        const auto& ctx = filtering.track_objects;
        const bool subject = ctx && (ctx->subject_track_id || ctx->subject_bounds);
        if (subject && ctx->subject_track_id) {
            const auto id = *ctx->subject_track_id;
            std::erase_if(*raw_tracks, [&](const auto& t) { return t.id != id; });
        } else if (subject) {
            const auto& bounds = *ctx->subject_bounds;
            std::erase_if(*raw_tracks, [&](const auto& t) { return !bounds.contains(t.position); });
        }
        analysis.track_objects = exported_tracks ? *exported_tracks : reduce_tracks(*raw_tracks, w, h);
        if (subject)
            Kinesis::Vision::add_vision_tracks(*analysis.assembly, *raw_tracks);
        else
            Kinesis::Vision::add_vision_sources(*analysis.assembly, latest("tracks"));
    }

    return analysis;
}

VisionAnalyzer::output_type VisionAnalyzer::analyze_implementation(const input_type& input)
{
    Kinesis::Vision::VisionAnalysis analysis;
    if (input.data) {
        analysis = analyze_vision(input.data, config<VisionAnalyzerConfig>().frame_index);
    } else {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "VisionAnalyzer: missing container");
        output_type output;
        output.metadata = input.metadata;
        output.facets = input.facets;
        return output;
    }

    output_type output = analysis.assembly ? output_type { analysis.assembly } : output_type {};
    output.metadata = input.metadata;
    output.facets = input.facets;
    if (input.data)
        output.set_container(input.data);
    output.facets.set(std::move(analysis));
    return output;
}

} // namespace MayaFlux::Yantra
