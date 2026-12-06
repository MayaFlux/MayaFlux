#include "SoundRender.hpp"

#include <filesystem>

namespace MayaFlux::Yantra::Common {

std::string render_name(const std::string& path, std::string_view of, size_t index)
{
    const std::filesystem::path given(path);
    const std::string name = of.empty() ? std::to_string(index + 1) : std::string(of);
    return (given.parent_path() / (given.stem().string() + " " + name + given.extension().string())).string();
}

IO::SoundWriteOptions write_options(const SoundRenderConfig& config)
{
    return IO::SoundWriteOptions { .codec_id = config.codec_id, .bit_depth = config.bit_depth, .bit_rate = static_cast<int64_t>(config.bit_rate) * 1000, .tags = config.tags };
}

void shape(std::vector<std::vector<double>>& channels, double rate, const SoundRenderConfig& config)
{
    if (channels.empty() || channels.front().empty()) {
        return;
    }
    if (config.normalize) {
        double peak = 0.0;
        for (const auto& channel : channels) {
            for (const double value : channel) {
                peak = std::max(peak, std::abs(value));
            }
        }
        if (peak > 0.0) {
            const double gain = std::pow(10.0, config.peak_db / 20.0) / peak;
            for (auto& channel : channels) {
                std::ranges::for_each(channel, [gain](double& value) { value *= gain; });
            }
        }
    }
    if (config.loop_count > 1) {
        for (auto& channel : channels) {
            const size_t once = channel.size();
            channel.reserve(once * config.loop_count);
            for (uint32_t again = 1; again < config.loop_count; ++again) {
                channel.insert(channel.end(), channel.begin(), channel.begin() + static_cast<std::ptrdiff_t>(once));
            }
        }
    }
    const size_t length = channels.front().size();
    const auto frames = [rate, length](double seconds) {
        return std::min(length, static_cast<size_t>(std::max(0.0, seconds) * rate));
    };
    const size_t in = frames(config.fade_in);
    const size_t out = frames(config.fade_out);
    for (auto& channel : channels) {
        for (size_t i = 0; i < in; ++i) {
            channel[i] *= static_cast<double>(i) / static_cast<double>(in);
        }
        for (size_t i = 0; i < out; ++i) {
            channel[length - 1 - i] *= static_cast<double>(i) / static_cast<double>(out);
        }
    }
    if (config.tail > 0.0) {
        const auto silence = static_cast<size_t>(config.tail * rate);
        for (auto& channel : channels) {
            channel.resize(channel.size() + silence, 0.0);
        }
    }
}

} // namespace MayaFlux::Yantra::Common
