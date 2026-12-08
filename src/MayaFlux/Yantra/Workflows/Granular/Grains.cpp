#include "Grains.hpp"

#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Source/SoundFileContainer.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSourceUtils.hpp"

namespace MayaFlux::Yantra::Granular {

namespace {

    template <typename Op, typename Config>
    std::function<void(ComputationGrammar::Builder&)> stage_of(ComputationSignature signature, Config config)
    {
        [[maybe_unused]] const Op checked { config };
        return [signature = std::move(signature), config = std::move(config)](ComputationGrammar::Builder& builder) {
            builder.rule(signature).uses(std::make_shared<Op>(config));
        };
    }

    ScatterTransformerConfig with_step(ScatterTransformerConfig config, ScatterStep step)
    {
        config.steps = { std::move(step) };
        return config;
    }

    [[noreturn]] void out_of_order(std::string_view what)
    {
        error<std::logic_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Grains: {}", what);
    }

} // namespace

Grains::Grains(std::shared_ptr<Kakshya::SignalSourceContainer> sound)
    : m_sound(std::move(sound))
{
    if (!m_sound) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Grains: no sound given");
    }
}

Grains::Grains(Datum<Kakshya::RegionGroup> grains)
    : m_sound(grains.get_container())
    , m_grains(std::move(grains))
    , m_held(Held::GRAINS)
{
}

Grains& Grains::add(Stage stage, Held needs, Held leaves)
{
    if (m_held != needs) {
        if (m_held == Held::SOUNDED) {
            out_of_order("the grains are already sounded; nothing follows the stage that sounds them");
        }
        if (m_held == Held::SOUND) {
            out_of_order("the sound is not cut into grains; cut or windows comes first");
        }
        out_of_order("the grains are already cut; cut and windows only start from a sound");
    }
    m_stages.push_back(std::move(stage));
    m_held = leaves;
    return *this;
}

Grains& Grains::cut(FeatureExtractorConfig config)
{
    const ComputationSignature by { static_cast<ExtractionMethod>(config.method) };
    return add(stage_of<ContainerGroupFeatureExtractor>(by, std::move(config)), Held::SOUND, Held::GRAINS);
}

Grains& Grains::windows(uint32_t size, uint32_t hop)
{
    if (size == 0 || hop == 0 || hop > size) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Grains: windows of {} frames every {} frames", size, hop);
    }
    FeatureExtractorConfig config;
    config.method = ExtractionMethod::OVERLAPPING_WINDOWS;
    config.window_size = size;
    config.hop_size = hop;
    config.overlap = hop == size ? 0.0 : 1.0 - (static_cast<double>(hop) + 0.5) / static_cast<double>(size);
    return cut(std::move(config));
}

Grains& Grains::select(RegionSelectorConfig config)
{
    const ComputationSignature by { static_cast<SelectionMethod>(config.method) };
    return add(stage_of<RegionSelector>(by, std::move(config)), Held::GRAINS, Held::GRAINS);
}

Grains& Grains::select_by(std::vector<RegionMeasure> measures)
{
    RegionSelectorConfig config;
    config.measures = std::move(measures);
    return select(std::move(config));
}

Grains& Grains::sort(RegionKeySorterConfig config)
{
    const ComputationSignature by { SortingType::ALGORITHMIC };
    return add(stage_of<RegionKeySorter>(by, std::move(config)), Held::GRAINS, Held::GRAINS);
}

Grains& Grains::order(GrainSorterConfig config)
{
    const ComputationSignature by { static_cast<GrainOrder>(config.method) };
    return add(stage_of<GrainSorter>(by, std::move(config)), Held::GRAINS, Held::GRAINS);
}

Grains& Grains::contour(ContourTransformerConfig config)
{
    const ComputationSignature by { static_cast<ContourQuantity>(config.operation) };
    return add(stage_of<ContourTransformer>(by, std::move(config)), Held::GRAINS, Held::SOUNDED);
}

Grains& Grains::scatter(ScatterTransformerConfig config)
{
    const ComputationSignature by { static_cast<ScatterQuantity>(config.operation) };
    return add(stage_of<ScatterTransformer>(by, std::move(config)), Held::GRAINS, Held::SOUNDED);
}

Grains& Grains::joined()
{
    ScatterTransformerConfig config;
    config.shape = { 1.0 };
    return joined(std::move(config));
}

Grains& Grains::joined(ScatterTransformerConfig config)
{
    ScatterStep kept;
    kept.quantity = ScatterQuantity::SPLICED;
    kept.values = { 0.0 };
    return scatter(with_step(std::move(config), std::move(kept)));
}

Grains& Grains::spaced(double seconds, ScatterTransformerConfig config)
{
    if (!std::isfinite(seconds) || seconds < 0.0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Grains: a spacing of {} seconds", seconds);
    }
    ScatterStep hop;
    hop.quantity = ScatterQuantity::SPACED;
    hop.values = { seconds };
    return scatter(with_step(std::move(config), std::move(hop)));
}

std::shared_ptr<ComputationGrammar> Grains::grammar_of(size_t count) const
{
    ComputationGrammar::Builder builder(std::make_shared<const OperationRegistry>());
    for (size_t i = 0; i < count; ++i) {
        m_stages[i](builder);
    }
    return builder.build();
}

std::shared_ptr<ComputationGrammar> Grains::grammar() const
{
    return grammar_of(m_stages.size());
}

Datum<Kakshya::RegionGroup> Grains::found() const
{
    if (m_held == Held::SOUND) {
        out_of_order("the sound is not cut into grains; cut or windows comes first");
    }
    const auto count = m_stages.size() - (m_held == Held::SOUNDED ? 1 : 0);
    const auto made = grammar_of(count);
    if (m_grains) {
        return made->process<Kakshya::RegionGroup>(*m_grains, made->signature());
    }
    return made->process<Kakshya::RegionGroup>(ContainerIO { m_sound }, made->signature());
}

void Grains::require_sounded() const
{
    if (m_held != Held::SOUNDED) {
        out_of_order("nothing sounds the grains; contour, scatter, joined or spaced comes last");
    }
}

DataIO Grains::sounded() const
{
    require_sounded();
    const auto made = grammar();
    if (m_grains) {
        return made->process<std::vector<Kakshya::DataVariant>>(*m_grains, made->signature());
    }
    return made->process<std::vector<Kakshya::DataVariant>>(ContainerIO { m_sound }, made->signature());
}

namespace {

    uint32_t rate_of(const std::shared_ptr<Kakshya::SignalSourceContainer>& sound)
    {
        const auto stream = std::dynamic_pointer_cast<Kakshya::SoundStreamContainer>(sound);
        if (!stream) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Grains: the grains lie in no sound, so there is no rate to answer at");
        }
        return stream->get_sample_rate();
    }

} // namespace

std::shared_ptr<Kakshya::DynamicSoundStream> Grains::to_stream() const
{
    const auto answer = sounded();
    return Common::stream_of(Common::planar_of(answer), rate_of(m_sound));
}

std::shared_ptr<Kakshya::SoundFileContainer> Grains::to_container() const
{
    const auto answer = sounded();
    auto channels = Common::planar_of(answer);
    const auto count = static_cast<uint32_t>(channels.size());
    return Kakshya::make_sound_file_container(std::move(channels), count, rate_of(m_sound));
}

} // namespace MayaFlux::Yantra::Granular
