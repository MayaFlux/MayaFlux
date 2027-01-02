# CPU-GPU IO in MayaFlux

A map of every way data crosses the CPU-GPU boundary in MayaFlux, as of the 1.0 development line. It describes what exists, not a target design. Each section names the call, what it requires, and what it does not do. Gaps are named as gaps. Files and formats are not covered here: see the [IO guide](IO-Guide.md).

Claims were checked against the headers and `.cpp` files. Snippets were not compiled.

## Pick a layer

| Layer | Readback | Reach for it when |
|---|---|---|
| Yantra (section 2) | Automatic by default on a synchronous call | You work through `Datum<T>`, operations and models. This is the default choice. |
| `VKBuffer` processors (section 3) | Only when you ask | You drive a shader directly against a `VKBuffer`, every audio buffer or every frame. |
| Portal (section 4) | Not applicable | You write a new processor class, or work outside the buffer chain. |
| Files (section 9) | One shot, on a worker | You save, load or record data. Covered by the IO guide. |

## 1. The three tiers of readback

Every readback path is one of three tiers. Decide which one you are in before touching any API.

| Tier | Meaning | Cost |
|---|---|---|
| **0: never leave the GPU** | Compute writes a buffer, render or another compute stage reads the same buffer. | None. The default whenever the CPU does not need the numbers. |
| **1: host-visible, direct read** | The buffer has a coherent `mapped_ptr`. Read it with a dereference or memcpy. | No staging buffer, no fence. |
| **2: device-local, staged transfer** | The buffer is in memory the CPU cannot see. Copy to staging, wait on a fence, read. | A real fence round trip. Gate it behind an explicit request. |

```mermaid
flowchart TD
    Q{"Does the CPU actually<br/>need the numbers?"}
    Q -- no --> T0["Tier 0: never leave the GPU<br/>one buffer, many consumers"]
    Q -- yes --> V{"Host-visible and coherent?"}
    V -- yes --> T1["Tier 1: direct read of mapped_ptr"]
    V -- "no, device-local" --> T2["Tier 2: staged transfer<br/>gate it behind a request"]
```

`ComputeMeshBuffer` rendering is tier 0. A vertex counter read through `mapped_ptr` is tier 1. `RelaxationGridBuffer` is request-gated and, because its state is host-visible, tier 1 in practice.

Tier 2 as `download_back_buffer` performs it: copy to a staging buffer with a fence, wait on that fence, invalidate the staging range, memcpy out, release the fence. The calling thread blocks on its own fence, not on the whole queue. `download_from_gpu` picks a direct read or this copy by checking whether the source is host-visible.

## 2. Yantra: the Datum-driven GPGPU layer

`Datum<T>` goes in, `Datum<T>` comes out, and GPU residency is not yours to manage. Yantra is not only offline: its models and analyzers run non-blocking (below) and the Vision lane runs per frame.

### Storage

`GpuResourceManager` owns two kinds of SSBO:

| | Per-unit | Shared |
|---|---|---|
| Keyed by | `(pipeline_unit_key, index)` | `(set, binding_index)` |
| Allocate | `ensure_buffer` | `ensure_shared_buffer` |
| Upload | `upload`, `upload_raw` | `upload_shared_raw` |
| Download | `download` | `download_shared` |
| Bind | `bind_descriptors_batch` | `bind_descriptors_batch`, or `import_shared` from another context |

A download is a memcpy from the slot's `mapped_ptr`, so these buffers are host-visible (tier 1). There is no staging path at this layer. When the manager has a recording attached, a download first submits the recording and waits for it, so the bytes are the result of everything recorded so far.

### Sharing without a host hop

- **Within one recording.** Contexts that share a `GpuDispatchRecorder` append to one command buffer, with a barrier after each dispatch. An `InferenceExecutionContext` records each run as a `GpuDispatchRecorder::Piece` instead, which any thread may push and wait for. Commands and pieces run in the order they were recorded and go to the device together. Nothing is submitted until a readback or an explicit `submit()`. `import_shared(set, binding, source, source_set, source_binding, element_type)` makes a binding resolve to another context's buffer and follow it if the owner reallocates. `shared_buffer_info` reports element type, size and a generation that rises on each reallocation, for a holder of a device address. Upload to a shared binding with `upload_shared_raw`: `upload` writes the context's own buffer, which the shader does not read.
- **Across recordings and queues.** `hand_over_shared(set, binding, next)` submits this recording and gives the buffer to another recording, on whichever queues the two use. The next recording waits on the GPU, owns the buffer and reads it by device address. The host copies nothing and waits for nothing. Only compute writes and compute reads are synchronised: a buffer last written by a host upload or fill, or read by another stage such as a vertex shader, is not covered. After the handover the writer finds the old contents undefined.
- **Host-only work does not stall rendering.** `GpuDispatchRecorder::set_host_consumed` marks a recording whose results only the host reads, once it has completed. `CommandRelay` then leaves its submissions out of what rendering and host image uploads wait for. Without it, every submission noted as produced is waited on by rendering on every queue, so a long compute submission can hold back each frame.

