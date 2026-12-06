#include "AudioPlayer.hpp"


#include "RegionView.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Kinesis/Discrete/IntervalScan.hpp"
#include "MayaFlux/Kinesis/Discrete/Transform.hpp"
#include "MayaFlux/Kinesis/Geometry2D.hpp"
#include "MayaFlux/Kinesis/Viewport/ViewAxis.hpp"
#include "MayaFlux/Kriya/SamplingPipeline.hpp"
#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Cursor.hpp"
#include "MayaFlux/Portal/Forma/Pastelle/Shapes.hpp"
#include "MayaFlux/Portal/Forma/Plot/PlotSpec.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Contoured.hpp"
#include "MayaFlux/Portal/Forma/Primitives/FormFactory.hpp"
#include "MayaFlux/Portal/Forma/Tend.hpp"
#include "MayaFlux/Portal/Text/InkPress.hpp"
#include "MayaFlux/Portal/Text/TypeFaceFoundry.hpp"
#include "MayaFlux/Portal/Text/TypeSetter.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;
namespace Geo = Portal::Forma::Geometry;
namespace Plot = Portal::Forma::Plot;
using Topology = Portal::Graphics::PrimitiveTopology;

namespace {

    constexpr size_t k_columns = 1024;
    constexpr size_t k_ticks = 6;
    constexpr double k_smallest_view = 16.0;
    constexpr double k_smallest_shown = 0.02; ///< Of a plot's range
    constexpr double k_zoom_step = 1.25;
    constexpr int k_side_rows = 8;
    constexpr size_t k_bins = k_audio_window / 2;
    constexpr float k_margin_pixels = 12.0F;
    constexpr float k_pad_pixels = 8.0F;
    constexpr float k_gap_pixels = 6.0F;
    constexpr float k_lead_pixels = 8.0F;
    constexpr double k_low_hz = 250.0;
    constexpr double k_high_hz = 4000.0;
    constexpr glm::vec3 k_guide { 0.25F, 0.28F, 0.35F };

    constexpr std::array<std::string_view, k_audio_lanes> k_lane_names { "waveform", "spectrogram", "pitch", "regions", "voices", "curves" };
    constexpr std::array<float, k_audio_lanes> k_lane_rows { 2.0F, 2.0F, 2.0F, 1.0F, 1.0F, 2.0F };
    constexpr float k_voice_gap_pixels = 3.0F;
    constexpr float k_grab_pixels = 8.0F;
    constexpr uint64_t k_shortest_voice = 64;
    constexpr size_t k_seats = 256;
    constexpr float k_loop_cells = 1.8F;
    constexpr float k_map_cells = 1.7F;
    constexpr float k_outputs_from = 3.0F + k_loop_cells;
    constexpr float k_map_rows = 10.0F;
    constexpr std::array<glm::vec3, 6> k_voice_colors { {
        { 0.95F, 0.62F, 0.25F },
        { 0.35F, 0.78F, 0.72F },
        { 0.78F, 0.52F, 0.92F },
        { 0.62F, 0.82F, 0.35F },
        { 0.95F, 0.45F, 0.55F },
        { 0.45F, 0.65F, 0.98F },
    } };

    float text_pixels(const std::string& content)
    {
        auto* atlas = Portal::Text::TypeFaceFoundry::instance().get_default_glyph_atlas();
        return atlas ? Portal::Text::x_at(content, *atlas, content.size()).x : 8.0F * static_cast<float>(content.size());
    }

    std::vector<glm::vec2> rounded(const Kinesis::AABB2D& box, float radius, glm::vec2 pixel)
    {
        return Kinesis::rounded_rect_ring(box, radius * pixel, 6);
    }

    Portal::Text::PressParams type(const Forma::Surface& surface, const Kinesis::AABB2D& area)
    {
        const auto extent = surface.extent();
        const auto pixels = [](float ndc, uint32_t size) {
            return static_cast<uint32_t>(std::lround(std::max(ndc * 0.5F * static_cast<float>(size), 8.0F)));
        };
        Portal::Text::PressParams params;
        params.color = { 0.88F, 0.88F, 0.9F, 1.0F };
        params.background = glm::vec4(0.0F);
        params.render_bounds = { pixels(area.width(), extent.x), pixels(area.height(), extent.y) };
        return params;
    }

    /** What of a text one line of a box holds, so that nothing spills past it. */
    std::string fitted(const AudioPlayer::Metrics& metrics, const Kinesis::AABB2D& box, const std::string& content)
    {
        auto* atlas = Portal::Text::TypeFaceFoundry::instance().get_default_glyph_atlas();
        const float room = box.width() / metrics.pixel.x - k_lead_pixels + 1.0F;
        const std::string out = atlas ? Portal::Text::fit_line(content, *atlas, std::max(room, 0.0F)) : content;
        return out.empty() ? " " : out;
    }

    Kinesis::AABB2D text_box(const AudioPlayer::Metrics& metrics, const Kinesis::AABB2D& box, const std::string& content)
    {
        const glm::vec2 unit = metrics.pixel;
        const float wide = (std::ceil(text_pixels(content)) + 12.0F) * unit.x;
        const glm::vec2 corner = glm::round(
                                     (glm::vec2(box.min.x + k_lead_pixels * unit.x, box.center().y + metrics.line * 0.5F) + 1.0F) / unit)
                * unit
            - 1.0F;
        return { .min = { corner.x, corner.y - metrics.line }, .max = { corner.x + wide, corner.y } };
    }

    /** Segments, four floats each, drawn as lines of one colour. */
    Forma::GeometryFn<std::vector<float>> segments(glm::vec3 color, float thickness)
    {
        return [color, thickness](const std::vector<float>& state, std::vector<uint8_t>& out, Forma::Element&) {
            std::vector<Kakshya::LineVertex> verts;
            verts.reserve(state.size() / 2);
            for (size_t i = 0; i + 3 < state.size(); i += 4) {
                verts.push_back({ .position = { state[i], state[i + 1], 0.0F }, .color = glm::vec4(color, 1.0F), .thickness = thickness });
                verts.push_back({ .position = { state[i + 2], state[i + 3], 0.0F }, .color = glm::vec4(color, 1.0F), .thickness = thickness });
            }
            if (verts.empty()) {
                verts.assign(2, { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F), .thickness = 0.0F });
            }
            Geo::write_verts(out, verts);
        };
    }

    Geo::Form<bool> lit_toggle(const Kinesis::AABB2D& box, glm::vec2 pixel)
    {
        Forma::GeometryFn<bool> geometry = [ring = rounded(box, 4.0F, pixel), pixel](
                                               bool value, std::vector<uint8_t>& out, Forma::Element& element) {
            const std::vector<Geo::RingDraw> draws { Geo::filled(value ? palette().chosen_edge : palette().control) };
            Geo::draw_contour(ring, draws, pixel, out, element);
        };
        return { std::move(geometry), Topology::TRIANGLE_LIST, 65536, Geo::press_flip() };
    }

    Geo::Form<float> filled_fader(const Kinesis::AABB2D& area, glm::vec2 pixel, const glm::vec4& color)
    {
        auto form = Geo::horizontal_fader(area, 0.012F);
        form.topology = Topology::TRIANGLE_LIST;
        form.capacity = 65536;
        form.geometry = [area, pixel, color](const float& value, std::vector<uint8_t>& out, Forma::Element& element) {
            const float width = std::max(area.width() * std::clamp(value, 0.0F, 1.0F), 12.0F * pixel.x);
            const Kinesis::AABB2D part { .min = area.min, .max = { area.min.x + width, area.max.y } };
            const std::vector<Geo::RingDraw> draws {
                Geo::filled(palette().well),
                [part, color](std::span<const glm::vec2>, glm::vec2 unit, std::vector<Kakshya::Vertex>& into) {
                    Geo::filled(color)(rounded(part, 4.0F, unit), unit, into);
                },
            };
            Geo::draw_contour(rounded(area, 4.0F, pixel), draws, pixel, out, element);
        };
        return form;
    }

    /** As filled_fader, standing up and filling from the bottom. */
    Geo::Form<float> filled_riser(const Kinesis::AABB2D& area, glm::vec2 pixel, const glm::vec4& color)
    {
        auto form = Geo::vertical_fader(area, 0.012F);
        form.topology = Topology::TRIANGLE_LIST;
        form.capacity = 65536;
        form.geometry = [area, pixel, color](const float& value, std::vector<uint8_t>& out, Forma::Element& element) {
            const float tall = std::max(area.height() * std::clamp(value, 0.0F, 1.0F), 12.0F * pixel.y);
            const Kinesis::AABB2D part { .min = area.min, .max = { area.max.x, area.min.y + tall } };
            const std::vector<Geo::RingDraw> draws {
                Geo::filled(palette().well),
                [part, color](std::span<const glm::vec2>, glm::vec2 unit, std::vector<Kakshya::Vertex>& into) {
                    Geo::filled(color)(rounded(part, 4.0F, unit), unit, into);
                },
            };
            Geo::draw_contour(rounded(area, 4.0F, pixel), draws, pixel, out, element);
        };
        return form;
    }

    float speed_to_fader(double speed)
    {
        return static_cast<float>(std::clamp(std::log2(std::max(speed, 0.25)) / 4.0 + 0.5, 0.0, 1.0));
    }

    /** Red, green and blue for how much of a stretch lies low, between and high. */
    glm::vec3 tint_of(const AudioSource& source, uint64_t from, uint64_t to)
    {
        if (source.windows.empty()) {
            return { 0.55F, 0.75F, 0.9F };
        }
        auto first = static_cast<size_t>(std::ranges::lower_bound(source.windows, from) - source.windows.begin());
        auto end = static_cast<size_t>(std::ranges::lower_bound(source.windows, to) - source.windows.begin());
        first = std::min(first, source.windows.size() - 1);
        end = std::clamp(end, first + 1, source.windows.size());

        glm::dvec3 energy { 0.0 };
        for (uint32_t band = 0; band < k_audio_bands; ++band) {
            const double middle = static_cast<double>(band_bins()[band] + band_bins()[band + 1]) * 0.5;
            const double hz = middle / static_cast<double>(k_bins) * source.rate * 0.5;
            const int part = hz < k_low_hz ? 0 : (hz < k_high_hz ? 1 : 2);
            for (size_t w = first; w < end; ++w) {
                energy[part] += source.spectrum[w * k_audio_bands + band];
            }
        }
        const glm::dvec3 amplitude = glm::sqrt(energy);
        const double most = std::max({ amplitude.x, amplitude.y, amplitude.z });
        if (!(most > 0.0)) {
            return { 0.35F, 0.4F, 0.5F };
        }
        return glm::vec3(0.18) + 0.82F * glm::vec3(amplitude / most);
    }

} // namespace

