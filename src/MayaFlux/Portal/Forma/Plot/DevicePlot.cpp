#include "DevicePlot.hpp"

#include "SeriesBuilder.hpp"

#include "MayaFlux/Buffers/Forma/SeriesTable.hpp"
#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Portal/Forma/Bridge.hpp"
#include "MayaFlux/Portal/Forma/Internal/Atelier.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Portal/Forma/Target.hpp"

namespace MayaFlux::Portal::Forma::Plot {

namespace {

    constexpr size_t k_vertices_per_item = 6;
    constexpr float k_smallest = 1.0e-30F;

    [[nodiscard]] uint32_t series_encoding(Kakshya::GpuDataFormat format) noexcept
    {
        return detail::series_is_double(format) ? 1U : 0U;
    }

    [[nodiscard]] float series_aspect(const Surface& surface)
    {
        const auto extent = surface.extent();
        return extent.y > 0 ? static_cast<float>(extent.x) / static_cast<float>(extent.y) : 1.F;
    }

    void require(const DevicePlotSpec& spec)
    {
        detail::require_series_format(spec.format, "DevicePlot");

        const uint32_t least = std::holds_alternative<PlotLine>(spec.look) ? 2U : 1U;
        if (spec.count < least) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(),
                "DevicePlot: this look needs a count of at least {}, got {}", least, spec.count);
        }

        const auto* raster = std::get_if<PlotRaster>(&spec.look);
        if (raster && raster->rows < 1) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "DevicePlot: a raster needs at least one row");
        }

        if (!spec.x) {
            return;
        }
        if (raster) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "DevicePlot: a raster takes no x source");
        }
        detail::require_series_format(spec.x->format, "DevicePlot x");
        if (spec.x->source.address == 0) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "DevicePlot: the x source has no device address");
        }
    }

    [[nodiscard]] float level_of(const AxisRange& range, float value)
    {
        const float span = range.max - range.min;
        return span != 0.F ? std::clamp((value - range.min) / span, 0.F, 1.F) : 0.F;
    }

    [[nodiscard]] Buffers::SeriesRow row_of(const DevicePlotSpec& spec, uint64_t source, float aspect)
    {
        Buffers::SeriesRow row {
            .source = source,
            .count = spec.count,
            .stride = spec.stride,
            .first = spec.offset,
            .encoding = series_encoding(spec.format),
            .range_min = spec.range.min,
            .range_max = spec.range.max,
            .bounds = { spec.bounds.min.x, spec.bounds.min.y, spec.bounds.max.x, spec.bounds.max.y },
            .look = { 0.F, aspect, 0.F, 0.F },
        };

        if (const auto* raster = std::get_if<PlotRaster>(&spec.look)) {
            row.kind = 1;
            row.rows = raster->rows;
            row.row_stride = raster->row_stride;
            row.scale = raster->logarithmic ? 1U : 0U;
            if (raster->logarithmic) {
                row.range_min = std::log(std::max(spec.range.min, k_smallest));
                row.range_max = std::log(std::max(spec.range.max, k_smallest));
            }
            return row;
        }

        row.stride = std::max(spec.stride, 1U);
        if (const auto* line = std::get_if<PlotLine>(&spec.look)) {
            row.look.x = line->thickness * 0.5F;
        } else if (const auto* points = std::get_if<PlotPoints>(&spec.look)) {
            row.kind = 2;
            row.look.x = points->size * 0.5F;
        } else if (const auto* bars = std::get_if<PlotBars>(&spec.look)) {
            row.kind = 3;
            row.look.x = bars->width * 0.5F;
            row.look.z = level_of(spec.range, bars->baseline);
        }

        if (spec.x) {
            row.x_source = spec.x->source.address;
            row.x_first = spec.x->offset;
            row.x_stride = std::max(spec.x->stride, 1U);
            row.x_encoding = series_encoding(spec.x->format);
            row.x_min = spec.x->range.min;
            row.x_max = spec.x->range.max;
        }
        return row;
    }

    [[nodiscard]] Kakshya::MeshVertex pulled_vertex(uint32_t row, uint32_t index, float corner, const glm::vec4& color)
    {
        return Kakshya::MeshVertex {
            .position = { 0.F, 0.F, 0.F },
            .color = color,
            .tangent = { static_cast<float>(row), static_cast<float>(index), corner, -1.F },
        };
    }

    [[nodiscard]] std::vector<Kakshya::MeshVertex> quad_vertices(uint32_t row, const Kinesis::AABB2D& bounds)
    {
        const auto vertex = [&](float x, float y, float u, float v) {
            return Kakshya::MeshVertex {
                .position = { x, y, 0.F },
                .color = glm::vec4(1.F),
                .uv = { u, v },
                .tangent = { static_cast<float>(row), 0.F, 0.F, -2.F },
            };
        };
        const auto& lo = bounds.min;
        const auto& hi = bounds.max;
        return {
            vertex(lo.x, lo.y, 0.F, 0.F),
            vertex(hi.x, lo.y, 1.F, 0.F),
            vertex(lo.x, hi.y, 0.F, 1.F),
            vertex(hi.x, lo.y, 1.F, 0.F),
            vertex(hi.x, hi.y, 1.F, 1.F),
            vertex(lo.x, hi.y, 0.F, 1.F),
        };
    }

    [[nodiscard]] std::vector<Kakshya::MeshVertex> vertices_of(const DevicePlotSpec& spec, uint32_t row)
    {
        if (std::holds_alternative<PlotRaster>(spec.look)) {
            return quad_vertices(row, spec.bounds);
        }

        const bool line = std::holds_alternative<PlotLine>(spec.look);
        const uint32_t items = line ? spec.count - 1 : spec.count;

        std::vector<Kakshya::MeshVertex> out;
        out.reserve(static_cast<size_t>(items) * k_vertices_per_item);
        for (uint32_t i = 0; i < items; ++i) {
            const auto vertex = [&](uint32_t index, float corner) {
                out.push_back(pulled_vertex(row, index, corner, spec.color));
            };
            if (line) {
                vertex(i, -1.F);
                vertex(i, 1.F);
                vertex(i + 1, -1.F);
                vertex(i, 1.F);
                vertex(i + 1, 1.F);
                vertex(i + 1, -1.F);
            } else {
                vertex(i, 0.F);
                vertex(i, 1.F);
                vertex(i, 2.F);
                vertex(i, 1.F);
                vertex(i, 3.F);
                vertex(i, 2.F);
            }
        }
        return out;
    }

    [[nodiscard]] bool vertices_differ(const DevicePlotSpec& a, const DevicePlotSpec& b)
    {
        if (a.look.index() != b.look.index()) {
            return true;
        }
        if (std::holds_alternative<PlotRaster>(a.look)) {
            return a.bounds.min != b.bounds.min || a.bounds.max != b.bounds.max;
        }
        return a.count != b.count || a.color != b.color;
    }

} // namespace