The analyzers use this. `VadAnalyzer::record` leaves speech probabilities in a device buffer that an `IntervalExtractor` reads with `bind_scores` and `submit_resident`. `SpectralAnalyzer::record` leaves descriptors that a `WordPairOp::ToFloat32` stage converts for a float32 consumer.

### Which queue

`GpuDispatchCore` and `GpuDispatchRecorder` take a `compute_isolated` flag, true by default. Isolated work runs on a distinct compute queue when the device has one, otherwise on the graphics queue. A recording that must be ordered before a draw is recorded with `compute_isolated` false. Contexts that share a recording must agree on the flag.

### GpuExecutionContext readback

- On every synchronous path, `execute` runs `readback_primary` and `readback_aux` before it returns.
- `ShaderExecutionContext::set_skip_readback(binding, true)` opts one auxiliary output out. The primary result is always read back on this path.
- `record_stages` runs its stages with no readback.
- **Non-blocking.** `dispatch_async(input)` returns a `Core::TimelinePoint`, the point the work completes at. Ask `CommandRelay::is_complete(point)`, then call `collect_result()` for a `GpuChannelResult` (`primary` floats, `aux` bytes keyed by binding). There is nothing to release. An empty point means that nothing was submitted, and it counts as complete, so test the point itself first. With a recording attached, `dispatch_async` appends and returns an empty point.
- **Models and extractors.** `IntervalExtractor::submit` starts a scan and returns, `ready()` reports completion, `collect()` takes the result. Silero and HuBERT run without blocking in the same way. The speech and phoneme extractors that take a whole recording block until done and must not run on the audio thread.
- `ShaderExecutionContext::read_output<T>(result, binding)` reads an auxiliary output from the `Datum` that `execute()` returns, not from the `GpuChannelResult`.

### TextureExecutionContext

| `OutputMode` | Behaviour |
|---|---|
| `CONTAINER` | Downloads the storage image at binding 0 into a `TextureContainer`. Full round trip. |
| `SCALAR` | No image download. SSBO readback only, through `collect_result()`. |
| `IMAGE` | Transitions the output image to shader-read layout, no CPU download. Retrieve it with `get_output_image(0)`. Tier 0 for textures. |

Image bindings and image transitions require `compute_isolated=false`. `TextureExecutionContext` sets it for you.

## 3. VKBuffer processors: the real-time-friendly layer

`ComputeProcessor`, `RenderProcessor` and their relatives attach to a `VKBuffer` through a `BufferProcessingChain`. This layer is not under, above or beside Yantra. It is meant to be safe to call every audio buffer or frame, so **readback is never automatic**.

```mermaid
flowchart LR
    subgraph Y["Yantra: correct by default"]
        y1["dispatch"] --> y2["readback_primary, readback_aux<br/>always"] --> y3["return"]
    end
    subgraph P["VKBuffer processors: cheap by default"]
        p1["execute_shader"] --> p2["buffer_barrier<br/>shader read, transfer read"] --> p3["submit_and_wait<br/>no readback"]
        p3 -. "you ask" .-> p4["DataReadProcessor or StagingUtils"]
    end
```

### Constants and bindings (CPU to GPU only)

- **Push constants.** `ShaderProcessor::set_push_constant_data` takes a struct and static-asserts its size at 256 bytes. The guaranteed hardware minimum is 128 bytes, so a shader that must run everywhere stays under that. `set_push_constant_data_raw` takes bytes. `NodeBindingsProcessor::bind_node(name, node, offset, size)` writes a node's output into a push constant offset every cycle.
- **UBO and SSBO.** `ShaderProcessor::bind_buffer(descriptor_name, vk_buffer)` registers a buffer under a name. A name with no binding config gets one auto-created at `set=1` with the next free binding. `DescriptorBindingsProcessor` has `bind_scalar_node`, `bind_vector_node`, `bind_matrix_node`, `bind_structured_node`, `bind_audio_buffer` and `bind_network`. Each allocates its own backing `VKBuffer` and calls `bind_buffer`.

Texture creation and sampler binding belong to `TextureLoom` and are outside this document.

