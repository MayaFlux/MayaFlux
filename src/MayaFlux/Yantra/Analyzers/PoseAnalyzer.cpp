#include "PoseAnalyzer.hpp"

#include "WeightFile.hpp"

#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"

namespace MayaFlux::Yantra {

namespace {

    using Kinesis::Vision::BoundingBox;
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

    [[nodiscard]] std::vector<BoundingBox> offered_boxes(const VisionAnalysis& analysis)
    {
        if (analysis.find_elements && !analysis.find_elements->boxes.empty()) {
            auto boxes = analysis.find_elements->boxes;
            std::ranges::stable_sort(boxes, std::ranges::greater {}, [](const BoundingBox& box) { return box.w * box.h; });
            return boxes;
        }
        if (analysis.track_objects && !analysis.track_objects->tracks.empty()) {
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
        m_model = std::make_unique<VitPoseModel>(read_weight_file(run.settings.weights_path, "PoseAnalyzer"));
        m_model->recording()->set_host_consumed();
    }

    const auto offered = run.settings.from_analysis ? offered_boxes(run.analysis) : std::vector<BoundingBox> {};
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
    using Kinesis::Vision::Joint;

    const auto read = m_model->collect().value_or(std::vector<VitPoseModel::Joints> {});
    auto run = std::move(*m_pending);
    m_pending.reset();

    std::vector<std::array<Joint, Kinesis::Vision::joint_count>> found(read.size());
    for (size_t person = 0; person < read.size() && person < run.crops.size(); ++person) {
        for (size_t joint = 0; joint < Kinesis::Vision::joint_count; ++joint) {
            const glm::vec3& value = read[person][joint];
            found[person][joint] = {
                .position = Kinesis::Vision::pose_to_frame(run.crops[person], { value.x, value.y }, run.frame),
                .confidence = value.z,
                .visible = value.z >= run.settings.min_confidence,
            };
        }
    }

    Kinesis::Vision::PoseAnalysis pose;
    pose.poses = m_follower.accept(run.candidates, found, run.settings.min_joints, run.settings.follow_margin);
    pose.frame_size = run.frame;
    run.analysis.pose = std::move(pose);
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
    output_type output;
    output.metadata = input.metadata;
    output.facets = input.facets;

    VisionAnalysis analysis;
    if (const auto* known = input.facets.get<VisionAnalysis>()) {
        analysis = *known;
    }

    std::shared_ptr<Core::VKImage> image = input.facets.get(Kinesis::Vision::vision_frame());
    if (!image) {
        const size_t index = analysis.layer.value_or(config<PoseAnalyzerConfig>().frame_index);
        image = Kakshya::to_image(input.data, index);
    }
    if (!image) {
        MF_ERROR(Journal::Component::Yantra, Journal::Context::ComputeMatrix, "PoseAnalyzer: no frame to analyze");
        return output;
    }

    output.facets.set(analyze_pose(image, std::move(analysis)));
    return output;
}

} // namespace MayaFlux::Yantra