// =============================================================================
// Drawing: the row and vertices of one plot, held by its Mapped geometry function
// =============================================================================

struct DevicePlot::Drawing {
    DevicePlotSpec drawn;
    SeriesSource source;
    FormaTarget target;
    std::shared_ptr<Buffers::SeriesTable> table;
    uint32_t row { 0 };
    float aspect { 1.F };
    bool removed { false };

    [[nodiscard]] bool take_row_in(const std::shared_ptr<Buffers::FormaBuffer>& buffer)
    {
        auto next = buffer ? buffer->series_table() : nullptr;
        if (!next) {
            return false;
        }
        const auto taken = next->add(row_of(drawn, source.address, aspect));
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

    void write_row() const { table->set(row, row_of(drawn, source.address, aspect)); }

    void write_vertices() const { target.submit(vertices_of(drawn, row)); }

    void draw(const DevicePlotSpec& next)
    {
        if (removed) {
            return;
        }
        try {
            require(next);
        } catch (const std::invalid_argument&) {
            return;
        }
        const bool rewrite = vertices_differ(drawn, next);
        drawn = next;
        write_row();
        if (rewrite) {
            write_vertices();
        }
    }
};

struct DevicePlot::Placed {
    Surface surface;
    std::shared_ptr<Drawing> drawing;
    Mapped<DevicePlotSpec> mapped;
};

// =============================================================================
// DevicePlot
// =============================================================================

DevicePlot DevicePlot::place(
    Surface& surface, const std::shared_ptr<Buffers::FormaBuffer>& batch, SeriesSource source, DevicePlotSpec spec, uint32_t relate_to)
{
    require(spec);
    if (source.address == 0) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "DevicePlot: the source has no device address");
    }
    if (!batch) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "DevicePlot: the batch is null");
    }
    auto& bridge = internal::atelier().bridge();

    auto drawing = std::make_shared<Drawing>();
    drawing->drawn = spec;
    drawing->source = std::move(source);
    drawing->aspect = series_aspect(surface);
    drawing->target = FormaTarget::slice_of(batch, Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST);

    if (!drawing->take_row_in(batch)) {
        error<std::runtime_error>(Journal::Component::Portal, Journal::Context::BufferManagement,
            std::source_location::current(),
            "DevicePlot: the batch has no room for another series, it holds {}", Buffers::SeriesTable::k_capacity);
    }
    drawing->write_vertices();

    Element el;
    el.with_buffer(drawing->target)
        .with_bounds(spec.bounds)
        .with_name(spec.name)
        .non_interactive();

    const uint32_t id = surface.layer().add(std::move(el));
    if (relate_to != 0) {
        surface.layer().relate(relate_to, id);
    }

    auto mapped = make_mapped<DevicePlotSpec>(
        std::move(spec),
        [drawing](const DevicePlotSpec& next, std::vector<uint8_t>&, Element& element) {
            drawing->draw(next);
            element.bounds_hint = drawing->drawn.bounds;
        },
        FormaTarget {});
    mapped.element.id = id;
    mapped.last_version = mapped.state->version;

    bridge.register_element(surface.layer(), mapped);

    const std::weak_ptr<Drawing> weak = drawing;
    drawing->target.on_moved([weak] {
        const auto self = weak.lock();
        if (!self || self->removed) {
            return;
        }
        if (self->take_row_in(self->target.buffer())) {
            self->write_vertices();
        } else {
            MF_WARN(Journal::Component::Portal, Journal::Context::API,
                "DevicePlot '{}': the destination batch has no room, the plot keeps its old row", self->drawn.name);
        }
    });
    surface.ctx().on_resize(id, [weak](uint32_t width, uint32_t height) {
        if (const auto self = weak.lock(); self && !self->removed && height > 0) {
            self->aspect = static_cast<float>(width) / static_cast<float>(height);
            self->write_row();
        }
    });

    DevicePlot out;
    out.m_placed = std::make_shared<Placed>(Placed {
        .surface = surface,
        .drawing = std::move(drawing),
        .mapped = std::move(mapped),
    });
    return out;
}

