# Forma Bridge: a value linked to anything

A value on a Forma surface is a `MappedState<T>`: a value and a version, held by a `shared_ptr`. The **bridge** is the one place where that value is linked to the rest of the engine. A node can drive it each frame. It can drive a push constant of a shader, a descriptor binding, an audio buffer, a vertex buffer, a constant node, a function of a span, or a control that a network reads every block. Between a source and a destination any number of stages can compute the next value from the current one. A whole struct can be kept in step with a tree of values on screen, in both directions.

None of this is specific to sliders. An element is a value that happens to be drawn, and the bridge links values, so a canvas you draw on is linked to the coefficients of a filter the same way a fader is linked to its cutoff. This guide is the connection layer of [Forma](Forma.md).

## Contents

1. [What the bridge is for](#1-what-the-bridge-is-for)
2. [States and registration](#2-states-and-registration)
3. [Inbound: what drives a value](#3-inbound-what-drives-a-value)
4. [Outbound: where a value goes](#4-outbound-where-a-value-goes)
5. [Typed stages: feed and deliver](#5-typed-stages-feed-and-deliver)
6. [A tree of values in both directions](#6-a-tree-of-values-in-both-directions)
7. [A value as a control of a network](#7-a-value-as-a-control-of-a-network)
8. [Recipes](#8-recipes)
9. [Lifetime and threads](#9-lifetime-and-threads)
10. [Limits](#10-limits)

---

## 1. What the bridge is for

```mermaid
flowchart LR
    subgraph SOURCES["Sources"]
        direction TB
        NODE["a Node's output"]
        FUNC["a function, a clock,<br/>another thread's value"]
        PTR["the pointer on an element"]
        TREE["a field of a struct"]
    end
    STATE(["MappedState&lt;T&gt;<br/>value + version"])
    subgraph STAGES["Typed stages"]
        direction TB
        S1["feed: next value<br/>from the current one"]
        S2["feed: clamp, scale, combine"]
    end
    subgraph SINKS["Destinations"]
        direction TB
        PC["shader push constant<br/>or descriptor"]
        AUD["audio write processor"]
        DATA["vertex or data buffer"]
        CONST["Constant node"]
        SPAN["a function of a span"]
        CTRL["a network control"]
        TREEOUT["the struct, written back"]
        DRAW["the element's own drawing"]
    end
    SOURCES --> STATE --> STAGES --> STATE
    STATE --> SINKS
    STATE --> DRAW
```

An analogy that holds: wgpu is the one contract between a program and many GPU backends, so the program is written once. `Bridge` is the one contract between a value on a surface and many things that are not a screen. It does not wrap the GPU, which `Portal::Graphics` does. What it abstracts is what a value is linked to, so a UI element, an audio parameter, a shader constant and a field of a struct are the same kind of end of the same kind of link. The practical consequence is that the interface is not a layer you write glue for. A form you wrote yesterday can be linked to something you add tomorrow.

Three properties carry the design:

- **Either direction, and both.** A value can be driven, can drive, or can do both at once, and a binding of one kind does not replace the other.
- **Any number on one state.** Several stages and several sinks can sit on one value, in the order they were added.
- **Typed where the type matters.** A state of `glm::vec3` or `mat4` keeps every component when written to a push constant of that format. A state of `vector<float>` is delivered as a span.

---

## 2. States and registration

An element is registered with the bridge when it is made. `create`, `Tend` and `create_element` do it for you and return the element with its `state`. `Portal::Forma::bridge()` is the application's bridge, valid after `initialize()`.

```cpp
auto fader = Portal::Forma::Tend<float> {
    .form = Portal::Forma::Geometry::horizontal_fader(track, 0.04F),
    .initial = 0.5F,
}.place(surface);

auto& bridge = Portal::Forma::bridge();
bridge.at(fader.result->state).bind(lfo);
```

Elements are addressed by an `ElementRef`, a layer and an id, since ids are unique only within a layer. Every overload also takes the `shared_ptr<MappedState<T>>` in place of the ref, because a registered state carries both halves. `bridge.at(state)` returns a `Binding`, a non-owning handle on one element for `bind`, `write` and `unbind`. `Tend::bridge()` is `at` on its own result, so a chain does not leave the statement.

A bridge registration also syncs the element: once a frame the element's geometry function runs if the version moved. A hand-made `Mapped` is registered with `register_element(layer, mapped)`, and a plot placed with `Plot::place` is registered the same way.

**A state that draws nothing.** `attach(layer, state)` registers a state that has no element, so it can still be linked. `attach(state)` puts it on a layer the bridge keeps for the purpose. A value that belongs to no region on screen is still a value you can bind, feed and read.

---

## 3. Inbound: what drives a value

```cpp
bridge.bind(state, node, [](double v) { return static_cast<float>(0.5 + 0.5 * v); });
bridge.bind(state, [] { return read_something(); });
```

`bind(state, node, project)` starts a graphics-rate routine that reads `node->get_last_output()` every tick, applies the projection, and writes the state. The node must be processed elsewhere. `bind(state, callable)` calls a `float()` every tick. Either replaces any inbound binding the element already had, and the two are independent of the typed chain in section 5.

![A level meter driven by a node](assets/forma/forma-gallery.webp)

*The level meter at the top of the middle column is a `level_meter` form with a `Sine` node bound to it. The form knows nothing about the node, and the node does not know it is drawn.*

The pointer is an inbound source too, written by a form's own wire: a fader writes where it was pressed, a canvas writes the samples a drag crossed. A form's wire writes the state, and whatever is linked to the state follows.

---

## 4. Outbound: where a value goes

Each is a call on the bridge or on a `Binding`, and several can be attached to one state.

| Destination | Call | Does |
|---|---|---|
| A push constant | `write(state, buffer, shader_path, offset, size)` | Stages the value into the push constant slot at a byte offset |
| A push constant of a given format | `write(state, buffer, shader_path, offset, GpuDataFormat)` | If the state's own type is that format it is written whole, so a vec3 or mat4 keeps every component. Otherwise the float value is converted, integers saturating |
| A descriptor | `write(state, buffer, shader_path, name, binding, set, role)` | Updates a uniform or storage descriptor through a processor made for the element |
| An audio buffer | `write(state, AudioWriteProcessor)` | Calls `set_data()` each frame |
| A data buffer | `write(state, DataWriteProcessor)` | The same, for vertex or other data |
| A node | `write(state, Constant)` | `set_constant()` each frame |
| A function of a span | `write(state, sink)` | A `vector<float>`, `vector<double>` or glm vector state is sent whole as a span. A scalar sends a span of one |

```cpp
bridge.at(canvas.state).write([iir](std::span<const float> s) {
    iir->setBCoefficients(std::vector<double>(s.begin(), s.end()));
});
```

**Many states, one packet.** A row of faders as one set of coefficients is a layer-owned route that samples states in order and hands the sink a span:

```cpp
bridge.write(surface.layer(), taps, [iir](std::span<const float> packet) {
    iir->setBCoefficients(std::vector<double>(packet.begin(), packet.end()));
});
```

It does not consume an element id and does not replace an element's own bindings. The task stops when the layer stops. A second form takes the states in their native type and an assembly function returning a `DataVariant`, and hands each result to a processor that has `set_data`, so a row of states can become a data buffer without a copy you write.

---

## 5. Typed stages: feed and deliver

Two calls take a state of any type. They are what the rest is made from.

**`feed(state, writer)`** appends a stage that computes the state's next value from its current one. Stages run in the order added, each given what the one before produced, and the state is written once per frame with the result. A stage that returns nothing leaves the value, and a result equal to the held value is not written again. A node, another thread's value and any computation are stages.

```cpp
bridge.feed(cutoff, [lfo](const double& now) { return now * lfo->get_last_output(); });
bridge.feed(cutoff, [](const double& v) { return std::clamp(v, 20.0, 8000.0); });
```

**`deliver(state, sink)`** calls a function with the value when it changes, and once to begin with. It runs after the writer chain in the same frame. Any member function of a node, network, processor or host is a destination.

```cpp
bridge.deliver(cutoff, [filter](const double& hz) { filter->set_cutoff(hz); });
```

Both return a `BindingHandle`. `release(handle)` removes one stage or sink, safely even from inside one, and for a handle already released.

**`mirror(state, access)`** keeps a state and a value reached by functions in step. `Access<T>` is a read function and a write function. The state takes what `read` newly answers and writes back what it did not get from `read`, and an echo is suppressed, so a host that applies at its next block is not undone while it has not. It returns both handles.

---

## 6. A tree of values in both directions

`present` and `inspect` ([Forma, 2.1](Forma.md#21-inspect-and-present-a-struct-becomes-an-interface)) show an `AccessorTree`. Under them is `Bridge::mirror(tree)`, which returns a `Mirrored`: a state for each value asked of the result, made when first asked for and kept in step as `mirror` does. `Presented::value<T>(accessor)` is that state.

```cpp
auto view = Portal::Forma::present(controls(physics), surface);
const auto drag = view->value<double>(FacetMember<&PhysicsControls::drag>::id());

Portal::Forma::bridge().feed(drag, [lfo](const double& now) { return now * lfo->get_last_output(); });
```

A value reached by `value()` takes what `read()` newly answers, runs the stages fed to it, and writes the result back when it did not come from `read()`. A grip feeds its own stage when the view is built, so a stage fed afterwards sees what a hand did and may clamp or reshape it. A field of a struct is therefore on the same footing as any element: it has a state, it takes a node, it takes a clamp.

`Mirrored` works without anything drawn. A host is read once a frame however many of its members are used, and a subtree whose container changed is rebuilt where it stands. This is also how the Granular windows keep their panes in step with the configurations they edit.

---

## 7. A value as a control of a network

A node network reads its controls every block, and a control is a value that can be read on the audio thread. `control_source(bridge, state)` makes one from a bridge state:

```cpp
physics->set({ .drag = Portal::Forma::control_source(bridge, fader.state) });
```

The state is carried across in a `ControlValue`, which is written on the frame and may be read from any thread, so the block never touches the state itself. Setting a value on the control later drops the source, as for a node.

---

## 8. Recipes

**A drawn curve is the coefficients of a filter.** A `drawable_canvas` state is a vector of floats. Its drag writes the samples it crossed, interpolating between them so a fast drag leaves no gaps. A span sink sets the coefficients.

```cpp
auto b = Portal::Forma::create_element<std::vector<float>>(surface,
    Portal::Forma::Geometry::drawable_canvas(b_bounds, { 0.3F, 0.8F, 0.4F }), b_initial,
    Portal::Graphics::PrimitiveTopology::LINE_LIST);
Portal::Forma::Geometry::wire_canvas_drag(surface.ctx(), b.element.id, b.state, b_bounds);
Portal::Forma::bridge().at(b.state).write([iir](std::span<const float> s) {
    iir->setBCoefficients(std::vector<double>(s.begin(), s.end()));
});
```

**Colours as partials.** A `ColorPicker` exposes its colour and its hue, saturation and value as states. The hue bends a partial up to an octave and the value sets its level, so a colour is the shape of a voice:

```cpp
Portal::Forma::bridge().at(picker.hsv).write([partial, root, voice](std::span<const float> hsv) {
    partial->set_frequency(*root * static_cast<float>(voice + 1) * std::pow(2.F, hsv[0]));
    partial->set_amplitude(hsv[2] * 0.08F);
});
```

**A range and a gate.** A `range_fader` (a `vec2`), a `radial` and a `momentary` are read by a metronome routine, and the values are shown by `readout`:

```cpp
Portal::Forma::readout(surface, label_box, low_state, [](float hz) { return std::format("{:.0f} Hz", hz); });
```

**A value with no region.** A readout is an element drawn from a state, and a state can come from anywhere. `attach` registers a state with no element, so a computed value can be given stages and sinks, and read by a readout placed later.

---

## 9. Lifetime and threads

- A bridge task per element runs on the graphics thread. A `MappedState` and its version counter are not atomic, so write a state from that thread only. From elsewhere, hand a value over through an inbound callable, or through a `ControlValue` a node reads.
- `unbind(state)` cancels every inbound and outbound binding of an element. `Surface::destroy(id)` and `Portal::Forma::destroy(surface, id)` do it for the element and everything related to it. A window closing stops the bridge tasks of its layer (`stop_sync`).
- An element registered on a layer with no `shared_ptr` owner is refused with an error, since the bridge tells layers apart by owner.
- A binding made on a state that is not registered logs an error and returns an empty handle.

---

## 10. Limits

- **One inbound `bind` per element.** A later `bind` replaces it. Use `feed` stages for more than one.
- **A state type with no float conversion** is warned about once when the bridge needs a float from it. Give it a projection, or link it through `feed` and `deliver`, which take any type.
- **`bind` to a node reads its last output** and does not process it. Process the node elsewhere.
- **Outbound writes ride the graphics frame.** A destination that must act inside an audio block takes a `ControlValue` or a processor, not a direct call.

Where to go next: [Forma.md](Forma.md) for the forms and the layer, [Forma-Plot.md](Forma-Plot.md) for plots, and `Bridge.hpp` and `Mirrored.hpp` for every overload.
