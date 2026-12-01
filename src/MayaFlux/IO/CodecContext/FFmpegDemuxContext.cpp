#include "FFmpegDemuxContext.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

namespace MayaFlux::IO {

// =========================================================================
// Static members
// =========================================================================

std::atomic<bool> FFmpegDemuxContext::s_ffmpeg_initialized { false };
std::mutex FFmpegDemuxContext::s_ffmpeg_init_mutex;

// =========================================================================
// Lifecycle
// =========================================================================

FFmpegDemuxContext::~FFmpegDemuxContext()
{
    close();
}

void FFmpegDemuxContext::init_ffmpeg()
{
    std::lock_guard<std::mutex> lock(s_ffmpeg_init_mutex);
    if (!s_ffmpeg_initialized.exchange(true)) {
        av_log_set_level(AV_LOG_WARNING);
    }
}

bool FFmpegDemuxContext::open(const std::string& filepath)
{
    close();
    init_ffmpeg();

    if (filepath.find('\0') != std::string::npos) {
        m_last_error = "open: path contains an embedded NUL byte";
        return false;
    }

    if (avformat_open_input(&format_context, filepath.c_str(), nullptr, nullptr) < 0) {
        m_last_error = "avformat_open_input failed: " + filepath;
        return false;
    }

    if (avformat_find_stream_info(format_context, nullptr) < 0) {
        avformat_close_input(&format_context);
        m_last_error = "avformat_find_stream_info failed: " + filepath;
        return false;
    }

    return true;
}

bool FFmpegDemuxContext::open_memory(std::span<const uint8_t> bytes)
{
    close();
    init_ffmpeg();

    if (bytes.empty()) {
        m_last_error = "open_memory: no bytes";
        return false;
    }

    m_memory = bytes;
    m_memory_position = 0;

    constexpr int k_io_bytes = 32 * 1024;
    auto* buffer = static_cast<unsigned char*>(av_malloc(k_io_bytes));
    if (buffer) {
        m_io = avio_alloc_context(buffer, k_io_bytes, 0, this,
            &FFmpegDemuxContext::read_memory, nullptr, &FFmpegDemuxContext::seek_memory);
        if (!m_io) {
            av_free(buffer);
        }
    }

    format_context = m_io ? avformat_alloc_context() : nullptr;
    if (!format_context) {
        close();
        m_last_error = "open_memory: allocation failed";
        return false;
    }
    format_context->pb = m_io;
    format_context->flags |= AVFMT_FLAG_CUSTOM_IO;

    if (avformat_open_input(&format_context, nullptr, nullptr, nullptr) < 0) {
        close();
        m_last_error = "open_memory: the content was not recognised";
        return false;
    }

    return true;
}

int FFmpegDemuxContext::read_memory(void* opaque, uint8_t* buffer, int size)
{
    auto& self = *static_cast<FFmpegDemuxContext*>(opaque);
    const size_t left = self.m_memory.size() - self.m_memory_position;
    if (left == 0 || size <= 0) {
        return AVERROR_EOF;
    }
    const size_t count = std::min(left, static_cast<size_t>(size));
    std::memcpy(buffer, self.m_memory.data() + self.m_memory_position, count);
    self.m_memory_position += count;
    return static_cast<int>(count);
}

int64_t FFmpegDemuxContext::seek_memory(void* opaque, int64_t offset, int whence)
{
    auto& self = *static_cast<FFmpegDemuxContext*>(opaque);
    const auto size = static_cast<int64_t>(self.m_memory.size());
    if ((whence & AVSEEK_SIZE) != 0) {
        return size;
    }

    int64_t base = 0;
    switch (whence & ~AVSEEK_FORCE) {
    case SEEK_SET:
        break;
    case SEEK_CUR:
        base = static_cast<int64_t>(self.m_memory_position);
        break;
    case SEEK_END:
        base = size;
        break;
    default:
        return AVERROR(EINVAL);
    }

    if (offset < -base || offset > size - base) {
        return AVERROR(EINVAL);
    }
    self.m_memory_position = static_cast<size_t>(base + offset);
    return base + offset;
}

void FFmpegDemuxContext::close()
{
    if (format_context) {
        avformat_close_input(&format_context);
        format_context = nullptr;
    }
    if (m_io) {
        av_freep(&m_io->buffer);
        avio_context_free(&m_io);
    }
    m_memory = {};
    m_memory_position = 0;
    m_last_error.clear();
}

bool FFmpegDemuxContext::open_device(const std::string& device_name,
    const std::string& format_name,
    AVDictionary** options)
{
    close();
    init_ffmpeg();

    const AVInputFormat* fmt = av_find_input_format(format_name.c_str());
    if (!fmt) {
        m_last_error = "av_find_input_format failed for: " + format_name;
        return false;
    }

    int ret = avformat_open_input(&format_context,
        device_name.c_str(), fmt, options);
    if (ret < 0) {
        char errbuf[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, errbuf, sizeof(errbuf));
        m_last_error = "avformat_open_input failed for device: "
            + device_name + " (" + errbuf + ")";
        return false;
    }

    if (avformat_find_stream_info(format_context, nullptr) < 0) {
        avformat_close_input(&format_context);
        m_last_error = "avformat_find_stream_info failed for device: " + device_name;
        return false;
    }

    return true;
}

// =========================================================================
// Stream discovery
// =========================================================================

int FFmpegDemuxContext::find_best_stream(int media_type, const void** out_codec) const
{
    const AVCodec* codec = nullptr;
    int idx = -1;
    if (format_context) {
        idx = av_find_best_stream(
            format_context,
            static_cast<AVMediaType>(media_type),
            -1, -1,
            &codec,
            0);
    }

    if (out_codec)
        *out_codec = codec;

    return idx;
}

AVStream* FFmpegDemuxContext::get_stream(int index) const
{
    if (!format_context || index < 0 || static_cast<unsigned>(index) >= format_context->nb_streams)
        return nullptr;
    return format_context->streams[index];
}

unsigned int FFmpegDemuxContext::stream_count() const
{
    return format_context ? format_context->nb_streams : 0U;
}

// =========================================================================
// Seeking
// =========================================================================

bool FFmpegDemuxContext::seek(int stream_index, int64_t timestamp)
{
    if (!format_context)
        return false;

    if (stream_index >= 0 && static_cast<unsigned>(stream_index) >= format_context->nb_streams) {
        m_last_error = "seek: stream index out of range";
        return false;
    }

    int ret = av_seek_frame(format_context, stream_index, timestamp, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        m_last_error = "av_seek_frame failed";
        return false;
    }
    return true;
}

void FFmpegDemuxContext::flush()
{
    // No-op at format level; codec flush is the stream context's responsibility.
    // Provided here so callers have a symmetric flush call site.
}

// =========================================================================
// Metadata / regions
// =========================================================================

void FFmpegDemuxContext::extract_container_metadata(FileMetadata& out) const
{
    if (!format_context)
        return;

    out.format = format_context->iformat->name;
    out.mime_type = format_context->iformat->mime_type
        ? format_context->iformat->mime_type
        : "application/" + std::string(format_context->iformat->name);

    ContainerInfo info;
    if (format_context->duration != AV_NOPTS_VALUE)
        info.duration_seconds = static_cast<double>(format_context->duration) / static_cast<double>(AV_TIME_BASE);
    info.bit_rate = static_cast<int64_t>(format_context->bit_rate);
    out.set(info);

    ContainerTags tags;
    AVDictionaryEntry* tag = nullptr;
    while ((tag = av_dict_get(format_context->metadata, "", tag, AV_DICT_IGNORE_SUFFIX)))
        tags.entries.emplace_back(tag->key, tag->value);
    out.set(std::move(tags));
}

std::vector<FileRegion> FFmpegDemuxContext::extract_chapter_regions() const
{
    std::vector<FileRegion> regions;
    if (!format_context)
        return regions;

    for (unsigned i = 0; i < format_context->nb_chapters; ++i) {
        const AVChapter* ch = format_context->chapters[i];
        FileRegion r;
        r.type = "chapter";
        r.name = "chapter_" + std::to_string(i);

        AVDictionaryEntry* title = av_dict_get(ch->metadata, "title", nullptr, 0);
        if (title)
            r.name = title->value;

        double tb = av_q2d(ch->time_base);
        r.start_coordinates = { static_cast<uint64_t>(ch->start * tb * 1000) };
        r.end_coordinates = { static_cast<uint64_t>(ch->end * tb * 1000) };
        r.set(ChapterInfo { .chapter_index = i });

        regions.push_back(std::move(r));
    }
    return regions;
}

double FFmpegDemuxContext::duration_seconds() const
{
    if (!format_context || format_context->duration == AV_NOPTS_VALUE)
        return 0.0;
    return static_cast<double>(format_context->duration) / static_cast<double>(AV_TIME_BASE);
}

} // namespace MayaFlux::IO
