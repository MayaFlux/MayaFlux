#include "Trace.hpp"

#include "MayaFlux/Buffers/Forma/SeriesTable.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Forma/Internal/Atelier.hpp"
#include "MayaFlux/Portal/Forma/Plot/SeriesBuilder.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Portal/Forma/Target.hpp"

namespace MayaFlux::Portal::Forma::Plot {

namespace {

    constexpr size_t k_vertices_per_segment = 6;

    [[nodiscard]] float aspect_of(const Surface& surface)
    {
        const auto extent = surface.extent();
        return extent.y > 0 ? static_cast<float>(extent.x) / static_cast<float>(extent.y) : 1.F;
    }

    [[nodiscard]] bool is_double(Kakshya::GpuDataFormat format) noexcept
    {
        return format == Kakshya::GpuDataFormat::FLOAT64 || format == Kakshya::GpuDataFormat::VEC2_U32;
    }

    void require_format(Kakshya::GpuDataFormat format, const char* who)
    {
        if (format != Kakshya::GpuDataFormat::FLOAT32 && !is_double(format)) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(),
                "{}: element format {} is not drawable, use FLOAT32, FLOAT64 or VEC2_U32",
                who, static_cast<int>(format));
        }
    }

    void require(const TraceSpec& spec)
    {
        require_format(spec.format, "Trace");
        if (spec.count < 2) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "Trace: a trace needs at least two samples, got {}", spec.count);
        }
    }

    [[nodiscard]] Buffers::SeriesRow row_of(const TraceSpec& spec, uint64_t source, float aspect)
    {
        return Buffers::SeriesRow {
            .source = source,
            .count = spec.count,
            .stride = std::max(spec.stride, 1U),
            .first = spec.offset,
            .encoding = is_double(spec.format) ? 1U : 0U,
            .range_min = spec.range.min,
            .range_max = spec.range.max,
            .bounds = { spec.bounds.min.x, spec.bounds.min.y, spec.bounds.max.x, spec.bounds.max.y },
            .look = { spec.thickness * 0.5F, aspect, 0.F, 0.F },
        };
    }

    [[nodiscard]] std::vector<Kakshya::MeshVertex> ribbon_vertices(uint32_t row, uint32_t count, const glm::vec4& color)
    {
        const auto vertex = [&](uint32_t index, float side) {
            return Kakshya::MeshVertex {
                .position = { 0.F, 0.F, 0.F },
                .color = color,
                .tangent = { static_cast<float>(row), static_cast<float>(index), side, -1.F },
            };
        };

        std::vector<Kakshya::MeshVertex> out;
        out.reserve(static_cast<size_t>(count - 1) * k_vertices_per_segment);
        for (uint32_t s = 0; s + 1 < count; ++s) {
            out.push_back(vertex(s, -1.F));
            out.push_back(vertex(s, 1.F));
            out.push_back(vertex(s + 1, -1.F));
            out.push_back(vertex(s, 1.F));
            out.push_back(vertex(s + 1, 1.F));
            out.push_back(vertex(s + 1, -1.F));
        }
        return out;
    }

} // namespace

// =============================================================================
// SeriesSource, SeriesStorage
// =============================================================================

SeriesSource SeriesSource::of(const std::shared_ptr<Buffers::VKBuffer>& buffer)
{
    if (!buffer) {
        return {};
    }
    return SeriesSource { .address = buffer->get_device_address(), .hold = buffer };
}

struct SeriesStorage::State {
    Buffers::VKBufferResources::GenerationSlot slot;
    uint64_t address { 0 };
    size_t elements { 0 };
    Kakshya::GpuDataFormat format { Kakshya::GpuDataFormat::FLOAT32 };

    State() = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;
    State(State&&) = delete;
    State& operator=(State&&) = delete;
    ~State() { Buffers::retire_slot(slot); }
};

SeriesStorage::SeriesStorage(size_t elements, Kakshya::GpuDataFormat format)
    : m_state(std::make_shared<State>())
{
    if (elements == 0) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "SeriesStorage: capacity must be at least one element");
    }
    require_format(format, "SeriesStorage");
    const size_t width = Kakshya::gpu_data_format_bytes(format);
    const std::vector<uint8_t> zeros(elements * width, 0);
    m_state->address = Buffers::allocate_address_slot(m_state->slot, zeros.data(), zeros.size());
    if (m_state->address == 0) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::BufferManagement,
            std::source_location::current(), "SeriesStorage: {} elements could not be allocated", elements);
    }
    m_state->elements = elements;
    m_state->format = format;
}

SeriesStorage::~SeriesStorage() = default;

size_t SeriesStorage::write(std::span<const double> values, size_t first)
{
    if (first >= m_state->elements) {
        return 0;
    }
    const size_t n = std::min(values.size(), m_state->elements - first);
    auto* base = static_cast<uint8_t*>(m_state->slot.mapped_ptr);
    if (is_double(m_state->format)) {
        std::memcpy(base + first * sizeof(double), values.data(), n * sizeof(double));
    } else {
        auto* out = reinterpret_cast<float*>(base) + first;
        for (size_t i = 0; i < n; ++i) {
            out[i] = static_cast<float>(values[i]);
        }
    }
    return n;
}