### Getting bytes out

`ComputeProcessor::execute_shader` ends each dispatch with a `buffer_barrier` to shader read and transfer read, then submits. The buffer is ready for a transfer read that the processor never issues. You add it:

| Option | What it is | Use it for |
|---|---|---|
| **`DataReadProcessor`** | Each `read_*` arms one request for the next graphics cycle. `resolve_*` finishes it on the consuming thread, waiting for a device-local copy if one is in flight. | The general case. Reach for it first. Section 6 lists what it reads. |
| **`StagingUtils`** | `download_from_gpu` picks host-visible or device-local. `download_back_buffer_async` records a copy and `resolve_back_buffer_read` finishes it later, so a read can span frames. | Direct calls against a `VKBuffer`, off the graphics thread. |

Rendered pixels are a different case:

- `DisplayService::readback_swapchain_region` and `get_last_frame` read the presented swapchain image. `get_last_frame` is lock-free: a per-window readback thread publishes it.
- `DisplayService::register_frame_observer` calls you back on that thread once per captured frame, for windows with capture enabled. The observer must not block. `unregister_frame_observer` removes it.
- `IOManager::capture_window` records those frames to a file (IO guide).

Vertex data written by compute and consumed again as geometry goes through `GeometryReadbackNode` (`Nodes::GpuSync`). It records a download with `download_back_buffer_async` and re-emits the previous call's result as a `GeometryWriterNode`, so device-local vertices arrive one call behind. Drive `compute_frame()` yourself from a `FRAME_ACCURATE` metro, never from the graphics thread.

```mermaid
flowchart TD
    A["execute_shader: barrier, no readback"] --> B{"What do you need back?"}
    B -- "a buffer, field, vertices, mesh or pixels, once" --> R["DataReadProcessor read_*, resolve_*"]
    B -- "a named descriptor" --> C["ShaderProcessor::download_bound"]
    B -- "any VKBuffer, off the graphics thread" --> D["StagingUtils::download_from_gpu"]
    B -- "a copy every cycle" --> E["DataReadProcessor::read_buffer, re-armed"]
    B -- "one raw back_buffers slot" --> F["StagingUtils::download_back_buffer"]
    B -- "several slots, every cycle" --> G["DataReadProcessor::read_back_buffer per slot"]
    B -- "rendered pixels" --> H["DisplayService readback"]
    B -- "vertices back into the node graph" --> I["GeometryReadbackNode"]
```

### Getting data in

`DataWriteProcessor` serves a plain `VKBuffer`. `set_data` and `set_vertices` are thread-safe, dirty-gated (nothing re-uploads unless you supplied new data) and applied on the graphics thread through a lock-free double buffer. Device-local targets get a persistent staging buffer at attach time. Its `write_*` requests reach other targets (section 6).

## 4. The raw layer underneath: Portal

Portal is `ComputePress`, `RenderFlow`, `ShaderFoundry`, `CommandRelay`, `TextureLoom` and `SamplerForge`: thin wrappers over Vulkan, with no buffer chain, no `VKBuffer` and no `Datum<T>`. Every processor in section 3 and every Yantra context drives it. `ComputeProcessor::execute_shader` calls `ComputePress::bind_all`, `push_constants` and `dispatch`, then `CommandRelay::buffer_barrier` and `submit_and_wait`.

Shader loading, descriptor allocation and command recording can be called from any thread without locks. `CommandRelay` also provides the cross-queue pieces that section 2 relies on: `wait_on` for a GPU wait on any queue's timeline point, `queue_family`, `set_host_consumed`, and a `buffer_barrier` overload that transfers queue ownership.

```mermaid
flowchart TB
    Y["Yantra: GpuExecutionContext, GpuResourceManager"] --> P["Portal: ComputePress, CommandRelay, ShaderFoundry, TextureLoom"]
    CP["ComputeProcessor, RenderProcessor"] --> P
    DR["DataReadProcessor, DataWriteProcessor"] --> SU["StagingUtils"] --> BS["BufferService"]
    P --> VK[("Vulkan")]
    BS --> VK
```

Almost no CPU-GPU IO decision is made at this level. Read it next if you are debugging barriers, descriptor binding or submission in a `ComputeProcessor`, not Yantra.

## 5. Binding data by name, and choosing an upload path

### Name-keyed maps

| Map | Owner | Key | Holds |
|---|---|---|---|
| `m_bound_buffers` | `ShaderProcessor` | descriptor name | A `VKBuffer` bound to a UBO or SSBO slot |
| `m_bindings` | `DescriptorBindingsProcessor` | logical name | A node, `AudioBuffer` or network source, plus its target descriptor name |
| `m_bindings` | `NodeBindingsProcessor` | logical name | A node source plus a push constant byte offset |

