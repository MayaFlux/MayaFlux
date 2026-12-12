# MayaFlux 0.6.0

**Commit**: {{COMMIT_SHA}}

---

0.5 made the breadth of MayaFlux available. 0.6 is what happened when that breadth was used hard. Roughly 1,070 commits separate the two, and they are not a pile of new features. Three things drove nearly all of them, and each one fed the next.

**Hardening came first, and it is the centre of the release.** Almost every subsystem was audited against its own stated contract: lifetimes, threading, ordering, teardown, dirty flags, descriptor and queue correctness, file format fidelity, off-by-one and off-by-a-factor defects. Some of that forced breaking changes, and they are listed at the end without apology. The larger consequence is that a system which is correct under concurrency, teardown and malformed input can be opened up. Most of what is new in 0.6 was only possible because the layer beneath it stopped being a liability.

**Then the dependencies and formats we already shipped were used to their full capacity.** FFmpeg, Assimp, Alembic, OpenVDB, HIDAPI, asio and Vulkan itself each exposed far more than MayaFlux was reading from them. Hardening the readers and writers to be faithful (tiles and inactive voxels, node trees and skins, animated cameras and lights, report descriptors, device features) is what let them carry real material instead of a convenient subset.

**Finally, existing systems were reused and extended to be more open and to depend on each other.** Input, networking, scheduling, sampling, containers, Yantra and Forma were not replaced by parallel new things. They were widened until they met: a serial port is a network endpoint is an input device; a frame source is a container is something a course can play back through time; a tensor is a container is something a compute operation consumes; a struct is a described type is something a GUI can edit and a file can store.

None of the sections below is a separate feature list. Each is one of these three forces seen from a different module. **Pillar markers** appear at the head of each section so the cause is visible.

---

## Pillar 1: Hardening

### Threads, queues and lifetimes

Concurrency in the engine was rebuilt around primitives that do not take locks on the paths that matter.

- **Hooks** are one lock-free copy-on-write `HookList` per node. Every `on_*` registration returns a `HookId`, and `Node::unhook(id)` removes exactly that registration, from any thread, even from inside the hook that is running. Input, tablet, OSC and MIDI hooks, which could previously never be cleared, now can. `process_input` is the only notifier, so tablet callbacks no longer run on the audio thread.
- **`PendingQueue`**, a bounded multi-producer queue, now carries deferred mutation for `RootNode`, the task scheduler, `BufferProcessingChain`, `RootBuffer` and `DataProcessingChain`. Overlapping drains from the audio, graphics and user threads give each operation to exactly one caller and apply in claim order, so a cancel can no longer run ahead of its add.
- **`SnapshotCell`, `FlatMap` and `SweepList`** replace unsynchronised maps and hazard pointers in the Vulkan command manager, the backend resource manager, `InputManager`, window capture, `SpatialIndex`, shader and descriptor registries, pipeline tables and platform library lookup. Any thread can now load shaders, allocate descriptors and record commands without locks.
- **Typed control values** (`ControlValue`, `ControlValueStore`) moved into Transitive, backed by seqlocks. Numbers set from any thread are never lost. Controls are identified by `std::type_index`, not by the address of an inline variable, which on Windows had silently made typed controls do nothing across a DLL boundary.
- **Teardown** is final and safe. `Fabric` and `Tapestry` seal on shutdown and tolerate removal from inside a callback. Root buffers stay valid through `Engine::End()`. Render sinks release their renderers. `InfluenceList` storage is released safely after the backend is gone. Images are released when their owner drops or replaces them, with `retain_image` for deliberate longer holds. `request_shutdown()` and `Unblock()` release a parked `Await`.
- **Routines and events**: copying an `Event` is deleted and moved-from handles report terminated. Cancelled handlers and listeners exit without running their callback. A destroyed `Timer` runs nothing. One-shot timer callbacks are released after firing. A window event is delivered to every matching waiter, where one shared queue had been giving hover and drags about a third of their events.
- **GPU submission**: every queue submission goes through timeline semaphores with one timeline per queue, on synchronization2 throughout. Resources are retired by completion point rather than by `waitIdle`. Deferred and async submit modes exist for transitions, blits and uploads. Present points are exposed so callers can ask whether a frame finished. Shader holds are counted. Queue ownership of shared buffers is handed over on the device, so a long compute submission no longer stalls rendering.
- **Vulkan 1.4 features** are used throughout: push descriptors, host image copy, maintenance5 and 6, a shared and persisted graphics and compute pipeline cache, and a validation layer whose errors are now logged at their severity.

