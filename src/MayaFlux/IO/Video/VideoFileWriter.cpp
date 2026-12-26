#include "VideoFileWriter.hpp"

#include "MayaFlux/IO/CodecContext/FFmpegMuxContext.hpp"
#include "MayaFlux/IO/CodecContext/VideoEncodeContext.hpp"
#include "MayaFlux/IO/FileWriter.hpp"

#include "MayaFlux/Buffers/Textures/TextureBuffer.hpp"

#include "MayaFlux/Kakshya/Source/TextureContainer.hpp"
#include "MayaFlux/Kakshya/Source/VideoStreamContainer.hpp"

#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
#include "MayaFlux/Core/Backends/Windowing/Window.hpp"

#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/DisplayService.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/pixfmt.h>
}

namespace MayaFlux::IO {

namespace {

    AVPixelFormat vk_format_to_avpixfmt(uint32_t vk_fmt_uint)
    {
        switch (static_cast<vk::Format>(vk_fmt_uint)) {
        case vk::Format::eR8G8B8A8Unorm:
        case vk::Format::eR8G8B8A8Srgb:
            return AV_PIX_FMT_RGBA;
        case vk::Format::eB8G8R8A8Unorm:
        case vk::Format::eB8G8R8A8Srgb:
            return AV_PIX_FMT_BGRA;
        case vk::Format::eR16G16B16A16Sfloat:
            return AV_PIX_FMT_RGBA64LE;
        default:
            return AV_PIX_FMT_BGRA;
        }
    }

    AVPixelFormat image_format_to_avpixfmt(Portal::Graphics::ImageFormat fmt)
    {
        using F = Portal::Graphics::ImageFormat;
        switch (fmt) {
        case F::RGBA8:
        case F::RGBA8_SRGB:
            return AV_PIX_FMT_RGBA;
        case F::BGRA8:
        case F::BGRA8_SRGB:
            return AV_PIX_FMT_BGRA;
        case F::RGB8:
            return AV_PIX_FMT_RGB24;
        case F::RGBA16F:
        case F::RGBA16:
            return AV_PIX_FMT_RGBA64LE;
        case F::RGBA32F:
            return AV_PIX_FMT_RGBAF32LE;
        default:
            return AV_PIX_FMT_NONE;
        }
    }

} // namespace

// =========================================================================
// Constructor / destructor
// =========================================================================

VideoFileWriter::VideoFileWriter()
    : m_state(std::make_shared<State>())
{
}

VideoFileWriter::~VideoFileWriter()
{
    detach_capture();
    m_state->closing.store(true, std::memory_order_release);
}

// =========================================================================
// Screen capture
// =========================================================================

bool VideoFileWriter::record(const std::shared_ptr<Core::Window>& window,
    const std::string& filepath,
    double frame_rate,
    AVCodecID codec_id)
{
    if (!window) {
        set_error("record: null window");
        return false;
    }

    auto* svc = Registry::BackendRegistry::instance()
                    .get_service<Registry::Service::DisplayService>();
    if (!svc || !svc->register_frame_observer) {
        set_error("record: DisplayService unavailable");
        return false;
    }

    if (m_observer_id.load(std::memory_order_acquire) != 0)
        stop_recording();

    if (m_state->used && (!is_open() || m_state->closing.load(std::memory_order_acquire))) {
        m_state = std::make_shared<State>();
    }

    m_capture_filepath = filepath;
    m_capture_frame_rate = frame_rate;
    m_capture_codec_id = codec_id;
    m_capture_window = window;
    m_capture_opened.store(false, std::memory_order_release);
    m_gate = std::make_shared<CaptureGate>();

    if (!window->is_capture_enabled()) {
        window->set_capture_enabled(true);
        m_capture_did_enable = true;
    }

    auto handle = std::static_pointer_cast<void>(window);

    uint32_t obs_id = svc->register_frame_observer(handle,
        [this, gate = m_gate](
            const std::shared_ptr<std::vector<uint8_t>>& buf,
            uint32_t w, uint32_t h, uint32_t vk_fmt) {
            gate->inside.fetch_add(1);
            if (!gate->shut.load()) {
                on_captured_frame(buf, w, h, vk_fmt);
            }
            gate->inside.fetch_sub(1);
            gate->inside.notify_all();
        });

    if (obs_id == 0) {
        set_error("record: register_frame_observer returned 0 — "
                  "capture not yet active for this window");
        if (m_capture_did_enable) {
            window->set_capture_enabled(false);
            m_capture_did_enable = false;
        }
        m_capture_window.reset();
        return false;
    }

    m_observer_id.store(obs_id, std::memory_order_release);

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "[VideoFileWriter] record: observer {} registered for '{}' -> '{}'",
        obs_id, window->get_create_info().title, filepath);

    return true;
}

