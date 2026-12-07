#include "AudioSource.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/Kinesis/Discrete/IntervalScan.hpp"
#include "MayaFlux/Kinesis/Discrete/Transform.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"

namespace MayaFlux::Yantra::Common {

namespace {

    constexpr size_t k_seats = 256;

}

const std::array<size_t, k_audio_bands + 1>& band_bins()
{
    static const auto bins = [] {
        std::array<size_t, k_audio_bands + 1> out {};
        for (size_t i = 1; i <= k_audio_bands; ++i) {
            const double along = static_cast<double>(i) / k_audio_bands;
            out[i] = std::max(static_cast<size_t>(std::ceil(along * along * static_cast<double>(k_audio_bins))), out[i - 1] + 1);
        }
        return out;
    }();
    return bins;
}

void Curve::clear()
{
    std::ranges::fill(values, std::numeric_limits<float>::quiet_NaN());
    drawn = false;
}

void Curve::stroke(uint64_t from, double from_value, uint64_t to, double to_value)
{
    if (values.empty()) {
        return;
    }
    if (from > to) {
        std::swap(from, to);
        std::swap(from_value, to_value);
    }
    const size_t first = std::min<size_t>(from / hop, values.size() - 1);
    const size_t last = std::min<size_t>(to / hop, values.size() - 1);
    const auto line = Kinesis::Discrete::ramp_linear(last - first + 1, last > first ? from_value : to_value, to_value);
    std::ranges::transform(line, values.begin() + static_cast<std::ptrdiff_t>(first),
        [](double value) { return static_cast<float>(value); });
    drawn = true;
}

std::optional<float> Curve::at(uint64_t frame) const
{
    const size_t i = frame / hop;
    if (i >= values.size() || std::isnan(values[i])) {
        return std::nullopt;
    }
    return values[i];
}

void AudioSource::reconcile_stack()
{
    const auto wanted = [this](AudioAction kind) {
        return kind == AudioAction::Pitch ? target.drawn : level.drawn;
    };
    for (const AudioAction kind : { AudioAction::Pitch, AudioAction::Level }) {
        const auto found = std::ranges::find(stack, kind, &std::pair<AudioAction, bool>::first);
        if (wanted(kind) && found == stack.end()) {
            stack.emplace_back(kind, true);
        } else if (!wanted(kind) && found != stack.end()) {
            stack.erase(found);
        }
    }

    const size_t regions = queued ? queued->regions.size() : 0;
    size_t edits = static_cast<size_t>(std::ranges::count(stack, AudioAction::Edit, &std::pair<AudioAction, bool>::first));
    while (edits > regions) {
        const auto last = std::ranges::find_last(stack, AudioAction::Edit, &std::pair<AudioAction, bool>::first);
        stack.erase(last.begin());
        --edits;
    }
    for (; edits < regions; ++edits) {
        stack.emplace_back(AudioAction::Edit, true);
    }
}

void AudioSource::drop_row(size_t row)
{
    reconcile_stack();
    if (row >= stack.size()) {
        return;
    }
    switch (stack[row].first) {
    case AudioAction::Pitch:
        target.clear();
        break;
    case AudioAction::Level:
        level.clear();
        break;
    case AudioAction::Edit: {
        const auto before = std::count_if(stack.begin(), stack.begin() + static_cast<std::ptrdiff_t>(row),
            [](const auto& entry) { return entry.first == AudioAction::Edit; });
        if (queued && static_cast<size_t>(before) < queued->regions.size()) {
            queued->regions.erase(queued->regions.begin() + before);
        }
        break;
    }
    }
    stack.erase(stack.begin() + static_cast<std::ptrdiff_t>(row));
    if (queued && queued->regions.empty()) {
        std::erase(groups, queued);
        queued.reset();
        taken.reset();
    }
}

bool AudioSource::sounding() const
{
    return !audition.empty() && audition.front()->slice(0).active;
}

void AudioSource::stop_audition()
{
    for (const auto& one : audition) {
        one->stop(0);
    }
}

void AudioSource::release()
{
    stop_taps();
    taps.clear();
    samplers.clear();
    stop_audition();
    audition.clear();
    open_output = {};
    map_windows.clear();
    mapped.reset();

    curves.clear();
    taken.reset();
    marked.reset();
    chosen.reset();
    groups.clear();
    selected.reset();
    position.reset();
    level = {};
    target = {};

    spectrum = {};
    windows = {};
    pitch_at = {};
    pitch_hz = {};
    pitch_sure = {};
    made_from.reset();
    stream.reset();
    length = 0;
    view = { 0, 0 };
}

uint32_t AudioSource::channel_of(const AudioTap& tap, const AudioTap::Seat& seat) const
{
    return tap.setting.source_channel.value_or(seat.output % std::max(stream->get_num_channels(), 1U));
}

std::optional<Kakshya::StreamSlice> AudioSource::slice_of(const AudioTap& tap, const AudioTap::Seat& seat) const
{
    auto setting = tap.setting;
    setting.source_channel = channel_of(tap, seat);
    auto slice = Kriya::tap_slice(stream, setting, 0, tap.velocity);
    if (slice) {
        slice->index = seat.slot;
        if (tap.curve) {
            slice->with_time_map(tap.curve->over(tap.range));
            if (tap.curve->cycle) {
                slice->with_repeat(Kinesis::constant<double, double>(tap.curve->seconds));
            }
        }
    }
    return slice;
}

std::optional<std::vector<std::vector<double>>> AudioSource::render_tap(size_t index, uint32_t passes) const
{
    if (index >= taps.size() || !stream || taps[index].seats.empty()) {
        return std::nullopt;
    }
    constexpr uint32_t k_block = 64;
    const AudioTap& tap = taps[index];
    const uint32_t laps = std::max(passes, 1U);

    const uint64_t first = tap.setting.start_frame;
    const uint64_t end = tap.setting.end_frame == 0 ? length : std::min(tap.setting.end_frame, length);
    const double once = tap.curve ? tap.curve->seconds
                                    : static_cast<double>(end > first ? end - first : 0) / std::max(std::abs(tap.velocity ? *tap.velocity : rate), 1.0e-9);
    const auto room = static_cast<size_t>(std::ceil(once * static_cast<double>(laps) * rate)) + k_block;

    uint32_t width = 0;
    for (const auto& seat : tap.seats) {
        width = std::max(width, seat.output + 1);
    }
    std::vector<std::vector<double>> out(width);
    bool sounded = false;
    for (const auto& seat : tap.seats) {
        auto slice = slice_of(tap, seat);
        if (!slice) {
            continue;
        }
        if (slice->looping) {
            slice->loop_count = laps;
        }
        const auto block = std::make_shared<Buffers::AudioBuffer>(seat.output, k_block);
        block->resize(k_block);
        const auto reader = std::make_shared<Buffers::StreamSliceProcessor>();
        reader->on_attach(block);
        reader->load(0, std::move(*slice));
        reader->bind(0);

        std::vector<double> heard;
        while (reader->any_active() && heard.size() < room) {
            reader->processing_function(block);
            const auto& data = block->get_data();
            heard.insert(heard.end(), data.begin(), data.end());
        }
        reader->on_detach(block);
        out[seat.output] = std::move(heard);
        sounded = true;
    }
    if (!sounded) {
        return std::nullopt;
    }
    const size_t longest = std::ranges::max(out | std::views::transform([](const auto& one) { return one.size(); }));
    for (auto& one : out) {
        one.resize(longest, 0.0);
    }
    return out;
}

/** The slot taken is the lowest free on that output, so its slots stay without gaps. */
bool AudioSource::seat_tap(AudioTap& tap, uint32_t output)
{
    if (output >= outputs || !open_output) {
        return false;
    }
    if (samplers.size() <= output) {
        samplers.resize(output + 1);
    }
    if (!samplers[output]) {
        samplers[output] = open_output(output);
    }
    if (!samplers[output]) {
        return false;
    }
    std::array<bool, k_seats> held {};
    for (const auto& other : taps) {
        for (const auto& seat : other.seats) {
            if (seat.output == output) {
                held[seat.slot] = true;
            }
        }
    }
    const auto free = std::ranges::find(held, false);
    if (free == held.end()) {
        return false;
    }
    const AudioTap::Seat seat { .output = output, .slot = static_cast<uint8_t>(free - held.begin()) };
    auto slice = slice_of(tap, seat);
    if (!slice) {
        return false;
    }
    samplers[output]->load(seat.slot, std::move(*slice));
    tap.seats.push_back(seat);
    return true;
}

std::optional<size_t> AudioSource::add_tap(const Stretch& stretch)
{
    const uint64_t end = std::min(stretch.second, length);
    if (stretch.first + 1 >= end) {
        return std::nullopt;
    }
    AudioTap tap;
    tap.setting.start_frame = stretch.first;
    tap.setting.end_frame = end;
    tap.setting.level = volume;
    tap.setting.speed = speed;
    tap.velocity = std::make_shared<double>(speed * rate);
    tap.range = std::make_shared<glm::dvec2>(static_cast<double>(stretch.first), static_cast<double>(end - 1));
    tap.id = next_tap;
    if (!seat_tap(tap, 0)) {
        return std::nullopt;
    }
    ++next_tap;
    taps.push_back(std::move(tap));
    return taps.size() - 1;
}

void AudioSource::play_tap(size_t index)
{
    if (index >= taps.size()) {
        return;
    }
    for (const auto& seat : taps[index].seats) {
        if (auto slice = slice_of(taps[index], seat)) {
            samplers[seat.output]->play(seat.slot, std::move(*slice));
        }
    }
}

void AudioSource::stop_tap(size_t index)
{
    if (index >= taps.size()) {
        return;
    }
    for (const auto& seat : taps[index].seats) {
        samplers[seat.output]->stop(seat.slot);
    }
}

void AudioSource::stop_taps()
{
    for (size_t i = 0; i < taps.size(); ++i) {
        stop_tap(i);
    }
}

void AudioSource::remove_tap(size_t index)
{
    if (index >= taps.size()) {
        return;
    }
    stop_tap(index);
    const uint32_t id = taps[index].id;
    std::erase_if(map_windows, [id](const auto& one) { return one.first == id; });
    if (mapped == id) {
        mapped.reset();
    }
    taps.erase(taps.begin() + static_cast<std::ptrdiff_t>(index));
}

void AudioSource::place_tap(size_t index, const Stretch& stretch)
{
    const uint64_t end = std::min(stretch.second, length);
    if (index >= taps.size() || stretch.first + 1 >= end) {
        return;
    }
    auto& tap = taps[index];
    tap.setting.start_frame = stretch.first;
    tap.setting.end_frame = end;
    *tap.range = { static_cast<double>(stretch.first), static_cast<double>(end - 1) };
    for (const auto& seat : tap.seats) {
        auto& region = samplers[seat.output]->slice(seat.slot).region;
        region.start_coordinates[0] = stretch.first;
        region.end_coordinates[0] = end - 1;
    }
}

void AudioSource::loop_tap(size_t index, bool looping)
{
    if (index >= taps.size()) {
        return;
    }
    taps[index].setting.loop = looping;
    for (const auto& seat : taps[index].seats) {
        samplers[seat.output]->slice(seat.slot).looping = looping;
    }
}

void AudioSource::reverse_tap(size_t index, bool backward)
{
    if (index >= taps.size()) {
        return;
    }
    auto& tap = taps[index];
    tap.setting.backward = backward;
    *tap.velocity = (backward ? -tap.setting.speed : tap.setting.speed) * rate;
}

void AudioSource::level_tap(size_t index, double level)
{
    if (index >= taps.size()) {
        return;
    }
    auto& tap = taps[index];
    tap.setting.level = level;
    for (const auto& seat : tap.seats) {
        samplers[seat.output]->slice(seat.slot).scale = level;
    }
}

void AudioSource::channel_tap(size_t index, std::optional<uint32_t> channel)
{
    if (index >= taps.size() || !stream || (channel && *channel >= stream->get_num_channels())) {
        return;
    }
    auto& tap = taps[index];
    tap.setting.source_channel = channel;
    for (const auto& seat : tap.seats) {
        samplers[seat.output]->slice(seat.slot).source_channel = channel_of(tap, seat);
    }
}

void AudioSource::set_tap_curve(size_t index, std::optional<TimeCurve> curve)
{
    if (index >= taps.size()) {
        return;
    }
    const bool playing = tap_sounding(index);
    taps[index].curve = std::move(curve);
    if (playing) {
        play_tap(index);
    }
}

std::optional<size_t> AudioSource::tap_of(uint32_t id) const
{
    const auto found = std::ranges::find(taps, id, &AudioTap::id);
    return found == taps.end() ? std::nullopt : std::optional<size_t> { static_cast<size_t>(found - taps.begin()) };
}

std::optional<double> AudioSource::tap_elapsed(size_t index) const
{
    if (!tap_sounding(index) || !taps[index].curve) {
        return std::nullopt;
    }
    const auto& seat = taps[index].seats.front();
    const auto frames = samplers[seat.output]->map_elapsed(seat.slot);
    return frames ? std::optional<double> { static_cast<double>(*frames) / rate } : std::nullopt;
}

TimeMapSubject AudioSource::tap_map(uint32_t id)
{
    const std::weak_ptr<AudioSource> weak = weak_from_this();
    const auto with = [weak, id](auto act) {
        const auto source = weak.lock();
        const auto index = source ? source->tap_of(id) : std::nullopt;
        using Result = decltype(act(*source, size_t {}));
        return index ? act(*source, *index) : Result {};
    };

    TimeMapSubject out;
    out.read = [with] {
        return with([](AudioSource& source, size_t i) { return source.taps[i].curve; });
    };
    out.write = [weak, id](std::optional<TimeCurve> curve) {
        const auto source = weak.lock();
        if (const auto index = source ? source->tap_of(id) : std::nullopt) {
            source->set_tap_curve(*index, std::move(curve));
        }
    };
    out.range = [with] {
        return with([](AudioSource& source, size_t i) {
            const auto& setting = source.taps[i].setting;
            return std::optional<std::pair<uint64_t, uint64_t>> { { setting.start_frame, setting.end_frame } };
        });
    };
    out.elapsed = [with] {
        return with([](AudioSource& source, size_t i) { return source.tap_elapsed(i); });
    };
    out.side = [weak](uint64_t first, uint64_t end) -> std::pair<float, float> {
        const auto source = weak.lock();
        if (!source || end <= first) {
            return {};
        }
        std::vector<double> samples(end - first, 0.0);
        source->stream->get_channel_frames(std::span<double>(samples), 0, first);
        const auto [low, high] = std::ranges::minmax(samples);
        return { static_cast<float>(low) / source->peak, static_cast<float>(high) / source->peak };
    };
    out.per_second = rate;
    out.color = k_tap_colors[id % k_tap_colors.size()];
    return out;
}

void AudioSource::open_map_window(uint32_t id)
{
    std::erase_if(map_windows, [](const auto& one) { return !one.second->open(); });
    if (!tap_of(id) || std::ranges::any_of(map_windows, [id](const auto& one) { return one.first == id; })) {
        return;
    }
    map_windows.emplace_back(id, std::make_shared<TimeMapWindow>(tap_map(id), std::format("{} tap {} map", name, id)));
}

void AudioSource::route_tap(size_t index, uint32_t output, bool on)
{
    if (index >= taps.size() || tap_routed(index, output) == on) {
        return;
    }
    const bool playing = tap_sounding(index);
    auto& tap = taps[index];
    if (on) {
        if (!seat_tap(tap, output)) {
            return;
        }
    } else {
        const auto seat = std::ranges::find(tap.seats, output, &AudioTap::Seat::output);
        samplers[output]->stop(seat->slot);
        tap.seats.erase(seat);
    }
    if (playing) {
        play_tap(index);
    }
}

bool AudioSource::tap_routed(size_t index, uint32_t output) const
{
    return index < taps.size()
        && std::ranges::find(taps[index].seats, output, &AudioTap::Seat::output) != taps[index].seats.end();
}

bool AudioSource::tap_sounding(size_t index) const
{
    return index < taps.size() && std::ranges::any_of(taps[index].seats, [this](const auto& seat) { return samplers[seat.output]->slice(seat.slot).active; });
}

std::optional<uint64_t> AudioSource::tap_position(size_t index) const
{
    if (index >= taps.size() || taps[index].seats.empty()) {
        return std::nullopt;
    }
    const auto& seat = taps[index].seats.front();
    return samplers[seat.output]->position(seat.slot);
}

} // namespace MayaFlux::Yantra::Common