size_t SeriesStorage::size() const noexcept
{
    return m_state->elements;
}

SeriesSource SeriesStorage::source() const
{
    return SeriesSource { .address = m_state->address, .hold = m_state };
}

// =============================================================================
// Trace
// =============================================================================

struct Trace::State {
    Surface surface;
    FormaTarget target;
    SeriesSource source;
    TraceSpec spec;
    std::shared_ptr<Buffers::SeriesTable> table;
    uint32_t row { 0 };
    uint32_t id { 0 };
    float aspect { 1.F };
    bool removed { false };

    explicit State(Surface& s)
        : surface(s)
    {
    }

    void write_row()
    {
        table->set(row, row_of(spec, source.address, aspect));
    }

    void write_vertices() const
    {
        target.submit(ribbon_vertices(row, spec.count, spec.color));
    }

    bool take_row_in(const std::shared_ptr<Buffers::FormaBuffer>& buffer)
    {
        auto next = buffer ? buffer->series_table() : nullptr;
        if (!next) {
            return false;
        }
        const auto taken = next->add(row_of(spec, source.address, aspect));
        if (!taken) {
            return false;
        }
        if (table) {
            table->release(row);
        }
        table = std::move(next);
        row = *taken;
        return true;
    }
};

Trace Trace::place(
    Surface& surface, const std::shared_ptr<Buffers::FormaBuffer>& batch, SeriesSource source, TraceSpec spec, uint32_t relate_to)
{
    require(spec);
    if (source.address == 0) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "Trace: the source has no device address");
    }
    if (!batch) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "Trace: the batch is null");
    }
    auto target = FormaTarget::slice_of(batch, Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST);

    auto state = std::make_shared<State>(surface);
    state->target = target;
    state->source = std::move(source);
    state->spec = std::move(spec);
    state->aspect = aspect_of(surface);

    if (!state->take_row_in(target.buffer())) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::BufferManagement,
            std::source_location::current(),
            "Trace: the batch has no room for another series, it holds {}", Buffers::SeriesTable::k_capacity);
    }
    state->write_vertices();

    Element el;
    el.with_buffer(target)
        .with_bounds(state->spec.bounds)
        .with_name(state->spec.name)
        .non_interactive();

    state->id = surface.layer().add(std::move(el));
    if (relate_to != 0) {
        surface.layer().relate(relate_to, state->id);
    }

    const std::weak_ptr<State> weak = state;
    surface.ctx().on_resize(state->id, [weak](uint32_t, uint32_t) {
        if (const auto s = weak.lock(); s && !s->removed) {
            s->aspect = aspect_of(s->surface);
            s->write_row();
        }
    });

    target.on_moved([weak] {
        const auto s = weak.lock();
        if (!s || s->removed) {
            return;
        }
        if (s->take_row_in(s->target.buffer())) {
            s->write_vertices();
        } else {
            MF_WARN(Journal::Component::Portal, Journal::Context::API,
                "Trace '{}': the destination batch has no room, the trace keeps its old row", s->spec.name);
        }
    });

    Trace out;
    out.m_state = std::move(state);
    return out;
}

Trace Trace::place(Surface& surface, SeriesSource source, TraceSpec spec, uint32_t relate_to)
{
    return place(surface, internal::atelier().surface_batch(surface), std::move(source), std::move(spec), relate_to);
}

void Trace::update(TraceSpec spec)
{
    require(spec);
    if (!m_state || m_state->removed) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Trace::update: the trace is empty or removed, nothing changed");
        return;
    }
    const bool rewrite = spec.count != m_state->spec.count || spec.color != m_state->spec.color;
    m_state->spec = std::move(spec);
    m_state->write_row();
    if (rewrite) {
        m_state->write_vertices();
    }
}

void Trace::frame(const SeriesSpec& frame)
{
    if (!m_state || m_state->removed) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "Trace::frame: the trace is empty or removed");
    }
    internal::atelier().place_frame(m_state->surface, frame, m_state->id, m_state->target.buffer());
}

void Trace::set_source(SeriesSource source)
{
    if (!m_state || m_state->removed) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Trace::set_source: the trace is empty or removed, nothing changed");
        return;
    }
    if (source.address == 0) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "Trace '{}': the new source has no device address, the trace keeps its source", m_state->spec.name);
        return;
    }
    m_state->source = std::move(source);
    m_state->write_row();
}

void Trace::remove()
{
    if (!m_state || m_state->removed) {
        return;
    }
    m_state->removed = true;
    m_state->surface.layer().remove(m_state->id);
    m_state->table->release(m_state->row);
}

const TraceSpec& Trace::spec() const
{
    static const TraceSpec empty;
    return m_state ? m_state->spec : empty;
}

uint32_t Trace::id() const noexcept
{
    return m_state ? m_state->id : 0;
}

} // namespace MayaFlux::Portal::Forma::Plot