### Correctness

A representative sample of defects that are gone, because this is the part users feel as things simply working.

- **Nodes**: `Impulse` applied amplitude twice. `Phasor` never cleared its wrap flag. The `Waveguide` string played an octave low and the tube two octaves low. A waveguide's continuous exciter never entered the delay line. `FilterProcessor` fed its output back as input history. Shared modulators are now processed once per channel tick. `TopologyGeneratorNode` stopped throwing on short paths. Geometry nodes separate "rebuild needed" from "GPU stale", so an upload between mutation and compute can no longer drop data.
- **Containers and files**: the final block of a played file is no longer dropped. Planar multichannel writes, interleaved ring wrap and slice ends are fixed. A late video frame repeats the previous output instead of flashing black. `WindowContainer` has a one-surface contract and keeps 10-bit and half-float captures lossless. `SoundFileWriter` deinterleaves an interleaved container. FLAC is no longer padded with silence. Video frames upload in their own format, which ended reads past the buffer on depth frames.
- **Kinesis**: FFT convolution scaling, cross-correlation lag, phase vocoder first-frame phase and pitch shift direction were wrong and are corrected. Spline basis matrices were read transposed. `BoundingSphere::overlaps_ray` now tests a ray. A NEON cube index put corners on the wrong bits and crashed on Apple Silicon. Marching cubes wound its faces the wrong way.
- **Vulkan**: image descriptor types come from shader reflection, which fixes `texture()` returning 0 on strict drivers. Draws record the depth format of their pipeline. The presentation semaphore is chosen by swapchain image. A pipeline with an unregistered binding no longer crashes the driver. A series-table specialization constant that collided with the layer-table feature bits lost the device, and no longer does.
- **Platform**: PipeWire output is clamped to its buffer capacity. WASAPI streams are primed before the clock starts. The PipeWire thread loop is locked around stream destruction. macOS HID opens non-exclusively so reopening works. Windows keeps shared state in one module across the DLL boundary, and Facet keys are defined once.

### Reflection and generated code

`mayaflux_reflect` generates `MF_DESCRIBE` sidecars for every described type, and `mayaflux_signatures` generates function descriptions and the `Creator` methods. Both run as build steps, skip unchanged work, and are checked in CI. The hand written `describe_facets` and `describe()` paths are gone, and so is the Python Creator generator. One generated, checked source of truth replaces dozens of hand maintained lists that had drifted. Non-encodable members now fail to compile instead of being silently skipped.

### Typed data replaces strings

String-keyed attribute maps and `std::any` transport were removed across Kakshya and Yantra. In their place:

- **`Facet<T>` and `Facets`**, a typed attribute bag, replace string attributes on `Region`, `RegionGroup`, `RegionSegment` and `OrganizedRegion`, and ride on `Datum` and `ExecutionContext`.
- **File facts are typed structs**: `ContainerInfo`, `AudioStreamInfo`, `VideoStreamInfo`, `ImageInfo`, `ModelInfo`, `VolumeInfo` and `DelimitedTextInfo`, read with `get<Info>()`.
- **Yantra operations are configured by config structs** (`AnalyzerConfig`, `ExtractorConfig`, `SorterConfig`, `TransformerConfig` and their families). The string parameter surface, `set_parameter`, shorthand setters and method string converters are removed. The `Universal` prefix is dropped from the operation bases.

This is the largest source of breaking changes in the release, and it is also why operations now compose.

### Tests and tooling

The tests live in the `mayaflux-tests` submodule, with more than 21,000 registered test cases, written adversarially: boundaries, malformed input, ordering, teardown and concurrency, not only the happy path. Many of the fixes above were found by those tests. ThreadSanitizer, AddressSanitizer and gcov coverage presets exist. CI shares one cache and build graph across platforms, reflection sidecars are checked in CI, and every release builds every platform with a standard checksum.

---

## Pillar 2: Using what we already depend on

### FFmpeg

