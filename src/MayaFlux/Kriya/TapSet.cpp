#include "TapSet.hpp"

#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Vruta/Routine.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Kriya {

void TapSet::level(size_t tap, double gain)
{
    for (const auto& seat : m_taps.at(tap).seats) {
        seat.sampler->slice(seat.slot).scale = gain;
    }
}

void TapSet::speed(size_t tap, double ratio)
{
    const auto& target = m_taps.at(tap);
    *target.velocity = ratio * target.rate;
}

std::optional<uint64_t> TapSet::position(size_t tap, size_t output) const
{
    const auto& seat = m_taps.at(tap).seats.at(output);
    return seat.sampler->position(seat.slot);
}

std::shared_ptr<SamplingPipeline> TapSet::sampler(size_t tap, size_t output) const
{
    return m_taps.at(tap).seats.at(output).sampler;
}

Kakshya::StreamSlice& TapSet::slice(size_t tap, size_t output)
{
    const auto& seat = m_taps.at(tap).seats.at(output);
    return seat.sampler->slice(seat.slot);
}

std::vector<TapState> TapSet::state() const
{
    return watch()().value_or(std::vector<TapState> {});
}

std::function<std::optional<std::vector<TapState>>()> TapSet::watch() const
{
    std::vector<TapState> made;
    std::vector<std::shared_ptr<double>> velocities;
    std::vector<double> rates;
    std::vector<std::optional<size_t>> entered_by;
    for (const auto& tap : m_taps) {
        TapState one;
        one.enters_after = tap.enters_after;
        one.lagged = tap.lagged;
        for (const auto& seat : tap.seats) {
            one.voices.push_back({ .sampler = seat.sampler, .slot = seat.slot });
        }
        made.push_back(std::move(one));
        velocities.push_back(tap.velocity);
        rates.push_back(tap.rate);
        entered_by.push_back(tap.entry);
    }

    return [made = std::move(made), velocities = std::move(velocities), rates = std::move(rates), entered_by = std::move(entered_by),
               entries = std::weak_ptr<EventChain>(m_entries)]() -> std::optional<std::vector<TapState>> {
        const auto chain = entries.lock();
        const auto routine = chain && chain->is_active() ? chain->routine() : nullptr;
        const auto* at = routine ? routine->get_state<ChainState>() : nullptr;

        bool any = false;
        auto taps = made;
        for (size_t i = 0; i < taps.size(); ++i) {
            auto& tap = taps[i];
            tap.waits = at && entered_by[i] && at->step <= *entered_by[i];
            tap.speed = *velocities[i] / rates[i];
            bool first = true;
            for (const auto& voice : tap.voices) {
                const auto sampler = voice.sampler.lock();
                if (!sampler) {
                    continue;
                }
                any = true;
                const auto& slice = sampler->slice(voice.slot);
                tap.sounds = tap.sounds || slice.active;
                if (std::exchange(first, false)) {
                    tap.level = slice.scale;
                    tap.position = sampler->position(voice.slot);
                }
            }
        }
        return any ? std::optional(std::move(taps)) : std::nullopt;
    };
}

void TapSet::stop()
{
    if (m_entries) {
        m_entries->cancel();
        m_entries.reset();
    }

    for (const auto& tap : m_taps) {
        for (const auto& seat : tap.seats) {
            seat.sampler->stop(seat.slot);
        }
    }
}

TapSetBuilder::TapSetBuilder(
    std::shared_ptr<Kakshya::DynamicSoundStream> stream,
    Buffers::BufferManager& mgr,
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    uint32_t buf_size)
    : m_stream(std::move(stream))
    , m_mgr(mgr)
    , m_scheduler(scheduler)
    , m_buf_size(buf_size)
{
}

TapSetBuilder::Spec& TapSetBuilder::current()
{
    if (m_specs.empty()) {
        m_specs.emplace_back();
    }
    return m_specs.back();
}

TapSetBuilder& TapSetBuilder::tap()
{
    m_specs.emplace_back();
    return *this;
}

TapSetBuilder& TapSetBuilder::enters_after(double seconds)
{
    current().tap.enters_after = std::max(seconds, 0.0);
    return *this;
}

TapSetBuilder& TapSetBuilder::speed(double ratio)
{
    auto& tap = current().tap;
    tap.speed = std::abs(ratio);
    tap.backward = tap.backward || ratio < 0.0;
    return *this;
}

TapSetBuilder& TapSetBuilder::backward(bool enable)
{
    current().tap.backward = enable;
    return *this;
}

TapSetBuilder& TapSetBuilder::level(double gain)
{
    current().tap.level = gain;
    return *this;
}

TapSetBuilder& TapSetBuilder::on_channel(uint32_t channel)
{
    current().channels = { channel };
    return *this;
}

