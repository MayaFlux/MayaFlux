#include "Grains.hpp"

#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Source/SoundFileContainer.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSourceUtils.hpp"

namespace MayaFlux::Yantra::Granular::detail {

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

void check_sound(const std::shared_ptr<Kakshya::SignalSourceContainer>& sound)
{
    if (!sound) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Grains: no sound given");
    }
}

void stage_out_of_order(std::string_view what)
{
    error<std::logic_error>(Journal::Component::Yantra, Journal::Context::Runtime,
        std::source_location::current(), "Grains: {}", what);
}

FeatureExtractorConfig windows_of(uint32_t size, uint32_t hop)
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
    return config;
}

ScatterTransformerConfig joined_in(ScatterTransformerConfig config)
{
    ScatterStep kept;
    kept.quantity = ScatterQuantity::SPLICED;
    kept.values = { 0.0 };
    config.steps = { std::move(kept) };
    return config;
}

ScatterTransformerConfig spaced_in(double seconds, ScatterTransformerConfig config)
{
    if (!std::isfinite(seconds) || seconds < 0.0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Grains: a spacing of {} seconds", seconds);
    }
    ScatterStep hop;
    hop.quantity = ScatterQuantity::SPACED;
    hop.values = { seconds };
    config.steps = { std::move(hop) };
    return config;
}

std::shared_ptr<Kakshya::DynamicSoundStream> stream_of_answer(const DataIO& answer,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& sound)
{
    return Common::stream_of(Common::planar_of(answer), rate_of(sound));
}

std::shared_ptr<Kakshya::SoundFileContainer> container_of_answer(const DataIO& answer,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& sound)
{
    const auto rate = rate_of(sound);
    auto channels = Common::planar_of(answer);
    const auto count = static_cast<uint32_t>(channels.size());
    return Kakshya::make_sound_file_container(std::move(channels), count, rate);
}

} // namespace MayaFlux::Yantra::Granular::detail