`ShaderProcessor::add_binding(descriptor_name, ShaderBinding)` sets the set and binding index for a name before any buffer is bound.

**The asymmetry to remember:** the maps only hold what was routed through them. A processor that writes descriptors directly with `foundry.update_descriptor_buffer`, bypassing `bind_buffer`, is invisible to name lookup. `RelaxationStepProcessor` does this for its ping-pong state.

### Choosing an upload path

| Source of the data | Every cycle? | Use |
|---|---|---|
| A node's output, to a push constant | Yes | `NodeBindingsProcessor::bind_node` |
| A node, `AudioBuffer` or `NodeNetwork`, to a UBO or SSBO | Yes | `DescriptorBindingsProcessor::bind_*` |
| Raw data in hand, to a push constant | Yes | `ShaderProcessor::set_push_constant_data` |
| Raw data in hand, to a named UBO or SSBO | Yes | `ShaderProcessor::bind_buffer` against a `VKBuffer` you populate |
| Data from another thread into a plain `VKBuffer`, only when new | Yes | `DataWriteProcessor::set_data` or `set_vertices` |
| A CPU buffer onto a specific `VKBuffer` | Yes | `DataWriteProcessor::write_buffer` |
| Data assembled once or rarely, for Yantra | No | Yantra `upload`, `upload_raw` or `upload_shared_raw` |

The line that matters is real-time chain versus not. Every row but the last lives in a `BufferProcessingChain` and is built to run every buffer or frame. Using `bind_buffer` to seed a Yantra buffer once is the most common wrong turn. Using Yantra's `upload` for something that must update every frame from a live node is the opposite mistake, since nothing re-calls it for you.

## 6. Reading and writing raw storage

### DataReadProcessor and DataWriteProcessor

Both attach to a `VKBuffer`. Each request is one-shot and applied on the next graphics cycle, in the order made.

| Target | Read | Write |
|---|---|---|
| The attached buffer's primary storage | `read_bytes(byte_count)` | `set_data`, `set_vertices` |
| Another `VKBuffer` | `read_buffer(source, byte_count)` | `write_buffer(target, data, dst_offset)` |
| A named field (`VolumeGridBuffer`, `NetworkGeometryBuffer` state) | `read_field(name)` | `write_field(name, data)` |
| A raw `back_buffers` slot | `read_back_buffer(index, byte_count)` | `write_back_buffer(index, data)` |
| Vertices | `read_vertices()` | `set_vertices` |
| Mesh geometry | `read_mesh()` | `write_mesh(mesh, slot)` |
| Pixels, host copy a `TextureBuffer` retains | `read_host_pixels()` | `write_pixels(image)` |
| Pixels, the GPU image | `read_texture_pixels()` | `write_texture_pixels(image)` |

```cpp
auto reader = std::make_shared<Buffers::DataReadProcessor>();
chain->add_processor(reader, buffer);
reader->read_mesh();
auto mesh = reader->resolve_mesh();
```

**Resolving a read.** Finish with `resolve_bytes()`, `resolve_vertices()`, `resolve_mesh()` or `resolve_pixels()`, on the consuming thread and outside the graphics thread, because a device-local result waits for its transfer. A resolver returns `nullopt` and leaves the result pending if the pending read was a different kind. `has_result()` and `is_pending()` report state. A newer `read_*` replaces an armed one that has not run yet. `set_skip_while_pending(true)` drops the newer call instead.

**Easy to get wrong:**

- `read_texture_pixels()` blocks the graphics cycle for the transfer. `read_host_pixels()` does not, but only returns pixels the `TextureBuffer` kept on the host.
- `read_mesh()` on a `MeshBuffer`, a `MeshWriterNode` driven `GeometryBuffer` or a `MeshNetworkBuffer` copies CPU-authoritative geometry with no transfer. On a `ComputeMeshBuffer`, or a `VolumeGridBuffer` with a surface, it reads the live vertices, sized by the live counter and not the capacity.
- Writes go to the authority of their target: meshes to the owning `MeshData` or node, retained pixels to the `TextureBuffer`, the rest to the GPU storage their owners read from.
- A `back_buffers` slot carries no size, so `byte_count` must not exceed what the owner allocated.
- Attach `DataWriteProcessor` before the producers that consume what it writes. Requests come from one supplier thread.

### By descriptor name: `ShaderProcessor::download_bound`

```cpp
std::vector<float> result;
compute_processor->download_bound("output", result);
compute_processor->download_bound("output", data_ptr, byte_count);
```

