#pragma once

#include "SlicePattern.hpp"

#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Kriya {

namespace Detail {

    template <typename Reading>
    void start_reading(const SliceOutputs& outputs, const Reading& reading, uint32_t offset)
    {
        if constexpr (std::convertible_to<const Reading&, const Kakshya::Region&>) {
            for (const auto& output : outputs) {
                output->start(reading, offset);
            }
        } else if constexpr (SliceShaped<Reading>) {
            const Kakshya::Region& region = std::get<0>(reading);
            const std::shared_ptr<const Kinesis::TimeMap> envelope = std::get<2>(reading);
            auto output = outputs.begin();
            for (const auto& level : std::get<1>(reading)) {
                if (output == outputs.end()) {
                    break;
                }
                if (static_cast<double>(level) > 0.0) {
                    (*output)->start(region, offset, static_cast<double>(level), envelope);
                }
                ++output;
            }
        } else {
            auto output = outputs.begin();
            for (const auto& level : reading.second) {
                if (output == outputs.end()) {
                    break;
                }
                if (static_cast<double>(level) > 0.0) {
                    (*output)->start(reading.first, offset, static_cast<double>(level));
                }
                ++output;
            }
        }
    }

    template <typename Index, typename Values, typename Cursor>
    Vruta::SoundRoutine slice_steps(std::weak_ptr<Vruta::TaskScheduler> clock, SliceOutputs outputs, Values values, Cursor durations)
    {
        typename CursorFor<Values, Index>::type steps(std::move(values));
        const uint64_t block = outputs.front()->frames_per_block();

        co_await BufferDelay { 1 };

        uint64_t origin {};
        double rate {};
        if (auto scheduler = clock.lock()) {
            origin = scheduler->current_units(Vruta::ProcessingToken::SAMPLE_ACCURATE);
            rate = static_cast<double>(scheduler->get_rate(Vruta::ProcessingToken::SAMPLE_ACCURATE));
        } else {
            co_return;
        }

        uint64_t next {};
        double elapsed {};
        uint32_t offset {};
        auto start = [&outputs, &offset](const auto& reading) {
            start_reading(outputs, reading, offset);
        };

        for (;;) {
            uint64_t first {};
            if (auto scheduler = clock.lock()) {
                first = scheduler->current_units(Vruta::ProcessingToken::SAMPLE_ACCURATE) - origin;
            } else {
                co_return;
            }

            while (next < first + block) {
                offset = static_cast<uint32_t>(next > first ? next - first : 0);
                if (!steps.deliver(start)) {
                    co_return;
                }

                const auto seconds = durations.next();
                if (!seconds) {
                    co_return;
                }
                elapsed += std::max(*seconds, 0.0);
                next = std::max(next + 1, static_cast<uint64_t>(std::llround(elapsed * rate)));
            }

            co_await BufferDelay { 1 };
        }
    }

} // namespace Detail

template <std::incrementable Index, typename Values, typename Durations>
    requires PatternValues<Values, Index>
    && SliceReading<std::remove_cvref_t<pattern_value_t<Values, Index>>>
    && PatternDurations<Durations>
std::shared_ptr<Vruta::SoundRoutine> slice_pattern(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    std::vector<std::shared_ptr<Buffers::StreamSliceProcessor>> outputs,
    Values values,
    Durations durations)
{
    const bool unusable = std::ranges::any_of(outputs, [](const auto& output) {
        return !output || output->frames_per_block() == 0;
    });

    if (!scheduler || outputs.empty() || unusable
        || Detail::is_unset(values) || Detail::durations_missing(durations)) {
        MF_ERROR(Journal::Component::Kriya, Journal::Context::CoroutineScheduling,
            "slice_pattern requires a scheduler, attached outputs, values and usable durations");
        return nullptr;
    }

    auto routine = std::make_shared<Vruta::SoundRoutine>(
        Detail::slice_steps<Index>(scheduler, std::move(outputs), std::move(values), Detail::make_durations(std::move(durations))));
    scheduler->add_task(routine);
    return routine;
}

template <std::incrementable Index, typename Values, typename Durations>
    requires PatternValues<Values, Index>
    && SliceReading<std::remove_cvref_t<pattern_value_t<Values, Index>>>
    && PatternDurations<Durations>
std::vector<std::vector<double>> render_slice_pattern(
    std::vector<std::vector<Kakshya::StreamSlice>> voices,
    Values values,
    Durations durations,
    uint64_t most_frames,
    uint32_t block,
    uint32_t release)
{
    return Detail::render_slices(std::move(voices), most_frames, block, release,
        [&values, &durations](const std::shared_ptr<Vruta::TaskScheduler>& scheduler, Detail::SliceOutputs outputs) {
            return slice_pattern<Index>(scheduler, std::move(outputs), std::move(values), std::move(durations));
        });
}

} // namespace MayaFlux::Kriya
