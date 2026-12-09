#include "SlicePattern.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Vruta/ChronUtils.hpp"

namespace MayaFlux::Kriya::Detail {

std::vector<std::vector<double>> render_slices(
    std::vector<std::vector<Kakshya::StreamSlice>> voices,
    uint64_t most_frames,
    uint32_t block,
    uint32_t release,
    const std::function<std::shared_ptr<Vruta::SoundRoutine>(const std::shared_ptr<Vruta::TaskScheduler>&, SliceOutputs)>& make)
{
    if (block == 0 || voices.empty()) {
        return {};
    }

    auto scheduler = std::make_shared<Vruta::TaskScheduler>(Vruta::s_registered_sample_rate, Vruta::s_registered_frame_rate);

    std::vector<std::shared_ptr<Buffers::AudioBuffer>> buffers;
    SliceOutputs outputs;
    for (uint32_t n = 0; n < voices.size(); ++n) {
        auto buffer = std::make_shared<Buffers::AudioBuffer>(n, block);
        buffer->resize(block);
        auto output = std::make_shared<Buffers::StreamSliceProcessor>();
        output->on_attach(buffer);
        output->set_release(release);
        for (size_t i = 0; i < voices[n].size(); ++i) {
            output->load(i, std::move(voices[n][i]));
        }
        buffers.push_back(std::move(buffer));
        outputs.push_back(std::move(output));
    }

    const auto detach = [&] {
        for (size_t n = 0; n < outputs.size(); ++n) {
            outputs[n]->on_detach(buffers[n]);
        }
    };

    const bool loaded = std::ranges::any_of(outputs, [](const auto& output) { return output->slot_count() > 0; });
    const auto routine = loaded ? make(scheduler, outputs) : nullptr;
    if (!routine) {
        detach();
        return {};
    }

    const auto sounding = [&] {
        return routine->is_active() || std::ranges::any_of(outputs, [](const auto& output) { return output->any_active(); });
    };

    std::vector<std::vector<double>> heard(outputs.size());
    for (uint64_t frames = 0; frames < most_frames && sounding(); frames += block) {
        scheduler->process_buffer_cycle_tasks();
        for (size_t n = 0; n < outputs.size(); ++n) {
            outputs[n]->processing_function(buffers[n]);
            const auto& data = buffers[n]->get_data();
            heard[n].insert(heard[n].end(), data.begin(), data.end());
        }
        scheduler->process_token(Vruta::ProcessingToken::SAMPLE_ACCURATE, block);
    }

    routine->set_should_terminate(true);
    detach();
    return heard;
}

} // namespace MayaFlux::Kriya::Detail