It returns `false` for an unbound name rather than throwing, and the vector form also logs an error. It only sees names bound through `bind_buffer`, directly or through a `DescriptorBindingsProcessor::bind_*` call. The pointer form takes an optional staging buffer.

### By raw slot: the `StagingUtils` back_buffers family

For a slot never routed through `bind_buffer`, such as one entry of `RelaxationGridBuffer`'s `back_buffers`. A `VKBufferResources::GenerationSlot` is three handles (`buffer`, `memory`, `mapped_ptr`) with no size, so every call takes the byte count from you.

| Direction | Blocking | Without waiting |
|---|---|---|
| Slot to host | `download_back_buffer(slot, data, size, staging)` | `download_back_buffer_async`, finished by `resolve_back_buffer_read` |
| Host to slot | `upload_back_buffer(slot, data, size, staging)` | `upload_back_buffer_async`, finished by `resolve_transfer` |

Both directions use `slot.mapped_ptr` directly when the slot is host-visible, which is true for every current `back_buffers` user. Otherwise they copy through the staging buffer with a fence. Keep `staging` alive across calls, or a device-local slot reallocates every time. For the async forms the staging buffer is busy until the returned handle is resolved. Issue every async download in a batch before resolving any.

For several slots every cycle, address them one at a time with `DataReadProcessor::read_back_buffer` and `DataWriteProcessor::write_back_buffer`, re-arming each cycle. Which slot is front is the caller's concern.

## 7. Specialized buffer classes

Choosing a tier for a new buffer class comes down to three questions: can it skip CPU visibility entirely, is a host-visible pointer read enough, or does it need a gated device-to-host transfer?

### ComputeMeshBuffer: tier 0

Compute writes vertices straight into the `VKBuffer` that `RenderProcessor` reads. Live rendering never reads vertex data back. The one scalar that crosses back every dirty frame, a vertex count from an atomic counter, is tier 1: `SDFMeshProcessor::on_after_execute` dereferences the counter buffer's `get_mapped_ptr()`.

Reading the geometry is an explicit one shot: `DataReadProcessor::read_mesh()`, or `download_compute_mesh(buffer)` in `StagingUtils`, which downloads exactly `get_live_vertex_count()` vertices as non-indexed triangles. It blocks, so call it off the graphics thread.

### RelaxationGridBuffer: request-gated

The canonical shape for "give me a copy on demand without paying every frame".

- State lives as raw handle pairs in `back_buffers`, ping-ponged by index. It is never wrapped as a `VKBuffer`, so it is invisible to `bind_buffer` and `get_bound_buffer`.
- `request_snapshot()` sets an atomic flag. It is wait-free and callable from any thread.
- `RelaxationStepProcessor` serves it after a dispatch completes, immediately under synchronous submission and from `on_dispatch_complete` under deferred submission. Only on a pending request does it call `download_back_buffer` on the newly front slot.
- Delivery is a `BroadcastSource<std::vector<uint8_t>>` from `snapshot_source()`, signalled once per fulfilled request and consumed with `co_await` or `Kriya::on_signal()`. The bytes are rule-defined, so only the caller can interpret them. `get_state_bytes()` gives the total size.
- `seed_state(data, size)` writes initial state into the current front generation with a host-visible memcpy, with `size` equal to `get_state_bytes()`.

The slots are host-visible and coherent, so the transfer is tier 1: a `mapped_ptr` memcpy with no fence. Cycles where nobody asked cost nothing.

### VolumeGridBuffer: named fields

`read_field(name, data, size)` and `read_fields(...)` read the current read slot. `seed_raw(name, data, size)` writes a field. These are blocking transfers that need command queue access, so they suit setup, export and occasional reads. `IOManager::capture_volume` does a full-field read per captured frame on the graphics thread and the encoding goes to a worker, so its cost there is the transfer alone.

### NetworkGeometryBuffer and claim readback

State fields live in `back_buffers`. `read_state_slot(name)` returns the whole `GenerationSlot`, because a CPU readback through `download_back_buffer` needs `mapped_ptr` for the host-visible fast path.

`ClaimAccumulateProcessor` is the example of conditional readback for GPU simulation state that a CPU simulation also needs. Each cycle it reads one counter word, `mutation_claim_events`. Only if that is nonzero does it download the full `claimed_by` array and hand it to the `PhysicsOperator` bond table. A zero count clears bonds instead. It uploads the accreted mass every cycle, unconditionally, since that is one float per particle with no "nothing to report" case. A null `physics_op` disables the readback while GPU claim and swallow still run.

