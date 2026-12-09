# Forma Plot: values drawn, zoomed and selected

A plot in Forma is an element like any other: a slice of the surface's shared batch whose geometry is a function of a value. What makes it a plot is where the values come from and how they are drawn. This guide covers the two ways to feed one, the host path and the device path, the frame around a plot, and navigation (select, zoom, pan, and asking for finer data).

It builds on [Forma](Forma.md). Linking a plot to a clock, a node or another value is the job of the [bridge](Forma-Bridge.md).

![A plot with a legend and labels](assets/forma/plot-host.webp)

*Two series from a host container, drawn as filled waveforms against a baseline, with a background, ticks along x, a legend and a label. The whole of it, the frame included, is elements of one surface and one draw.*

## Contents

1. [Two paths to one draw](#1-two-paths-to-one-draw)
2. [Host plots](#2-host-plots)
3. [Device plots](#3-device-plots)
4. [The frame: background, ticks, legend, labels](#4-the-frame-background-ticks-legend-labels)
5. [Navigation: select, zoom, pan](#5-navigation-select-zoom-pan)
6. [Finer data on request](#6-finer-data-on-request)
7. [Driving a plot](#7-driving-a-plot)
8. [Your own encoding](#8-your-own-encoding)
9. [Limits](#9-limits)

---

## 1. Two paths to one draw

```mermaid
flowchart TB
    subgraph HOST["Host path"]
        direction TB
        SRC["Plot::source()<br/>nodes, buffers, callables"] --> CONT["PlotContainer<br/>named series"]
        CONT --> GEOM["SeriesSpec<br/>a geometry function"]
    end
    subgraph DEVICE["Device path"]
        direction TB
        STORE["SeriesStorage, an analysis<br/>buffer, any device address"] --> SSRC["SeriesSource<br/>address, records, width, strides"]
        SSRC --> DSPEC["DevicePlotSpec<br/>look, range, bounds"]
    end
    GEOM --> SLICE["a slice of the surface's batch"]
    DSPEC --> ROW["a row of the batch's SeriesTable"]
    ROW --> SLICE
    SLICE --> ONE["one draw"]
```

**The host path** builds vertices on the CPU each time a plot is synced. The data lives in a `PlotContainer` of named series bound to nodes, audio buffers or callables, and a geometry function turns it into a waveform, scatter, bars or a filled waveform. It is the quickest way to see a node or a buffer.

**The device path** never builds vertices. The values stay in device memory, whether written by the host through `SeriesStorage`, by a compute kernel, or already in some buffer with a device address. The batch's `SeriesTable` holds a row describing them, and the vertex stage places each vertex from that row. Changing the values changes the plot with no host work. It draws lines, points, bars and rasters, and it is the path for analysis output that already lives on the GPU.

Either way a plot is an element: it orders, hides, relates and removes like the axes and labels around it, and several plots can share a surface.

---

## 2. Host plots

### 2.1 A source

`Plot::source()` builds a `PlotContainer` one series at a time. `.as()` adds a named series with a length, a role and a modality, and `.from()` binds where its values come from.

```cpp
using Role = Kakshya::DataDimension::Role;
using Modality = Kakshya::DataModality;
namespace P = Portal::Forma::Plot;

auto container = P::source()
    .as("osc", 512, Role::SPATIAL_Y, Modality::AUDIO_1D).from(sine_node)
    .as("mic", 512, Role::SPATIAL_Y, Modality::AUDIO_1D).from(audio_buffer)
    .as("ramp", 512, Role::SPATIAL_Y, Modality::TENSOR_ND)
    .from([](std::vector<double>& s) {
        for (size_t i = 0; i < s.size(); ++i)
            s[i] = static_cast<double>(i) / static_cast<double>(s.size());
    })
    .build();
```

`from` takes a node, an `AudioBuffer`, or a callable that fills the vector. `Role` is the axis intent the geometry function uses to find a series: `SPATIAL_X`, `SPATIAL_Y`, `SPATIAL_Z`, `FREQUENCY`, `TIME`, `COLOR`, `CUSTOM`. `Modality` says what the series represents and how it is acquired from a node.

### 2.2 How it is drawn

`Plot::series()` describes the drawing. `.y(role, range, palette)` says which series are y and over what range, and a terminal chooses the encoding.

| Terminal | Topology | Options |
|---|---|---|
| `as_waveform()` | line strip | `thickness(px)` |
| `as_scatter()` | point list | `point_size(px)` |
| `as_bars()` | triangle list | |
| `as_filled_waveform()` | triangle strip | `baseline(value)` |

`.x(...)` and `.z(...)` do the same for the other axes, so a scatter of one series against another, or a Lissajous figure, is two series with their own ranges. A palette gives each series a colour in turn. `AxisRange` is a domain: `range(min, max)`, or `auto_scale()` to recompute it from the data each process, optionally gated by `scale_if(predicate)`.

```cpp
auto spec = P::series()
    .y(Role::SPATIAL_Y, P::AxisRange {}.range(-1.F, 1.F), { glm::vec3(0.2F, 0.9F, 0.6F) })
    .as_waveform().thickness(1.5F).done();
```

### 2.3 Placing it

The convenience call opens a window, builds the surface, places the plot and its frame, and runs the first sync:

```cpp
auto [plot, surface] = Portal::Forma::plot("Plot window", 1280, 720, container, spec);
Portal::Forma::bridge().register_element(surface.layer(), plot);
```

Nothing syncs a plot on its own. Register it with the bridge, which syncs it every frame, or call `plot.sync()` at the rate you want. A plot whose data never changes needs neither. The returned surface is yours: anything you add to it joins the same batch.

On a surface you already have, place it by hand:

```cpp
auto plot = P::place(surface, Portal::Forma::slice(surface, spec.topology), std::move(spec), std::move(container));
```

`spec.topology` selects the slice's input primitive. The result is a `Mapped<shared_ptr<PlotContainer>>` that regenerates on every sync, since the container's pointer is stable while its data changes.

---

## 3. Device plots

### 3.1 A source in device memory

A `SeriesSource` says where values are and how they are laid out. `records` records of `width` elements each: a series has width 1, and a table of windows has one record per window. Element `e` of record `r` is at `offset + r * record_stride + e * element_stride`, in elements of the format. The views select from that layout and copy nothing:

| View | Is |
|---|---|
| `field(i)`, `fields(first, count)` | Element or elements `i` of every record, as a series |
| `record(i)` | One record as a series of `width` values |
| `slice(first, count)` | Records `first` to `first + count` |
| `grouped(size)` | A series read as a table of `size` elements a record |

Where the values came from does not matter to a reader. `SeriesStorage` is the host's way in: it allocates memory a draw reads directly, and `write` stores values in the encoding chosen (`FLOAT32`, or `FLOAT64` and `VEC2_U32` for a double's eight bytes) with no vertex built and nothing uploaded per frame. `SeriesSource::of(buffer, format, records, width)` describes a table in any buffer made with a device address (`UNIFORM_BDA` or `STORAGE_BDA`), such as a kernel's output.

```cpp
auto storage = std::make_shared<P::SeriesStorage>(96 * 160, Kakshya::GpuDataFormat::FLOAT32);
storage->write(values);
const auto table = storage->source().grouped(96);
```

### 3.2 What it draws

A `DevicePlotSpec` holds the source, the plot's bounds, the value range (used as given), a colour and a look:

| Look | Takes | Draws |
|---|---|---|
| `PlotLine { thickness }` | a series | A line through the points. Record `i` sits `i / (records - 1)` of the way across the bounds |
| `PlotPoints { size }` | a series | A square at each point |
| `PlotBars { width, baseline }` | a series | A bar from the baseline to the value at each point |
| `PlotRaster { logarithmic, window }` | a table | Cells: a column per record, a row per element, time across and bins up. Values map through the range to a colour, or through their logarithm for data that spans orders of magnitude |

Sizes are in units of the vertical axis. A series can have its points placed along x by another series (`x_from`) instead of spread evenly.

```cpp
P::DevicePlotSpec line;
line.data = series_storage->source();
line.bounds = { { 0.1F, 0.35F }, { 0.95F, 0.9F } };
line.range = { .min = 0.F, .max = 1.F };
line.color = { 0.4F, 0.85F, 0.6F, 1.F };
line.look = P::PlotLine { .thickness = 0.012F };
auto plot = P::DevicePlot::place(surface, line);
```

![A raster, a line, bars and points from device memory](assets/forma/plot-device.webp)

*Four device plots on one surface: a raster of a table of 160 windows by 96 bins on the left, and one series of 200 values drawn as a line, as bars and as points. All four read device memory directly.*

A `DevicePlot` is an element whose state is a `Mapped<DevicePlotSpec>`, registered with the bridge when placed. Write its `state()` and the next frame draws it, or call `sync()` to draw now. The spec can be changed whole: other data, another range, another look.

### 3.3 One builder for the plot and its frame

`Plot::device(source)` chains a plot and what is drawn around it, so bounds and range are stated once and the ticks follow, whatever order the calls come in:

```cpp
auto design = P::device(spectral_bands)
    .raster().logarithmic()
    .range(1.0e-6F, 4.0F)
    .x_ticks(0.F, 8.F, 5)
    .label("spectrogram")
    .done();
auto [plot, surface] = Portal::Forma::plot("Spectrogram", 1280, 720, design);
```

`line`, `points` and `bars` choose the look the same way. The window plot is driven by the bridge from the start.

---

## 4. The frame: background, ticks, legend, labels

Adornments are elements related to the plot, in slices of the same batch, and a plot removed leaves them in place. They are declared on the `Series` chain, and `Portal::Forma::plot` places them for you.

```cpp
constexpr Kinesis::AABB2D bounds { { -0.75F, -0.75F }, { 0.7F, 0.8F } };

P::series()
    .y(Role::SPATIAL_Y, P::AxisRange {}.range(-1.F, 1.F), { glm::vec3(0.2F, 0.6F, 1.0F), glm::vec3(0.9F, 0.4F, 0.1F) })
    .background(bounds)
    .bounds(bounds)
    .x_ticks(P::AxisRange {}.range(0.F, 512.F), 5, P::TickEdge::Bottom, 0)
    .legend(glm::vec2(0.72F, 0.8F),
        { P::LegendEntry { "sine_a", glm::vec3(0.2F, 0.6F, 1.0F) }, P::LegendEntry { "sine_b", glm::vec3(0.9F, 0.4F, 0.1F) } })
    .label("Amplitude vs Sample", Kinesis::AABB2D { .min = { -0.15F, 0.83F }, .max = { 0.5F, 0.95F } })
    .as_filled_waveform().baseline(0.F).done();
```

- `bounds` is the plot area in NDC, and every adornment is placed against it. It is required whenever ticks or a legend are used.
- `x_ticks`, `y_ticks` and `ticks` request evenly spaced numeric labels along an edge (`Bottom`, `Top`, `Left`, `Right`), with a count and a number of decimals. The range comes from the axis mapping or is given.
- `legend(origin, entries)` is a vertical legend of swatches and names.
- `label(text, box)` is a free text label.

The batch behind `Portal::Forma::plot` has a text slot for the glyph atlas, and its shader draws negative vertex weights as glyph coverage and every other weight as plain colour. On the manual path, place each adornment yourself with `Plot::place_rect` into a `TRIANGLE_STRIP` slice and `Plot::place_label` into a `TRIANGLE_LIST` slice. For a device plot, `DevicePlot::frame(spec)` places a frame declared on a `Series`, and its bounds and ranges must match the plot's for the ticks to agree.

---

## 5. Navigation: select, zoom, pan

`Navigator` is selection, zoom and pan over the content an element shows. It knows nothing about what the element draws. It reads two axes that say where the content lies on the surface, and tells whoever draws it which parts are visible.

| Gesture | Does |
|---|---|
| left drag | selects a stretch, and a press clears it (the button is an option) |
| scroll | zooms across about the pointer. With Shift, zooms up |
| middle drag | pans across. With Shift, pans up |

The selection is held in content, so it stays on the same content through zoom and pan, and an element related to the plot outlines it. `Plot::navigate(surface, plot, options)` attaches one to a device plot. For a raster it zooms and pans smoothly down to a fraction of a cell, by narrowing the raster's `window`. For a series it shows a slice of whole records, which copies nothing, and narrows the value range. Tick labels do not follow the view.

```cpp
auto navigator = P::navigate(surface, raster_plot);
navigator.show({ 40.0, 100.0 }, { 20.0, 60.0 });
navigator.select(Portal::Forma::NavigatorSelection { .across = { 55.0, 80.0 }, .up = { 28.0, 44.0 } });
navigator.on_view([](const auto& across, const auto& up) { });
navigator.on_select([](const std::optional<Portal::Forma::NavigatorSelection>& chosen) { });
```

![The raster zoomed](assets/forma/plot-device-zoom.webp)

*Columns 40 to 100 and rows 20 to 60 of the raster shown. A cell is drawn as wide as the zoom allows, so the structure of the table opens up and the three plots at the right are unaffected.*

![A selection on the zoomed raster](assets/forma/plot-device-selection.webp)

*A selection set from code, outlined where its content now lies. The same selection can be dragged out with the left button.*

Content across is record numbers: 0 to `records` for a raster, and 0 to `records - 1` for a series, whose points sit on its edges. Content up is rows for a raster and values for a series. `reset_view()` shows all of it with the selection kept, and `detach()` stops navigating, removes the outline and restores the data and range the plot had. The data the plot has now is the whole, so after giving a plot other data, detach and navigate again. A plot that takes its x from a source cannot be navigated.

`Navigator` is not specific to plots. It works over any element of a surface, and the audio player's lanes use it the same way.

---

## 6. Finer data on request

A navigated raster can ask for more. `Plot::Detail::attach(surface, raster, navigator, supplier)` offers finer data for the part that is shown. Nothing is asked for until `request()` is called, so zooming and panning cost no work beyond drawing.

```cpp
auto detail = P::Detail::attach(surface, raster_plot, navigator,
    [](const P::DetailRequest& wanted, const auto& deliver) {
        deliver({ .data = finer(wanted), .across = wanted.across, .up = wanted.up });
    });
detail.request();
```

A `DetailRequest` holds the columns and rows now shown, fractional, and the pixels the plot area covers. The supplier does whatever it sees fit, at once or later, and calls `deliver` once from the graphics thread with a `DetailPatch`: a table as a raster takes it, which part of the whole it spans, and optionally a value range. The patch is drawn over the part of the plot it covers and follows the view, with the plot's own cells around it, and a new patch replaces the one before. Detaching the navigator removes it. The plot knows nothing about what happens between the request and the delivery, so the supplier can be an analysis at a finer window, a kernel run on a visible stretch, or a file read.

This is how the Voiced editor's spectrogram works. It is a raster over a `SeriesStorage` of analysed bands, drawn by a `DevicePlot` and navigated by a `Navigator`, and its Focus button is a `Detail` supplier that analyses the stretch shown again, as finely as it has pixels.

![The Voiced editor: a waveform, a spectrogram and a pitch plot](assets/granular/editor.webp)

*The middle lane is a device raster. Zooming opens it up, and Focus asks a supplier for a finer table of the part shown.*

---

## 7. Driving a plot

- **From the bridge.** A device plot and a plot made by `Portal::Forma::plot` for a device design are registered with the bridge when placed, so writing the `state()` draws the next frame. For a host plot, `bridge().register_element(layer, plot)` syncs it every frame.
- **From a clock.** `schedule_metro(1.0 / 60.0, [plot]() mutable { plot.sync(); })` syncs a host plot at a rate you choose.
- **From a value.** A device plot's range, bounds and look are fields of its spec, so a fader linked to the range, a node linked to the colour and a navigator linked to the window are the same kind of link as any other ([Forma-Bridge.md](Forma-Bridge.md)).
- **From where the values already are.** A kernel that writes a table can be drawn without a copy, since a `SeriesSource` is only an address and a layout. Work that writes the values must be visible to the draw, which work recorded earlier on the graphics queue is.

---

## 8. Your own encoding

A plot geometry function is a `GeometryFn<shared_ptr<PlotContainer>>`. The builder terminals produce one, and a raw lambda is always allowed when the builder cannot say what you need. It receives the container, an output byte vector and the element, and writes whatever vertices it likes. It must call `container->process_default()` itself if it reads node bindings.

```cpp
Portal::Forma::GeometryFn<std::shared_ptr<Kakshya::PlotContainer>> encode =
    [](std::shared_ptr<Kakshya::PlotContainer> data, std::vector<uint8_t>& out, Portal::Forma::Element& element) {
        data->process_default();
        std::vector<Kakshya::PointVertex> points;
        // one point per sample, placed however you decide
        Portal::Forma::Geometry::write_verts(out, points);
    };
```

Because a plot is a slice, a custom encoding sits in the same batch as the axes and labels around it. A custom fragment shader that a plot cannot share its batch with takes a buffer of its own from `create_buffer`.

---

## 9. Limits

- **A device plot reads a range as given.** Values in device memory cannot be scanned from the host, so `AxisRange::auto_scaling` has no effect there. Give a range.
- **A line needs two records**, and any other look one.
- **Tick labels do not follow a zoom.** Redeclare them, or draw your own from `on_view`.
- **Nothing syncs a host plot by itself.** Register it, or sync it.
- **A plot that takes its x from a source** (`x_from`) cannot be navigated.
- **The batch holds a limited table of series.** `DevicePlot::place` throws when the batch's table is full or cannot be made.
- **Painting a plot you can edit is not part of it.** A drawn curve is a `drawable_canvas` ([Forma](Forma.md#25-a-bare-function)), and a plot is read-only until you link it to a value.

Where to go next: [Forma.md](Forma.md) for the layer under it, [Forma-Bridge.md](Forma-Bridge.md) for linking, and `Plot/Plot.hpp`, `Plot/DevicePlot.hpp`, `Plot/DeviceBuilder.hpp`, `Plot/SeriesSource.hpp`, `Plot/PlotNavigation.hpp` and `Plot/PlotDetail.hpp` for every signature.