FFmpeg now handles all raster image decoding and encoding in MayaFlux, and **stb is removed entirely**: the dependency, its readers and its writers are gone, not only the files that used it. WebP, TIFF and DDS are read, TIFF and WebP are written (where the encoder exists), `RGB8`, `RGB16` and `RGB32F` image formats exist, and sRGB is explicit (`RGBA8_SRGB`, `ImageDecodeOptions`) and tagged from stream colour metadata. `SoundWriteOptions` exposes codec, bit depth, bit rate and container tags. Failure paths were hardened: seek validation, unknown pixel formats rejected, decode threads always joined. Texture compression is read directly: DDS BC1 to BC7 upload as blocks with their mips, KTX2 transcodes through the vendored Basis Universal transcoder to BC7 or BC6H, and embedded compressed textures stay compressed on export.

### Assimp

The mesh path stopped reading "a mesh" and started reading a scene. `ModelReader` produces a **`MeshAssemblyContainer`**: the node tree, joints, skins with any joint count, dual quaternion blending, morph targets, animations, cameras, lights, embedded textures, all material maps, extra UV and colour sets, metadata, quads and n-gons (`set_keep_polygons`), glTF cubic spline tangents and FBX pivots. glTF extensions are drawn, not just parsed: transmission, ior, volume, clearcoat, sheen, anisotropy, iridescence, dispersion, unlit shading, UV transforms, visibility and animated materials. `ModelWriter` writes a whole assembly back, hierarchy, skins and motions included, and bakes slot transforms. Vertices carry a `vec4` colour and tangent with bitangent sign through import and export.

### Alembic

Alembic became a sequence format. `SpatialReader` recurses the object tree, reads polygon and subdivision meshes as frames, cameras as lenses, lights, materials, face sets, creases, velocities, widths and curve data, and serves one stream as a `FrameSource`. `AlembicModelWriter` is registered for `.abc`. `vec4` vertex attributes round trip, which fixed a network capture that failed on its first frame.

### OpenVDB

VDB is read and written faithfully: every stored value including tiles and inactive voxels, off-lattice grids resampled, `double`, `int32` and `dvec3` types kept, half-float and flood-filled level sets written, and numbered files served as a lazy `VolumeFileSequence`. Frames upload to the GPU in one batch.

### Vulkan 1.4

Capability checks replaced platform checks, and features that were being worked around are now used: `hostImageCopy` removes staging from image uploads and readbacks, push descriptors drive set 0 for render, compute, the primitive mill and Yantra, timeline semaphores drive completion, `shaderFloat64` is used when present and emulated exactly when not, and buffer device addresses carry texture layer weights, layer table records, shared analysis buffers and device resident plot series. Unsupported polygon modes (LINE, POINT) are emulated by milling instead of silently falling back to fill. macOS moved from MoltenVK to KosmicKrisp.

### HID, serial, sockets and windowing

HIDAPI and the descriptors it exposes are now parsed. Reports decode by usage through the parsed descriptor, so any device that describes itself works. Bluetooth HID, replug and reconnect, output and feature reports (rumble, LEDs), actionable open-failure hints and shipped udev rules are in. Wayland gains pointer lock and relative motion, clipboard text and cursor images. Win32 and Cocoa gain clipboard and cursor modes. Key and mouse events carry real modifier state.

### Models and weights

PyTorch checkpoints (`.pt`, `.pth`, `.ckpt`, `.bin`) are read without running their pickle. Safetensors, `.npy`, `.npz` and headerless raw tensors read and write through a format registry, with DLPack zero copy exchange. Model weights (Silero, HuBERT, SwiftF0, DINOv2, ViTPose, Track-On2) are not bundled with the library. They are listed in `data/assets.json`, hash pinned and tagged by purpose, and the asset script fetches them into `data/tensors/<name>/` with progress and stall detection. An operation backed by a model reports which assets it is missing instead of failing obscurely. Some checkpoints carry their own licences (the whole body pose head is trained on data that is research use only), so read the notice beside each asset before shipping it.

---

## Pillar 3: Reuse, extension and openness

### Input, serial and the network

The input subsystem and the network stack were extended until devices and endpoints stopped being different kinds of thing.