## 8. Tensors and composite records

Tensors and composite records are Kakshya's two structured data types. Neither is a `VKBuffer`, and each crosses the boundary differently.

### Tensors

`TensorData` owns one 256-byte aligned block described by a `TensorSpec`, for any element type the spec can name (half, int8, int64 and so on, with no `DataVariant` alternative needed). `TensorSet` is a group of named tensors, such as a model's weights. `TensorContainer` wraps a tensor for the container and region machinery.

**Into the GPU** has four routes:

| Route | What happens | Copy |
|---|---|---|
| As operation input | Numeric operations read a `TensorContainer` as channels of doubles (`OperationHelper::extract_tensor_channels`). A shader context whose buffers are all float32, and the operations that run a model, read it as float32 (`extract_structured_float`), which views a dense float32 tensor where it lies. Complex values fold to real ones in both. | Widened to double on the host for numeric operations. For shaders and models, none beside the upload where it is float32 already. |
| As model weights | An `InferenceExecutionContext` checks a `TensorSet` against its `InferenceGraph`, converts each tensor to float32 and uploads it. By hand, `TensorKernels::check_tensors` validates a set against what the model needs, `pack_weights` converts each tensor to float32 and lays them out in one block in the order the model uses them, for `upload_shared_raw` to put on a context. A tensor that cannot become float32 returns the reason, not a partial pack. | Yes, once, at model load. |
| Once, to be read many times | `device_tensor(values)` in `Executors/DeviceData.hpp` puts a tensor on the device in its own element type and gives a held `TensorContainer`. Any model reads it where it is when it is float32, whatever recording it is on. `tensor_series` gives it to a plot, `upload_of` to a shader binding through `import_shared`, and `device_address()` to anything else. | One upload. One with strides is made dense on the host first. |
| A picture as a model's input, and its output as a picture | `ContainerInferenceOperation` and `PictureInferenceOperation` take any container that holds one. Underneath, `PixelExchange::tensor` reads an image on the graphics queue and hands the planes to the compute queue, and `PixelExchange::picture` goes the other way once the run is over. `InferenceConfig::pixels` sets size, fit and scale. | None. |
| By your own upload | `TensorData::access()->gpu_view()` gives a `TensorGpuView`: pointer, byte count and element format of a dense tensor. | Yours to decide. |

`FftContext::transform` takes a one channel `TensorContainer`, runs the batched FFT and returns a float64 tensor of shape `{ windows, values_per_window }` on the host. `TensorConverter` changes the element type on the host and returns a new container.

**Out of the GPU** is a held tensor, not a download:

- `shared_tensor(slot, shape, name)`, or `shared_tensor(owner, set, binding, shape, name)` for any owner with a shared slot (a `GpuResourceManager`, a `GpuDispatchCore`, so any analysis context), makes a `TensorContainer` that holds the device allocation. Nothing is copied. The element type is the one the owner declared, with `VEC2_U32` standing for the eight bytes of a double.
- The host copy happens on the first access that needs values: `view`, `access`, the copy constructor, a region read. It waits for what writes the buffer, reads once, and from then on every host access reads that copy. Until that first read it is a live view, so it shows the buffer as it is when read, not as it was when the container was made.
- A model result (`InferenceExecutionContext::tensor`, `InferenceOperation`) is not such a live view: later runs write elsewhere for as long as it is held. Its `device_work()` says what writes it. `is_ready()` starts that work and never waits, and `wait()` waits for it and leaves the values on the device.
- What shaders use at full speed is slow for the host to read over the bus. Anything larger than a kilobyte is copied on the device to cached memory first, and the host reads that. Only what is asked for is copied: `InferenceExecutionContext::read` and `tensor` take a part of a value as well.
- `is_held()`, `device_address()` and `device_hold()` let a GPU consumer take the address without ever reading. `spec()` is known without reading. An insertion adapter on a held tensor makes it a host tensor and drops the device memory.
- The Vision lane returns its results this way: pose heatmaps, classification scores, patch embeddings and label maps are held tensors, so a result nobody reads costs no transfer.

Exchange with other libraries goes through DLPack (`export_dlpack`, `TensorImport` in `TensorDLPack.hpp`). That is a host interchange and not a GPU path.

### Composite records

`CompositeArray` and `CompositeContainer` hold typed records with nested and list fields, GLM fields and per-field presence, and live on the host.

