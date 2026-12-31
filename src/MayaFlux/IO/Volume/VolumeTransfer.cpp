#include "VolumeTransfer.hpp"

#include "MayaFlux/IO/FileWriter.hpp"

#include "MayaFlux/Buffers/State/VolumeGridBuffer.hpp"

#include "MayaFlux/Kriya/Awaiters/DelayAwaiters.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::IO {

// ============================================================================
// download_volume
// ============================================================================

std::optional<Kakshya::VolumeData> download_volume(
    const std::shared_ptr<Buffers::VolumeGridBuffer>& volume,
    const std::vector<std::string>& field_names)
{
    if (!volume) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "download_volume: null volume");
        return std::nullopt;
    }

    const auto names = field_names.empty() ? volume->get_field_names() : field_names;
    if (names.empty()) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "download_volume: volume declares no fields");
        return std::nullopt;
    }

    Kakshya::VolumeData result;
    result.lattice = volume->get_lattice();
    if (const auto placement = volume->get_placement(); placement != glm::mat4(1.0F)) {
        result.facets.set(Kakshya::volume_placement(), placement);
    }
    result.fields.reserve(names.size());

    const size_t cells = result.cell_count();

    std::vector<std::string> batch_names;
    std::vector<std::pair<void*, size_t>> batch_dsts;
    std::vector<std::vector<glm::vec4>> padded;

    batch_names.reserve(names.size());
    batch_dsts.reserve(names.size());
    padded.reserve(names.size());

    for (const auto& name : names) {
        if (!volume->has_field(name)) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "download_volume: no field named '{}', skipped", name);
            continue;
        }

        const size_t stride = volume->get_field_stride(name);

        Kakshya::VolumeField field;
        field.name = name;
        field.semantics = volume->get_field_semantics(name);

        if (stride == sizeof(float)) {
            field.values = std::vector<float>(cells);
            result.fields.push_back(std::move(field));
            auto& values = *result.fields.back().as_scalar();
            batch_names.push_back(name);
            batch_dsts.emplace_back(values.data(), cells * sizeof(float));
            continue;
        }

        if (stride == sizeof(glm::vec4)) {
            field.values = std::vector<glm::vec3>(cells);
            result.fields.push_back(std::move(field));
            auto& scratch = padded.emplace_back(cells);
            batch_names.push_back(name);
            batch_dsts.emplace_back(scratch.data(), cells * sizeof(glm::vec4));
            continue;
        }

        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "download_volume: field '{}' has stride {}, which VolumeData "
            "cannot represent (expected {} or {})",
            name, stride, sizeof(float), sizeof(glm::vec4));
    }

    volume->read_fields(batch_names, batch_dsts);

    size_t vector_index = 0;
    for (auto& field : result.fields) {
        auto* out = field.as_vector();
        if (!out) {
            continue;
        }
        const auto& src = padded[vector_index++];
        for (size_t i = 0; i < cells; ++i) {
            (*out)[i] = glm::vec3(src[i]);
        }
    }

    if (result.fields.empty()) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "download_volume: no field was downloaded");
        return std::nullopt;
    }

    if (!result.is_consistent()) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "download_volume: resulting VolumeData failed is_consistent()");
        return std::nullopt;
    }

    MF_DEBUG(Journal::Component::IO, Journal::Context::FileIO,
        "download_volume: {}x{}x{} lattice, {} of {} fields",
        result.lattice.resolution.x, result.lattice.resolution.y,
        result.lattice.resolution.z, result.fields.size(), names.size());

    return result;
}

// ============================================================================
// upload_volume
// ============================================================================

bool upload_volume(
    const Kakshya::VolumeData& data,
    const std::shared_ptr<Buffers::VolumeGridBuffer>& volume)
{
    if (!volume) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "upload_volume: null volume");
        return false;
    }

    if (!data.is_consistent()) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "upload_volume: VolumeData failed is_consistent()");
        return false;
    }

    size_t uploaded = 0;

    for (const auto& field : data.fields) {
        if (!volume->has_field(field.name)) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "upload_volume: no field named '{}' on this volume, skipped", field.name);
            continue;
        }

        const size_t stride = volume->get_field_stride(field.name);

        const auto narrowed = field.narrowed();
        if (const auto* scalars = std::get_if<std::vector<float>>(&narrowed)) {
            if (stride != sizeof(float)) {
                MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                    "upload_volume: field '{}' has stride {}, but VolumeData holds a scalar "
                    "(expected {}), skipped",
                    field.name, stride, sizeof(float));
                continue;
            }
            volume->seed_raw(field.name, scalars->data(), scalars->size() * sizeof(float));
            ++uploaded;
            continue;
        }

        const auto* vectors = std::get_if<std::vector<glm::vec3>>(&narrowed);
        if (stride != sizeof(glm::vec4)) {
            MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
                "upload_volume: field '{}' has stride {}, but VolumeData holds a vector "
                "(expected {}), skipped",
                field.name, stride, sizeof(glm::vec4));
            continue;
        }

        std::vector<glm::vec4> padded(vectors->size());
        for (size_t i = 0; i < vectors->size(); ++i) {
            padded[i] = glm::vec4((*vectors)[i], 0.0F);
        }
        volume->seed_raw(field.name, padded.data(), padded.size() * sizeof(glm::vec4));
        ++uploaded;
    }

    if (uploaded == 0) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "upload_volume: no field was uploaded");
        return false;
    }

    MF_DEBUG(Journal::Component::IO, Journal::Context::FileIO,
        "upload_volume: {} of {} fields", uploaded, data.fields.size());

    const auto* placement = data.facets.get(Kakshya::volume_placement());
    volume->set_placement(placement ? *placement : glm::mat4(1.0F));

    return true;
}

