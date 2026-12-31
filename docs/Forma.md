# Forma: any region, any shape, any value

Forma is the spatial layer of MayaFlux. A region of a surface, of any shape, can take the pointer and the keyboard, whether or not it draws anything. A function turns a value into whatever that region looks like. A value on a surface can be connected to a node, a shader, a buffer, a struct or another value, and be driven by any of them.

That is the whole idea, and everything else in this guide is a way of saying it more briefly or more openly. Forma ships faders, dropdowns, colour pickers, a text field, a tree of editable values, plots and a paper-coloured ground. None of them is special. Each is a function that returns a form, and a form you write yourself is placed, wired and bridged exactly as they are.

This guide goes from the shortest call to the buffer underneath. [Forma-Bridge.md](Forma-Bridge.md) is the connection layer in depth. [Forma-Plot.md](Forma-Plot.md) is plots.

![A gallery of Forma forms on one surface](assets/forma/forma-gallery.webp)

*One surface, every form of this page: faders, a radial, a range, toggles, a level meter driven by a node, a position picker with a crosshair, a canvas you draw on, a path of handles, a dropdown, a colour picker, a text field. The level meter is moving. Nothing here is more than a function that draws a value.*

## Contents

1. [Intent](#1-intent)
2. [The ladder: fluent to direct](#2-the-ladder-fluent-to-direct)
3. [Surface, Layer, Context, Element](#3-surface-layer-context-element)
4. [Drawing: the buffer, its slices and batching](#4-drawing-the-buffer-its-slices-and-batching)
5. [Anything can be an interface](#5-anything-can-be-an-interface)
6. [Forma in 3D](#6-forma-in-3d)
7. [Layout](#7-layout)
8. [Text](#8-text)
9. [Lifetime and threads](#9-lifetime-and-threads)
10. [Driving a surface without a window](#10-driving-a-surface-without-a-window)
11. [Limits](#11-limits)

---

## 1. Intent

Forma is built on seven commitments. Read the rest of the module as consequences of them.

**A region comes first, and it need not draw.** An `Element` is a bounded region. Its spatial description is open: an axis-aligned box as a fast reject, a containment predicate for the exact shape, a mapping from a screen point to the element's own coordinates, or any mix. An element with no buffer is valid: it is a hit region and nothing more. A hit region can be a polygon, a stroke along a path, a circle, or a function you compute. The waveform regions of an audio editor, the points of a cloud in a rotated box, the handles of a curve are all elements whose shape is a function.

**A function is the primitive.** A `GeometryFn<T>` takes a value and fills a vector of vertex bytes. It also updates the element's hit shape if the value moves it. `Mapped<T>` is only the mechanism around it: a value, a version, and a `sync()` that calls the function when the version moved. The forms that ship in `Geometry` are starting points for reading the contract. They have no privilege, and the idiomatic use is a function of your own that writes from whatever source makes sense.

**A value is a carrier with a version.** `MappedState<T>` holds the current value and a counter. Anything can hold a pointer to it and write it, and the next frame draws the result. A fader's position, a pointer's position, a vector of coefficients and a texture's tint are all just values of some `T`.

**Connections, not callbacks.** What a value is connected to is the job of the `Bridge`: a node's output drives it, it drives a shader's push constant, it is written into an audio buffer, it passes through a chain of stages computed from other values. Forma elements do not know what they are connected to, and what they are connected to does not know it is on a screen. [Forma-Bridge.md](Forma-Bridge.md) is about this.

**Drawing is retained and batched.** Every element draws as a slice of one shared buffer, so a surface with a thousand elements is one draw. Order, visibility and removal are changes to a list of runs, not to vertex data. See [section 4](#4-drawing-the-buffer-its-slices-and-batching).

**The plane can be in space.** A surface can be seen through a view, placed on a plane in a three-dimensional scene, or have single elements on planes of their own, and the pointer is mapped back through all of it. A mesh, a set of points or geometry only the GPU holds can be a region too. See [section 6](#6-forma-in-3d).

**Nothing is walled off.** A fluent call is built from the direct one beneath it, and the direct one is public. `Surface` names a window, a layer and a context, and gives all three back. Anything that works on the direct level works on what the fluent level made.

```mermaid
flowchart TB
    subgraph FLUENT["Fluent"]
        direction LR
        PRESENT["inspect, present<br/>a tree of values"]
        BUILD["builders<br/>Dropdown, ColorPicker,<br/>Collapsible, Scrollable, TextField"]
        TEND["Tend and FormFactory<br/>a form for a value"]
    end
    subgraph DIRECT["Direct"]
        direction LR
        FORM["Form&lt;T&gt;<br/>geometry, topology, wire"]
        MAPPED["Mapped&lt;T&gt;<br/>value, version, sync"]
        ELEMENT["Element, Layer, Context<br/>regions and events"]
    end
    subgraph UNDER["Underneath"]
        direction LR
        BATCH["FormaBuffer<br/>slices, one draw"]
        BRIDGE["Bridge<br/>value to anything"]
        TARGETS["image targets, placed planes,<br/>custom shaders"]
    end
    FLUENT --> DIRECT --> UNDER
```

### Compared with egui and wgpu

The useful comparison is not to an immediate-mode widget kit alone. egui builds interaction and paint output each pass, keeps application data outside the widget calls, and retains local widget memory by a stable id. Its output is painted by a renderer, for instance egui_wgpu over wgpu, which is a graphics API with a resource contract. Forma covers parts of both layers and then goes elsewhere.

| In the egui and wgpu stack | In MayaFlux | What differs |
|---|---|---|
| egui interaction, local state and layout | `Surface`, `Layer`, `Context`, `Element`, `MappedState`, `Arranged` | Elements are retained and addressable. They have an id and a lifetime. A hit region can be any shape and need not draw |
| epaint shapes and tessellation | `GeometryFn`, the `Geometry` forms, `Contoured`, `Kinesis` geometry | A shape is whatever vertices a function writes, with any topology. The default forms are not the vocabulary |
| egui_wgpu painting | `FormaBuffer` through the render processor | The batch can draw to a window, to an image target, or onto a plane placed in a 3D view. The image is a texture other renderers sample |
| wgpu device, passes, resource contract | `Portal::Graphics`, Vulkan, `VKBuffer`, `ShaderProcessor` | Forma does not wrap the GPU. A form can ask for a buffer of its own with its own shader when it must |
| Application bindings around egui | `Bridge` | See below |

The bridge is where the comparison pays. wgpu is the one contract between a program and many GPU backends, so the program is written once against it. `Bridge` is the one contract between a value on a surface and many kinds of things that are not a screen: a node, a shader slot, an audio write processor, a vertex buffer, a constant, a span sink, another thread's control value, a tree of values reflected from a struct. It does not abstract the GPU, which `Portal::Graphics` does. It abstracts what a value is linked to, so anything can be linked to anything, in either direction, and any number of stages can sit between them.

What Forma takes from egui is authoring ease: a concise call returning a result, a tree of values shown with one call, local identity for elements. What it does not take is the lifecycle. There is no pass that rebuilds the interface every frame. An element is made once, and a value changing is a version number moving.

---

## 2. The ladder: fluent to direct

Every rung is a complete way to make an interface. Take the highest one that says what you mean, and drop a rung when it cannot.

```mermaid
flowchart LR
    R1["1. inspect or present<br/>a struct or tree of values"] --> R2["2. builders<br/>one control, laid out"]
    R2 --> R3["3. Tend + Form<br/>a form for a value"]
    R3 --> R4["4. your own Form<br/>geometry + wire"]
    R4 --> R5["5. create_element<br/>a bare GeometryFn"]
    R5 --> R6["6. Element, Layer, Context<br/>regions and events by hand"]
    R6 --> R7["7. buffer, image, plane<br/>your shader, your target"]
```

### 2.1 inspect and present: a struct becomes an interface

Any struct with `MF_DESCRIBE`, and any object that hosts controls, can be shown with one call and edited live.

```cpp
auto view = Portal::Forma::inspect(config, "ScatterTransformerConfig");
```

`inspect` opens a window and shows the tree: a header that folds each subtree, a row for each value with its name and current text, and a row for each action. It scrolls, draws a list of numbers in its row, lays more than four alike records out as a table, and shows the `Note` a value carries beside its row while the pointer is over it. `inspect_options()` gives those choices, to change some and keep the rest. Values are those of a `Mirrored`, so a host is read once a frame, a subtree whose container changed is rebuilt where it stands, and what you change on the screen is written back to the object.

`present` is the same on a surface you already have, with every choice open:

```cpp
Portal::Forma::PresentOptions options;
options.grips = [](const Accessor& value) {
    return std::vector<Portal::Forma::Grip> { Portal::Forma::scrub_grip(), Portal::Forma::fader_grip() };
};
options.scrolls = true;
options.scrollbar = true;
auto view = Portal::Forma::present(controls(physics), surface, options);
```

A **grip** is a way to change one value on screen. `scrub_grip` is a number scrubbed by a drag with no range needed. `fader_grip` and `radial_grip` use the value's `ControlRange`. `toggle_grip`, `dropdown_grip`, `choice_grip` and `text_grip` take the other kinds. `grip_with` makes one from any form. A **drawing** is a grip that need not write, such as `shape_grip`. Options choose them by key, type, name, facets or anything else the accessor carries, so the same tree can be a column of faders in one place and a table of numbers in another. A tree can be laid out as a table, one record to a row. See [Forma-Bridge.md](Forma-Bridge.md#6-a-tree-of-values-in-both-directions) for how a presented value joins the bridge.

`inspect` also has overloads that open the engine's own state: the node graph, the buffers, the scheduler, the events, and any single node, buffer, network or event. `inspect(node)` plots what the node puts out as it runs, large and with zoom when pressed, and draws its modulators as a diagram, each box with its own trace. It listens to the node and never runs it. `inspect(get_session_manager(), session)` shows what a session has now, from its nodes and what fills its buffers to its channels and windows, and follows what it registers and what is released. `inspect_events()` lists the keys, buttons and events that are bound on each window, and who listens to each broadcast or network source.

![The node graph inspected](assets/forma/forma-inspect-graph.webp)

*`inspect_node_graph()`: the tokens, their networks and the root nodes, each a header that opens. Inspection windows are made with the same tree machinery as a presented struct.*

### 2.2 Builders: one control, laid out

The builders are structs you configure with a chain and place. `Dropdown`, `ColorPicker`, `Collapsible`, `Scrollable` and `TextField` are the shipped ones, and the shape they share is the one to copy.

```cpp
Portal::Forma::LayoutCursor cursor { -0.1F, 0.42F, 0.95F };

Portal::Forma::Dropdown drop;
drop.options({ "sine", "saw", "square", "noise" }).initial(1).place(surface, cursor, 0.08F);

cursor.advance(0.03F);
Portal::Forma::ColorPicker color;
color.initial({ 0.9F, 0.4F, 0.2F }).place(surface, cursor, 0.45F);

auto field = Portal::Forma::create_text_field(surface, { { 0.4F, -0.9F }, { 0.95F, -0.8F } }, params, "any text, edited here");
```

`place` takes the surface, a `LayoutCursor` that advances down a column, and a height. The result keeps its own state, such as the picker's `color`, and `track(panel, layer)` hands it to a `Scrollable` so it moves with the wheel and is clipped with it. `readout(surface, bounds, state, format)` is text showing a value, redrawn when the value's version changes.

### 2.3 Tend and the forms: a form for a value

`Tend<T>` takes a form and a starting value, places it, and keeps the result so the chain does not stop:

```cpp
auto cutoff = Portal::Forma::Tend<float> {
    .form = Portal::Forma::Geometry::horizontal_fader({ { -0.95F, 0.78F }, { -0.35F, 0.86F } }, 0.04F),
    .initial = 0.7F,
}.place(surface);

cutoff.bridge().write(vega.Constant(0.5) | Audio[0]);
```

`Tend` can only call `create`, never the bare `create_element`, so the mistake of dropping a form's interaction cannot be made through it. `bridge()` returns the connection handle of the element, and `track(...)` joins a scrollable.

The forms of `FormFactory.hpp` are functions returning a `Form<T>`, a value type chosen for what the control means:

| Form | Value | Draws and answers |
|---|---|---|
| `horizontal_fader`, `vertical_fader` | `float` 0 to 1 | A handle on a track. A press moves the value there, a drag continues |
| `radial` | `float` | An indicator swept round a centre between two angles |
| `range_fader` | `glm::vec2` low, high | Two handles, the nearer taken, never passing the other |
| `toggle`, `tick_box`, `momentary` | `bool` | A box that flips on a press. `momentary` is true only while held |
| `level_meter` | `float` | A bar with no hit region, for a reading |
| `position_picker`, `crosshair`, `point` | `glm::vec2` | A point in a square, a cross at a position, a draggable point |
| `drawable_canvas`, `handle_path` | `vector<float>`, `vector<glm::vec2>` | A curve drawn by dragging across it, a path of draggable handles |
| `stroke_slider` | `float` | A value scrubbed along any polyline you give |
| `scroll_indicator` | `glm::vec2` | The default indicator for a `Scrollable`, replaceable by any form of the same pair |

`tinted_lines`, `tinted_boxes` and `pictured_boxes` are geometry functions for many shapes at once from one vector of floats. The cut strips and ribbons of the Granular stage are drawn this way.

### 2.4 Your own form

A `Form<T>` is four things together: a geometry function, the topology of the vertices it writes, a buffer capacity for the vertex count, and a `wire`, a function run once after the element exists that registers interaction. Nothing lists the forms. A function that returns one is on the same footing as the shipped ones.

```cpp
Portal::Forma::Geometry::Form<float> notch(Kinesis::AABB2D region)
{
    Portal::Forma::GeometryFn<float> draw = [region](float value, std::vector<uint8_t>& out, Portal::Forma::Element& element) {
        std::vector<Kakshya::LineVertex> lines;
        const float x = region.min.x + value * region.width();
        lines.push_back({ .position = { x, region.min.y, 0.F }, .color = { 1.F, 0.8F, 0.3F, 1.F }, .thickness = 2.F });
        lines.push_back({ .position = { x, region.max.y, 0.F }, .color = { 1.F, 0.8F, 0.3F, 1.F }, .thickness = 2.F });
        Portal::Forma::Geometry::write_verts(out, lines);
        element.bounds_hint = region;
    };
    return { std::move(draw), Portal::Graphics::PrimitiveTopology::LINE_LIST, 4096,
        Portal::Forma::Geometry::drag_with<float>([region](glm::vec2 ndc) { return (ndc.x - region.min.x) / region.width(); }) };
}
```

`drag_with` turns a projection from the pointer to a value into a `wire`. `Kinesis::Projection` supplies the inverses that match the shipped forms. `press_flip`, `paint_over`, `grab_nearest` and `follow_move` are the other ready-made wires. `grip_with` puts any form on a presented tree.

### 2.5 A bare function

`create_element<T>(surface, geometry, initial, topology)` places a geometry function with no form around it. A bare `GeometryFn` converts to a form with the default topology and no interaction, which is why interaction is registered by hand afterwards:

```cpp
auto canvas = Portal::Forma::create_element<std::vector<float>>(surface,
    Portal::Forma::Geometry::drawable_canvas(bounds, { 0.3F, 0.8F, 0.4F }), values,
    Portal::Graphics::PrimitiveTopology::LINE_LIST);
Portal::Forma::Geometry::wire_canvas_drag(surface.ctx(), canvas.element.id, canvas.state, bounds);
```

The result is a `Mapped<T>`: `state` (a `shared_ptr<MappedState<T>>`), the geometry function, the `Element` and a last-seen version. `sync(layer)` calls the function when the state's version has moved, submits the bytes to the element's target, and pushes the updated bounds and containment back to the layer so hit testing stays right past the first frame. An element made through `create`, `Tend` or `create_element` is registered with the bridge, which syncs it once a frame. A `Mapped` made by hand, and a plot placed with `Plot::place`, are not: register it with `bridge().register_element(layer, mapped)`, or call `sync()` yourself at the rate you want.

### 2.6 Elements, the layer and the context

At this level there is no buffer and no form. You describe a region and listen to it.

```cpp
const uint32_t id = surface.add(Portal::Forma::Element {}
    .with_polygon(outline)
    .with_name("outline")).id();

surface.ctx().on_press(id, IO::MouseButtons::Left, [](uint32_t, glm::vec2 at) { });
surface.ctx().on_drag(id, IO::MouseButtons::Left, [](uint32_t, glm::vec2 at) { });
surface.ctx().on_scroll(id, [](uint32_t, glm::vec2 at, double dx, double dy) { });
```

`with_rect`, `with_circle`, `with_polygon`, `with_stroke` (a path with a half thickness), `with_bounds` plus `with_contains`, and `with_to_local` (a mapping from a screen point to the element's own coordinates, with a depth) say what the region is. A region can be given a clip, hidden, made non-interactive, related to another so that visibility, order and removal follow it, or owned by another so that it is destroyed with it. `Layer::add` returns a `Slot` that chains these: `layer.add(el).relate_to(parent).hidden().id()`.

`Context` routes the pointer and keyboard to elements: press, release, move, enter, leave, scroll, drag with begin and end, and for the element that holds keyboard focus, key press, release and hold (with modifiers), text, and focus gained and lost. Focus is given by a click or `set_focus(id)` from code.

### 2.7 A buffer, an image, a plane

When a form cannot share the surface's batch, it brings its own. `create_buffer(render_config)` makes a buffer with a custom shader, textures or bindings, and `Tend::batch` or `create_element(surface, target, ...)` places an element in a slice of it. A surface can be drawn into an image instead of a window, and an image can be mapped onto a mesh in a 3D scene while input reaches the surface through it ([section 5](#5-anything-can-be-an-interface)). `PickImage` finds what the pointer is on by drawing geometry the CPU does not hold, such as vertices deformed or instanced on the GPU.

---

## 3. Surface, Layer, Context, Element

```mermaid
classDiagram
    class Surface {
        window
        layer()
        ctx()
        image
        set_view()
        place()
        each_frame()
    }
    class Layer {
        add(Element) Slot
        relate / own
        hit_test
        batch()
        bind_picture()
        set_view / set_placement
    }
    class Context {
        on_press / on_drag / on_scroll
        key / text / focus
        feed_*
    }
    class Element {
        bounds_hint
        contains
        to_local
        buffer: FormaTarget
        text, texture
    }
    class Mapped~T~ {
        state: MappedState~T~
        geometry_fn
        sync()
    }
    Surface --> Layer
    Surface --> Context
    Layer o-- Element
    Mapped --> Element
    Context ..> Layer : hit tests against
```

**Surface** is the named owner of a window, a layer and a context, the canvas. It gives all three back, and a `SurfaceConfig` lets you supply your own layer or context for a custom subclass or for one layer seen by several contexts, as a split pane does. It also carries the pieces that make a canvas: named regions (`top_left`, `bottom_strip`, `full` and the rest), `drag_strip` (an unseen strip dragged to move a division), `each_frame(name, fn)`, `set_cursor`, `request_close`, and the destination for its drawing (`render_config`, `image_config`).

**Layer** is a flat registry of elements in NDC, stored back to front, so the last added is on top for hit testing. Ids are unique within a layer, so a layer used with a bridge is held by a `shared_ptr`. It owns the relations between elements, the shared batch, picture slots for images, a per-element clip, and a view.

**Context** maps pointer events to element ids through the layer and calls what is registered. It has no window of its own on a windowless surface, where `feed_move`, `feed_press`, `feed_scroll`, `feed_text` and `feed_key` stand in for the system.

**Element** is the region. Its fields are the ones in [2.6](#26-elements-the-layer-and-the-context) plus the target it draws to and what it draws there: a buffer, a texture quad, or text.

---

## 4. Drawing: the buffer, its slices and batching

A `FormaBuffer` is a vertex buffer for two-dimensional geometry in screen space. It encodes what holds for all Forma drawing: no depth test and no view transform of its own, alpha blending on, and a topology fixed at construction that selects its default shaders. Everything on a surface draws into **one** of them.

```mermaid
flowchart TB
    subgraph LAYER["a Layer"]
        E1["element: fader"]
        E2["element: label text"]
        E3["element: plot line"]
        E4["element: 5000 boxes"]
    end
    subgraph BATCH["its shared FormaBuffer"]
        S1["slice 1<br/>TRIANGLE_STRIP"]
        S2["slice 2<br/>TRIANGLE_LIST, glyphs"]
        S3["slice 3<br/>LINE_LIST"]
        S4["slice 4<br/>TRIANGLE_LIST"]
    end
    E1 --> S1
    E2 --> S2
    E3 --> S3
    E4 --> S4
    BATCH --> RUNS["a list of runs<br/>in draw order"]
    RUNS --> DRAW["one draw"]
```

**Slices.** A slice, held through a `FormaTarget`, is one element's block of vertices in the shared buffer. The buffer is a `SliceSet`: a CPU mirror shared with the GPU buffer, blocks identified by id and laid out contiguously in the order added. Each block has a topology, and a buffer set up to triangulate draws mixed topologies, points and lines and triangles, as one batch. Several blocks cost one draw when they are adjacent in memory and in order, visible, and of one topology. Strip and fan topologies are never joined, since joining their runs would make a primitive across the seam.

**Dynamics.** A write that keeps a block's size goes into the mirror and marks one dirty range, so a fader moving is a few bytes. A write that changes its size shifts the blocks after it, which then upload as one range. Adding appends.

**Order and visibility are a list, not a copy.** `bring_to_front`, `send_to_back` and `set_visible` change the run list and never move vertex data. That is what makes showing a card, hiding a tooltip and raising a panel cheap. `retire` removes a slice, and a buffer left with no slice is retired with it. `move_to` carries a slice into another buffer, and every handle to it follows.

**Draw priority and text.** The layer's batch has a glyph slot, so any slice can carry text through `Element::with_text`: positive vertex weights select an image and negative weights select glyph coverage in the default shader. The batch also carries four picture slots after its glyph atlases. `Layer::bind_picture(image)` takes the first free one and returns an index, and `Geometry::pictured_boxes` draws boxes that each show part of the image, so a thumbnail, a glyph or a texture can sit in the same single draw.

**A buffer of your own.** `create_buffer(render_config)` is the escape hatch for an element that cannot share: a custom fragment shader, bindings, extra textures. It takes slices the same way (`FormaTarget::slice_of`). Plots use it for the shader that draws lines and points mixed with glyphs, and a `SeriesTable` in the buffer lets a vertex be placed from a row of values in device memory, which is how [device plots](Forma-Plot.md#3-device-plots) draw data they never copied.

**Many destinations.** The layer has its own batch for the window, and another for each image target its elements are placed for. A surface with no window draws into the part of an image it is given.

**Dynamics at the value.** Geometry is regenerated only when a value's version moves, or every sync for an element that sets `force_redraw_on_sync`. A value written ten times in a frame is drawn once.

---

## 5. Anything can be an interface

A control is a function of a value, and a hit region is a function of a point. Neither is a rectangle. The shipped forms look like the usual controls because those are the quickest to read. The rest of this section is what else it can be, in the library and in what is built on it.

![Forms in the paper-coloured ground, a contoured panel and framed shapes](assets/forma/forma-pastelle.webp)

*`Pastelle`: a handmade-paper ground (a fragment shader behind everything), a panel whose outline is a ring with a shadow band, a fill and a lit edge drawn over it, framed boxes and discs. A rounded panel, a border and a soft shadow are drawings over a ring, not settings.*

**The look is also a function.** `Contoured` draws any closed ring with drawings along its boundary, in the order they are painted, and only the inside of the ring answers the pointer. `Pastelle` holds a palette of colours by role made from five seeds, a ground that is any fragment shader plus its push constants, and small shapes. A cursor image is made from outlines too, so a glyph outline can be the pointer.

**The value space is not a slider.** The Granular windows are built on this layer, and what each control is can be read off the pictures.

![The stage of a grain view](assets/granular/grains-selected.webp)

*A stage over an audio source. Strips of stacked grains are drawn from one vector of floats each. A hit test along a strip picks a grain, a drag along it selects every grain it crosses, and a ribbon between two strips is a line from a cut to where it is laid, lit while its grain is pointed at. The control is the source's own timeline.*

![A point for each grain in a space](assets/granular/space-pointed.webp)

*A cloud of points in a turnable box, from the same layer given a view. Pointing at a point finds it by the ray the pointer makes through the view, not by a rectangle. A card of that grain stands facing the eye beside it on a plane of its own, and a drag moves the point and writes the value that place stands for to the grain.*

| Control | What its region and value are | Built from |
|---|---|---|
| A waveform with regions and taps | Regions are hit shapes along a time axis. A drag on a bar moves or reshapes a tap, a press on a region takes it | `Element` containment, `Navigator`, mapped geometry for the bars |
| A cloud of points in a rotated box | A hit test along the pointer's ray with a tolerance, each point a value written back to what it stands for | `Layer::set_view`, `Element::to_local`, `points_to_local` |
| A card that follows a grain | An element placed on its own plane facing the eye | `Surface::place` |
| A spectrogram you zoom and select | A device-memory raster with a navigator over it, finer data supplied on request | [`DevicePlot`, `Navigator`, `Detail`](Forma-Plot.md#6-finer-data-on-request), as in the Voiced editor |
| A curve drawn by a drag | A vector of floats, each drag writing the samples it crossed | `drawable_canvas`, `wire_canvas_drag` |
| A row of faders as one packet | A set of states sampled together in range order | `Bridge::write(layer, states, sink)` |
| A surface shown on a mesh | The surface drawn into an image, the image on a mesh, input mapped back through the mesh's UVs | `route_input_from`, `mesh_to_local` |
| A readout of the engine itself | A tree of the node graph, the buffers or the scheduler | `inspect`, `Inspector` |

**A surface on a mesh.** A `Surface` made from an image target has no window. Its extent is the image's size, and input reaches it through `route_input_from(host, element)`: the pointer, buttons, scroll, text and keys that reach an element of the host surface are passed to the offscreen surface's `feed_*` calls, mapped from the element's bounds to its extent. Show that image on a mesh instead of a rectangle by giving the host element the whole surface as bounds and `mesh_to_local(view, model, mesh, bounds)` as its `to_local`. The pointer's ray hits the mesh, the hit UV lands on a texel, and that texel is a point of the interface. The faders of one surface can be on the side of a model of any shape and still be dragged. [Section 6](#6-forma-in-3d) is about this and the other ways of putting a surface in a scene.

**Another kind of point.** `plane_to_local` gives a plane placed in 3D. `points_to_local` hits where the ray passes within a tolerance of one of a set of points, and competes by depth with every other element. They are all `to_local` functions: a region is whatever answers the question "is this screen point inside, and how far away".

---

## 6. Forma in 3D

An element's coordinates are two-dimensional, and the layer lies in the z = 0 plane of its own space. Forma puts that plane into a three-dimensional scene in three ways, and in every one the pointer is mapped back so that hit regions, drags and callbacks keep working in the element's own coordinates. Nothing about a form changes to be in 3D.

```mermaid
flowchart TB
    PLANE["a Layer: elements in the z = 0 plane"]
    PLANE --> VIEW["set_view(view)<br/>the whole surface seen through a view:<br/>turn it, zoom it"]
    PLANE --> PLACE["set_placement(view, placement)<br/>the whole surface on a plane in a scene:<br/>depth, hidden by what is nearer"]
    PLANE --> EL["place(element, placement)<br/>one element on a plane of its own:<br/>a card facing the eye"]
    VIEW --> HIT["pointer to element coordinates<br/>through the view"]
    PLACE --> HIT
    EL --> HIT
    MESH["mesh_to_local, PickImage,<br/>points_to_local"] --> HIT2["pointer to a point of a surface,<br/>a mesh or a set of points"]
```

**A surface seen through a view.** `Surface::set_view(view)` draws the batches through a `Kinesis::ViewTransform` and maps the pointer back through it. The Granular space is this: a cloud of points in a box that you turn with a middle drag and move through with the wheel. The box, the points, the lines between them and the labels at its edges are elements of one layer, and the view is the one call that makes them a space. `Layer::from_view(screen)` gives the element coordinates that show at a screen position.

![A cloud of points in a turnable box](assets/granular/space-open.webp)

*One layer seen through a viewpoint. A drag in the box moves a point in three dimensions, and a rectangle dragged across it selects the points inside as they are seen from where the eye is.*

**A surface placed in a scene.** `Surface::set_placement(view, placement)` takes two functions, read for every draw and every event: the view the scene is seen with, and the matrix that puts the layer's plane in it. The elements keep their NDC coordinates on that plane. The surface draws with depth, so it is hidden by what is nearer and hides what is farther, and it draws nothing seen from behind. It is hit where its plane shows, and carries its distance along the pointer ray so it competes by depth with everything else that answers the pointer.

```cpp
const auto view = [cell = binding.first, window] {
    const auto [placement, frustum] = cell->read();
    const auto& state = window->get_state();
    const float aspect = static_cast<float>(state.current_width) / std::max(static_cast<float>(state.current_height), 1.0F);
    return Kinesis::view_from_frustum(placement, frustum, aspect);
};

surface.set_placement(view, [] {
    return glm::translate(glm::mat4(1.0F), glm::vec3(2.6F, 0.4F, 0.0F))
        * glm::rotate(glm::mat4(1.0F), -0.45F, glm::vec3(0.0F, 1.0F, 0.0F));
});

auto height = Portal::Forma::Tend<float> {
    .form = Portal::Forma::Geometry::vertical_fader({ { -0.7F, -0.7F }, { -0.45F, 0.35F } }, 0.08F),
    .initial = 0.5F,
}.place(surface);
```

Here `binding` is the viewpoint an orbit controller keeps for a window (`bind_orbit_preset`), so the controls and the mesh they drive share one camera. The faders, the range and the square are ordinary forms, placed as on a flat surface.

![A rippling mesh with its controls standing beside it](assets/forma/forma-3d-front.webp)

*A wireframe surface rippling under three controls: a range that picks the band of radii that moves, two faders for the height and for the number of rings, and a square that holds the ripple while pressed. The controls are one `Surface` placed on a plane in the same scene as the mesh.*

Orbit and the controls turn and shrink with the mesh. Come in close and they are as usable as on a flat window, since the pointer is mapped through the placement:

![The same controls from near, the mesh at the edge](assets/forma/forma-3d-near.webp)

*Dollied in. The controls fill the view and the mesh is at the left. The number of rings is read out above the faders.*

Seen from behind, the plane draws nothing, and the controls are gone with it:

![The same scene from behind the plane](assets/forma/forma-3d-behind.webp)

*From the other side of the plane the mesh is still there and the controls are not. The surface is a plane with a front.*

**One element on its own plane.** `Surface::place(id, placement)` gives a single element and everything removed with it a plane of its own, relative to the surface's own. It keeps its coordinates in that plane, is hidden by what was drawn before it with depth, and is hit where its plane shows, ranked by distance with every other element that lies in depth. Elements placed this way share the surface's context, so one press goes to the nearest of them. The Granular space stands a card beside the point under the pointer this way:

```cpp
surface.layer().own(item, detail);
surface.ctx().on_enter(item, [&surface, detail](uint32_t) { surface.layer().set_visible(detail, true); });
surface.ctx().on_leave(item, [&surface, detail](uint32_t) { surface.layer().set_visible(detail, false); });
surface.place(item, [at, view] { return Kinesis::facing_placement(*at, view()); });
```

![A card facing the eye, beside a point](assets/granular/space-pointed.webp)

*Cards stand facing the eye beside the point pointed at, each on its own plane, with a line to its point. They turn as the box does.*

**A mesh is an interface.** An element's `to_local` maps a screen point to the element's own coordinates, and `mesh_to_local(view, model, mesh, bounds)` is one for a mesh that shows an image across its UVs: the pointer's ray hits the mesh, and the hit UV lands in the host element's bounds, with the distance along the ray. Both faces can be hit. A torus whose place around the ring is a pitch and around the tube a loudness is a three-dimensional instrument in a few lines:

```cpp
constexpr Kinesis::AABB2D map { glm::vec2(-1.0F), glm::vec2(1.0F) };

const uint32_t id = surface.add(Portal::Forma::Element {}
    .with_name("torus")
    .with_bounds(map)
    .with_to_local(Portal::Forma::mesh_to_local(view, [] { return glm::mat4(1.0F); }, torus, map)));

const auto strike = [tone](uint32_t, glm::vec2 at) {
    const float around = std::clamp(0.5F * (at.x + 1.0F), 0.0F, 1.0F);
    const float tube = std::clamp(0.5F * (1.0F - at.y), 0.0F, 1.0F);
    tone->set_frequency(110.0F * std::pow(2.0F, around * 3.0F));
    tone->set_amplitude(0.05F + 0.25F * (0.5F - 0.5F * std::cos(tube * 6.2831853F)));
};
surface.ctx().on_press(id, IO::MouseButtons::Left, strike);
surface.ctx().on_drag(id, IO::MouseButtons::Left, strike);
```

For a large mesh that does not move, a version takes a `Kinesis::BoxHierarchy`, so the triangle is found through a hierarchy and not by testing every one.

**What the CPU does not hold.** A mesh deformed in a vertex shader, or instanced on the GPU, has no triangles to test. `PickImage` finds what the pointer is on by drawing. Buffers you `add` are drawn a second time into an image holding, per texel, which buffer is nearest, its UV and its depth, and `to_local(buffer, view, bounds)` hits where that buffer is nearest. `occlude(buffer)` draws a buffer so that it hides the added ones without being picked itself, so a plate in front of a torus makes the part of the torus behind it silent. The answer is the last one that has arrived, about a frame behind, and a buffer's vertex shader has to pass its UV at location 1.

**Points and planes.** `plane_to_local(view, model)` hits a placed plane. `points_to_local(view, model, positions, tolerance)` hits where the pointer's ray passes within a tolerance of one of a set of points, with the screen position as x and y and the distance to the point as z. `Kinesis::ray_through` and `ray_nearest` find the point again in a callback. These are what a cloud of thousands of points, one of which you pick, needs.

**Sharing the pointer with a camera.** An orbit camera takes the middle button and Forma takes what it hits, so the window's event source can say whether Forma has a press (`pointer_claimed(0)`), and a handler of your own stays quiet when it does. A camera can have a shape, so that a drag outside a drawn circle does nothing, and the faders outside it take the pointer. Put the camera, the controls and your own handlers in one window and each press has one owner.

---

## 7. Layout

There is no layout pass. Positions are NDC boxes (`Kinesis::AABB2D`), and the layout tools compute boxes you then give to what draws. Pick the one that matches the job.

| Tool | Does |
|---|---|
| `Kinesis::place(anchor, Side, ...)` | A box placed beside any object with `bounds()`: right, left, above, below or over, aligned to centre, start, end or spanning |
| `Surface::top_left`, `bottom_strip`, `full`, and the other named regions | Corner and strip boxes without NDC arithmetic |
| `LayoutCursor` | Advances a baseline down a column, can be scoped to a column, and syncs two columns to the lower of them |
| `Arranged` | A tree that places elements, forms and composed primitives in boxes and places them again |
| `drag_strip` | An unseen strip that a drag moves, for the division between two parts |

`Arranged` is the layout engine when you want one. A leaf is anything that can be given a box and shown or hidden: an element, a form through `arranged_form`, or a composed primitive through its reposition. A group divides its box with a `Kinesis::BoxPartition`: `column(gap)`, `row(gap)`, or one of your own. A node states a claim per axis: a size in NDC, a size in pixels added once the extent is known, and a share of what room is left.

```cpp
auto root = Arranged::group(column(0.01F));
root->add(Arranged::element(layer, title_id, { .pixels = { 0, 24 } }));
auto knob = arranged_form<float>(surface, make_knob, 0.5F, { .size = { 0, 0.3F } });
root->add(knob.node);
root->arrange({ .min = { -1, -1 }, .max = { 1, 1 } }, surface.extent());
```

A hidden node takes no room, which is how a collapsed section closes up. `arrange()` places everything and is called again after changing `hidden`, a claim or the children. It computes boxes only. It owns nothing, draws nothing and takes no input, and nothing has to be placed through it.

---

## 8. Text

Text is an element's content. `Element::with_text` draws glyph quads into the target the element draws to, and `with_text` again or `reposition` lays it out again at a new size. `Portal::Text` (see [Portal-Text.md](Portal-Text.md)) owns fonts, atlases and the pressed-image path. In Forma:

- `readout` is text showing a value. `Entry` and `EntryGroup` are labelled rows redrawn by a `Link`.
- `TextField` is an editable field with a cursor, selection and key handling. It can sit in a `Scrollable`'s buffer, and `create_text_field(..., scrollable)` builds the pair.
- `Prompt` (`ask`) opens a one-line prompt window and reports what the user typed, with an optional validator that refuses text on every edit. `pick` opens a list of clickable rows and reports the choice.
- Rows of a presented tree are text elements with grips after them.

---

## 9. Lifetime and threads

Call `Portal::Forma::initialize(...)` once after the engine starts. It stores the managers every later call needs.

**Removal.** `destroy(surface, id)` is the one call to tear a composed element down. It walks the element and everything related to it, a collapsible's body, a scrollable's tracked rows, a text field's viewport, unbinds each from the context and the bridge, then removes it from the layer, which retires its slices. `Layer::remove(id)` alone is the layer-side cascade without callbacks or bindings. A window's close detaches the surface from the bridge and releases the window.

**Threads.** A `MappedState` and everything that touches it runs on the graphics thread, in order within a frame: bridge tasks, buffer processing, then window polling, which fires the context's callbacks. Its version counter is a plain integer, not an atomic. Write a state from that thread only. From any other thread, hand the value over through a bridge inbound callable, or through a `ControlValue` a node reads. A form is made from a thread that is allowed to touch the layer, which in practice is a frame callback or startup code.

---

## 10. Driving a surface without a window

A surface can have no window, and a context can be fed. That is how a surface is shown on a mesh, and how a surface is tested.

```cpp
auto target = Portal::Graphics::get_texture_manager().create_image_target({ .width = 200, .height = 100 });
auto offscreen = Portal::Forma::create_surface(Portal::Forma::SurfaceConfig { .image = target });
offscreen.ctx().feed_move(40.0, 20.0);
offscreen.ctx().feed_press(40.0, 20.0, IO::MouseButtons::Left);
```

A surface with a window reads the real pointer, so `feed_*` is for a windowless surface or a scripted one. `owns_pointer()` says which.

---

## 11. Limits

- **A rectangle in the layer is a rectangle.** A hit region is an exact shape, but layout (`Arranged`, `Scrollable`) places boxes, so a rounded or contoured panel does not mask its children to its outline.
- **A `Mapped` made by hand is not synced for you.** Elements from `create`, `Tend` and `create_element` are registered with the bridge. A hand-made `Mapped`, and `Plot::place`, need `register_element` or a `sync()` of your own.
- **Graphics thread only** for writes to a `MappedState`.
- **A placed surface is a plane with a front.** It draws nothing seen from behind, and it is not hit there. A mesh's `mesh_to_local` hits either face.
- **A pick by drawing is a frame behind.** `PickImage` reads the texel without waiting.
- **Four pictures a layer.** `bind_picture` holds at most four images at once. A buffer from `create_buffer` has none.
- **A long list of numbers in a presented tree** is shown as one text row by default and can crowd the rows below it. Give such a value a drawing or a grip.
- **A device plot reads device memory.** `AxisRange::auto_scaling` has no effect there, since values cannot be scanned. Give a range.
- **The XML document layer** (`XmlManifest`, the `Manifest` tables) is experimental. It places forms from a file through tables a host registers, and its examples are not part of the contract above.

Where to go next: [Forma-Bridge.md](Forma-Bridge.md) for the connections, [Forma-Plot.md](Forma-Plot.md) for plots, [Portal-Text.md](Portal-Text.md) for text, and the headers `Forma.hpp`, `Tend.hpp`, `Primitives/FormFactory.hpp`, `Primitives/Present.hpp`, `Surface.hpp`, `Layer.hpp` and `Target.hpp` for every signature.