void VideoFileWriter::on_captured_frame(const std::shared_ptr<std::vector<uint8_t>>& pixels,
    uint32_t width, uint32_t height, uint32_t vk_format)
{
    if (!pixels || pixels->empty())
        return;

    if (!m_capture_opened.exchange(true, std::memory_order_acq_rel)) {
        const AVPixelFormat av_fmt = vk_format_to_avpixfmt(vk_format);
        if (!open(m_capture_filepath, width, height,
                m_capture_frame_rate, av_fmt, m_capture_codec_id)) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "[VideoFileWriter] record: failed to open encoder for '{}': {}",
                m_capture_filepath, last_error());
            m_capture_opened.store(false, std::memory_order_release);
            return;
        }
    }

    if (!is_open())
        return;

    post(RawFrame {
        .pixels = pixels,
        .width = width,
        .height = height });
}

void VideoFileWriter::detach_capture()
{
    const uint32_t obs_id = m_observer_id.exchange(0, std::memory_order_acq_rel);
    if (obs_id == 0)
        return;

    auto* svc = Registry::BackendRegistry::instance()
                    .get_service<Registry::Service::DisplayService>();
    if (svc && svc->unregister_frame_observer && m_capture_window) {
        svc->unregister_frame_observer(
            std::static_pointer_cast<void>(m_capture_window), obs_id);
    }

    m_gate->shut.store(true);
    for (auto running = m_gate->inside.load(); running != 0; running = m_gate->inside.load()) {
        m_gate->inside.wait(running);
    }

    if (m_capture_did_enable && m_capture_window) {
        m_capture_window->set_capture_enabled(false);
        m_capture_did_enable = false;
    }

    m_capture_window.reset();
}

std::future<bool> VideoFileWriter::stop_recording()
{
    detach_capture();
    return close();
}

// =========================================================================
// Lifecycle
// =========================================================================

bool VideoFileWriter::open(const std::string& filepath,
    uint32_t width,
    uint32_t height,
    double frame_rate,
    AVPixelFormat src_pixel_format,
    AVCodecID explicit_codec)
{
    if (is_open() && !m_state->closing.load(std::memory_order_acquire)) {
        set_error("open() called while already open");
        return false;
    }

    if (width == 0 || height == 0 || frame_rate <= 0.0) {
        set_error("open: no size or no frame rate");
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
    m_width = width;
    m_height = height;
    m_src_fmt = src_pixel_format;
    m_state->used = true;
    m_state->open.store(true, std::memory_order_release);

    std::thread(&VideoFileWriter::worker_loop, m_state,
        resolved, width, height, frame_rate, src_pixel_format, explicit_codec)
        .detach();

    return true;
}

std::future<bool> VideoFileWriter::close()
{
    detach_capture();

    if (!m_state->used || m_state->closing.exchange(true, std::memory_order_acq_rel)) {
        std::promise<bool> refused;
        refused.set_value(false);
        return refused.get_future();
    }

    return m_state->answer.get_future();
}

// =========================================================================
// Write — raw pixels (capture path lands here; m_width/m_height from open())
// =========================================================================

void VideoFileWriter::write(const uint8_t* pixels, size_t size)
{
    if (!is_open() || !pixels || size == 0)
        return;
    post(RawFrame {
        .pixels = std::make_shared<std::vector<uint8_t>>(pixels, pixels + size),
        .width = m_width,
        .height = m_height });
}

void VideoFileWriter::write(std::span<const uint8_t> pixels)
{
    if (!is_open() || pixels.empty())
        return;
    post(RawFrame {
        .pixels = std::make_shared<std::vector<uint8_t>>(pixels.begin(), pixels.end()),
        .width = m_width,
        .height = m_height });
}

// =========================================================================
// Write — TextureContainer
// =========================================================================

void VideoFileWriter::write(const std::shared_ptr<Kakshya::TextureContainer>& container,
    uint32_t layer)
{
    if (!is_open() || !container)
        return;

    auto span = container->pixel_bytes(layer);
    if (span.empty()) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "VideoFileWriter::write(TextureContainer): pixel_bytes empty for layer {}",
            layer);
        return;
    }

    post(RawFrame {
        .pixels = std::make_shared<std::vector<uint8_t>>(span.begin(), span.end()),
        .width = container->get_width(),
        .height = container->get_height() });
}

// =========================================================================
// Write — VideoStreamContainer / CameraContainer
// =========================================================================

void VideoFileWriter::write(const std::shared_ptr<Kakshya::VideoStreamContainer>& container,
    uint64_t frame_index)
{
    if (!is_open() || !container)
        return;

    auto span = container->get_frame_pixels(frame_index);
    if (span.empty()) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "VideoFileWriter::write(VideoStreamContainer): get_frame_pixels({}) returned empty",
            frame_index);
        return;
    }

    post(RawFrame {
        .pixels = std::make_shared<std::vector<uint8_t>>(span.begin(), span.end()),
        .width = container->get_width(),
        .height = container->get_height() });
}

// =========================================================================
// Write — TextureBuffer
// =========================================================================

void VideoFileWriter::write(const std::shared_ptr<Buffers::TextureBuffer>& buffer)
{
    if (!is_open() || !buffer)
        return;

    if (buffer->get_pixel_data().empty() && !buffer->has_texture()) {
        MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
            "VideoFileWriter::write(TextureBuffer): no CPU pixels and no GPU texture");
        return;
    }

    post(DownloadCmd { .buffer = buffer });
}