DevicePlot DevicePlot::place(Surface& surface, SeriesSource source, DevicePlotSpec spec, uint32_t relate_to)
{
    return place(surface, internal::atelier().surface_batch(surface), std::move(source), std::move(spec), relate_to);
}

void DevicePlot::sync()
{
    if (m_placed && !m_placed->drawing->removed) {
        m_placed->mapped.sync(&m_placed->surface.layer());
    }
}

void DevicePlot::sync(DevicePlotSpec spec)
{
    require(spec);
    if (!m_placed || m_placed->drawing->removed) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "DevicePlot::sync: the plot is empty or removed, nothing changed");
        return;
    }
    m_placed->mapped.state->write(std::move(spec));
    sync();
}

std::shared_ptr<MappedState<DevicePlotSpec>> DevicePlot::state() const noexcept
{
    return m_placed ? m_placed->mapped.state : nullptr;
}

const DevicePlotSpec& DevicePlot::spec() const
{
    static const DevicePlotSpec empty;
    return m_placed ? m_placed->mapped.state->value : empty;
}

void DevicePlot::frame(const SeriesSpec& frame)
{
    if (!m_placed || m_placed->drawing->removed) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "DevicePlot::frame: the plot is empty or removed");
    }
    internal::atelier().place_frame(
        m_placed->surface, frame, m_placed->mapped.element.id, m_placed->drawing->target.buffer());
}

void DevicePlot::set_source(SeriesSource source)
{
    if (!m_placed || m_placed->drawing->removed) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "DevicePlot::set_source: the plot is empty or removed, nothing changed");
        return;
    }
    auto& drawing = *m_placed->drawing;
    if (source.address == 0) {
        MF_WARN(Journal::Component::Portal, Journal::Context::API,
            "DevicePlot '{}': the new source has no device address, the plot keeps its source", drawing.drawn.name);
        return;
    }
    drawing.source = std::move(source);
    drawing.write_row();
}

void DevicePlot::remove()
{
    if (!m_placed || m_placed->drawing->removed) {
        return;
    }
    auto& drawing = *m_placed->drawing;
    auto& layer = m_placed->surface.layer();
    const uint32_t id = m_placed->mapped.element.id;

    drawing.removed = true;
    internal::atelier().bridge().unbind({ layer.weak_from_this(), id });
    layer.remove(id);
    drawing.table->release(drawing.row);
}

uint32_t DevicePlot::id() const noexcept
{
    return m_placed ? m_placed->mapped.element.id : 0;
}

} // namespace MayaFlux::Portal::Forma::Plot