- **Serial** is a network transport (`NetworkTransport::SERIAL`) with parity, stop bits, flow control, DTR and RTS, break, settle time and non-standard baud rates, and an input backend over it. A `SerialDevice` request and response layer with matchers and timeouts targets Arduino class boards. `SerialNode` and `read_serial` read a port in several ways at once, and `Portal::Network::serial_source` exposes a port as a source for coroutines. This opens a very wide field of hardware that does not describe itself as HID or MIDI.
- **Framing** is a first class idea: line, length prefix, delimiter, COBS, SLIP (RFC 1055) and idle gap framers, chosen per endpoint, with configurable message limits.
- **Transports**: TCP now runs on a shared `StreamBackend` template alongside **Unix domain sockets**, with ownership checks and stale socket probing. Accepted connections route correctly, receive callbacks may call back into the stack, and stream writes queue on the io thread. `NetworkSink::to_connection` replies on an accepted connection. `message_received` replaces the old `on_message` family.
- **Forma pickers** (`choose_input_device`, `choose_serial_port`, `choose_endpoint`) let a user choose a device or endpoint in a window, and `read_hid`, `read_midi`, `read_tablet` and `read_serial` open them when given no binding.
- **Lila** listens over TCP or a Unix socket, returns errors as values, reports every evaluation to observers, and refuses to start when the library and loaded headers disagree on version. Starting it with precompiled MayaFlux headers dropped from about 13.7 s to about 4 s on Windows.

### Time, scheduling and sampling

`EventChain` gained `on`, `when`, `parallel`, `fork`, `forever` and `until`. `metro` and `sequence` run on all four tokens. Conditional waits block instead of spinning, and `FreeRoutines` can run on several worker threads. `pattern` takes ranges, recurring ranges and `TimeMap` durations, and `slice_pattern` starts each step on its own frame with no drift, live or offline. Sampling gained trigger, envelope and offset starts, slice speed that is a real playback rate, loop counting under time maps, pooled voices that let a taken voice fade, and taps that read a stream without a `TapSet`. `Kriya::record` captures input of a set length into a stream.

### Earshot and Reflow

**Earshot** is live audio that Yantra work plugs into: capture at buffer rate, process at frame rate through bounded lock-free queues with counted drops, delivered as typed containers in any channel count, with cuts, regions and pooled capture across many slices.

**Reflow** and **Course** bring the frames of any source back through time. A `FrameSource` is anything with timed frames: a numbered VDB sequence, an Alembic stream, mesh motions, a live ring, a pipeline. A `Course` is its time and control surface (speed, time maps, loops, markers, scrubbing, fades), held as typed controls. The same machinery plays volumes into a `VolumeGridBuffer`, spatial frames into a `RecordedGeometryBuffer`, and assemblies onto many targets, and Nexus influences can steer it.

### Nexus, scenes and Stagecraft

Nexus principals hold their state as typed controls. **A whole scene is saved and restored**: wirings, triggers, schedules, sinks, bound buffers (as file references or snapshots), playback state of courses and user types, by name, through generated function descriptions. `StateOrchestrator` turns an assembly read from a model or Alembic file into principals that follow their buffers. `Stagecraft` builds Nexus objects over the engine's managers in one call. Lighting is a real system: radiometry math in Kinesis, directional, sphere, disk, rectangle and tube sources, spot cones, area highlights, shadows, and one lit shader for push, list and surround delivery. Materials draw see-through with weighted blended transparency and glass over a captured image of what is behind it.

### Networks and nodes

`NodeNetwork` has typed controls: `net->set({ .decay = lfo })`, with numbers, flags, enums, vectors, boxes, nodes and networks as values, applied to modal, resonator, waveguide, physics, path, topology, field and mesh operators, with the old setters kept as deprecated forwards. **`DuctNetwork`** is an FDTD acoustic duct with reed, radiation, wall and junction operators that keeps its sound while its shape changes. `RewriteOperator` is a bounded parallel L-system rewriter for `RelationNetwork`. Sources are routed by time maps of weights per channel through one `RoutingState` shared by nodes, networks and buffers.

### Yantra, tensors and models

Operations resolve by signature, target and fitness through an `OperationRegistry` and `ComputationGrammar`, so a CPU and a GPU implementation of one idea are interchangeable and a grammar remembers its choice per stage.

- **Tensors are data.** `TensorData` follows the DLPack model, `TensorContainer` holds it, `TensorConverter` converts dtypes, and tensors flow through `ComputeOperation`, `FftContext` and device buffers shared by slot.
- **GPU analysis**: exact IEEE double arithmetic without `shaderFloat64` (including divide and square root), `BitonicSorter`, FFT, spectral analysis and editing on Vulkan with overlap add, convolution, feature extraction, `WaveformAnalyzer`, `WindowedKernelAnalyzer`, `IntervalExtractor`, `TensorKernels` for running your own network, and audio compute on the `AUDIO_PARALLEL` root with a lock-free triple buffered handoff to the device mix.
- **Speech**: Silero voice activity, HuBERT phonemes with sample ranges, voicing measurement, SwiftF0 pitch with contour following.
- **Vision**: DINOv2 (classify, embed, segment by label, depth, learned anomaly), ViTPose (17 joint and 133 point whole body pose with finger bends), Track-On2 appearance tracking. Results are library data: `AABB2D` boxes, `SpatialData` frames, tensors and a `VisionAssembly`, which also made the old per-feature result structs breaking changes.
- **Granular** was rewritten on the same machinery: `Granular::Grains` chains stages from a sound or from grains (`cut`, `select`, `sort`, `order`, then `contour`, `scatter`, `joined` or `spaced`), with segment and group forms that share one code path.

