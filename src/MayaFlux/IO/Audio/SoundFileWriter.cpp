#include "SoundFileWriter.hpp"

#include "MayaFlux/IO/CodecContext/AudioEncodeContext.hpp"
#include "MayaFlux/IO/CodecContext/FFmpegMuxContext.hpp"
#include "MayaFlux/IO/FileWriter.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/Source/SoundStreamContainer.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Kakshya/Utils/DataUtils.hpp"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

#include <chrono>
#include <cstddef>

namespace MayaFlux::IO {

// =========================================================================
// Constructor / destructor
// =========================================================================

SoundFileWriter::SoundFileWriter()
    : m_state(std::make_shared<State>())
{
}

SoundFileWriter::~SoundFileWriter()
{
    m_state->closing.store(true, std::memory_order_release);
}

// =========================================================================
// Lifecycle
// =========================================================================

bool SoundFileWriter::open(const std::string& filepath,
    uint32_t channels,
    uint32_t sample_rate,
    AVCodecID explicit_codec,
    const SoundWriteOptions& options)
{
    if (is_open() && !m_state->closing.load(std::memory_order_acquire)) {
        set_error("open() called while already open");
        return false;
    }

    if (channels == 0 || sample_rate == 0) {
        set_error("open: no channels or no sample rate");
        return false;
    }

    const auto resolved = resolve_write_path(filepath);
    if (!av_guess_format(nullptr, resolved.c_str(), nullptr)) {
        set_error("open: no format for '" + resolved + "'");
        return false;
    }

    std::error_code ec;
    const auto folder = std::filesystem::path(resolved).parent_path();
    if (!folder.empty() && !std::filesystem::is_directory(folder, ec)) {
        set_error("open: no folder for '" + resolved + "'");
        return false;
    }

    if (m_state->used) {
        m_state = std::make_shared<State>();
    }
    m_channels = channels;
    m_state->used = true;
    m_state->result = m_state->settled.get_future().share();
    m_state->open.store(true, std::memory_order_release);

    std::thread(&SoundFileWriter::worker_loop, m_state,
        resolved, channels, sample_rate, explicit_codec, options)
        .detach();

    return true;
}

std::future<bool> SoundFileWriter::close()
{
    State& state = *m_state;

    if (!state.used) {
        std::promise<bool> refused;
        refused.set_value(false);
        return refused.get_future();
    }

    if (!state.closing.exchange(true, std::memory_order_acq_rel)) {
        return state.answer.get_future();
    }

    return std::async(std::launch::deferred,
        [result = state.result]() { return result.get(); });
}

// =========================================================================
// Write — interleaved doubles
// =========================================================================

void SoundFileWriter::write(std::span<const double> interleaved, uint32_t num_frames)
{
    if (!is_open() || interleaved.empty())
        return;

    uint32_t frames = num_frames > 0
        ? num_frames
        : static_cast<uint32_t>(interleaved.size() / (m_channels > 0 ? m_channels : 1));

    post(FrameChunk {
        .samples = std::vector<double>(interleaved.begin(), interleaved.end()),
        .num_frames = frames });
}

void SoundFileWriter::write(const std::vector<Kakshya::DataVariant>& planar)
{
    if (!is_open() || planar.empty())
        return;

    const auto& ch0 = std::get<std::vector<double>>(planar[0]);
    auto frames = static_cast<uint32_t>(ch0.size());
    if (frames == 0)
        return;

    PlanarChunk chunk;
    chunk.num_frames = frames;
    chunk.channels.reserve(planar.size());
    for (const auto& v : planar)
        chunk.channels.push_back(std::get<std::vector<double>>(v));

    post(std::move(chunk));
}

void SoundFileWriter::write(const std::shared_ptr<Buffers::AudioBuffer>& buffer)
{
    if (!is_open() || !buffer)
        return;

    const auto& data = buffer->get_data();
    if (data.empty())
        return;

    post(FrameChunk { .samples = data, .num_frames = static_cast<uint32_t>(data.size()) });
}

void SoundFileWriter::write(const std::shared_ptr<Kakshya::SoundStreamContainer>& container)
{
    if (!is_open() || !container)
        return;

    const auto& data = container->get_data();
    if (data.empty())
        return;

    if (container->get_structure().organization == Kakshya::OrganizationStrategy::INTERLEAVED
        && container->get_num_channels() > 1) {
        const auto interleaved = Kakshya::convert_variant<double>(data.front());
        const auto planar = Kakshya::deinterleave_channels<double>(
            std::span<const double>(interleaved.data(), interleaved.size()), container->get_num_channels());
        write(std::vector<Kakshya::DataVariant>(planar.begin(), planar.end()));
        return;
    }

    write(data);
}

// =========================================================================
// Error
// =========================================================================

std::string SoundFileWriter::last_error() const
{
    std::lock_guard lock(m_state->error_mutex);
    return m_state->error;
}

void SoundFileWriter::set_error(std::string msg)
{
    std::lock_guard lock(m_state->error_mutex);
    m_state->error = std::move(msg);
}

// =========================================================================
// Internal helpers
// =========================================================================

bool SoundFileWriter::post(const WorkItem& item)
{
    return !m_state->closing.load(std::memory_order_acquire) && m_state->queue->push(item);
}

// =========================================================================
// Worker loop
// =========================================================================

void SoundFileWriter::worker_loop(const std::shared_ptr<State>& state,
    const std::string& filepath,
    uint32_t channels,
    uint32_t sample_rate,
    AVCodecID codec_id,
    const SoundWriteOptions& options)
{
    FFmpegMuxContext mux;
    AudioEncodeContext enc;

    const auto report = [&state, &filepath](const std::string& msg) {
        {
            std::lock_guard lock(state->error_mutex);
            state->error = msg;
        }
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "SoundFileWriter '{}': {}", filepath, msg);
    };

