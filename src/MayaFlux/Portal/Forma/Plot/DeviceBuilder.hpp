#pragma once

#include "DevicePlot.hpp"
#include "SeriesBuilder.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Portal::Forma::Plot {

/**
 * @struct DevicePlotDesign
 * @brief A DevicePlot and what is drawn around it, stated once.
 *
 * Made by DeviceBuilder. Placed by Forma::plot in a window of its own, or by
 * Plot::place on a Surface.
 */
struct DevicePlotDesign {
    DevicePlotSpec spec;
    /** Background, ticks and labels, laid out against the spec's bounds. */
    SeriesSpec frame;
};

/**
 * @class DeviceBuilder
 * @brief Chainable description of a DevicePlot and its frame.
 *
 * Bounds and range are given once and the ticks follow them, whatever order the calls
 * come in. Unset, the plot area leaves room for labels and the range is 0 to 1.
 * Begin with Plot::device().
 *
 * @code
 * auto design = Plot::device(Yantra::spectral_bands(analyzer.descriptor_buffer()))
 *                   .raster().logarithmic()
 *                   .range(1.0e-6F, 4.0F)
 *                   .x_ticks(0.F, 8.F, 5)
 *                   .label("spectrogram")
 *                   .done();
 * auto [plot, surface] = Portal::Forma::plot("Spectrogram", 1280, 720, design);
 * @endcode
 */
class DeviceBuilder {
public:
    explicit DeviceBuilder(SeriesSource data)
    {
        m_spec.data = std::move(data);
        m_spec.bounds = { .min = { -0.75F, -0.75F }, .max = { 0.7F, 0.8F } };
    }

    DeviceBuilder& line(float thickness = 0.01F)
    {
        m_spec.look = PlotLine { .thickness = thickness };
        return *this;
    }

    DeviceBuilder& points(float size = 0.01F)
    {
        m_spec.look = PlotPoints { .size = size };
        return *this;
    }

    DeviceBuilder& bars(float width = 0.01F, float baseline = 0.F)
    {
        m_spec.look = PlotBars { .width = width, .baseline = baseline };
        return *this;
    }

    DeviceBuilder& raster()
    {
        m_spec.look = PlotRaster {};
        return *this;
    }

    /** @brief A raster of the logarithm of the values. Selects raster(). */
    DeviceBuilder& logarithmic()
    {
        m_spec.look = PlotRaster { .logarithmic = true };
        return *this;
    }

    DeviceBuilder& range(float min, float max)
    {
        m_spec.range.min = min;
        m_spec.range.max = max;
        return *this;
    }

    DeviceBuilder& color(glm::vec4 color)
    {
        m_spec.color = color;
        return *this;
    }

    DeviceBuilder& bounds(Kinesis::AABB2D bounds)
    {
        m_spec.bounds = bounds;
        return *this;
    }

    DeviceBuilder& name(std::string name)
    {
        m_spec.name = std::move(name);
        return *this;
    }

    /** @brief Place the points along x by another series, mapped through min and max. */
    DeviceBuilder& x_from(SeriesSource data, float min, float max)
    {
        SeriesAxis axis;
        axis.data = std::move(data);
        axis.range.min = min;
        axis.range.max = max;
        m_spec.x = std::move(axis);
        return *this;
    }

    /** @brief A solid background behind the plot area. */
    DeviceBuilder& background(glm::vec3 color = glm::vec3(0.08F))
    {
        m_background = color;
        return *this;
    }

    /** @brief Labels below the plot, evenly spaced from min to max. */
    DeviceBuilder& x_ticks(float min, float max, uint32_t count, uint8_t decimals = 1)
    {
        m_ticks.push_back({ .edge = TickEdge::Bottom, .values = std::pair { min, max }, .count = count, .decimals = decimals });
        return *this;
    }

    /** @brief Labels left of the plot giving the range of the values. Not for a raster, whose range is its colours. */
    DeviceBuilder& y_ticks(uint32_t count, uint8_t decimals = 1)
    {
        m_ticks.push_back({ .edge = TickEdge::Left, .values = std::nullopt, .count = count, .decimals = decimals });
        return *this;
    }

    /** @brief Labels left of the plot, evenly spaced from min to max, such as what the rows of a raster mean. */
    DeviceBuilder& y_ticks(float min, float max, uint32_t count, uint8_t decimals = 1)
    {
        m_ticks.push_back({ .edge = TickEdge::Left, .values = std::pair { min, max }, .count = count, .decimals = decimals });
        return *this;
    }

    /** @brief A line of text above the plot area. */
    DeviceBuilder& label(std::string text)
    {
        m_titles.push_back(std::move(text));
        return *this;
    }

    /** @brief A line of text anywhere. */
    DeviceBuilder& label(std::string text, Kinesis::AABB2D bounds)
    {
        m_labels.push_back(LabelSpec { .text = std::move(text), .bounds = bounds });
        return *this;
    }

    /**
     * @brief The plot and its frame.
     * @throws std::invalid_argument When y_ticks without values was asked of a raster.
     */
    [[nodiscard]] DevicePlotDesign done() const
    {
        DevicePlotDesign out;
        out.spec = m_spec;

        auto& frame = out.frame;
        const auto& area = m_spec.bounds;
        frame.topology = Graphics::PrimitiveTopology::TRIANGLE_LIST;
        frame.plot_bounds = area;
        if (m_background) {
            frame.background_fn = Plot::background(area, *m_background);
        }

        for (const auto& title : m_titles) {
            frame.labels.push_back(LabelSpec {
                .text = title,
                .bounds = { .min = { area.min.x, area.max.y + 0.03F }, .max = { area.max.x, area.max.y + 0.15F } } });
        }
        frame.labels.insert(frame.labels.end(), m_labels.begin(), m_labels.end());

        for (const auto& tick : m_ticks) {
            if (!tick.values && std::holds_alternative<PlotRaster>(m_spec.look)) {
                error<std::invalid_argument>(Journal::Component::Portal, Journal::Context::API,
                    std::source_location::current(),
                    "DeviceBuilder: a raster's range is its colours, give y_ticks the values of its rows");
            }
            TickLabelsSpec ticks;
            ticks.plot_bounds = area;
            ticks.range.min = tick.values ? tick.values->first : m_spec.range.min;
            ticks.range.max = tick.values ? tick.values->second : m_spec.range.max;
            ticks.count = tick.count;
            ticks.edge = tick.edge;
            ticks.decimal_places = tick.decimals;
            ticks.name_prefix = tick.edge == TickEdge::Bottom ? "x_tick" : "y_tick";
            frame.tick_labels.push_back(std::move(ticks));
        }
        return out;
    }

private:
    struct Ticks {
        TickEdge edge;
        std::optional<std::pair<float, float>> values;
        uint32_t count;
        uint8_t decimals;
    };

    DevicePlotSpec m_spec;
    std::optional<glm::vec3> m_background;
    std::vector<std::string> m_titles;
    std::vector<LabelSpec> m_labels;
    std::vector<Ticks> m_ticks;
};

/** @brief Begin describing a plot of values in device memory. */
[[nodiscard]] inline DeviceBuilder device(SeriesSource data)
{
    return DeviceBuilder { std::move(data) };
}

/**
 * @brief Place a design on a surface: the plot in the surface's shared batch, then its frame.
 * @throws As DevicePlot::place.
 */
[[nodiscard]] inline DevicePlot place(Surface& surface, const DevicePlotDesign& design)
{
    auto plot = DevicePlot::place(surface, design.spec);
    plot.frame(design.frame);
    return plot;
}

} // namespace MayaFlux::Portal::Forma::Plot