### Forma and the editors

Forma renders everything placed in one shared buffer per layer, with glyph quads from a shared atlas, and gained dropdowns, colour pickers, tick boxes, range faders, readouts, text selection with clipboard, chords with modifiers, navigator based select, zoom and pan, rounded and shadowed shapes, placed surfaces in 3D with depth and picking, and device memory plots that read series straight from GPU buffers. XML documents instantiate Forma through named factories and described function calls. The **Bridge** attaches and mirrors any value, struct or tree, and `Accessor` and `AccessorTree` let a GUI present and edit any described configuration in its own type. **Voiced** (work in progress, interface will change) builds an audio player, region editor, operations dock and Grains window on those pieces.

### Rendering destinations and assemblies

Buffers draw into images, several targets from one buffer, with mip chains, layers and sampleable depth, and Forma works on such surfaces without a window. Layer tables remove the per-draw descriptor limit, which is what lets imported materials with many maps draw at all. Subdivision surfaces, displacement, skinning, morph targets, instancing and volumes in solid cells all draw through the same pipeline.

---

## Also in 0.6, by module

The sections above follow the causes. This is some of the rest of the surface, by where you will look for it. It is a selection, not a complete list. The git history from `v0.5.0` is the full record.

**Kinesis**
- Signal: `Discrete::resample` (polyphase Kaiser sinc) and the streaming `Discrete::Resampler`, windowed `periodicity`, continuous fundamental following near an estimate (`refine_fundamental`), `SpectralSelection` with `select_gain` and Burg autoregressive extension so edges are not mirrored, `SortOrder` with custom comparators and a mountain order, `onset_gaps` (a rhythm as gaps), interval tools (`spans_between`, `trough_positions`, `unjoin_intervals`, `IntervalScanner`), `k_means`, exponential tilt, frequency scaling and pitch scaled splitting for grains.
- Geometry: ear clipping polygon fill and triangulation with holes, `Polyhedral` face level math, `subdivide_faces` with creases, corners and holes, `BoxHierarchy` ray queries on large meshes, point picking, projected boxes, nearest point and ray tests, `BoxPartition` layout (axis, grid, elliptic), 2D box mapping and `HitRegion` in 1D, 2D and 3D, cyclic weights and placement, a convex hull fix.
- Viewpoint and radiometry: one owned `Viewpoint` with `Frustum` for every view and viewpoint operations for orbit, pan, dolly and scale, ray through a view, `Radiometry` (attenuation, Fresnel, GGX, tone curves), area irradiance, order-2 spherical harmonics and GGX prefiltering, sRGB transfer functions, `RenderTransform`.
- Acoustics: bore, radiation and reed pieces for FDTD ducts, a bracketed Newton root finder, radial fan cubic interpolation.

**Kakshya**
- `SemanticContainer`, `SequenceContainer`, `TensorContainer`, `MeshAssemblyContainer`, `TimeSampling`, `TimedValues`, `FrameSource` and `ResidentFrames`, `ForestIndex` and `DataForestTraversal` for hierarchical rows, nested compound and list fields in `Composite`, exact `glm` fields, described `Vertex` records, an `INSTANCE` axis role, a shared half-float codec, `GpuValue` and std430 push constant layout.
- `RegionSequencer` and `RegionWalkProcessor` replace the old region processors (selection patterns, overlap and crossfade, byte-budget cache), `WindowContainer::region_crops`, and `RegionSelector` for selecting regions by values measured over their spans.

**IO**
- XML `Composite` reading and writing (hierarchy, attributes, described decoding into structs), `StagedFileSet` for staged multi-file commits so a failed save leaves the earlier one readable, a format-agnostic tensor layer, safetensors, `.npy`, `.npz` and PyTorch readers, blank CSV and TSV line handling, per-format typed file facts, image regions validated before decode, and `SoundWriteOptions`.