Forma::GeometryFn<std::vector<float>> tinted_lines(float thickness)
{
    return [thickness](const std::vector<float>& state, std::vector<uint8_t>& out, Forma::Element&) {
        std::vector<Kakshya::LineVertex> verts;
        verts.reserve(state.size() / 7 * 2);
        for (size_t i = 0; i + 6 < state.size(); i += 7) {
            const glm::vec4 color { state[i + 4], state[i + 5], state[i + 6], 1.0F };
            verts.push_back({ .position = { state[i], state[i + 1], 0.0F }, .color = color, .thickness = thickness });
            verts.push_back({ .position = { state[i + 2], state[i + 3], 0.0F }, .color = color, .thickness = thickness });
        }
        if (verts.empty()) {
            verts.assign(2, { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F), .thickness = 0.0F });
        }
        Geo::write_verts(out, verts);
    };
}

Forma::GeometryFn<std::vector<float>> tinted_boxes(glm::vec2 pixel)
{
    return [pixel](const std::vector<float>& state, std::vector<uint8_t>& out, Forma::Element&) {
        std::vector<Kakshya::Vertex> verts;
        for (size_t i = 0; i + 6 < state.size(); i += 7) {
            const Kinesis::AABB2D box { .min = { state[i], state[i + 2] }, .max = { state[i + 1], state[i + 3] } };
            Geo::filled({ state[i + 4], state[i + 5], state[i + 6], 1.0F })(rounded(box, 3.0F, pixel), pixel, verts);
        }
        if (verts.empty()) {
            verts.assign(3, Kakshya::Vertex { .position = { -2.0F, -2.0F, 0.0F }, .color = glm::vec4(0.0F) });
        }
        Geo::write_verts(out, Kakshya::to_mesh_vertices(verts, { 0.0F, 0.0F }));
    };
}

