#include "MixProcessor.hpp"

#include "RootAudioBuffer.hpp"

namespace MayaFlux::Buffers {

MixSource::MixSource(const std::shared_ptr<AudioBuffer>& buffer, double level, bool once_flag)
    : mix_level(level)
    , once(once_flag)
    , buffer_ref(buffer)
{
    if (buffer) {
        data = buffer->get_data();
    }
}

bool MixSource::refresh_data()
{
    if (buffer_ref.expired()) {
        return false;
    }

    if (auto buffer = buffer_ref.lock()) {
        data = buffer->get_data();
        return !data.empty();
    }

    return false;
}

bool MixProcessor::register_source(std::shared_ptr<AudioBuffer> source, double mix_level, bool once)
{
    if (!source || source->get_data().empty()) {
        return false;
    }

    m_sources.update([&](std::vector<MixSource>& sources) {
        const auto it = std::ranges::find_if(sources, [&source](const MixSource& s) { return s.matches_buffer(source); });
        if (it == sources.end()) {
            sources.emplace_back(source, mix_level, once);
            return;
        }
        it->mix_level = mix_level;
        it->once = once;
        it->refresh_data();
    });
    return true;
}

void MixProcessor::processing_function(const std::shared_ptr<Buffer>& buffer)
{
    const auto root_buffer = std::dynamic_pointer_cast<RootAudioBuffer>(buffer);
    if (!root_buffer) {
        return;
    }

    auto& data = root_buffer->get_data();
    const uint32_t channel = root_buffer->get_channel_id();
    size_t mixed = 0;
    bool gone = false;
    std::vector<std::shared_ptr<AudioBuffer>> done;

    if (const auto sources = m_sources.read()) {
        for (const auto& source : *sources) {
            const auto held = source.buffer();
            if (!held || held->get_data().empty()) {
                gone = true;
                continue;
            }
            const auto& samples = held->get_data();
            const size_t count = std::min(data.size(), samples.size());
            const bool routed = held->needs_routing();
            for (size_t i = 0; i < count; ++i) {
                const double weight = routed ? held->get_routing_state().weight_at(channel, i) : 1.0;
                data[i] += samples[i] * source.mix_level * weight;
            }
            ++mixed;
            if (source.once) {
                done.push_back(held);
            }
        }
    }

    if (mixed > 0 && root_buffer->is_mix_normalized()) {
        for (double& sample : data) {
            sample /= static_cast<double>(mixed);
        }
    }

    if (gone || !done.empty()) {
        m_sources.update([&done](std::vector<MixSource>& sources) {
            return std::erase_if(sources, [&done](const MixSource& s) {
                const auto held = s.buffer();
                return !held || held->get_data().empty() || (s.once && std::ranges::contains(done, held));
            }) > 0;
        });
    }
}

bool MixProcessor::remove_source(const std::shared_ptr<AudioBuffer>& buffer)
{
    if (!buffer) {
        return false;
    }

    return m_sources.update([&buffer](std::vector<MixSource>& sources) {
        return std::erase_if(sources, [&buffer](const MixSource& s) { return s.matches_buffer(buffer); }) > 0;
    });
}

bool MixProcessor::update_source_mix(const std::shared_ptr<AudioBuffer>& buffer, double new_mix_level)
{
    return m_sources.update([&](std::vector<MixSource>& sources) {
        const auto it = std::ranges::find_if(sources, [&buffer](const MixSource& s) { return s.matches_buffer(buffer); });
        if (it == sources.end()) {
            return false;
        }
        it->mix_level = new_mix_level;
        return true;
    });
}

bool MixProcessor::has_source(const std::shared_ptr<AudioBuffer>& buffer) const
{
    const auto sources = m_sources.read();
    return sources && std::ranges::any_of(*sources, [&buffer](const MixSource& source) { return source.matches_buffer(buffer); });
}

}