    const auto finish = [&state](bool ok) {
        state->open.store(false, std::memory_order_release);
        state->answer.set_value(ok);
        state->settled.set_value(ok);
    };

    const auto fail = [&report, &finish](const std::string& msg) {
        report(msg);
        finish(false);
    };

    if (!mux.open(filepath)) {
        fail(mux.last_error());
        return;
    }

    if (!enc.open(mux, sample_rate, channels, codec_id, options)) {
        fail(enc.last_error());
        return;
    }

    for (const auto& [key, value] : options.tags.entries) {
        av_dict_set(&mux.format_context->metadata, key.c_str(), value.c_str(), 0);
    }

    if (!mux.write_header()) {
        fail(mux.last_error());
        return;
    }

    bool ok = true;

    while (true) {
        const bool closing = state->closing.load(std::memory_order_acquire);
        auto item = state->queue->pop();
        if (!item) {
            if (closing)
                break;
            std::this_thread::yield();
            continue;
        }

        if (std::holds_alternative<FrameChunk>(*item)) {
            auto& fc = std::get<FrameChunk>(*item);
            if (!enc.encode_frames(std::span<const double>(fc.samples), fc.num_frames, mux)) {
                report(enc.last_error());
                ok = false;
            }
        } else {
            auto& pc = std::get<PlanarChunk>(*item);
            const auto ch = static_cast<uint32_t>(pc.channels.size());
            std::vector<double> interleaved(static_cast<size_t>(pc.num_frames) * ch);

            for (uint32_t f = 0; f < pc.num_frames; ++f) {
                for (uint32_t c = 0; c < ch; ++c)
                    interleaved[(size_t)f * ch + c] = pc.channels[c][f];
            }

            if (!enc.encode_frames(interleaved, pc.num_frames, mux)) {
                report(enc.last_error());
                ok = false;
            }
        }
    }

    if (ok && !enc.drain(mux)) {
        report(enc.last_error());
        ok = false;
    }
    mux.close();
    finish(ok);
}

} // namespace MayaFlux::IO
