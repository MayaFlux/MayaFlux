#include "PoseAnalyzer.hpp"

#include "MayaFlux/Kinesis/Vision/VisionAssembly.hpp"
#include "MayaFlux/Yantra/Inference/WeightFile.hpp"

#include "MayaFlux/Kakshya/Source/TextureContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Yantra/Executors/SharedSeries.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Kinesis::AABB2D;
    using Kinesis::Vision::VisionAnalysis;

    struct PoseCropPC {
        glm::vec2 origin;
        glm::vec2 pitch;
        uint32_t width;
        uint32_t height;
        uint32_t offset;
    };

    constexpr uint32_t k_crop_binding = 2;
    constexpr size_t k_crop_floats = 3ULL * VitPoseModel::input_width * VitPoseModel::input_height;

    [[nodiscard]] std::vector<AABB2D> offered_boxes(const VisionAnalysis& analysis)
    {
        if (auto boxes = Kinesis::Vision::vision_boxes(analysis.assembly); !boxes.empty()) {
            std::ranges::stable_sort(boxes, std::ranges::greater {}, &AABB2D::area);
            return boxes;
        }
        if (analysis.track_objects && !Kinesis::Vision::vision_tracks(analysis.assembly).empty()) {
            return { analysis.track_objects->bounds };
        }
        return {};
    }

}

PoseAnalyzer::PoseAnalyzer(PoseAnalyzerConfig config)
{
    set_config(std::move(config));
}

PoseAnalyzer::~PoseAnalyzer()
{
    drain();
}

void PoseAnalyzer::drain()
{
    if (!m_pending) {
        return;
    }
    while (!m_model->ready()) {
        std::this_thread::yield();
    }
    static_cast<void>(m_model->collect());
    m_pending.reset();
}

void PoseAnalyzer::reset()
{
    drain();
    m_follower.reset();
}

void PoseAnalyzer::start(const std::shared_ptr<Core::VKImage>& image, VisionAnalysis analysis)
{
    Run run { .analysis = std::move(analysis), .settings = config<PoseAnalyzerConfig>(),
        .frame = { image->get_width(), image->get_height() } };

    if (!m_model) {
        const auto weights = read_weight_file(run.settings.weights_path, "PoseAnalyzer");
        std::optional<Kakshya::TensorSet> wholebody;
        if (!run.settings.wholebody_head_path.empty()) {
            wholebody = read_weight_file(run.settings.wholebody_head_path, "PoseAnalyzer");
        }
        m_model = std::make_unique<VitPoseModel>(weights, wholebody ? &*wholebody : nullptr);
        m_model->recording()->set_host_consumed();
    }

    const auto offered = run.settings.from_analysis ? offered_boxes(run.analysis) : std::vector<AABB2D> {};
    run.candidates = m_follower.choose(run.settings.boxes, offered, run.frame, run.settings.max_people);
    const auto people = static_cast<uint32_t>(run.candidates.size());

    uint64_t crops = 0;
    if (people > 0) {
        if (!m_crop) {
            m_crop_recording = std::make_shared<GpuDispatchRecorder>(false);
            m_crop = std::make_shared<TextureExecutionContext>(
                GpuComputeConfig {
                    .shader_path = "vision_pose_crop.comp.spv",
                    .workgroup_size = { 8, 8, 1 },
                    .push_constant_size = sizeof(PoseCropPC) },
                Portal::Graphics::ImageFormat::RGBA8,
                TextureExecutionContext::OutputMode::SCALAR,
                1,
                std::vector<GpuBufferBinding> {
                    { .set = 0, .binding = k_crop_binding, .direction = GpuBufferBinding::Direction::INPUT_OUTPUT, .element_type = GpuBufferBinding::ElementType::FLOAT32 } });
            m_crop->set_recording(m_crop_recording);
        }
        m_crop->ensure_shared_buffer(0, k_crop_binding, k_crop_floats * people,
            GpuBufferBinding::ElementType::FLOAT32, Portal::Graphics::BufferUsageHint::COMPUTE);

        constexpr glm::vec2 last { VitPoseModel::input_width - 1, VitPoseModel::input_height - 1 };
        run.crops.reserve(people);
        for (uint32_t person = 0; person < people; ++person) {
            const auto crop = Kinesis::Vision::pose_crop(run.candidates[person].box, run.frame);
            run.crops.push_back(crop);
            m_crop->stage_image(image);
            m_crop->set_push_constants(PoseCropPC {
                .origin = crop.centre - crop.size * 0.5F,
                .pitch = crop.size / last,
                .width = VitPoseModel::input_width,
                .height = VitPoseModel::input_height,
                .offset = static_cast<uint32_t>(person * k_crop_floats) });
            m_crop->set_output_dimensions(VitPoseModel::input_width, VitPoseModel::input_height);
            static_cast<void>(m_crop->dispatch_async({}));
            m_crop->clear_output_dimensions();
        }
        m_crop->hand_over_shared(0, k_crop_binding, *m_model->recording());
        crops = m_crop->shared_buffer_address(0, k_crop_binding);
    }

    static_cast<void>(m_model->submit_resident(crops, people));
    m_pending = std::move(run);
}

