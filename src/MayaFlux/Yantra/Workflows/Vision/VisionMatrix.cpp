#include "VisionMatrix.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/TextureContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

namespace MayaFlux::Yantra::Vision {

namespace {

    using Kinesis::Vision::VisionIntent;

    template <typename Params>
    void complete(std::optional<Params>& params, VisionIntent intents, VisionIntent intent)
    {
        if (Kinesis::Vision::has_flag(intents, intent) && !params)
            params.emplace();
    }

    /**
     * @brief @p query with default parameters for every intent it sets but
     *        does not configure, which resolve() would otherwise skip.
     */
    Kinesis::Vision::VisionQuery completed(Kinesis::Vision::VisionQuery query)
    {
        const auto intents = query.intents;
        complete(query.find_elements, intents, VisionIntent::FindElements);
        complete(query.track_objects, intents, VisionIntent::TrackObjects);
        complete(query.detect_features, intents, VisionIntent::DetectFeatures);
        complete(query.detect_edges, intents, VisionIntent::DetectEdges);
        complete(query.estimate_motion, intents, VisionIntent::EstimateMotion);
        complete(query.measure_appearance, intents, VisionIntent::MeasureAppearance);
        complete(query.estimate_depth, intents, VisionIntent::EstimateDepth);
        complete(query.detect_anomaly, intents, VisionIntent::DetectAnomaly);
        return query;
    }

} // namespace

std::shared_ptr<VisionMatrix> VisionMatrix::create(
    Kinesis::Vision::VisionQuery query,
    std::optional<VisionExtractMode> extract,
    Kinesis::Vision::VisionAnalysisContext context)
{
    return std::make_shared<VisionMatrix>(query, extract, context);
}

VisionMatrix::~VisionMatrix()
{
    keep(m_frame, nullptr);
    keep(m_extraction, nullptr);
}

void VisionMatrix::keep(std::shared_ptr<Core::VKImage>& held, std::shared_ptr<Core::VKImage> image)
{
    auto& loom = Portal::Graphics::get_texture_manager();
    loom.retain_image(image);
    loom.release_image(held);
    held = std::move(image);
}

VisionMatrix::VisionMatrix(
    Kinesis::Vision::VisionQuery query,
    std::optional<VisionExtractMode> extract,
    Kinesis::Vision::VisionAnalysisContext context)
{
    auto parameters = completed(query);
    create_operation<VisionAnalyzer>("analyze",
        VisionAnalyzerConfig {
            .method = parameters.intents,
            .query = std::move(parameters),
            .context = std::move(context),
        });
    if (extract)
        create_operation<VisionExtractor>("extract", VisionExtractorConfig { .method = *extract });
}

void VisionMatrix::count_call()
{
    const auto now = std::chrono::steady_clock::now();
    if (m_last_call) {
        const double seconds = std::chrono::duration<double>(now - *m_last_call).count();
        if (seconds > 0.0) {
            const double rate = 1.0 / seconds;
            m_rate = m_rate > 0.0 ? m_rate + 0.1 * (rate - m_rate) : rate;
        }
    }
    m_last_call = now;
}

void VisionMatrix::execute(const std::shared_ptr<Core::VKImage>& image)
{
    if (image)
        count_call();
    keep(m_frame, image);
    keep(m_extraction, nullptr);
    m_analysis = image ? analyze(image) : Kinesis::Vision::VisionAnalysis {};
}

void VisionMatrix::execute(const std::shared_ptr<Kakshya::SignalSourceContainer>& source, size_t index)
{
    execute(Kakshya::to_image(source, index));
}

void VisionMatrix::extract(const Kinesis::Vision::VisionAnalysis& analysis, const std::shared_ptr<Core::VKImage>& image)
{
    count_call();
    m_analysis = analysis;
    keep(m_frame, image);
    keep(m_extraction, nullptr);

    if (!image || !extractor())
        return;

    const auto held = Kakshya::TextureContainer::holding(image);
    if (!held) {
        MF_WARN(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            "VisionMatrix::extract: the frame cannot be held as a container, so nothing was extracted");
        return;
    }

    Datum<std::shared_ptr<Kakshya::MeshAssemblyContainer>> input;
    input.data = analysis.assembly;
    input.set_container(held);
    input.facets.set(analysis);

    const auto output = with(std::move(input))
                            .then<VisionExtractor, std::shared_ptr<Kakshya::SignalSourceContainer>>("extract")
                            .to_io();
    if (const auto* extracted = output.facets.get<VisionExtraction>())
        keep(m_extraction, extracted->image);
}

std::shared_ptr<const Kinesis::Vision::VisionResult> VisionMatrix::result(VisionIntent intent)
{
    using Kinesis::Vision::VisionOp;

    const auto analyzer_op = analyzer();
    const auto results = analyzer_op->get_shared_results();
    const auto resolved = Kinesis::Vision::resolve(analyzer_op->config<VisionAnalyzerConfig>().effective_query());
    const size_t lanes = std::min(results->size(), resolved.size());

    for (size_t lane = 0; lane < lanes; ++lane) {
        const auto& steps = resolved[lane].sequence.steps;
        const auto has = [&steps](VisionOp op) {
            return std::ranges::any_of(steps, [op](const auto& step) { return step.op == op; });
        };

        bool serves = false;
        switch (intent) {
        case VisionIntent::FindElements:
            serves = has(VisionOp::ConnectedComponents);
            break;
        case VisionIntent::TrackObjects:
            serves = has(VisionOp::TrackKeypoints) || (resolved[lane].model && resolved[lane].model->track);
            break;
        case VisionIntent::DetectFeatures:
            serves = has(VisionOp::HarrisResponse) && !has(VisionOp::TrackKeypoints) && !resolved[lane].seed_only;
            break;
        case VisionIntent::DetectEdges:
            serves = has(VisionOp::Canny);
            break;
        case VisionIntent::EstimateMotion:
            serves = has(VisionOp::OpticalFlowDense);
            break;
        case VisionIntent::MeasureAppearance:
            serves = has(VisionOp::Sobel);
            break;
        case VisionIntent::Classify:
            serves = resolved[lane].model && resolved[lane].model->classify;
            break;
        case VisionIntent::Embed:
            serves = resolved[lane].model && resolved[lane].model->embed;
            break;
        default:
            break;
        }

        if (serves)
            return { results, &(*results)[lane] };
    }

    return nullptr;
}

Kinesis::Vision::VisionAnalysis VisionMatrix::analyze(const std::shared_ptr<Core::VKImage>& image)
{
    auto analysis = analyzer()->analyze_vision(image);
    if (const auto pose = get_operation<PoseAnalyzer>())
        analysis = pose->analyze_pose(image, std::move(analysis));
    if (const auto motion = get_operation<PoseMotionAnalyzer>())
        analysis = motion->analyze_motion(std::move(analysis));
    return analysis;
}

Kinesis::Vision::VisionAnalysis VisionMatrix::analyze(
    const std::shared_ptr<Kakshya::SignalSourceContainer>& source, size_t index)
{
    if (!get_operation<PoseAnalyzer>())
        return analyzer()->analyze_vision(source, index);

    const auto image = Kakshya::to_image(source, index);
    if (!image)
        return {};

    auto analysis = analyze(image);
    if (std::dynamic_pointer_cast<Kakshya::TextureContainer>(source))
        analysis.layer = index;
    return analysis;
}

std::optional<Kinesis::Vision::VisionAnalysis> VisionMatrix::advance(const std::shared_ptr<Core::VKImage>& image)
{
    if (!m_stepped) {
        m_stepped = analyzer()->advance(image);
        if (!m_stepped)
            return std::nullopt;
    }

    if (const auto pose = get_operation<PoseAnalyzer>()) {
        const auto held = analyzer()->get_frame();
        auto posed = pose->advance(held ? held->to_image(0) : nullptr, *m_stepped);
        if (!posed)
            return std::nullopt;
        m_stepped = std::move(posed);
    }

    if (const auto motion = get_operation<PoseMotionAnalyzer>())
        m_stepped = motion->analyze_motion(std::move(*m_stepped));

    return std::exchange(m_stepped, std::nullopt);
}

void VisionMatrix::abandon()
{
    analyzer()->abandon();
    if (const auto pose = get_operation<PoseAnalyzer>())
        pose->abandon();
    m_stepped.reset();
}

void VisionMatrix::reset()
{
    analyzer()->reset();
    if (const auto pose = get_operation<PoseAnalyzer>())
        pose->reset();
    if (const auto motion = get_operation<PoseMotionAnalyzer>())
        motion->reset();
    m_stepped.reset();
}

} // namespace MayaFlux::Yantra::Vision