The same records as a struct declared with `MF_DESCRIBE` go to the device as an array of structs. `Kakshya::gpu_record_layout<T>()` places the members as std430 does, `pack_gpu_records` and `unpack_gpu_records` go to and from the bytes, and `ShaderSpec::Assemble::records<T>` declares the struct in a kernel, which then reads and writes `boids[i].position`. `device_records` puts them on the device once for any context to import, and `read_records` reads them back. Text, lists and nested structs stay on the host. `IO::records_of<T>` makes the structs from a composite.

A composite itself reaches the GPU by projection. `OperationHelper` reads a record field as a double series with its presence mask (`CompositeFieldDoubleData`), and the numeric operations treat the fields as channels and write the answer back into a copy of the records, integer fields keeping their integer values. Everything after the projection is the numeric path of section 2. Model results such as recognised phonemes arrive as host composite records. Reading and writing composite files is in the [IO guide](IO-Guide.md).

## 9. Files and images

Moving data between files and GPU storage is the job of the `IO` module and is covered in the [IO guide](IO-Guide.md). Two facts matter at this boundary:

- `IOManager::save_*` does the GPU download and the encode on a worker thread, so a save does not stall your thread. The free functions in `IO` run the same work synchronously.
- Only `ComputeMeshBuffer` and `VolumeGridBuffer` surfaces need a real device readback for export. `MeshData` for `MeshBuffer` and its relatives is CPU-authoritative, so export copies CPU data.

## 10. Decision table

| I need to... | Use |
|---|---|
| Move a node graph value to the GPU and back | Yantra `ensure_buffer`, `upload`, `download` |
| Share GPU state across contexts without a CPU hop | `ensure_shared_buffer`, `import_shared` on one recording |
| Hand a buffer to a recording on another queue without a host wait | `GpuResourceManager::hand_over_shared` |
| Keep a long host-only compute from stalling rendering | `GpuDispatchRecorder::set_host_consumed` |
| Dispatch a Yantra shader without blocking | `dispatch_async`, ask `CommandRelay::is_complete`, then `collect_result` |
| Feed one operation's result to the next without a host copy | For models, hand over the tensor: the run joins its input. Otherwise a shared `GpuDispatchRecorder`, or `record` on the analyzer with `bind_scores` or `submit_resident` on the consumer |
| Keep a Yantra auxiliary output on the GPU | `ShaderExecutionContext::set_skip_readback(binding, true)` |
| Keep a texture result GPU-resident | `TextureExecutionContext::OutputMode::IMAGE` |
| Send a node's scalar to a shader every cycle | `NodeBindingsProcessor::bind_node` or `DescriptorBindingsProcessor::bind_scalar_node` |
| Supply data from another thread into a plain `VKBuffer` | `DataWriteProcessor::set_data`, `set_vertices` |
| Upload a CPU buffer onto a specific `VKBuffer` every cycle | `DataWriteProcessor::write_buffer` |
| Upload once or rarely into Yantra | Yantra `upload`, `upload_raw`, `upload_shared_raw` |
| Bind an SSBO or UBO under a name I can look up | `ShaderProcessor::bind_buffer`, then `get_bound_buffer` |
| Download a named descriptor's contents | `ShaderProcessor::download_bound` |
| Keep compute output on the GPU for render | The same `VKBuffer` in both processors' chain slots |
| Read one scalar from a host-visible buffer | Dereference `mapped_ptr` |
| Read a buffer, field, vertices, mesh or pixels once | `DataReadProcessor::read_*`, then `resolve_*` |
| Write into a buffer, field, `back_buffers` slot, mesh or pixels | `DataWriteProcessor::write_*` |
| Copy a source buffer to a CPU target every cycle | `DataReadProcessor::read_buffer`, re-armed each cycle |
| Occasional full-state snapshots without a per-frame cost | A request flag and `BroadcastSource`, as in `RelaxationGridBuffer::request_snapshot` |
| Move a raw `back_buffers` slot once | `StagingUtils::download_back_buffer`, `upload_back_buffer`, or the `_async` forms |
| Move several `back_buffers` slots every cycle | `read_back_buffer`, `write_back_buffer`, one per slot |
| Read presented pixels from a window | `DisplayService::readback_swapchain_region`, `get_last_frame` |
| React to every captured window frame | `DisplayService::register_frame_observer` |
| Pull GPU-written vertices back into the node graph | `GeometryReadbackNode`, driven manually |
| Run a compute shader over an audio block under `AUDIO_PARALLEL` | `AudioComputeProcessor` on a child `AudioBuffer` |
| Run a word-pair shader over audio without waiting | `AudioContextProcessor`, which lags its input by `depth` blocks |
| Read the live geometry of a `ComputeMeshBuffer` | `DataReadProcessor::read_mesh` or `download_compute_mesh` |
| Feed a tensor to a Yantra operation | A `Datum` holding a `TensorContainer`, read as double channels, or as float32 by a model or an all float32 shader |
| Load a model's weights onto the device | `InferenceExecutionContext`, or by hand `check_tensors`, `pack_weights`, `upload_shared_raw` |
| Feed a model from device memory | `InferenceExecutionContext::set` with a device address on the same recording |
| Read a model's output, or any value it keeps | `read` for a copy, `tensor` for a held `TensorContainer`, `slot` for the buffer |
| Keep a GPU result as a tensor without reading it | `shared_tensor(slot or owner, shape, name)`, a held `TensorContainer` |
| Save a tensor, held or not | `IOManager::save_tensors` with its container |
| Read a held tensor | `view`, `access` or a copy, which reads once; `device_address()` to skip the read |
| Put a tensor on the device once for models, shaders and plots | `device_tensor` |
| Give a model a texture, video or camera, or draw what it makes | `PictureInferenceOperation`, or `PixelExchange` |
| Read a decoded image as a tensor, or upload a tensor as texels, on the host | `as_tensor_access(image)`, `as_texture_access(tensor)` |
| Give a shader a list of structs | `ShaderSpec::Assemble::records<T>` with `device_records`, or `set_binding_data` and `pack_gpu_records` for structs the shader changes |
| Run a numeric Yantra operation on composite records | Fields are projected to doubles and take the numeric path |
| Save or record to disk | The [IO guide](IO-Guide.md) |

