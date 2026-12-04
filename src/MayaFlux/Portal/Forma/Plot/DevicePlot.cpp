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

    void require_source(const SeriesSource& source, const char* who)
    {
        if (!source) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "DevicePlot: the {} source is empty", who);
        }
        if (!detail::series_readable(source.format)) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(),
                "DevicePlot: {} element format {} is not drawable, use FLOAT32, FLOAT64 or VEC2_U32",
                who, static_cast<int>(source.format));
        }
    }

    void require(const DevicePlotSpec& spec)
    {
        require_source(spec.data, "data");

        const bool raster = std::holds_alternative<PlotRaster>(spec.look);
        if (!raster && spec.data.width != 1) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(),
                "DevicePlot: this look takes a series, the data has {} elements a record; select one with field()",
                spec.data.width);
        }
        if (std::holds_alternative<PlotLine>(spec.look) && spec.data.records < 2) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "DevicePlot: a line needs two records, got {}", spec.data.records);
        }

        if (!spec.x) {
            return;
        }
        if (raster) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(), "DevicePlot: a raster takes no x source");
        }
        require_source(spec.x->data, "x");
        if (spec.x->data.width != 1 || spec.x->data.records < spec.data.records) {
            error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                std::source_location::current(),
                "DevicePlot: x must be a series of at least {} records", spec.data.records);
        }
    }

    [[nodiscard]] float level_of(const AxisRange& range, float value)
    {
        const float span = range.max - range.min;
        return span != 0.F ? std::clamp((value - range.min) / span, 0.F, 1.F) : 0.F;
    }

    [[nodiscard]] Buffers::SeriesRow row_of(const DevicePlotSpec& spec, float aspect)
    {
        const auto& data = spec.data;
        Buffers::SeriesRow row {
            .source = data.address,
            .count = data.records,
            .stride = data.record_stride,
            .first = data.offset,
            .encoding = series_encoding(data.format),
            .range_min = spec.range.min,
            .range_max = spec.range.max,
            .bounds = { spec.bounds.min.x, spec.bounds.min.y, spec.bounds.max.x, spec.bounds.max.y },
            .look = { 0.F, aspect, 0.F, 0.F },
        };

        if (const auto* raster = std::get_if<PlotRaster>(&spec.look)) {
            row.kind = 1;
            row.rows = data.width;
            row.row_stride = data.element_stride;
            row.scale = raster->logarithmic ? 1U : 0U;
            row.x_min = raster->window.min.x;
            row.x_max = raster->window.max.x;
            row.look.z = raster->window.min.y;
            row.look.w = raster->window.max.y;
            if (raster->logarithmic) {
                row.range_min = std::log(std::max(spec.range.min, k_smallest));
                row.range_max = std::log(std::max(spec.range.max, k_smallest));
            }
            return row;
        }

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
            row.x_source = spec.x->data.address;
            row.x_first = spec.x->data.offset;
            row.x_stride = spec.x->data.record_stride;
            row.x_encoding = series_encoding(spec.x->data.format);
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
        const uint32_t items = line ? spec.data.records - 1 : spec.data.records;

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
        return a.data.records != b.data.records || a.color != b.color;
    }

} // namespace

// =============================================================================
// Drawing: the row and vertices of one plot, held by its Mapped geometry function
// =============================================================================

struct DevicePlot::Drawing {
    DevicePlotSpec drawn;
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
        const auto taken = next->add(row_of(drawn, aspect));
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

    void write_row() const { table->set(row, row_of(drawn, aspect)); }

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
    Surface& surface, const std::shared_ptr<Buffers::FormaBuffer>& batch, DevicePlotSpec spec, uint32_t relate_to)
{
    require(spec);
    if (!batch) {
        error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
            std::source_location::current(), "DevicePlot: the batch is null");
    }
    auto& bridge = internal::atelier().bridge();

    auto drawing = std::make_shared<Drawing>();
    drawing->drawn = spec;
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

DevicePlot DevicePlot::place(Surface& surface, DevicePlotSpec spec, uint32_t relate_to)
{
    return place(surface, internal::atelier().surface_batch(surface), std::move(spec), relate_to);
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