// =========================================================================
// Error / post
// =========================================================================

std::string VideoFileWriter::last_error() const
{
    std::lock_guard lock(m_state->error_mutex);
    return m_state->error;
}

void VideoFileWriter::set_error(std::string msg)
{
    std::lock_guard lock(m_state->error_mutex);
    m_state->error = std::move(msg);
}

bool VideoFileWriter::post(const WorkItem& item)
{
    return !m_state->closing.load(std::memory_order_acquire) && m_state->queue->push(item);
}

// =========================================================================
// Worker loop
// =========================================================================

void VideoFileWriter::worker_loop(const std::shared_ptr<State>& state,
    const std::string& filepath,
    uint32_t width,
    uint32_t height,
    double frame_rate,
    AVPixelFormat src_fmt,
    AVCodecID codec_id)
{
    FFmpegMuxContext mux;
    VideoEncodeContext enc;

    const auto set_error = [&state](std::string msg) {
        std::lock_guard lock(state->error_mutex);
        state->error = std::move(msg);
    };

    const auto finish = [&state](bool ok) {
        state->open.store(false, std::memory_order_release);
        state->answer.set_value(ok);
    };

    const auto fail = [&](const std::string& msg) {
        set_error(msg);
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "[VideoFileWriter] '{}': {}", filepath, msg);
        finish(false);
    };

    if (!mux.open(filepath)) {
        fail(mux.last_error());
        return;
    }
    if (!enc.open(mux, width, height, frame_rate, src_fmt, codec_id)) {
        fail(enc.last_error());
        return;
    }
    if (!mux.write_header()) {
        fail(mux.last_error());
        return;
    }

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "[VideoFileWriter] worker started: '{}' {}x{} @{:.3f}fps",
        filepath, width, height, frame_rate);

    bool frames_ok = true;

    while (true) {
        const bool closing = state->closing.load(std::memory_order_acquire);
        auto item_opt = state->queue->pop();
        if (!item_opt) {
            if (closing)
                break;
            std::this_thread::sleep_for(std::chrono::microseconds(100));
            continue;
        }

        std::visit([&](auto& cmd) {
            using T = std::decay_t<decltype(cmd)>;

            if constexpr (std::is_same_v<T, RawFrame>) {
                if (!enc.encode_frame(cmd.pixels->data(), cmd.pixels->size(),
                        cmd.width, cmd.height, mux)) {
                    set_error(enc.last_error());
                    frames_ok = false;
                    MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                        "[VideoFileWriter] encode_frame failed: {}", enc.last_error());
                }
            }

            else if constexpr (std::is_same_v<T, DownloadCmd>) {
                const auto img_fmt = cmd.buffer->get_format();
                const AVPixelFormat av_fmt = image_format_to_avpixfmt(img_fmt);
                if (av_fmt == AV_PIX_FMT_NONE) {
                    MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                        "[VideoFileWriter] DownloadCmd: unsupported ImageFormat {}",
                        static_cast<int>(img_fmt));
                    return;
                }

                const auto& cpu = cmd.buffer->get_pixel_data();
                if (!cpu.empty()) {
                    if (!enc.encode_frame(cpu.data(), cpu.size(),
                            cmd.buffer->get_width(), cmd.buffer->get_height(), mux)) {
                        set_error(enc.last_error());
                        frames_ok = false;
                        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                            "[VideoFileWriter] encode_frame (cpu) failed: {}", enc.last_error());
                    }
                    return;
                }

                auto tex = cmd.buffer->get_texture();
                if (!tex) {
                    MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                        "[VideoFileWriter] DownloadCmd: no CPU pixels and no GPU texture");
                    return;
                }

                using Portal::Graphics::TextureLoom;
                const size_t mip0_bytes = static_cast<size_t>(tex->get_width())
                    * tex->get_height()
                    * TextureLoom::get_bytes_per_pixel(img_fmt);

                if (mip0_bytes == 0)
                    return;

                std::vector<uint8_t> pixels(mip0_bytes);

                TextureLoom::instance().download_data(tex, pixels.data(), mip0_bytes);

                if (!enc.encode_frame(pixels.data(), pixels.size(),
                        tex->get_width(), tex->get_height(), mux)) {
                    set_error(enc.last_error());
                    frames_ok = false;
                    MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                        "[VideoFileWriter] encode_frame (gpu) failed: {}", enc.last_error());
                }
            }
        },
            *item_opt);
    }

    const bool drained = enc.drain(mux);
    if (!drained) {
        set_error(enc.last_error());
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "[VideoFileWriter] drain failed: {}", enc.last_error());
    }
    const bool ok = frames_ok && drained;

    mux.close();
    finish(ok);

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "[VideoFileWriter] worker finished: '{}' status={}",
        filepath, ok ? "ok" : "error");
}

} // namespace MayaFlux::IO