**Portal and graphics**
- Buffers draw into images (several targets from one buffer, mip chains, layers, storage use, sampleable depth), `SampledTexture` with per-binding sampler choice and named `SamplerPresets`, `TextureLoom` image residency clearance and holder counts, `PassMontage`, `PrimitiveMill` with billboarded points and ribbons, `SlotArena` leases, and a texture array history ring with a faded mean, max or min shader.
- Texture capture reaches `TextureCollection` and rings from a pipeline (`capture_to_collection`, `capture_to_ring`), and texture array layer weights are read through a device address so the 30 layer cap is gone.

**Core and platform**
- The stream configuration is resolved against the device before the engine is sized. Window `request_close`, clipboard text on Wayland, Cocoa and Win32, cursor modes with pointer lock and a picture as the cursor on every backend. Library and local endpoint acquisition with a Homebrew lookup through `brew --prefix`, table driven platform candidates, and `vswhere` discovery on Windows.
- Transitive is split into dependency free and live targets, so the Host and Lila link only what they need. Host gains `Session` and `Dependencies`. `mayaflux_reflect` and `mayaflux_signatures` can generate sidecars for your own project headers. A GPU image cache is released when owners drop it.

**Text and Forma**
- Glyph quads from a shared atlas with several atlases per buffer, glyph alpha, icons from a font in `data/fonts` (words where none), `Pastelle` palettes, fitted text, one line prompts with commit and cancel, `Forma::ask`, picture slots in the shared batch, `Dropdown`, `ColorPicker`, tick box, `readout`, range fader and momentary elements, rewired and owned elements, rounded and shadowed shapes, and keyboard focus set from code.

**Kriya and Vruta**
- `SamplingPipeline` trigger, envelope and offset starts, `Course::time_after`, `Course::fade_weight`, `Course::scrub`, markers and follow, `each_cycle` and `window_event`, `mouse_dragged` with start and end, ranges and recurring ranges in `pattern`, `ConditionalWorker` threads, and `TokenTraits` for guarded duration conversion.

**Nexus and Stagecraft**
- `Fabric::commit_every`, `cancel_wiring`, `set_all`, `set_each` and `set_within`, wirings with several triggers and endings, track anchors on skinned meshes, `Locus::follow` and `mix_viewpoints`, `InfluenceList` for many emitters in one buffer, spot cones and attenuation, and `Stagecraft` save and load.

**Packaging and tools**
- udev rules for graphics tablets, an installed IO guide and Granular guide, the reflection tools in the development RPM, a precompiled-header tool for Lila host projects, and `scripts/lila.ps1` with printed connect commands on Windows.

---

## Upgrading from 0.5

### Things that compile but behave differently

Hardening corrected behaviour as well as interfaces. An existing composition may build without changes and still sound or look different, because it was relying on a defect. Listen to it again before a performance.

- **Sound**: `Impulse` no longer applies its amplitude twice. `Phasor` clears its wrap flag, so `on_phase_wrap` fires once per wrap. A `WaveguideNetwork` string and tube now sound at the requested pitch, an octave and two octaves higher than before. `FilterProcessor` no longer feeds its output back as history. `MixProcessor` with no sources outputs silence, and the final limiter no longer exceeds full scale.
- **Spectral**: FFT convolution scaling, cross-correlation lag, phase vocoder first-frame phase and pitch shift direction are corrected. `pitch_shift` takes a ratio, and `FREQUENCY_SHIFT` moves every component by `shift_hz` instead of band-passing.
- **Random**: `Stochastic` sequences differ for a given seed, and saved and restored generator state is now exact.
- **Playback and sampling**: the final block of a file plays. Slice ends are inclusive, so slices keep their last frame. Slice speed is a real playback rate. `loop_count` counts under time maps. A late video frame repeats the previous output.
- **Defaults**: `StatisticalAnalyzer` defaults are window 256, hop 128, classification off. `MathematicalTransformer`'s default polynomial is the identity. A `FeatureExtractor` silence minimum duration now filters. Region intersection now finds overlapping spans.
- **Time**: `metro` and `sequence` run on the token you asked for. Networks and `Locus` advance by the library frame period, so simulations are deterministic and frame-rate aware.
- **Input**: `InputNode` hooks fire once per delivered input, a MIDI node ignores rejected messages and treats note-on with velocity 0 as note-off, and `capture_input_from` no longer monitors input.
- **Geometry and images**: Alembic UVs are read as `1 - v`, uncoloured meshes are white, marching cubes wind outward, blending materials draw see-through, and image decoding goes through FFmpeg, so JPEG and lossy WebP colours can differ slightly from stb.
- **Saved state**: a Nexus state written by 0.5.0 does not load.