TapSetBuilder& TapSetBuilder::on_channels(const std::vector<uint32_t>& channels)
{
    if (!channels.empty()) {
        current().channels = channels;
    }
    return *this;
}

TapSetBuilder& TapSetBuilder::from_channel(uint32_t channel)
{
    current().tap.source_channel = channel;
    return *this;
}

TapSetBuilder& TapSetBuilder::lag(double seconds)
{
    return lag(Kinesis::constant<double, double>(seconds));
}

TapSetBuilder& TapSetBuilder::lag(Kinesis::TimeMap seconds)
{
    current().tap.lag = std::make_shared<const Kinesis::TimeMap>(std::move(seconds));
    return *this;
}

TapSetBuilder& TapSetBuilder::repeat_every(double seconds)
{
    return repeat_every(Kinesis::constant<double, double>(seconds));
}

TapSetBuilder& TapSetBuilder::repeat_every(Kinesis::TimeMap seconds)
{
    current().tap.repeat = std::make_shared<const Kinesis::TimeMap>(std::move(seconds));
    return *this;
}

TapSetBuilder& TapSetBuilder::loop(bool enable)
{
    m_looping = enable;
    return *this;
}

TapSetBuilder& TapSetBuilder::region(uint64_t start_frame, uint64_t end_frame)
{
    m_start_frame = start_frame;
    m_end_frame = end_frame;
    return *this;
}

TapSet TapSetBuilder::start()
{
    TapSet taps;

    if (!m_stream) {
        MF_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
            "TapSetBuilder::start called with a null stream");
        return taps;
    }

    if (m_specs.empty()) {
        m_specs.emplace_back();
    }

    const uint64_t frames = m_stream->get_num_frames();
    const uint64_t end_frame = (m_end_frame == 0 || m_end_frame > frames) ? frames : m_end_frame;

    if (m_start_frame + 1 >= end_frame) {
        MF_ERROR(Journal::Component::Kriya, Journal::Context::Configuration,
            "TapSetBuilder::start region [{}, {}) is too short", m_start_frame, end_frame);
        return taps;
    }

    const auto rate = static_cast<double>(m_stream->get_sample_rate());
    const uint32_t source_count = std::max<uint32_t>(m_stream->get_num_channels(), 1);

    std::vector<uint32_t> channels;
    std::vector<size_t> slot_counts;

    for (const auto& spec : m_specs) {
        TapSetting setting = spec.tap;
        setting.loop = m_looping;
        setting.start_frame = m_start_frame;
        setting.end_frame = end_frame;

        TapSet::Tap built;
        built.rate = rate;
        built.lagged = setting.lag != nullptr;
        built.enters_after = setting.enters_after;
        built.velocity = std::make_shared<double>((setting.backward ? -setting.speed : setting.speed) * rate);

        const uint64_t head = m_stream->get_write_head(0);

        for (const uint32_t output : spec.channels) {
            auto found = std::ranges::find(channels, output);
            if (found == channels.end()) {
                auto made = std::make_shared<SamplingPipeline>(
                    m_stream, m_mgr, m_scheduler, output, m_buf_size);
                made->keep_while_playing();
                made->build();
                taps.m_pipelines.push_back(std::move(made));
                channels.push_back(output);
                slot_counts.push_back(0);
                found = std::prev(channels.end());
            }

            const auto pipeline = static_cast<size_t>(std::distance(channels.begin(), found));
            const auto& sampler = taps.m_pipelines[pipeline];
            const size_t slot = slot_counts[pipeline]++;

            setting.source_channel = spec.tap.source_channel.value_or(output % source_count);
            auto slice = tap_slice(m_stream, setting, m_buf_size, built.velocity, head);
            slice->index = static_cast<uint8_t>(slot);
            sampler->load(slot, std::move(*slice));

            built.seats.push_back({ .sampler = sampler, .slot = slot });
        }

        taps.m_taps.push_back(std::move(built));
    }

    std::vector<size_t> order(m_specs.size());
    for (size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::ranges::stable_sort(order, {}, [this](size_t i) { return m_specs[i].tap.enters_after; });

    auto entries = std::make_shared<EventChain>(m_scheduler);
    double elapsed = 0.0;

    for (const size_t i : order) {
        const auto& seats = taps.m_taps[i].seats;
        const double delay = m_specs[i].tap.enters_after;

        if (delay <= 0.0) {
            for (const auto& seat : seats) {
                seat.sampler->play(seat.slot);
            }
            continue;
        }

        taps.m_taps[i].entry = entries->event_count();
        entries->then([seats] {
            for (const auto& seat : seats) {
                seat.sampler->play(seat.slot);
            }
        },
            delay - elapsed);
        elapsed = delay;
    }

    if (entries->event_count() > 0) {
        entries->start();
        taps.m_entries = std::move(entries);
    }

    return taps;
}

} // namespace MayaFlux::Kriya