std::vector<Buffers::VolumeGridBuffer::FieldDecl> volume_field_decls(const Kakshya::VolumeData& data)
{
    std::vector<Buffers::VolumeGridBuffer::FieldDecl> decls;
    decls.reserve(data.fields.size());
    for (const auto& field : data.fields) {
        decls.push_back({
            .name = field.name,
            .stride_bytes = field.is_vector() ? sizeof(glm::vec4) : sizeof(float),
            .double_buffered = true,
            .semantics = field.semantics,
        });
    }
    return decls;
}

// ============================================================================
// save_volume
// ============================================================================

bool save_volume(
    const Kakshya::VolumeData& data,
    const std::string& filepath,
    const VolumeWriteOptions& options)
{
    auto writer = VolumeWriterRegistry::instance().create_writer(filepath);
    if (!writer) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_volume: no writer registered for extension of '{}'", filepath);
        return false;
    }

    const bool ok = writer->write(filepath, data, options);
    if (!ok) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_volume: writer failed: {}", writer->get_last_error());
    }
    return ok;
}

bool save_volume(
    const std::shared_ptr<Buffers::VolumeGridBuffer>& volume,
    const std::string& filepath,
    const VolumeWriteOptions& options,
    const std::vector<std::string>& field_names)
{
    auto data = download_volume(volume, field_names);
    if (!data) {
        return false;
    }

    return save_volume(*data, filepath, options);
}

// ============================================================================
// VolumeCapture
// ============================================================================

namespace {
    std::atomic<uint32_t> g_next_capture_id { 1 };
}

VolumeCapture::VolumeCapture(
    Vruta::TaskScheduler& scheduler,
    std::shared_ptr<Buffers::VolumeGridBuffer> volume,
    std::string path_pattern,
    std::vector<std::string> field_names,
    VolumeWriteOptions options,
    VolumeWriteHook write)
    : m_scheduler(scheduler)
    , m_volume(std::move(volume))
    , m_pattern(std::move(path_pattern))
    , m_fields(std::move(field_names))
    , m_options(std::move(options))
    , m_write(write ? std::move(write)
                    : [](Kakshya::VolumeData&& d, const std::string& p,
                          const VolumeWriteOptions& o) {
                          return save_volume(d, p, o);
                      })
{
}

VolumeCapture::~VolumeCapture()
{
    stop();
}

bool VolumeCapture::capture_frame()
{
    if (m_max_frames != 0 && m_frame >= m_max_frames) {
        return false;
    }

    auto data = download_volume(m_volume, m_fields);
    if (!data) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "VolumeCapture: readback failed at frame {}", m_frame);
        return false;
    }

    if (!m_write(std::move(*data), resolve_sequence_path(m_pattern, m_frame), m_options)) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "VolumeCapture: write failed at frame {}", m_frame);
        return false;
    }

    ++m_frame;
    return true;
}

void VolumeCapture::start(uint32_t max_frames, uint64_t frame_interval)
{
    if (!m_volume) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "VolumeCapture: cannot start, null volume");
        return;
    }

    stop();

    m_frame = 0;
    m_max_frames = max_frames;
    m_recording = true;
    m_task_name = "volume_capture_"
        + std::to_string(g_next_capture_id.fetch_add(1, std::memory_order_relaxed));

    auto routine = [](Vruta::TaskScheduler&,
                       VolumeCapture* capture,
                       uint64_t interval) -> Vruta::GraphicsRoutine {
        auto& p = co_await Kriya::GetGraphicsPromise {};
        while (!p.should_terminate && capture->capture_frame()) {
            co_await Kriya::FrameDelay { .frames_to_wait = interval };
        }
        capture->m_recording = false;
    };

    m_scheduler.add_task(
        std::make_shared<Vruta::GraphicsRoutine>(
            routine(m_scheduler, this, frame_interval)),
        { .name = m_task_name });

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "VolumeCapture: recording '{}' every {} frame(s), {}",
        m_pattern, frame_interval,
        max_frames == 0 ? std::string("unbounded")
                        : std::format("{} frames", max_frames));
}

void VolumeCapture::stop()
{
    if (!m_recording) {
        return;
    }

    m_scheduler.cancel_task(m_task_name);
    m_task_name.clear();
    m_recording = false;

    MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
        "VolumeCapture: stopped after {} frames", m_frame);
}

} // namespace MayaFlux::IO