const std::array<size_t, k_audio_bands + 1>& band_bins()
{
    static const auto bins = [] {
        std::array<size_t, k_audio_bands + 1> out {};
        for (size_t i = 1; i <= k_audio_bands; ++i) {
            const double along = static_cast<double>(i) / k_audio_bands;
            out[i] = std::max(static_cast<size_t>(std::ceil(along * along * static_cast<double>(k_bins))), out[i - 1] + 1);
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
    stop_voices();
    voices.clear();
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

std::optional<Kakshya::StreamSlice> AudioSource::slice_of(const AudioVoice& voice, const AudioVoice::Seat& seat) const
{
    auto setting = voice.setting;
    setting.source_channel = setting.source_channel.value_or(seat.output % std::max(stream->get_num_channels(), 1U));
    auto slice = Kriya::tap_slice(stream, setting, 0, voice.velocity);
    if (slice) {
        slice->index = seat.slot;
        if (voice.curve) {
            slice->with_time_map(voice.curve->over(voice.range));
            if (voice.curve->cycle) {
                slice->with_repeat(Kinesis::constant<double, double>(voice.curve->seconds));
            }
        }
    }
    return slice;
}

std::optional<std::vector<std::vector<double>>> AudioSource::render_voice(size_t index, uint32_t passes) const
{
    if (index >= voices.size() || !stream || voices[index].seats.empty()) {
        return std::nullopt;
    }
    constexpr uint32_t k_block = 64;
    const AudioVoice& voice = voices[index];
    const uint32_t laps = std::max(passes, 1U);

    const uint64_t first = voice.setting.start_frame;
    const uint64_t end = voice.setting.end_frame == 0 ? length : std::min(voice.setting.end_frame, length);
    const double once = voice.curve ? voice.curve->seconds
                                    : static_cast<double>(end > first ? end - first : 0) / std::max(std::abs(voice.velocity ? *voice.velocity : rate), 1.0e-9);
    const auto room = static_cast<size_t>(std::ceil(once * static_cast<double>(laps) * rate)) + k_block;

    uint32_t width = 0;
    for (const auto& seat : voice.seats) {
        width = std::max(width, seat.output + 1);
    }
    std::vector<std::vector<double>> out(width);
    bool sounded = false;
    for (const auto& seat : voice.seats) {
        auto slice = slice_of(voice, seat);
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
bool AudioSource::seat_voice(AudioVoice& voice, uint32_t output)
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
    for (const auto& other : voices) {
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
    const AudioVoice::Seat seat { .output = output, .slot = static_cast<uint8_t>(free - held.begin()) };
    auto slice = slice_of(voice, seat);
    if (!slice) {
        return false;
    }
    samplers[output]->load(seat.slot, std::move(*slice));
    voice.seats.push_back(seat);
    return true;
}

std::optional<size_t> AudioSource::add_voice(const Stretch& stretch)
{
    const uint64_t end = std::min(stretch.second, length);
    if (stretch.first + 1 >= end) {
        return std::nullopt;
    }
    AudioVoice voice;
    voice.setting.start_frame = stretch.first;
    voice.setting.end_frame = end;
    voice.setting.level = volume;
    voice.setting.speed = speed;
    voice.velocity = std::make_shared<double>(speed * rate);
    voice.range = std::make_shared<glm::dvec2>(static_cast<double>(stretch.first), static_cast<double>(end - 1));
    voice.id = next_voice;
    if (!seat_voice(voice, 0)) {
        return std::nullopt;
    }
    ++next_voice;
    voices.push_back(std::move(voice));
    return voices.size() - 1;
}

void AudioSource::play_voice(size_t index)
{
    if (index >= voices.size()) {
        return;
    }
    for (const auto& seat : voices[index].seats) {
        if (auto slice = slice_of(voices[index], seat)) {
            samplers[seat.output]->play(seat.slot, std::move(*slice));
        }
    }
}

void AudioSource::stop_voice(size_t index)
{
    if (index >= voices.size()) {
        return;
    }
    for (const auto& seat : voices[index].seats) {
        samplers[seat.output]->stop(seat.slot);
    }
}

void AudioSource::stop_voices()
{
    for (size_t i = 0; i < voices.size(); ++i) {
        stop_voice(i);
    }
}

void AudioSource::remove_voice(size_t index)
{
    if (index >= voices.size()) {
        return;
    }
    stop_voice(index);
    const uint32_t id = voices[index].id;
    std::erase_if(map_windows, [id](const auto& one) { return one.first == id; });
    if (mapped == id) {
        mapped.reset();
    }
    voices.erase(voices.begin() + static_cast<std::ptrdiff_t>(index));
}

void AudioSource::place_voice(size_t index, const Stretch& stretch)
{
    const uint64_t end = std::min(stretch.second, length);
    if (index >= voices.size() || stretch.first + 1 >= end) {
        return;
    }
    auto& voice = voices[index];
    voice.setting.start_frame = stretch.first;
    voice.setting.end_frame = end;
    *voice.range = { static_cast<double>(stretch.first), static_cast<double>(end - 1) };
    for (const auto& seat : voice.seats) {
        auto& region = samplers[seat.output]->slice(seat.slot).region;
        region.start_coordinates[0] = stretch.first;
        region.end_coordinates[0] = end - 1;
    }
}

void AudioSource::loop_voice(size_t index, bool looping)
{
    if (index >= voices.size()) {
        return;
    }
    voices[index].setting.loop = looping;
    for (const auto& seat : voices[index].seats) {
        samplers[seat.output]->slice(seat.slot).looping = looping;
    }
}

void AudioSource::reverse_voice(size_t index, bool backward)
{
    if (index >= voices.size()) {
        return;
    }
    auto& voice = voices[index];
    voice.setting.backward = backward;
    *voice.velocity = (backward ? -voice.setting.speed : voice.setting.speed) * rate;
}

void AudioSource::set_voice_curve(size_t index, std::optional<TimeCurve> curve)
{
    if (index >= voices.size()) {
        return;
    }
    const bool playing = voice_sounding(index);
    voices[index].curve = std::move(curve);
    if (playing) {
        play_voice(index);
    }
}

std::optional<size_t> AudioSource::voice_of(uint32_t id) const
{
    const auto found = std::ranges::find(voices, id, &AudioVoice::id);
    return found == voices.end() ? std::nullopt : std::optional<size_t> { static_cast<size_t>(found - voices.begin()) };
}

std::optional<double> AudioSource::voice_elapsed(size_t index) const
{
    if (!voice_sounding(index) || !voices[index].curve) {
        return std::nullopt;
    }
    const auto& seat = voices[index].seats.front();
    const auto frames = samplers[seat.output]->map_elapsed(seat.slot);
    return frames ? std::optional<double> { static_cast<double>(*frames) / rate } : std::nullopt;
}

TimeMapSubject AudioSource::voice_map(uint32_t id)
{
    const std::weak_ptr<AudioSource> weak = weak_from_this();
    const auto with = [weak, id](auto act) {
        const auto source = weak.lock();
        const auto index = source ? source->voice_of(id) : std::nullopt;
        using Result = decltype(act(*source, size_t {}));
        return index ? act(*source, *index) : Result {};
    };

    TimeMapSubject out;
    out.read = [with] {
        return with([](AudioSource& source, size_t i) { return source.voices[i].curve; });
    };
    out.write = [weak, id](std::optional<TimeCurve> curve) {
        const auto source = weak.lock();
        if (const auto index = source ? source->voice_of(id) : std::nullopt) {
            source->set_voice_curve(*index, std::move(curve));
        }
    };
    out.range = [with] {
        return with([](AudioSource& source, size_t i) {
            const auto& setting = source.voices[i].setting;
            return std::optional<std::pair<uint64_t, uint64_t>> { { setting.start_frame, setting.end_frame } };
        });
    };
    out.elapsed = [with] {
        return with([](AudioSource& source, size_t i) { return source.voice_elapsed(i); });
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
    out.color = k_voice_colors[id % k_voice_colors.size()];
    return out;
}

void AudioSource::open_map_window(uint32_t id)
{
    std::erase_if(map_windows, [](const auto& one) { return !one.second->open(); });
    if (!voice_of(id) || std::ranges::any_of(map_windows, [id](const auto& one) { return one.first == id; })) {
        return;
    }
    map_windows.emplace_back(id, std::make_shared<TimeMapWindow>(voice_map(id), std::format("{} voice {} map", name, id)));
}

void AudioSource::route_voice(size_t index, uint32_t output, bool on)
{
    if (index >= voices.size() || voice_routed(index, output) == on) {
        return;
    }
    const bool playing = voice_sounding(index);
    auto& voice = voices[index];
    if (on) {
        if (!seat_voice(voice, output)) {
            return;
        }
    } else {
        const auto seat = std::ranges::find(voice.seats, output, &AudioVoice::Seat::output);
        samplers[output]->stop(seat->slot);
        voice.seats.erase(seat);
    }
    if (playing) {
        play_voice(index);
    }
}

bool AudioSource::voice_routed(size_t index, uint32_t output) const
{
    return index < voices.size()
        && std::ranges::find(voices[index].seats, output, &AudioVoice::Seat::output) != voices[index].seats.end();
}

bool AudioSource::voice_sounding(size_t index) const
{
    return index < voices.size() && std::ranges::any_of(voices[index].seats, [this](const auto& seat) { return samplers[seat.output]->slice(seat.slot).active; });
}

std::optional<uint64_t> AudioSource::voice_position(size_t index) const
{
    if (index >= voices.size() || voices[index].seats.empty()) {
        return std::nullopt;
    }
    const auto& seat = voices[index].seats.front();
    return samplers[seat.output]->position(seat.slot);
}

AudioPlayer::Metrics AudioPlayer::Metrics::of(const Forma::Surface& surface)
{
    auto* atlas = Portal::Text::TypeFaceFoundry::instance().get_default_glyph_atlas();
    const float height = atlas ? static_cast<float>(atlas->line_height()) : 20.0F;

    Metrics out;
    out.pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    out.line = height * out.pixel.y;
    out.row = (height + 4.0F) * out.pixel.y;
    out.margin = k_margin_pixels * out.pixel;
    out.pad = k_pad_pixels * out.pixel;
    out.gap = k_gap_pixels * out.pixel;
    return out;
}

float AudioPlayer::Metrics::width_of(const std::string& content) const
{
    return (text_pixels(content) + 2.0F * k_lead_pixels + 4.0F) * pixel.x;
}

uint32_t AudioPlayer::dress(Forma::Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const glm::vec4& color, float radius)
{
    const glm::vec2 pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    const auto form = Geo::contoured<bool>(
        [ring = rounded(box, radius, pixel)](const bool&) { return ring; }, { Geo::filled(color) }, pixel);
    const uint32_t id = Forma::create_element<bool>(surface, form.geometry, false, form.topology).element.id;
    surface.layer().set_interactive(id, false);
    owned.push_back(id);
    return id;
}

AudioPlayer::Label AudioPlayer::label(Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, const glm::vec4& color)
{
    const std::string shown = fitted(metrics, box, content);
    const auto area = text_box(metrics, box, shown);
    auto params = type(surface, area);
    params.color = color;
    auto element = Forma::Element {}
                       .with_bounds(area)
                       .with_buffer(Forma::slice(surface))
                       .with_text(shown, params, area);
    element.non_interactive();
    const uint32_t id = surface.layer().add(element).id();
    owned.push_back(id);
    return { .element = element, .id = id };
}

void AudioPlayer::relabel(Forma::Surface& surface, const Metrics& metrics, Label& text,
    const Kinesis::AABB2D& box, const std::string& content)
{
    const std::string shown = fitted(metrics, box, content);
    const auto area = text_box(metrics, box, shown);
    text.element.set_text(shown, type(surface, area));
    text.element.retarget(area);
}

AudioPlayer::Label AudioPlayer::button(Forma::Surface& surface, const Metrics& metrics, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, const std::string& content, std::function<void()> act, const glm::vec4& color)
{
    const uint32_t face = dress(surface, owned, box, color, 4.0F);
    surface.layer().set_interactive(face, true);
    const Label made = label(surface, metrics, owned, box, content);
    surface.ctx().on_press(face, IO::MouseButtons::Left,
        [act = std::move(act)](uint32_t, glm::vec2) { act(); });
    return made;
}

void AudioPlayer::divider(Forma::Surface& surface, std::optional<uint32_t>& strip,
    const Kinesis::AABB2D& box, std::function<void(glm::vec2)> dragged)
{
    if (!strip) {
        strip = surface.layer().add(Forma::Element {}.with_name("divider").with_bounds(box)).id();
        surface.ctx().on_drag(*strip, IO::MouseButtons::Left,
            [dragged = std::move(dragged)](uint32_t, glm::vec2 at) { dragged(at); });
    }
    surface.layer().set_bounds(*strip, box);
    surface.layer().set_visible(*strip, true);
    surface.layer().bring_to_front(*strip);
}

uint32_t AudioPlayer::glyph(Forma::Surface& surface, std::vector<uint32_t>& owned,
    const Kinesis::AABB2D& box, std::span<const glm::vec2> shape)
{
    const glm::vec2 pixel = 2.0F / glm::max(glm::vec2(surface.extent()), glm::vec2(1.0F));
    const float half = 0.34F * box.height() / pixel.y;
    std::vector<glm::vec2> ring;
    ring.reserve(shape.size());
    for (const auto& point : shape) {
        ring.push_back(box.center() + point * half * pixel);
    }
    const auto form = Geo::contoured<bool>(
        [ring = std::move(ring)](const bool&) { return ring; }, { Geo::filled(palette().text) }, pixel);
    const uint32_t id = Forma::create_element<bool>(surface, form.geometry, false, form.topology).element.id;
    surface.layer().set_interactive(id, false);
    owned.push_back(id);
    return id;
}

AudioPlayer::AudioPlayer(Forma::Surface surface, std::shared_ptr<AudioSource> source, Events events)
    : m_surface(std::move(surface))
    , m_source(std::move(source))
    , m_events(std::move(events))
    , m_metrics(Metrics::of(m_surface))
{
    m_side_start = -1.0F + m_metrics.margin.x + m_metrics.pad.x;
    m_side_end = m_side_start + 3.0F * m_metrics.width_of("0.00x") + 2.0F * m_metrics.gap.x;
    const float names = std::max(m_metrics.width_of("spectrogram"),
        m_metrics.width_of("grid") + m_metrics.width_of("axis") + m_metrics.width_of("key") + 4.0F * m_metrics.pixel.x);
    const float controls = (cell_width() + 2.0F * m_metrics.pixel.x)
        * std::max(k_outputs_from, static_cast<float>(m_source->outputs) + k_map_cells + 1.0F);
    m_left = std::min(m_side_end + 2.0F * m_metrics.gap.x + std::max(names, controls), 0.0F);
    m_names_left = m_side_end + m_metrics.gap.x;
}

std::vector<AudioPlayer::LaneSpec> AudioPlayer::lanes() const
{
    return {
        { .lane = AudioLane::Waveform, .laid = true, .open = true, .eye = false },
        { .lane = AudioLane::Voices, .laid = true, .open = true, .eye = false },
        { .lane = AudioLane::Regions, .laid = true, .open = true, .eye = false },
    };
}

float AudioPlayer::least_height() const
{
    float rows = 1.0F;
    float gaps = 0.0F;
    for (const auto& spec : lanes()) {
        if (spec.laid) {
            rows += rows_of(spec.lane);
            gaps += 1.0F;
        }
    }
    return std::max(rows * m_metrics.row + gaps * m_metrics.gap.y,
               static_cast<float>(k_side_rows) * (m_metrics.row + m_metrics.gap.y))
        + map_height();
}

float AudioPlayer::map_height() const
{
    const auto& source = *m_source;
    return source.mapped && source.voice_of(*source.mapped) ? k_map_rows * m_metrics.row + m_metrics.gap.y : 0.0F;
}

std::vector<std::pair<const Kakshya::RegionGroup*, size_t>> AudioPlayer::grouping() const
{
    std::vector<std::pair<const Kakshya::RegionGroup*, size_t>> out;
    out.reserve(m_source->groups.size());
    for (const auto& group : m_source->groups) {
        out.emplace_back(group.get(), RegionView::rows(*group));
    }
    return out;
}

float AudioPlayer::rows_of(AudioLane lane) const
{
    if (lane == AudioLane::Voices) {
        const float header = m_metrics.row + k_voice_gap_pixels * m_metrics.pixel.y;
        return (header + static_cast<float>(m_source->voices.size()) * voice_pitch()) / m_metrics.row;
    }
    if (lane == AudioLane::Curves) {
        return k_lane_rows[static_cast<size_t>(lane)] * static_cast<float>(std::max<size_t>(m_source->curves.size(), 1));
    }
    if (lane != AudioLane::Regions) {
        return k_lane_rows[static_cast<size_t>(lane)];
    }
    size_t rows = 0;
    for (const auto& [group, needed] : grouping()) {
        rows += needed;
    }
    return k_lane_rows[static_cast<size_t>(lane)] * static_cast<float>(std::max<size_t>(rows, 1));
}

Kinesis::AABB2D AudioPlayer::side_box(int index, int column, int columns) const
{
    const float cell = (m_side_end - m_side_start - 2.0F * m_metrics.gap.x) / 3.0F;
    const float from = m_side_start + (cell + m_metrics.gap.x) * static_cast<float>(column);
    const float top = m_top - (m_metrics.row + m_metrics.gap.y) * static_cast<float>(index);
    return { .min = { from, top - m_metrics.row },
        .max = { from + cell * static_cast<float>(columns) + m_metrics.gap.x * static_cast<float>(columns - 1), top } };
}

Kinesis::AABB2D AudioPlayer::tick_box(size_t index) const
{
    const float from = m_left + (m_right - m_left) * static_cast<float>(index) / static_cast<float>(k_ticks);
    return { .min = { from, m_bottom }, .max = { std::min(from + 0.2F, m_right), m_bottom + m_metrics.row } };
}

Kinesis::AABB2D AudioPlayer::time_area() const
{
    return { .min = { m_left, lane_box(AudioLane::Regions).min.y }, .max = { m_right, m_top } };
}

uint64_t AudioPlayer::frame_at(float x) const
{
    const auto& view = m_source->view;
    const double along = std::clamp((x - m_left) / std::max(m_right - m_left, 1.0e-6F), 0.0F, 1.0F);
    return view.first + static_cast<uint64_t>(along * static_cast<double>(view.second - view.first));
}

float AudioPlayer::x_of(uint64_t frame) const
{
    const auto& view = m_source->view;
    const double span = std::max<double>(static_cast<double>(view.second - view.first), 1.0);
    const double along = (static_cast<double>(frame) - static_cast<double>(view.first)) / span;
    return m_left + static_cast<float>(std::clamp(along, 0.0, 1.0)) * (m_right - m_left);
}

size_t AudioPlayer::columns_of(size_t most) const
{
    const float pixels = (m_right - m_left) * 0.5F * static_cast<float>(m_surface.extent().x);
    return std::clamp<size_t>(static_cast<size_t>(pixels), 2, most);
}

uint64_t AudioPlayer::column_start(const Stretch& view, size_t column, size_t columns)
{
    return view.first
        + static_cast<uint64_t>(static_cast<double>(view.second - view.first) * static_cast<double>(column) / static_cast<double>(columns));
}

bool AudioPlayer::within(AudioLane lane, glm::vec2 at) const
{
    return open(lane) && at.y >= lane_box(lane).min.y && at.y <= lane_box(lane).max.y;
}

bool AudioPlayer::owns(uint32_t element) const
{
    return std::ranges::find(m_elements, element) != m_elements.end();
}

Forma::Mapped<std::vector<float>> AudioPlayer::shape(Forma::GeometryFn<std::vector<float>> geometry, Topology topology)
{
    auto made = Forma::create_element<std::vector<float>>(m_surface, std::move(geometry), std::vector<float> {}, topology);
    m_surface.layer().set_interactive(made.element.id, false);
    m_elements.push_back(made.element.id);
    return made;
}

void AudioPlayer::put(Forma::Mapped<std::vector<float>>& into, std::vector<float> state)
{
    into.state->write(std::move(state));
    into.sync(&m_surface.layer());
}

void AudioPlayer::build(float top, float bottom, float edge)
{
    const float floor = bottom;
    bottom += map_height();
    m_top = top;
    m_bottom = bottom;
    m_right = edge - m_metrics.pad.x;
    const auto& source = *m_source;
    const float row = m_metrics.row;
    const glm::vec2 gap = m_metrics.gap;

    const Kinesis::AABB2D whole {
        .min = { -1.0F + m_metrics.margin.x, floor - m_metrics.pad.y },
        .max = { edge, top + m_metrics.pad.y }
    };
    const glm::vec4 clear { 0.0F };
    m_elements.push_back(Forma::Pastelle::framed(m_surface, whole, clear, palette().edge, 8.0F));
    m_highlight = Forma::Pastelle::framed(m_surface,
        { .min = whole.min - m_metrics.pixel, .max = whole.max + m_metrics.pixel }, clear, palette().branch, 9.0F);
    m_elements.push_back(m_highlight);

    const auto specs = lanes();
    float total = 0.0F;
    float gaps = 0.0F;
    float closed_rows = 0.0F;
    for (const auto& spec : specs) {
        if (!spec.laid) {
            continue;
        }
        gaps += 1.0F;
        if (!spec.open) {
            closed_rows += 1.0F;
        } else if (spec.lane != AudioLane::Regions && spec.lane != AudioLane::Voices) {
            total += rows_of(spec.lane);
        }
    }

    m_laid_groups = grouping();
    m_laid_curves = source.curves;
    m_laid_guides = guides_now();
    float room = (top - bottom) - row - closed_rows * row - gaps * gap.y;
    const float regions = std::min(row * rows_of(AudioLane::Regions), room);
    room -= regions;
    const float voices = std::min(row * rows_of(AudioLane::Voices), room);
    room -= voices;
    float at = top;
    m_open = {};
    m_has_eye = {};
    for (const auto& spec : specs) {
        const auto index = static_cast<size_t>(spec.lane);
        m_boxes[index] = { .min = { m_left, at }, .max = { m_right, at } };
        if (!spec.laid) {
            continue;
        }
        m_open[index] = spec.open;
        float height = row;
        if (spec.lane == AudioLane::Regions) {
            height = regions;
        } else if (spec.lane == AudioLane::Voices) {
            height = voices;
        } else if (spec.open) {
            height = room * rows_of(spec.lane) / total;
        }
        const Kinesis::AABB2D named {
            .min = { m_names_left, at - std::min(height, row) },
            .max = { m_left - gap.x, at }
        };
        if (spec.open) {
            m_boxes[index].min.y = at - height;
            dress(m_surface, m_elements, m_boxes[index], palette().well, 0.0F);
        }
        if (spec.eye && index < m_eyes.size()) {
            m_eyes[index] = Forma::create<bool>(m_surface, lit_toggle(named, m_metrics.pixel), !source.hidden[index]);
            m_eyes_seen[index] = m_eyes[index].state->version;
            m_has_eye[index] = true;
            m_elements.push_back(m_eyes[index].element.id);
        }
        if (spec.lane != AudioLane::Curves && (spec.lane != AudioLane::Regions || source.groups.empty())) {
            label(m_surface, m_metrics, m_elements, named, std::string(k_lane_names[index]));
        }
        if (spec.open && index < source.guides.size() && height >= 2.0F * row) {
            guide_switches({ .min = { named.min.x, named.min.y - row }, .max = { named.max.x, named.min.y } },
                [weak = std::weak_ptr<AudioSource>(m_source), index]() -> PlotGuides* {
                    const auto held = weak.lock();
                    return held ? &held->guides[index] : nullptr;
                });
        }
        at -= height + gap.y;
    }

    m_backdrop = m_surface.layer().add(Forma::Element {}.with_name("audio_time_" + source.name).with_bounds(time_area())).id();
    m_elements.push_back(m_backdrop);

    auto guide = shape(segments(k_guide, 1.0F), Topology::LINE_LIST);
    if (open(AudioLane::Waveform)) {
        const auto& lane = lane_box(AudioLane::Waveform);
        put(guide, { m_left, lane.center().y, m_right, lane.center().y });
    }
    m_wave = shape(tinted_lines(1.0F), Topology::LINE_LIST);
    build_lanes();
    redraw_guides();
    size_t all_rows = 0;
    for (const auto& [group, needed] : m_laid_groups) {
        all_rows += needed;
    }
    const auto& lane = lane_box(AudioLane::Regions);
    float group_top = lane.max.y;
    m_region_views.clear();
    for (size_t i = 0; i < source.groups.size(); ++i) {
        const float tall = lane.height() * static_cast<float>(m_laid_groups[i].second) / static_cast<float>(all_rows);
        auto view = std::make_shared<RegionView>(m_surface, source.groups[i]);
        view->build(m_metrics, { .min = { lane.min.x, group_top - tall }, .max = { lane.max.x, group_top } });
        label(m_surface, m_metrics, m_elements,
            { .min = { m_names_left, group_top - std::min(tall, m_metrics.row) },
                .max = { m_left - m_metrics.gap.x, group_top } },
            source.groups[i]->name);
        m_region_views.push_back(std::move(view));
        group_top -= tall;
    }
    build_voices();

    m_ticks.clear();
    for (size_t i = 0; i < k_ticks; ++i) {
        m_ticks.push_back(label(m_surface, m_metrics, m_elements, tick_box(i), " "));
    }

    m_playhead = Forma::create_element<float>(m_surface,
        Plot::plot_cursor(time_area(), true, { 1.0F, 0.35F, 0.3F }, 2.0F), 0.0F, Topology::LINE_LIST);
    m_elements.push_back(m_playhead.element.id);
    m_surface.layer().set_interactive(m_playhead.element.id, false);
    m_surface.layer().set_visible(m_playhead.element.id, false);

    m_heads = shape(tinted_lines(2.0F), Topology::LINE_LIST);
    m_heads_shown = false;

    build_controls();
    listen();
    attach();
    attached();
    build_map(floor);
    draw();
}

void AudioPlayer::build_map(float bottom)
{
    if (map_height() <= 0.0F) {
        return;
    }
    const uint32_t id = *m_source->mapped;
    const std::weak_ptr<AudioSource> weak = m_source;
    TimeMapEditor::Events events {
        .window = [weak, id] {
            if (const auto source = weak.lock()) {
                source->open_map_window(id);
                source->mapped.reset();
            } },
        .close = [weak] {
            if (const auto source = weak.lock()) {
                source->mapped.reset();
            } },
    };
    m_map = std::make_shared<TimeMapEditor>(m_surface, m_source->voice_map(id), std::move(events));
    m_map->build({ .min = { m_side_start, bottom }, .max = { m_right, m_bottom - m_metrics.gap.y } });
}

void AudioPlayer::build_controls()
{
    const std::weak_ptr<AudioPlayer> weak = weak_from_this();
    const auto& source = *m_source;
    const auto asks = [weak](std::function<void()> Events::* event) {
        return [weak, event] {
            if (const auto self = weak.lock(); self && self->m_events.*event) {
                (self->m_events.*event)();
            }
        };
    };

    button(m_surface, m_metrics, m_elements, side_box(0), source.name, asks(&Events::pressed));
    const auto play_box = m_events.recapture ? side_box(1, 0, 1) : side_box(1);
    button(m_surface, m_metrics, m_elements, play_box, "", asks(&Events::play));
    m_play_icon = glyph(m_surface, m_elements, play_box, k_play_shape);
    m_stop_icon = glyph(m_surface, m_elements, play_box, k_stop_shape);
    if (m_events.recapture) {
        button(m_surface, m_metrics, m_elements, side_box(1, 1, 2), "recapture", asks(&Events::recapture));
    }
    m_surface.layer().set_visible(m_stop_icon, false);

    const auto loop_box = side_box(2, 0, 1);
    m_loop = Forma::create<bool>(m_surface, lit_toggle(loop_box, m_metrics.pixel), source.loop);
    m_elements.push_back(m_loop.element.id);
    label(m_surface, m_metrics, m_elements, loop_box, "loop");
    button(m_surface, m_metrics, m_elements, side_box(2, 1, 2), switch_name(), asks(&Events::switched));

    m_volume = Forma::create<float>(m_surface, filled_fader(side_box(3, 1, 2), m_metrics.pixel, palette().chosen_edge),
        static_cast<float>(std::clamp(source.volume, 0.0, 1.0)));
    m_elements.push_back(m_volume.element.id);
    label(m_surface, m_metrics, m_elements, side_box(3, 0, 1), "vol");

    m_speed = Forma::create<float>(m_surface, filled_fader(side_box(4, 1, 2), m_metrics.pixel, palette().chosen_edge),
        speed_to_fader(source.speed));
    m_elements.push_back(m_speed.element.id);
    m_speed_text = label(m_surface, m_metrics, m_elements, side_box(4, 0, 1), std::format("{:.2f}x", source.speed));

    m_zoom = Forma::create<float>(m_surface, filled_fader(side_box(5, 1, 2), m_metrics.pixel, palette().chosen_edge), 0.0F);
    m_elements.push_back(m_zoom.element.id);
    m_zoom_seen = m_zoom.state->version;

    m_height = Forma::create<float>(m_surface, filled_riser(*area(AudioPart::Height), m_metrics.pixel, palette().chosen_edge), 0.0F);
    m_elements.push_back(m_height.element.id);
    reflect_height();

    m_seen = { m_loop.state->version, m_volume.state->version, m_speed.state->version };
    m_sounding = false;
}

void AudioPlayer::show_span(double span)
{
    const auto length = static_cast<double>(m_source->length);
    const auto& view = m_source->view;
    span = std::clamp(span, std::min(k_smallest_view, length), length);
    const double middle = 0.5 * static_cast<double>(view.first + view.second);
    const double first = std::clamp(middle - 0.5 * span, 0.0, length - span);
    zoom({ static_cast<uint64_t>(std::llround(first)), static_cast<uint64_t>(std::llround(first + span)) });
}

/** The slider runs from all of the source to its smallest view, by ratio. */
void AudioPlayer::reflect_zoom()
{
    const auto length = static_cast<double>(m_source->length);
    if (m_zooming || length <= k_smallest_view) {
        return;
    }
    const auto span = static_cast<double>(m_source->view.second - m_source->view.first);
    const double along = std::log(std::max(span, k_smallest_view) / length) / std::log(k_smallest_view / length);
    m_zoom.state->write(static_cast<float>(std::clamp(along, 0.0, 1.0)));
    m_zoom.sync(&m_surface.layer());
    m_zoom_seen = m_zoom.state->version;
}

void AudioPlayer::listen()
{
    const std::weak_ptr<AudioPlayer> weak = weak_from_this();
    auto& ctx = m_surface.ctx();

    ctx.on_press(m_backdrop, IO::MouseButtons::Left, [weak](uint32_t, glm::vec2 at) {
        if (const auto self = weak.lock()) {
            if (self->m_events.pressed) {
                self->m_events.pressed();
            }
            self->pressed(at);
        }
    });
    ctx.on_drag(m_backdrop, IO::MouseButtons::Left, [weak](uint32_t, glm::vec2 at) {
        if (const auto self = weak.lock()) {
            self->dragged(at);
        }
    });
    ctx.on_drag_end(m_backdrop, IO::MouseButtons::Left, [weak](uint32_t, glm::vec2) {
        const auto self = weak.lock();
        if (!self) {
            return;
        }
        self->m_during.reset();
        self->refresh_pointer();
        if (std::exchange(self->m_seeking, false) && self->m_events.released) {
            self->m_events.released();
        }
    });
    ctx.on_move(m_backdrop, [weak](uint32_t, glm::vec2 at) {
        if (const auto self = weak.lock()) {
            self->m_hover = at;
            self->refresh_pointer();
        }
    });
    ctx.on_leave(m_backdrop, [weak](uint32_t) {
        if (const auto self = weak.lock()) {
            self->m_hover.reset();
            self->show_pointer(AudioPointer::Arrow);
        }
    });
    ctx.on_scroll(m_backdrop, [weak](uint32_t, glm::vec2 at, double dx, double dy) {
        const auto self = weak.lock();
        const double steps = dy != 0.0 ? dy : dx;
        if (self && steps != 0.0 && has_flag(self->m_surface.ctx().modifiers(), IO::Modifiers::Shift)) {
            self->zoom_up(at, steps);
        }
    });
    ctx.on_drag_begin(m_backdrop, IO::MouseButtons::Middle, [weak](uint32_t, glm::vec2 at) {
        const auto self = weak.lock();
        if (!self) {
            return;
        }
        self->m_lifting.reset();
        self->m_during = AudioPointer::Move;
        self->refresh_pointer();
        for (const auto& [box, shown] : self->plot_boxes()) {
            if (at.y >= box.min.y && at.y <= box.max.y) {
                self->m_lifting = { shown, at };
                self->m_lifting_box = box;
            }
        }
    });
    ctx.on_drag(m_backdrop, IO::MouseButtons::Middle, [weak](uint32_t, glm::vec2 at) {
        const auto self = weak.lock();
        if (!self || !self->m_lifting) {
            return;
        }
        if (has_flag(self->m_surface.ctx().modifiers(), IO::Modifiers::Shift)) {
            self->pan_up(at);
        } else {
            self->m_lifting->second = at;
        }
    });
    ctx.on_drag_end(m_backdrop, IO::MouseButtons::Middle, [weak](uint32_t, glm::vec2) {
        if (const auto self = weak.lock()) {
            self->m_during.reset();
            self->refresh_pointer();
        }
    });
    for (const IO::Keys shift : { IO::Keys::LShift, IO::Keys::RShift }) {
        const auto changed = [weak](uint32_t) {
            if (const auto self = weak.lock()) {
                self->refresh_pointer();
            }
        };
        ctx.on_press(m_backdrop, shift, changed);
        ctx.on_release(m_backdrop, shift, changed);
    }
    ctx.on_press(m_backdrop, IO::MouseButtons::Right, [weak](uint32_t, glm::vec2) {
        if (const auto self = weak.lock(); self && self->m_events.pressed) {
            self->m_events.pressed();
        }
    });
}

void AudioPlayer::pressed(glm::vec2 at)
{
    m_grab.reset();
    m_seeking = false;
    if (on_plot(at)) {
        if ((m_surface.ctx().modifiers() & IO::Modifiers::Shift) == IO::Modifiers {}) {
            m_seeking = true;
            m_during = AudioPointer::Seeking;
            refresh_pointer();
            seek(at.x);
        }
        return;
    }
    if (within(AudioLane::Voices, at)) {
        const float reach = k_grab_pixels * m_metrics.pixel.x;
        const auto& view = m_source->view;
        for (size_t i = 0; i < m_source->voices.size(); ++i) {
            const auto row = voice_row(i);
            const auto& setting = m_source->voices[i].setting;
            if (at.y < row.min.y || at.y > row.max.y
                || setting.end_frame <= view.first || setting.start_frame >= view.second) {
                continue;
            }
            const float from = x_of(setting.start_frame);
            const float to = x_of(setting.end_frame);
            if (at.x < from - reach || at.x > to + reach) {
                continue;
            }
            const float inner = std::min(reach, (to - from) / 3.0F);
            const int end = at.x <= from + inner ? -1 : (at.x >= to - inner ? 1 : 0);
            m_grab = Grab { .voice = i,
                .end = end,
                .offset = static_cast<int64_t>(frame_at(at.x)) - static_cast<int64_t>(setting.start_frame) };
        }
        if (m_grab) {
            m_during = AudioPointer::Move;
            refresh_pointer();
        }
        return;
    }
    if (!within(AudioLane::Regions, at)) {
        return;
    }
    auto& source = *m_source;
    source.taken.reset();
    for (const auto& view : m_region_views) {
        if (const auto index = view->at(at, source.view)) {
            source.taken.emplace(view->group(), *index);
        }
    }
    draw_regions();

    if (source.taken) {
        const auto& region = source.taken->first->regions[source.taken->second];
        source.selected = Stretch { region.start_coordinates[0], region.end_coordinates[0] + 1 };
        source.position.reset();
        show_selection();
        if (m_events.taken) {
            m_events.taken();
        }
    }
}

std::vector<PlotGuides> AudioPlayer::guides_now() const
{
    std::vector<PlotGuides> out(m_source->guides.begin(), m_source->guides.end());
    for (const auto& curves : m_source->curves) {
        out.push_back(curves->guides);
    }
    return out;
}

AudioPlayer::Ticks AudioPlayer::ticks_of(AudioLane lane) const
{
    if (lane != AudioLane::Waveform) {
        return {};
    }
    const double peak = m_source->peak;
    return spread(m_source->shown[static_cast<size_t>(lane)], 3,
        [peak](double at) { return std::format("{:.2g}", (2.0 * at - 1.0) * peak); });
}

AudioPlayer::Ticks AudioPlayer::spread(const Kinesis::AABB1D& shown, size_t count, const std::function<std::string(double)>& value)
{
    Ticks out;
    for (size_t i = 0; i < count; ++i) {
        const double along = count > 1 ? static_cast<double>(i) / static_cast<double>(count - 1) : 0.5;
        out.emplace_back(static_cast<float>(along), value(shown.min + along * shown.width()));
    }
    return out;
}

float AudioPlayer::lift(const Kinesis::AABB1D& shown, double fraction)
{
    return static_cast<float>((fraction - shown.min) / std::max(shown.width(), 1.0e-9));
}

std::vector<std::pair<Kinesis::AABB2D, Kinesis::AABB1D*>> AudioPlayer::plot_boxes()
{
    std::vector<std::pair<Kinesis::AABB2D, Kinesis::AABB1D*>> out;
    for (const AudioLane lane : { AudioLane::Waveform, AudioLane::Spectrogram, AudioLane::Pitch }) {
        if (open(lane)) {
            out.emplace_back(lane_box(lane), &m_source->shown[static_cast<size_t>(lane)]);
        }
    }
    return out;
}

std::string AudioPlayer::legend_of(AudioLane lane) const
{
    return lane == AudioLane::Waveform ? "red under 250 Hz, green to 4 kHz, blue above" : "";
}

void AudioPlayer::draw_guides(const Kinesis::AABB2D& box, const PlotGuides& shows, const Ticks& ticks, const std::string& legend)
{
    const size_t first = m_guide_ids.size();
    const float row = std::min(m_metrics.row, box.height());

    if (shows[static_cast<size_t>(PlotGuide::Grid)]) {
        const glm::vec4 color = palette().edge;
        std::vector<float> lines;
        const auto line = [&lines, &color](float from_x, float from_y, float to_x, float to_y) {
            lines.insert(lines.end(), { from_x, from_y, to_x, to_y, color.r, color.g, color.b });
        };
        for (size_t i = 1; i < k_ticks; ++i) {
            const float x = box.min.x + box.width() * static_cast<float>(i) / static_cast<float>(k_ticks);
            line(x, box.min.y, x, box.max.y);
        }
        for (const auto& [height, reads] : ticks) {
            const float y = box.min.y + box.height() * height;
            line(box.min.x, y, box.max.x, y);
        }
        auto grid = shape(tinted_lines(1.0F), Topology::LINE_LIST);
        m_guide_ids.push_back(m_elements.back());
        m_elements.pop_back();
        put(grid, std::move(lines));
    }
    if (shows[static_cast<size_t>(PlotGuide::Axis)]) {
        for (const auto& [height, reads] : ticks) {
            const float middle = box.min.y + box.height() * height;
            const float low = std::clamp(middle - 0.5F * row, box.min.y, box.max.y - row);
            label(m_surface, m_metrics, m_guide_ids,
                { .min = { box.min.x, low }, .max = { box.min.x + m_metrics.width_of(reads), low + row } }, reads, palette().faded);
        }
    }
    if (shows[static_cast<size_t>(PlotGuide::Legend)] && !legend.empty()) {
        const float wide = std::min(m_metrics.width_of(legend), box.width());
        label(m_surface, m_metrics, m_guide_ids,
            { .min = { box.max.x - wide, box.max.y - row }, .max = box.max }, legend);
    }
    for (size_t i = first; i < m_guide_ids.size(); ++i) {
        m_surface.layer().bring_to_front(m_guide_ids[i]);
    }
}

void AudioPlayer::redraw_guides()
{
    for (const uint32_t id : m_guide_ids) {
        Forma::destroy(m_surface, id);
    }
    m_guide_ids.clear();
    for (const AudioLane lane : { AudioLane::Waveform, AudioLane::Spectrogram, AudioLane::Pitch }) {
        if (open(lane)) {
            draw_guides(lane_box(lane), m_source->guides[static_cast<size_t>(lane)], ticks_of(lane), legend_of(lane));
        }
    }
    draw_lane_guides();
}

void AudioPlayer::show_height(float along)
{
    const double extent = std::pow(k_smallest_shown, std::clamp(static_cast<double>(along), 0.0, 1.0));
    for (const auto& [box, shown] : plot_boxes()) {
        const double first = std::clamp(0.5 * (shown->min + shown->max) - 0.5 * extent, 0.0, 1.0 - extent);
        *shown = { .min = first, .max = first + extent };
    }
}

/** The slider reads the plot zoomed furthest. */
void AudioPlayer::reflect_height()
{
    double narrowest = 1.0;
    for (const auto& [box, shown] : plot_boxes()) {
        narrowest = std::min(narrowest, shown->width());
    }
    const double along = std::log(std::max(narrowest, k_smallest_shown)) / std::log(k_smallest_shown);
    m_height.state->write(static_cast<float>(std::clamp(along, 0.0, 1.0)));
    m_height.sync(&m_surface.layer());
    m_height_seen = m_height.state->version;
}

void AudioPlayer::reshown()
{
    draw();
    redraw_guides();
    reflect_height();
    m_surface.layer().bring_to_front(m_playhead.element.id);
}

void AudioPlayer::zoom_up(glm::vec2 at, double steps)
{
    for (const auto& [box, shown] : plot_boxes()) {
        if (at.y >= box.min.y && at.y <= box.max.y && at.x >= box.min.x && at.x <= box.max.x) {
            auto axis = Kinesis::ViewAxis::over({ .min = box.min.y, .max = box.max.y }, { .min = 0.0, .max = 1.0 });
            axis.visible = *shown;
            axis.zoom(at.y, std::pow(k_zoom_step, steps), k_smallest_shown);
            *shown = axis.visible;
            reshown();
            return;
        }
    }
}

void AudioPlayer::pan_up(glm::vec2 to)
{
    if (!m_lifting) {
        return;
    }
    auto axis = Kinesis::ViewAxis::over(
        { .min = m_lifting_box.min.y, .max = m_lifting_box.max.y }, { .min = 0.0, .max = 1.0 });
    axis.visible = *m_lifting->first;
    axis.pan(m_lifting->second.y, to.y);
    m_lifting->second = to;
    *m_lifting->first = axis.visible;
    reshown();
}

void AudioPlayer::guide_switches(const Kinesis::AABB2D& row, const std::function<PlotGuides*()>& of)
{
    constexpr std::array<std::string_view, 3> names { "grid", "axis", "key" };
    const PlotGuides* now = of();
    if (!now) {
        return;
    }
    float at = row.min.x;
    for (size_t i = 0; i < names.size(); ++i) {
        const std::string name(names[i]);
        const float wide = m_metrics.width_of(name);
        button(m_surface, m_metrics, m_elements, { .min = { at, row.min.y }, .max = { at + wide, row.max.y } }, name, [of, i] {
                if (PlotGuides* guides = of()) {
                    (*guides)[i] = !(*guides)[i];
                } }, (*now)[i] ? palette().chosen_edge : palette().control);
        at += wide + m_metrics.pixel.x * 2.0F;
    }
}

bool AudioPlayer::on_plot(glm::vec2 at) const
{
    return within(AudioLane::Waveform, at) || within(AudioLane::Spectrogram, at) || within(AudioLane::Pitch, at)
        || within(AudioLane::Curves, at);
}

void AudioPlayer::seek(float x)
{
    m_source->position = std::min(frame_at(x), m_source->length - 1);
    if (m_events.sought) {
        m_events.sought();
    }
}

void AudioPlayer::dragged(glm::vec2 at)
{
    if (m_seeking) {
        seek(at.x);
        return;
    }
    if (!m_grab || m_grab->voice >= m_source->voices.size()) {
        return;
    }
    const auto& setting = m_source->voices[m_grab->voice].setting;
    const uint64_t frame = frame_at(at.x);
    Stretch stretch { setting.start_frame, setting.end_frame };
    const uint64_t shortest = std::min(k_shortest_voice, m_source->length);
    if (m_grab->end < 0) {
        stretch.first = std::min(frame, stretch.second - std::min(shortest, stretch.second));
    } else if (m_grab->end > 0) {
        stretch.second = std::clamp(frame, std::min(stretch.first + shortest, m_source->length), m_source->length);
    } else {
        const auto span = static_cast<int64_t>(stretch.second - stretch.first);
        const auto first = std::clamp<int64_t>(static_cast<int64_t>(frame) - m_grab->offset,
            0, static_cast<int64_t>(m_source->length) - span);
        stretch = { static_cast<uint64_t>(first), static_cast<uint64_t>(first + span) };
    }
    m_source->place_voice(m_grab->voice, stretch);
    draw_voices();
}

float AudioPlayer::voice_pitch() const
{
    return 2.0F * (m_metrics.row + k_voice_gap_pixels * m_metrics.pixel.y);
}

float AudioPlayer::cell_width() const
{
    return m_metrics.row * m_metrics.pixel.x / m_metrics.pixel.y;
}

/** The first row of the lane is its header. Each voice then takes two. */
Kinesis::AABB2D AudioPlayer::voice_row(size_t index) const
{
    const auto& lane = lane_box(AudioLane::Voices);
    const float header = m_metrics.row + k_voice_gap_pixels * m_metrics.pixel.y;
    const float top = lane.max.y - header - voice_pitch() * static_cast<float>(index);
    return { .min = { m_left, top - voice_pitch() + k_voice_gap_pixels * m_metrics.pixel.y }, .max = { m_right, top } };
}

/**
 * A control of a voice's row, from and cells counted in squares of a line's height.
 * Those from the outputs on lie on its second line.
 */
Kinesis::AABB2D AudioPlayer::voice_cell(size_t index, float from, float cells) const
{
    const auto row = voice_row(index);
    const float step = cell_width() + 2.0F * m_metrics.pixel.x;
    const bool second = from >= k_outputs_from;
    const float left = m_side_end + m_metrics.gap.x + step * (second ? from - k_outputs_from : from);
    const float top = second ? row.max.y - m_metrics.row - k_voice_gap_pixels * m_metrics.pixel.y : row.max.y;
    return { .min = { left, top - m_metrics.row }, .max = { left + step * cells - 2.0F * m_metrics.pixel.x, top } };
}

Kinesis::AABB2D AudioPlayer::header_cell(int from_right) const
{
    const float right = m_left - m_metrics.gap.x - (cell_width() + 2.0F * m_metrics.pixel.x) * static_cast<float>(from_right);
    const float top = lane_box(AudioLane::Voices).max.y;
    return { .min = { right - cell_width(), top - m_metrics.row }, .max = { right, top } };
}

std::vector<uint32_t> AudioPlayer::voice_state() const
{
    std::vector<uint32_t> out;
    out.reserve(m_source->voices.size() * 3 + 1);
    for (size_t i = 0; i < m_source->voices.size(); ++i) {
        uint32_t routed = 0;
        for (const auto& seat : m_source->voices[i].seats) {
            routed |= 1U << (seat.output % 31U);
        }
        const auto& voice = m_source->voices[i];
        out.push_back(voice.id);
        out.push_back(routed);
        out.push_back((voice.setting.loop ? 1U : 0U) | (voice.setting.backward ? 2U : 0U) | (voice.curve ? 4U : 0U));
    }
    out.push_back(m_source->mapped.value_or(0));
    return out;
}

void AudioPlayer::build_voices()
{
    m_voice_icons.clear();
    m_voice_laid = voice_state();
    if (!open(AudioLane::Voices)) {
        return;
    }
    const std::weak_ptr<AudioPlayer> weak = weak_from_this();
    const auto acts = [weak](std::function<void(AudioSource&)> act) {
        return [weak, act = std::move(act)] {
            if (const auto self = weak.lock()) {
                if (self->m_events.pressed) {
                    self->m_events.pressed();
                }
                act(*self->m_source);
            }
        };
    };
    const auto icon = [this](const Kinesis::AABB2D& box, std::span<const glm::vec2> shape) {
        return glyph(m_surface, m_elements, box, shape);
    };

    const auto all = header_cell(1);
    button(m_surface, m_metrics, m_elements, all, "", acts([](AudioSource& source) {
        bool any = false;
        for (size_t i = 0; i < source.voices.size(); ++i) {
            any = any || source.voice_sounding(i);
        }
        for (size_t i = 0; i < source.voices.size(); ++i) {
            any ? source.stop_voice(i) : source.play_voice(i);
        }
    }));
    m_all_icons = { icon(all, k_play_shape), icon(all, k_stop_shape) };
    m_surface.layer().set_visible(m_all_icons[1], false);

    button(m_surface, m_metrics, m_elements, header_cell(0), "+", acts([](AudioSource& source) {
        static_cast<void>(source.add_voice(source.selected.value_or(Stretch { 0, source.length })));
    }));

    for (size_t i = 0; i < m_source->voices.size(); ++i) {
        const glm::vec3 color = k_voice_colors[m_source->voices[i].id % k_voice_colors.size()];
        const auto play = voice_cell(i, 0.0F, 1.0F);
        button(m_surface, m_metrics, m_elements, play, "", acts([i](AudioSource& source) {
            source.voice_sounding(i) ? source.stop_voice(i) : source.play_voice(i);
        }),
            glm::vec4(color * 0.45F, 1.0F));
        m_voice_icons.push_back({ icon(play, k_play_shape), icon(play, k_stop_shape) });
        m_surface.layer().set_visible(m_voice_icons.back()[1], false);

        const auto restart = voice_cell(i, 1.0F, 1.0F);
        button(m_surface, m_metrics, m_elements, restart, "", acts([i](AudioSource& source) { source.play_voice(i); }));
        icon(restart, k_bar_shape);
        icon(restart, k_back_shape);

        const bool backward = m_source->voices[i].setting.backward;
        const bool curved = m_source->voices[i].curve.has_value();
        const auto reverse = voice_cell(i, 2.0F, 1.0F);
        button(m_surface, m_metrics, m_elements, reverse, "",
            acts([i, backward](AudioSource& source) { source.reverse_voice(i, !backward); }),
            curved ? palette().ground : (backward ? palette().chosen_edge : palette().control));
        icon(reverse, k_rewind_left_shape);
        icon(reverse, k_rewind_right_shape);

        const bool loop = m_source->voices[i].setting.loop;
        button(m_surface, m_metrics, m_elements, voice_cell(i, 3.0F, k_loop_cells), "loop",
            acts([i, loop](AudioSource& source) { source.loop_voice(i, !loop); }), loop ? palette().chosen_edge : palette().control);

        float at = k_outputs_from;
        for (uint32_t output = 0; output < m_source->outputs; ++output) {
            const bool routed = m_source->voice_routed(i, output);
            button(m_surface, m_metrics, m_elements, voice_cell(i, at, 1.0F), std::format("{}", output + 1),
                acts([i, output, routed](AudioSource& source) { source.route_voice(i, output, !routed); }),
                routed ? palette().chosen_wash : palette().control);
            at += 1.0F;
        }
        const uint32_t id = m_source->voices[i].id;
        const bool shown = m_source->mapped == id;
        button(m_surface, m_metrics, m_elements, voice_cell(i, at, k_map_cells), "map",
            acts([id](AudioSource& source) {
                source.mapped = source.mapped == id ? std::nullopt : std::optional<uint32_t> { id };
            }),
            shown ? palette().chosen_edge : (curved ? palette().chosen_wash : palette().control));
        button(m_surface, m_metrics, m_elements, voice_cell(i, at + k_map_cells, 1.0F), "x",
            acts([i](AudioSource& source) { source.remove_voice(i); }));
    }
    m_bars = shape(tinted_boxes(m_metrics.pixel), Topology::TRIANGLE_LIST);
}

void AudioPlayer::draw_voices()
{
    m_voice_drawn.clear();
    for (const auto& voice : m_source->voices) {
        m_voice_drawn.push_back(voice.setting.start_frame);
        m_voice_drawn.push_back(voice.setting.end_frame);
    }
    if (!open(AudioLane::Voices)) {
        return;
    }
    const auto& view = m_source->view;
    const float edge = 3.0F * m_metrics.pixel.x;
    std::vector<float> boxes;
    for (size_t i = 0; i < m_source->voices.size() && i < m_voice_icons.size(); ++i) {
        const auto& setting = m_source->voices[i].setting;
        if (setting.end_frame <= view.first || setting.start_frame >= view.second) {
            continue;
        }
        const auto row = voice_row(i);
        const float from = x_of(setting.start_frame);
        const float to = std::max(x_of(setting.end_frame), from + 2.0F * edge);
        const glm::vec3 color = k_voice_colors[m_source->voices[i].id % k_voice_colors.size()];
        const auto box = [&boxes, &row](float left, float right, const glm::vec3& tint) {
            boxes.insert(boxes.end(), { left, right, row.min.y, row.max.y, tint.r, tint.g, tint.b });
        };
        box(from, to, color * 0.5F);
        box(from, from + edge, color);
        box(to - edge, to, color);
    }
    put(m_bars, std::move(boxes));
}

void AudioPlayer::follow_voices()
{
    if (!open(AudioLane::Voices)) {
        return;
    }
    const auto& source = *m_source;
    const auto& view = source.view;
    const auto& wave = lane_box(AudioLane::Waveform);
    std::vector<float> heads;
    bool any = false;
    for (size_t i = 0; i < m_voice_icons.size() && i < source.voices.size(); ++i) {
        const bool playing = source.voice_sounding(i);
        any = any || playing;
        m_surface.layer().set_visible(m_voice_icons[i][0], !playing);
        m_surface.layer().set_visible(m_voice_icons[i][1], playing);
        const auto at = playing ? source.voice_position(i) : std::nullopt;
        if (!at || *at < view.first || *at >= view.second) {
            continue;
        }
        const float x = x_of(*at);
        const auto row = voice_row(i);
        const glm::vec3 color = k_voice_colors[source.voices[i].id % k_voice_colors.size()];
        heads.insert(heads.end(), { x, row.min.y, x, row.max.y, 1.0F, 1.0F, 1.0F });
        if (open(AudioLane::Waveform)) {
            heads.insert(heads.end(), { x, wave.min.y, x, wave.max.y, color.r, color.g, color.b });
        }
    }
    m_surface.layer().set_visible(m_all_icons[0], !any);
    m_surface.layer().set_visible(m_all_icons[1], any);

    if (!heads.empty() || m_heads_shown) {
        m_heads_shown = !heads.empty();
        put(m_heads, std::move(heads));
    }
}

std::optional<Kinesis::AABB2D> AudioPlayer::area(VoicePart part, size_t voice) const
{
    if (!open(AudioLane::Voices) || voice >= m_source->voices.size()) {
        return std::nullopt;
    }
    const float after = k_outputs_from + static_cast<float>(m_source->outputs);
    switch (part) {
    case VoicePart::Bar:
        return voice_row(voice);
    case VoicePart::Play:
        return voice_cell(voice, 0.0F, 1.0F);
    case VoicePart::Restart:
        return voice_cell(voice, 1.0F, 1.0F);
    case VoicePart::Reverse:
        return voice_cell(voice, 2.0F, 1.0F);
    case VoicePart::Loop:
        return voice_cell(voice, 3.0F, k_loop_cells);
    case VoicePart::Map:
        return voice_cell(voice, after, k_map_cells);
    case VoicePart::Remove:
        return voice_cell(voice, after + k_map_cells, 1.0F);
    }
    return std::nullopt;
}

std::optional<Kinesis::AABB2D> AudioPlayer::output_area(size_t voice, uint32_t output) const
{
    if (!open(AudioLane::Voices) || voice >= m_source->voices.size() || output >= m_source->outputs) {
        return std::nullopt;
    }
    return voice_cell(voice, k_outputs_from + static_cast<float>(output), 1.0F);
}

void AudioPlayer::attach()
{
    const auto& source = *m_source;
    const auto area = time_area();

    Forma::NavigatorOptions given;
    given.smallest_across = k_smallest_view;
    given.grid_across = 1.0;
    given.smallest_up = 1.0;
    given.color = { 1.0F, 0.9F, 0.5F, 1.0F };
    given.select_button = IO::MouseButtons::Right;

    const Stretch view = source.view;
    m_navigator = Forma::Navigator::attach(m_surface, m_backdrop,
        Kinesis::ViewAxis::over({ .min = m_left, .max = m_right }, { .min = 0.0, .max = static_cast<double>(source.length) }),
        Kinesis::ViewAxis::over({ .min = area.min.y, .max = area.max.y }, { .min = 0.0, .max = 1.0 }),
        given);

    if (view.first != 0 || view.second < source.length) {
        m_navigator.show({ .min = static_cast<double>(view.first), .max = static_cast<double>(view.second) },
            { .min = 0.0, .max = 1.0 });
    }
    show_selection();
    reflect_zoom();

    const std::weak_ptr<AudioPlayer> weak = weak_from_this();
    m_navigator.on_view([weak](const Kinesis::ViewAxis& across, const Kinesis::ViewAxis&) {
        if (const auto self = weak.lock()) {
            self->m_source->view = { static_cast<uint64_t>(std::llround(across.visible.min)),
                static_cast<uint64_t>(std::llround(across.visible.max)) };
            self->reflect_zoom();
            self->draw();
        }
    });
    m_navigator.on_select([weak](const std::optional<Forma::NavigatorSelection>& chosen) {
        const auto self = weak.lock();
        if (!self || self->m_showing) {
            return;
        }
        auto& held = *self->m_source;
        held.selected.reset();
        held.band.reset();
        if (chosen) {
            const auto first = static_cast<uint64_t>(std::llround(std::max(chosen->across.min, 0.0)));
            const auto end = std::min<uint64_t>(static_cast<uint64_t>(std::llround(std::max(chosen->across.max, 0.0))), held.length);
            if (end > first) {
                held.selected = Stretch { first, end };
                held.position.reset();
            }
        }
        self->chosen(chosen);
        if (self->m_events.selected) {
            self->m_events.selected();
        }
    },
        [weak](const std::optional<Forma::NavigatorSelection>&) {
            if (const auto self = weak.lock(); self && !self->m_showing) {
                self->m_during = AudioPointer::Selecting;
                self->refresh_pointer();
            }
        },
        [weak](const std::optional<Forma::NavigatorSelection>&) {
            if (const auto self = weak.lock()) {
                self->m_during.reset();
                self->refresh_pointer();
            }
        });

    m_surface.layer().bring_to_front(m_navigator.overlay_id());
    m_surface.layer().bring_to_front(m_playhead.element.id);
}

void AudioPlayer::clear()
{
    if (m_map) {
        m_map->clear();
        m_map.reset();
    }
    clear_lanes();
    for (const auto& view : m_region_views) {
        view->clear();
    }
    m_region_views.clear();
    if (m_navigator) {
        m_navigator.detach();
    }
    for (auto* owned : { &m_guide_ids, &m_elements }) {
        for (const uint32_t id : *owned) {
            Forma::destroy(m_surface, id);
        }
        owned->clear();
    }
    m_lifting.reset();
    m_hover.reset();
    m_during.reset();
    show_pointer(AudioPointer::Arrow);
}

AudioPointer AudioPlayer::pointer_at(glm::vec2 at) const
{
    if (on_plot(at)) {
        return AudioPointer::Select;
    }
    if (within(AudioLane::Voices, at)) {
        const auto& view = m_source->view;
        for (size_t i = 0; i < m_source->voices.size(); ++i) {
            const auto row = voice_row(i);
            const auto& setting = m_source->voices[i].setting;
            if (at.y >= row.min.y && at.y <= row.max.y && setting.end_frame > view.first && setting.start_frame < view.second
                && at.x >= x_of(setting.start_frame) && at.x <= x_of(setting.end_frame)) {
                return AudioPointer::Grab;
            }
        }
    }
    return AudioPointer::Arrow;
}

void AudioPlayer::refresh_pointer()
{
    show_pointer(m_during ? *m_during : (m_hover ? pointer_at(*m_hover) : AudioPointer::Arrow));
}

void AudioPlayer::show_pointer(AudioPointer which)
{
    if (which == m_pointer) {
        return;
    }
    m_pointer = which;
    std::shared_ptr<const Core::CursorImage> image;
    if (which != AudioPointer::Arrow) {
        static constexpr std::array<std::pair<Portal::Text::Icon, glm::vec2>, 7> k_pictures { {
            { Portal::Text::Icon::Close, { 0.0F, 0.0F } },
            { Portal::Text::Icon::Crosshair, { 0.0F, 0.0F } },
            { Portal::Text::Icon::Pencil, { -0.85F, -0.85F } },
            { Portal::Text::Icon::Hand, { 0.0F, 0.0F } },
            { Portal::Text::Icon::Move, { 0.0F, 0.0F } },
            { Portal::Text::Icon::Beam, { 0.0F, 0.0F } },
            { Portal::Text::Icon::Marquee, { 0.0F, 0.0F } },
        } };
        const auto& [icon, hotspot] = k_pictures[static_cast<size_t>(which)];
        auto& held = m_cursors[static_cast<size_t>(which)];
        if (!held) {
            try {
                held = Forma::Pastelle::cursor_image(icon, hotspot);
            } catch (const std::exception&) {
                held = nullptr;
            }
        }
        image = held;
    }
    m_surface.set_cursor(image);
}

bool AudioPlayer::set_edge(bool end, bool band)
{
    if (!m_navigator || !m_hover) {
        return false;
    }
    if (band && !within(AudioLane::Spectrogram, *m_hover)) {
        return false;
    }
    auto chosen = m_navigator.selection().value_or(Forma::NavigatorSelection {
        .across = { .min = 0.0, .max = static_cast<double>(m_source->length) }, .up = { .min = 0.0, .max = 1.0 } });
    auto& axis = band ? chosen.up : chosen.across;
    const double at = band ? m_navigator.up().to_content(m_hover->y) : m_navigator.across().to_content(m_hover->x);
    (end ? axis.max : axis.min) = at;
    if (axis.min > axis.max) {
        std::swap(axis.min, axis.max);
    }
    if (!(axis.max > axis.min)) {
        return false;
    }
    m_navigator.select(chosen);
    return true;
}

void AudioPlayer::draw_wave()
{
    const auto& source = *m_source;
    if (!open(AudioLane::Waveform)) {
        put(m_wave, {});
        return;
    }
    const auto& lane = lane_box(AudioLane::Waveform);
    const size_t columns = columns_of(k_columns);
    const auto& shown = source.shown[static_cast<size_t>(AudioLane::Waveform)];
    const auto at_level = [&](float level) {
        return lane.min.y + lane.height() * std::clamp(lift(shown, 0.5 + 0.5 * level), 0.0F, 1.0F);
    };
    std::vector<float> peaks;
    std::vector<float> body;
    peaks.reserve(columns * 7);
    body.reserve(columns * 7);
    std::vector<double> samples;
    for (size_t column = 0; column < columns; ++column) {
        const uint64_t from = column_start(source.view, column, columns);
        const uint64_t to = std::max(column_start(source.view, column + 1, columns), from + 1);
        samples.assign(to - from, 0.0);
        source.stream->get_channel_frames(std::span<double>(samples), 0, from);

        double low = samples.front();
        double high = samples.front();
        double squares = 0.0;
        for (const double sample : samples) {
            low = std::min(low, sample);
            high = std::max(high, sample);
            squares += sample * sample;
        }
        const auto rms = static_cast<float>(std::sqrt(squares / static_cast<double>(samples.size())));

        const float x = lane.min.x + lane.width() * (static_cast<float>(column) + 0.5F) / static_cast<float>(columns);
        const float bottom = at_level(std::clamp(static_cast<float>(low) / source.peak, -1.0F, 1.0F));
        const float top = at_level(std::clamp(static_cast<float>(high) / source.peak, -1.0F, 1.0F));
        const float inner = std::min(rms / source.peak, 1.0F);
        const glm::vec3 tint = tint_of(source, from, to);
        const glm::vec3 faint = tint * 0.5F;

        peaks.insert(peaks.end(), { x, bottom, x, std::max(top, bottom + m_metrics.pixel.y), faint.r, faint.g, faint.b });
        body.insert(body.end(), { x, at_level(-inner), x, at_level(inner), tint.r, tint.g, tint.b });
    }
    peaks.insert(peaks.end(), body.begin(), body.end());
    put(m_wave, std::move(peaks));
}

void AudioPlayer::draw_regions()
{
    const auto& source = *m_source;
    for (const auto& view : m_region_views) {
        view->draw(source.view, source.taken && source.taken->first == view->group()
                ? std::optional(source.taken->second)
                : std::nullopt);
    }
}

void AudioPlayer::draw_ticks()
{
    const auto& source = *m_source;
    for (size_t i = 0; i < m_ticks.size(); ++i) {
        const auto at = static_cast<double>(column_start(source.view, i, k_ticks));
        relabel(m_surface, m_metrics, m_ticks[i], tick_box(i), std::format("{:.3f} s", at / source.rate));
    }
}

void AudioPlayer::draw()
{
    if (m_elements.empty()) {
        return;
    }
    draw_wave();
    draw_lanes();
    draw_regions();
    draw_voices();
    draw_ticks();
}

void AudioPlayer::set_active(bool active)
{
    if (!m_elements.empty()) {
        m_surface.layer().set_visible(m_highlight, active);
    }
}

bool AudioPlayer::follow()
{
    auto& source = *m_source;
    bool relay = grouping() != m_laid_groups || source.curves != m_laid_curves || guides_now() != m_laid_guides || voice_state() != m_voice_laid;
    if (!relay) {
        std::vector<uint64_t> stretches;
        for (const auto& voice : source.voices) {
            stretches.push_back(voice.setting.start_frame);
            stretches.push_back(voice.setting.end_frame);
        }
        if (stretches != m_voice_drawn) {
            draw_voices();
        }
        follow_voices();
        if (m_map) {
            m_map->follow();
        }
    }

    if (m_zoom.state->version != m_zoom_seen) {
        m_zoom_seen = m_zoom.state->version;
        m_zoom.sync(&m_surface.layer());
        const auto length = static_cast<double>(source.length);
        if (length > k_smallest_view) {
            m_zooming = true;
            show_span(length * std::pow(k_smallest_view / length, static_cast<double>(m_zoom.state->value)));
            m_zooming = false;
        }
    }

    if (m_height.state->version != m_height_seen) {
        m_height_seen = m_height.state->version;
        m_height.sync(&m_surface.layer());
        show_height(m_height.state->value);
        draw();
        redraw_guides();
        m_surface.layer().bring_to_front(m_playhead.element.id);
    }

    for (size_t i = 0; i < m_eyes.size(); ++i) {
        if (m_has_eye[i] && m_eyes[i].state->version != m_eyes_seen[i]) {
            m_eyes_seen[i] = m_eyes[i].state->version;
            source.hidden[i] = !m_eyes[i].state->value;
            relay = true;
        }
    }

    const std::array<uint64_t, 3> now { m_loop.state->version, m_volume.state->version, m_speed.state->version };
    if (now != m_seen) {
        const auto before = std::exchange(m_seen, now);
        if (now[0] != before[0]) {
            source.loop = m_loop.state->value;
            m_loop.sync(&m_surface.layer());
        }
        if (now[1] != before[1]) {
            source.volume = m_volume.state->value;
            m_volume.sync(&m_surface.layer());
            for (const auto& one : source.audition) {
                one->slice(0).scale = source.volume;
            }
        }
        if (now[2] != before[2]) {
            source.speed = std::exp2((static_cast<double>(m_speed.state->value) - 0.5) * 4.0);
            m_speed.sync(&m_surface.layer());
            relabel(m_surface, m_metrics, m_speed_text, side_box(4, 0, 1), std::format("{:.2f}x", source.speed));
            for (const auto& one : source.audition) {
                one->slice(0).speed = source.speed;
            }
        }
    }

    const bool playing = source.sounding();
    bool head = false;
    const auto at = playing && !m_seeking ? source.audition.front()->position(0) : source.position;
    if (at && *at >= source.view.first && *at < source.view.second) {
        m_playhead.state->write((x_of(*at) - m_left) / (m_right - m_left));
        m_playhead.sync(&m_surface.layer());
        head = true;
    }
    m_surface.layer().set_visible(m_playhead.element.id, head);
    if (playing != m_sounding) {
        m_sounding = playing;
        m_surface.layer().set_visible(m_play_icon, !playing);
        m_surface.layer().set_visible(m_stop_icon, playing);
    }
    return relay;
}

std::optional<Kinesis::AABB2D> AudioPlayer::area(AudioPart part) const
{
    switch (part) {
    case AudioPart::Time:
        return time_area();
    case AudioPart::Play:
        return m_events.recapture ? side_box(1, 0, 1) : side_box(1);
    case AudioPart::Recapture:
        return m_events.recapture ? std::optional(side_box(1, 1, 2)) : std::nullopt;
    case AudioPart::Switch:
        return side_box(2, 1, 2);
    case AudioPart::Zoom:
        return side_box(5, 1, 2);
    case AudioPart::Height: {
        const auto cell = side_box(5, 0, 1);
        const float wide = m_metrics.row * m_metrics.pixel.x / m_metrics.pixel.y;
        const float left = cell.center().x - 0.5F * wide;
        return Kinesis::AABB2D {
            .min = { left, cell.max.y - 3.0F * m_metrics.row - 2.0F * m_metrics.gap.y },
            .max = { left + wide, cell.max.y }
        };
    }
    case AudioPart::AddVoice:
        return open(AudioLane::Voices) ? std::optional(header_cell(0)) : std::nullopt;
    case AudioPart::PlayVoices:
        return open(AudioLane::Voices) ? std::optional(header_cell(1)) : std::nullopt;
    }
    return std::nullopt;
}

std::optional<Kinesis::AABB2D> AudioPlayer::area(AudioLane lane) const
{
    return open(lane) ? std::optional(lane_box(lane)) : std::nullopt;
}

std::optional<Kinesis::AABB2D> AudioPlayer::area(TimeMapPart part) const
{
    return m_map ? m_map->area(part) : std::nullopt;
}

std::optional<Kinesis::AABB2D> AudioPlayer::area(TimeShape shape) const
{
    return m_map ? m_map->area(shape) : std::nullopt;
}

void AudioPlayer::zoom(const Stretch& stretch)
{
    m_navigator.show({ .min = static_cast<double>(stretch.first), .max = static_cast<double>(stretch.second) },
        { .min = 0.0, .max = 1.0 });
}

void AudioPlayer::show_all()
{
    m_navigator.reset_view();
}

void AudioPlayer::show_selection()
{
    if (!m_navigator) {
        return;
    }
    const auto selected = m_source->selected;
    if (!selected) {
        m_showing = true;
        m_navigator.select(std::nullopt);
        m_showing = false;
        return;
    }
    const Kinesis::AABB1D up = selection_up().value_or(Kinesis::AABB1D { .min = 0.0, .max = 1.0 });
    m_showing = true;
    m_navigator.select(Forma::NavigatorSelection {
        .across = { .min = static_cast<double>(selected->first), .max = static_cast<double>(selected->second) },
        .up = up });
    m_showing = false;
}

void AudioPlayer::toggle_loop()
{
    m_loop.state->write(!m_source->loop);
}

} // namespace MayaFlux::Yantra::Common