Kinesis::Vision::VisionAnalysis PoseAnalyzer::finish()
{
    const auto read = m_model->collect().value_or(std::vector<VitPoseModel::Joints> {});
    auto run = std::move(*m_pending);
    m_pending.reset();

    const size_t joints = m_model->joint_count();
    std::vector<Kakshya::SpatialData> found;
    found.reserve(read.size());
    for (size_t person = 0; person < read.size() && person < run.crops.size(); ++person) {
        std::vector<glm::vec3> placed;
        placed.reserve(read[person].size());
        for (const glm::vec3& value : read[person]) {
            placed.emplace_back(Kinesis::Vision::pose_to_frame(run.crops[person], { value.x, value.y }, run.frame), value.z);
        }
        found.push_back(Kinesis::Vision::person_data(placed, run.settings.min_confidence));
    }

    const auto people = m_follower.accept(run.candidates, found, run.settings.min_joints, run.settings.follow_margin);
    run.analysis.assembly = Kinesis::Vision::without_vision_poses(run.analysis.assembly);
    Kinesis::Vision::add_vision_poses(*run.analysis.assembly, people);
    std::shared_ptr<Kakshya::TensorContainer> heatmaps;
    if (!read.empty()) {
        heatmaps = shared_tensor(m_model->heatmap_buffer(),
            { read.size(), joints, VitPoseModel::heatmap_height, VitPoseModel::heatmap_width }, "heatmaps");
    }
    run.analysis.pose = Kinesis::Vision::PoseAnalysis { .motion = {}, .frame_size = run.frame, .heatmaps = std::move(heatmaps) };
    return std::move(run.analysis);
}

Kinesis::Vision::VisionAnalysis PoseAnalyzer::analyze_pose(const std::shared_ptr<Core::VKImage>& image, VisionAnalysis analysis)
{
    if (!image) {
        return analysis;
    }
    drain();
    start(image, std::move(analysis));
    while (!m_model->ready()) {
        std::this_thread::yield();
    }
    return finish();
}

std::optional<Kinesis::Vision::VisionAnalysis> PoseAnalyzer::advance(
    const std::shared_ptr<Core::VKImage>& image, const VisionAnalysis& analysis)
{
    if (!m_pending) {
        if (!image) {
            return analysis;
        }
        start(image, analysis);
        if (!m_pending->candidates.empty()) {
            return std::nullopt;
        }
    }
    if (!m_model->ready()) {
        return std::nullopt;
    }
    return finish();
}

PoseAnalyzer::output_type PoseAnalyzer::analyze_implementation(const input_type& input)
{
    VisionAnalysis analysis;
    if (const auto* known = input.facets.get<VisionAnalysis>()) {
        analysis = *known;
    }
    if (input.data) {
        analysis.assembly = input.data;
    }

    std::shared_ptr<Core::VKImage> image;
    if (const auto source = input.get_container()) {
        const auto texture = std::dynamic_pointer_cast<Kakshya::TextureContainer>(source);
        const size_t index = analysis.layer.value_or(config<PoseAnalyzerConfig>().frame_index);
        image = Kakshya::to_image(source, texture && texture->get_layer_count() > 1 ? index : 0);
    }
    if (!image) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "PoseAnalyzer: no frame to analyze");
        return input;
    }

    analysis = analyze_pose(image, std::move(analysis));

    output_type output { analysis.assembly };
    output.metadata = input.metadata;
    output.facets = input.facets;
    output.facets.set(std::move(analysis));
    return output;
}

} // namespace MayaFlux::Yantra