### Breaking interface changes

The breaking changes by area. Each has a reason in the pillars above.

**Build and platform**
- Dependencies changed (stb removed, `pugixml`, `miniz`, `dlpack` and HIDAPI 0.15.0 added or updated), and the setup scripts and packages handle all of it. macOS uses KosmicKrisp instead of MoltenVK.
- Building tests needs the `mayaflux-tests` submodule initialised.

**Nodes, hooks and input**
- `Node::m_callbacks` and `m_conditional_callbacks` are `HookList`. Overrides of `on_tick` and `on_tick_if` must return `HookId`. `InputNode` hooks fire once per delivered input, not once per sample.
- `HIDConfig::axis`, `button` and byte-parsing `custom` are removed. Use usage-addressed controls.
- The mock process aliases are removed. Use `exclude_output_from_graph`. `Kriya::Gate`, `Trigger`, `Toggle` and `on_message` are removed. Use `Logic::while_true`, `on_change_to`, `on_change` and `message_received`.
- `capture_input_from` no longer monitors input by default.

**Buffers and graphics**
- `BufferUploadProcessor`, `BufferDownloadProcessor`, `TransferProcessor`, `BufferTokenDistributor` and `download_from_gpu_async` are removed. `Portal::Graphics::mill_on_host` is removed.
- Vertices carry a `vec4` colour and tangent and are 68 bytes (72 with the group index). Hand packed records must change.
- `CompositeGeometryBuffer::add_geometry` takes topology through `RenderConfig`. `ComputeProcessor` hooks run once and receive no command buffer.
- Staging overloads are removed from `TextureLoom`, `TextureContainer` and `WindowContainer`. TextureLoom sampler caches are replaced by `SamplerForge`.
- Blending materials no longer draw opaque. Uncoloured meshes are white, not grey. Marching cubes wind outward. `InfluenceBlock` is 128 bytes.

**Kakshya and IO**
- String attribute maps and `get_attribute` are removed. Use `Facet<T>`. `Region::get_label` and `set_label` are removed.
- `SpatialData::positions` is replaced by `SpatialData::vertices`. `RegionSegment` loses its positional state. `contains_position` takes container coordinates.
- `STBImageWriter` is removed. Softimage PIC and Apple CgBI PNG are no longer read. `VolumeField::values` has alternatives, so use `narrowed()`.
- The int channel overloads of `read_image` and `choose_image` are deprecated.

**Yantra, Vision and Granular**
- The `Universal` prefix is gone. Operations are configured with config structs. `set_parameter`, `get_parameter`, `GpuSorter`, `GpuAnalyzer`, `GpuExtractor` and `with_gpu_backend` are removed.
- Vision results are library data (`VisionAnalysis::assembly`, `AABB2D`, `SpatialData`, `TextureContainer`). `VisionExtractor` returns a `SignalSourceContainer`.
- `GranularWorkflow` is removed. Use `Granular::Grains`.
- `Kinesis::Discrete::pitch_shift` takes a frequency ratio, and `FREQUENCY_SHIFT` moves every component by `shift_hz`.
- `Stochastic::configure` and friends are removed. Use `set_settings` with `StochasticSettings`. Sequences differ for a given seed.

**Nexus, Forma, Lila**
- `Fabric` and `Tapestry` take a `BufferManager`. `Fabric::on` takes shared sources. A second `on()` no longer replaces the first. Agent and Locus face -Z.
- Saved Nexus state written by 0.5.0 does not load in 0.6.
- Forma `create_buffer`, `create_batch` and window-taking `create_element` are replaced by `create_buffer(RenderConfig)`. `Editor` is `Grip`. `Mirror.hpp` is removed. Layers used with a `Bridge` must be owned by a `shared_ptr`.
- `Lila::initialize` no longer takes a mode or port. `listen(Address)` returns a `Result`. `LiveAid` is removed.

---

**Source**: [github.com/MayaFlux/MayaFlux](https://github.com/MayaFlux/MayaFlux)
**Docs**: [mayaflux.org](https://mayaflux.org)
**License**: GPLv3