## 11. Design boundaries and genuine gaps

A boundary is a place two concerns were deliberately kept apart. A gap is something unfinished, worth closing when a real caller needs it.

### Design boundaries, not gaps

- **Descriptor names and raw handles are separate worlds, on purpose.** `ShaderProcessor`'s name maps and the `back_buffers` primitives serve different concerns. One lets a shader author look something up by the name they gave it. The other moves bytes for state that was never named. `DataReadProcessor` and `DataWriteProcessor` therefore address back buffers by index, not by descriptor name.
- **`ComputeProcessor` and `RenderProcessor` do not read back their own output.** A tier 2 transfer costs a fence round trip, and paying it every cycle whether or not anyone asked is the wrong default for a layer called every buffer or frame. `RelaxationGridBuffer` is the model: a request flag, so the cost is paid only when a snapshot is wanted. Yantra's synchronous path chooses the opposite, readback by default, because a node graph values correctness by default.
- **Per-cycle transfers are explicit requests.** `DataReadProcessor` and `DataWriteProcessor` take one request per call, so the cost of each transfer is visible where it is made.
- **`MeshData` has no GPU download step** for `MeshBuffer` and its relatives. Every mutation writes the CPU copy first and the GPU is upload-only.

### Genuine gaps

- **No audio-specific transfer between an `AudioBuffer` and a `VKBuffer`.** `AudioWriteProcessor` writes supplied samples into an `AudioBuffer`, not a `VKBuffer`. The audio GPU paths are `AudioComputeProcessor` and `AudioContextProcessor`, each of which owns its own block buffers. A reusable audio to `VKBuffer` copy would be new work. `DataWriteProcessor::set_data` accepts a `DataVariant` and covers the push direction for a plain buffer.
- **`back_buffers` transfers cannot validate size.** `GenerationSlot` has no size field, so `upload_back_buffer`, `download_back_buffer` and the per-cycle requests trust the byte count they are given, and a misconfigured source can silently short-write. Callers get the right size out of band (`RelaxationGridBuffer::get_state_bytes()`). Fixing it means adding a size to `GenerationSlot`, a struct change to weigh against how many call sites assume its shape.
- **Tensors for other than float32 shaders reach the GPU through doubles.** Where a shader reads any buffer that is not float32, the operation path widens the tensor to double channels on the host. `device_tensor` keeps the element type, and a shader reads it through an import.
- **A composite without a struct has no device form.** Records whose fields are known only at run time go through a double projection and back. Described structs go as they are.
- **A held tensor has one read.** After the first host access the container is a host copy and no longer follows the device buffer. Reading a later state means making a new `shared_tensor`.
- **Some one-shot reads have no asynchronous form.** `download_compute_mesh`, `VolumeGridBuffer::read_field` and `read_texture_pixels` block the calling thread. The `back_buffers` transfers have `_async` pairs and `DataReadProcessor` arms its other reads without blocking, but there is no non-blocking texture, mesh or volume read.
- **`hand_over_shared` covers compute writes and compute reads only.** A buffer last written by a host upload or fill, or read by a vertex stage, needs its own synchronisation.
