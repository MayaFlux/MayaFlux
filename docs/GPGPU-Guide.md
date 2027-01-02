# Yantra Compute Guide

Yantra is MayaFlux's compute and grammar substrate. It is the layer you reach for when computation needs to be composed, orchestrated, and reasoned about as a data transformation graph rather than executed as a one-shot callback. The scope is deliberately wide and it is still growing: audio analysis and exact double-precision DSP on the GPU, spectral editing, convolution, learned speech, pitch and phoneme models, image analysis with dozens of operations, body pose and point tracking, vision transformers, depth estimation, granular synthesis, and arbitrary GPGPU work all use the same types and the same execution machinery. A result can stay on the device as a tensor, feed the next stage with no host copy, be plotted straight from device memory, or become sound, geometry or an image. See [What Yantra covers](#what-yantra-covers) for the shape of it before the parts.

The central premise is that audio samples, vertex positions, image pixels, spectral bins, and region descriptors are all just numbers with metadata. Yantra does not special-case any of them. All data flows through the same `Datum<T>` envelope, crosses every operation boundary in that envelope, and is processed by the same executor, operation, and matrix types regardless of what the numbers represent. Domain (audio, visual, spatial) is a routing annotation carried by `DataModality` on the `Datum`, not an architectural boundary in the system.

The layers stack as follows. At the bottom, Kakshya provides the raw data types: `DataVariant` for concrete storage, `DataDimension` for structural metadata, `DataModality` for semantic labelling, and a family of `SignalSourceContainer` subclasses for resident or streaming data. Above that, Yantra's executor layer bridges typed `Datum` values to Vulkan SSBO and image dispatch, handling buffer staging, dispatch sizing, and readback. The operation layer sits on top of executors: operations own computational identity, typed configuration, and one implementation per target they run on. Finally, the orchestration layer - `ComputeMatrix`, `ComputationPipeline`, and `ComputationGrammar` - composes operations into pipelines that can be linear, branching, async, or grammar-driven.

```mermaid
flowchart TB
    subgraph ORCH["Orchestration"]
        direction LR
        CP["ComputationPipeline<br/>linear"]
        CM["ComputeMatrix<br/>branch, parallel, async"]
        GM["GrammarAwareComputeMatrix<br/>a ComputeMatrix plus a ComputationGrammar"]
    end
    subgraph OPS["Operation: computational identity"]
        direction LR
        U["CPU operation<br/>operation_function"]
        G["GPU operation<br/>target = targets::vulkan"]
    end
    subgraph EXEC["Executor: staging, dispatch, readback"]
        direction LR
        SEC["ShaderExecutionContext"]
        TEC["TextureExecutionContext"]
        WPC["WordPairExecutionContext"]
        IEC["InferenceExecutionContext"]
        CUS["custom GpuExecutionContext"]
    end
    subgraph DATA["Data: Kakshya"]
        direction LR
        DV["DataVariant"]
        DM["DataModality, DataDimension"]
        SSC["SignalSourceContainer"]
    end
    ORCH --> OPS --> EXEC --> DATA
    EXEC --> RM["GpuResourceManager"] --> VK["ComputePress, ShaderFoundry, CommandRelay, Vulkan"]
```


An operation is not a thin wrapper around a shader. It is the unit of algorithmic intent: a class with typed configuration, a category, and an implementation for each place it can run. Where it runs is declared on the class, not attached to it. A CPU operation needs no declaration. A GPU operation declares `static constexpr Target target = targets::vulkan;` and dispatches through its own executor. Grammar rules describe when and how to instantiate and invoke operations based on what data arrives, decoupling operation selection from call-site logic.

---

## What Yantra covers

The guide below is organised by layer. This section is organised by what you can do, so that the breadth is visible before the machinery. Every row is built from the same layers, and most rows compose with each other because they pass the same `Datum`.

| You want to | What exists | Where in this guide |
|---|---|---|
| Measure sound | Energy, statistics, waveform and spectral descriptors per window, on CPU and on the GPU. Pitch every 16 ms (`PitchAnalyzer`, SwiftF0). Voice activity (`VadAnalyzer`, Silero). Phonemes per 20 ms frame (`PhonemeAnalyzer`, HuBERT) | [The operation map](#the-operation-map), [Speech and model operations](#speech-and-model-operations) |
| Find parts of sound | `FeatureExtractor` (onsets, silence, peaks, outliers, overlapping windows, pieces), `IntervalExtractor` (hysteresis on any score sequence), `SpeechSegmenter`, `PhonemeExtractor` with a voicing gate | [The operation map](#the-operation-map) |
| Change sound | Spectral edits (shift, pitch shift, time stretch, filter, gate, invert, harmonic enhance, band gain), convolution, correlation and deconvolution, time-domain edits, pointwise maps | [The operation map](#the-operation-map) |
| Compute exactly | Double-precision arithmetic, FFT, reductions, lagged sums, overlap add and complex multiply accumulate on a device with no fp64 | [Doubles without fp64 on the device](#doubles-without-fp64-on-the-device) |
| Run a trained model | Your own model from its PyTorch export, over native float32 kernels for convolution, attention, LSTM and GRU, normalisation, spectra and more, packed from a safetensors or PyTorch file. Models: Silero, HuBERT, SwiftF0, DINOv2, ViTPose++, Track-On2 | [Models on tensor kernels](#models-on-tensor-kernels), [Inference Guide](Inference-Guide.md) |
| See | A vision lane of more than twenty image operations (edges, morphology, contours, labelling, optical flow, keypoint tracking), learned classification, embedding and segmentation, whole body pose, point tracking, depth, and departure from a learned baseline | [The Vision lane](#the-vision-lane) |
| Rearrange and grain | `Granular::Grains` cuts, selects, orders, scatters and contours sound as one grammar | [Workflows](#workflows) |
| Hold, edit and hear audio | `VoicedWorkflow`: streams as material with a player, an editor with spectrogram and pitch, a stack of edits, operations picked from a list, and rendering | [Workflows](#workflows) |
| Keep results on the device | Held tensors over shared buffers, `import_shared` within a recording, `hand_over_shared` across queues, and plots drawn from device memory | [Sharing a recording and its buffers](#sharing-a-recording-and-its-buffers) |
| Compose all of it | `ComputeMatrix` chains, `ComputationPipeline`, and a `ComputationGrammar` that picks an implementation by target and fitness | [Orchestration Layer](#orchestration-layer) |
| Write your own | A `.comp` file, a `ShaderSpec`, an `MF_KERNEL` body, a `WindowedKernelAnalyzer` kernel, or a `FunctionalOperation` | [Declarative Shaders](#declarative-shaders-shaderspec), [The operation map](#the-operation-map) |

Some of what this allows is not obvious from the parts. A phoneme extractor returns regions, a region group goes straight into `Granular::Grains`, so speech can be cut into its vowels and scattered as a granular cloud with no glue code. A Vision result is a mesh assembly and held tensors, so a body pose can drive geometry and a result that stays on the device can be plotted from device memory without a download. A spectral edit written for the CPU has a Vulkan candidate of the same name, and a grammar chooses by what the device can do right now.

## The Compute Chain

Before the individual components, it helps to see how they connect end to end.

Data enters Yantra as a `Datum<T>`, where `T` is any type satisfying the `ComputeData` concept: flat vectors, `DataVariant` collections, region descriptors, or container handles. The `Datum` carries not just the data but its dimensional structure (`DataDimension`), its semantic role (`DataModality`), its typed facets, and, for data that lives in a resident or streaming source rather than a flat buffer, a container. This envelope is the only thing that crosses operation boundaries. Nothing is extracted, flattened, or converted until an executor needs to stage it for GPU dispatch.

A `ComputeOperation` consumes a `Datum<InputType>` and produces a `Datum<OutputType>`. Its settings are typed config structs (`OperationConfig`, read with `config<T>()`), and each call may carry typed facets in its `ExecutionContext`. Its implementation is `operation_function` on the CPU, or `apply_operation_internal` in a GPU class that dispatches through its own executor. The caller does not choose the implementation by name. The grammar chooses it by target and fitness; see [Targets, permits and fitness](#targets-permits-and-fitness).

A grammar stage is selected by an enum signature such as `MathematicalOperation::GAIN | TemporalOperation::TIME_REVERSE`, and the signature is resolved against an `OperationRegistry`.

Operations are composed by the orchestration layer. Three shapes are available:

`ComputationPipeline` is a sequential chain. Operations are added by name and run in declaration order. A grammar can be attached; its rules are evaluated before the chain executes, allowing dynamic pre-processing. An operation may give another type of data than it takes, as long as the next one takes it. This is the right choice when the sequence is fixed and linear.

`ComputeMatrix` is the general engine. It supports arbitrary composition: named operations, typed execute calls, two-op sequential chains, parallel execution across multiple operations on the same input, batch execution across multiple inputs on one operation, and fluent `.with().then().then().to_io()` chains. Crucially, `with_async()` runs an entire chain on a background thread and delivers the result via a completion callback. The matrix owns the future; destruction and `drain_async()` both guarantee completion. The fluent chain is typed end to end: the compiler enforces that each `.then<Op>()` call's input type matches the previous step's output type.

`GrammarAwareComputeMatrix` extends `ComputeMatrix` with a `ComputationGrammar`. When the matrix runs `execute_with_grammar()`, the grammar picks the highest-priority rule that matches the input, runs it, and returns its result as the matrix's output. This enables pipelines whose operation selection is data-driven rather than hard-coded.

The async chain pattern in `ComputeMatrix` is not just fire-and-forget. It is the primary mechanism for building offline processing pipelines that do not block the audio or graphics thread. The chain lambda captures operation handles, the context, and any reconstruction state. The completion callback delivers a fully typed `Datum` result. Because the matrix holds the future and the chain is entirely described in the lambda, the caller's only obligation is to keep the matrix alive until the result arrives.

---

## Targets, permits and fitness

Where an operation runs is described by a `Target`, which is a set of (device, runtime) pairs. This is what lets a CPU implementation and a GPU implementation of one algorithm coexist as separate classes, with the grammar choosing between them.

**Devices and runtimes** (`OperationSpec/ExecutionTarget.hpp`):

| Device | Runtime | Named target |
|---|---|---|
| `CPU` | `NATIVE` (compiled C++ in this library) | `targets::cpu` |
| `GPU` | `VULKAN` (Vulkan compute shaders) | `targets::vulkan` |

`Device` and `Runtime` are flag sets. `Target` built from a device set and a runtime set names every combination of the two, and `|` joins targets as a union of pairs. `CPU | GPU` with `NATIVE` is therefore CPU+Native and GPU+Native, while `targets::cpu | targets::vulkan` names exactly CPU+Native and GPU+Vulkan. Two targets meet when they share a pair.

A class declares its target as `static constexpr Target target = targets::vulkan;`. A class that declares none is a CPU operation (`target_of_v`).

**Fitness** is an optional `static float fitness(const input_type&)`. The grammar compares fitness across candidates for the same selection. Larger wins. Zero or less declines the input. A missing fitness counts as neutral, and ties keep the existing priority order, so a rule without a fitness resolves as it always did. `BitonicSorter` grows its fitness with channel length and is zero while no device is up. `SpectralAnalyzer` is one while the shader foundry is initialised and zero otherwise.

**Permits** limit a call to some targets. A `Permit` is stored by type in `ExecutionContext::facets`. A rule whose target does not meet the permitted one is skipped. With no candidate left, the call throws. There is no CPU fallback, so a GPU-only call cannot silently run on the CPU.

**Pins** are applied when a grammar is built. `Builder::on(target)` filters a stage's candidates to those that meet the target, and throws if none qualify.

**Stateful choices.** A grammar remembers which rule ran at each stage. A class declaring `static constexpr bool stateful = true` keeps its choice while it still accepts its input, even when another candidate scores higher, until `reset_choices()` is called. `VisionAnalyzer` is declared stateful, because its tracks and flow atlases persist between calls. `set_switch_margin()` (or `Builder::switch_margin`) lets a stateless incumbent yield only to a candidate that beats its score by the margin. The default of zero keeps the best score winning on every call.

---

## Data Layer (Kakshya)

### DataVariant

Concrete storage inside every `Datum`. Carries numeric, complex, vector, and matrix types without conversion at the boundary.

```cpp
using Kakshya::DataVariant = std::variant<
    std::vector<double>,
    std::vector<float>,
    std::vector<uint8_t>,
    std::vector<uint16_t>,
    std::vector<uint32_t>,
    std::vector<std::complex<float>>,
    std::vector<std::complex<double>>,
    std::vector<glm::vec2>,
    std::vector<glm::vec3>,
    std::vector<glm::vec4>,
    std::vector<glm::mat4>
>;
```

### DataModality

Semantic label that travels with a `Datum`. Influences how `OperationHelper` extracts channels and how grammar rules match. Set explicitly or inferred from dimension structure.

Notable values: `AUDIO_1D`, `AUDIO_MULTICHANNEL`, `IMAGE_2D`, `IMAGE_COLOR`, `IMAGE_COLOR_ARRAY`, `VIDEO_COLOR`, `VIDEO_GRAYSCALE`, `TEXTURE_2D`, `SPECTRAL_2D`, `VOLUMETRIC_3D`, `TENSOR_ND`, `VERTEX_POSITIONS_3D`, `VERTEX_NORMALS_3D`, `VERTEX_COLORS_RGB`, `VERTEX_COLORS_RGBA`, `TEXTURE_COORDS_2D`, `TRANSFORMATION_MATRIX`, `SCALAR_F32`.

### DataDimension

Single-axis descriptor with a `Role` (`TIME`, `CHANNEL`, `SPATIAL_X/Y/Z`, `FREQUENCY`, `POSITION`, `NORMAL`, `TANGENT`, `UV`, `COLOR`, `INDEX`, `MIP_LEVEL`, `INSTANCE`, `CUSTOM`) and a `size`. Used by `OperationHelper` to determine dispatch element count and by grammar matchers to inspect structure.

Factory methods:
```cpp
DataDimension::time(n_samples);
DataDimension::channel(n_channels);
DataDimension::spatial(extent, 'x');
DataDimension::vertex_positions(n_verts);
```

### Datum\<T\>

The envelope. Every operation, executor, and grammar boundary crosses via `Datum`.

```cpp
template <ComputeData T>
struct Datum {
    T data;
    std::vector<DataDimension> dimensions;
    DataModality modality;
    std::unordered_map<std::string, std::any> metadata;
    Facets facets;                       // typed results, read by type
};
```

`facets` is the typed store: results such as an analysis or an interval list, and the container a `Datum` refers to, are read back by type. A container is set with `set_container` and read with `get_container<C>()`, with one slot per container family (signal, composite, tensor). `metadata` is a string-keyed bag for untyped values. Prefer facets.

```mermaid
classDiagram
    class Datum {
        +T data
        +vector~DataDimension~ dimensions
        +DataModality modality
        +map metadata
        +Facets facets
    }
    class DataDimension {
        +Role role
        +size
    }
    class DataModality {
        <<enumeration>>
        AUDIO_1D
        IMAGE_COLOR
        TEXTURE_2D
        VERTEX_POSITIONS_3D
    }
    class SignalSourceContainer {
        <<abstract>>
    }
    Datum *-- DataDimension
    Datum --> DataModality
    Datum o-- SignalSourceContainer : in a facet
```

Common aliases (`Yantra/Data/DataIO.hpp`):

| Alias | Underlying type |
|---|---|
| `DataIO` | `Datum<std::vector<Kakshya::DataVariant>>` |
| `ContainerIO` | `Datum<std::shared_ptr<Kakshya::SignalSourceContainer>>` |
| `CompositeIO` | `Datum<Kakshya::CompositeArray>` |
| `CompositeContainerIO` | `Datum<std::shared_ptr<Kakshya::CompositeContainer>>` |
| `TensorContainerIO` | `Datum<std::shared_ptr<Kakshya::TensorContainer>>` |
| `MeshAssemblyContainerIO` | `Datum<std::shared_ptr<Kakshya::MeshAssemblyContainer>>` |
| `RegionIO` | `Datum<Kakshya::Region>` |
| `RegionGroupIO` | `Datum<Kakshya::RegionGroup>` |
| `SegmentIO` | `Datum<std::vector<Kakshya::RegionSegment>>` |

Construction:
```cpp
std::vector<float> buf = ...;
Datum<std::vector<float>> d(buf);
d.set_metadata("sample_rate", 48000);
```

### Container types

Containers are pure storage with processing state and optional reader support. They sit in `Datum::container` and are resolved by executors and operations that need access to structured data beyond flat channels.

`SignalSourceContainer` - abstract base. Covers streaming, file-backed, and in-memory sources. Subclasses: `SoundFileContainer`, `SoundStreamContainer`, `AudioOutputContainer`, `DynamicSoundStream`, `VideoFileContainer`, `VideoStreamContainer`, `CameraContainer`, `PlotContainer`, `WindowContainer`, `TextureContainer`.

`CompositeContainer` - typed records with nested and list fields, GLM fields and per-field presence. It lives on the host. A numeric operation reads a record field as a double series with its presence mask and writes the answer back into a copy of the records, integer fields keeping their integer values. Phoneme and analysis results arrive as composite records.

`MeshAssemblyContainer` - placed geometry: meshes, materials, skins and animation as one passive container. A `Datum` can carry one, numeric operations read an assembly's vertex positions as channels and write back into a copy, and Vision hands its results over as one.

`TensorContainer` - one N-dimensional tensor, for model weights, activations and other numeric arrays that are not signals. It can also hold a device buffer and read it into host memory only when the host first asks (`TensorContainer::holding`, and `shared_tensor` over a shared buffer, see [Sharing a recording and its buffers](#sharing-a-recording-and-its-buffers)), so a result nobody reads costs no transfer. Tensors are read from safetensors, NumPy and PyTorch files with `IOManager::load_tensors`, and `TensorConverter` changes their element type (half, bfloat16, float, double, integers with optional quantization). A numeric operation reads a tensor as double channels: the axis with the `CHANNEL` role splits it, each channel holds the other axes in C order, and a tensor with no `CHANNEL` axis is one channel. Any element type converts and strides are honoured, and the values are copied. A tensor result is a float64 tensor that takes the shape and axes of the source when the channel count and length allow, and `[channels, length]` otherwise.

`TextureContainer` - layer-aware image data. Key methods: `get_layer_count()`, `to_image(layer)`, `from_image(layer, img)`, `set_pixels(...)`, `pixel_bytes()`. Used as the input/output carrier for `TextureExecutionContext` and for array shaders.

`DynamicSoundStream` - writable sample stream. Produced by `Granular::Grains::to_stream()` and consumed by `create_sampler_from_stream`.

---

### GpuBufferBinding

Vulkan-agnostic description of a single storage buffer or image binding. Carries no `vk::` types; translation happens at the point of use in `ComputePress`/`ShaderFoundry`.

```cpp
struct GpuBufferBinding {
    uint32_t set { 0 };
    uint32_t binding { 0 };
    bool skip_auto_readback { false };

    enum class Direction : uint8_t { INPUT, OUTPUT, INPUT_OUTPUT } direction { Direction::INPUT };
    enum class ElementType : uint8_t {
        FLOAT32, UINT32, INT32, PASSTHROUGH, IMAGE_STORAGE, IMAGE_SAMPLED, VEC2_U32, FLOAT64
    } element_type { ElementType::FLOAT32 };

    BufferUsageHint usage_hint { BufferUsageHint::COMPUTE_STORAGE };
};
```

`set` is a real per-binding index, not always 0. Multi-set layouts are used directly, for example vision pipelines binding image data at `set=0` and structured scalar output at `set=1`.

`skip_auto_readback` skips the automatic CPU readback after dispatch for this binding. Use for bindings that stay GPU-resident and are never needed on CPU.

`usage_hint` (`BufferUsageHint`) selects how the buffer is allocated: staging, device-local, compute storage, vertex, index, uniform, indirect, host-visible, or storage with a device address. The default suits compute shaders.

`INPUT_OUTPUT` bindings receive a cross-pass memory barrier automatically when used across multiple recorded dispatches in one command buffer (`ComputePress::record_sequence`), since the same resource is read and written by consecutive stages.

## Executor Layer

Bridges `Datum<T>` to Vulkan SSBO and image dispatch. Executors own buffer staging, dispatch sizing, and readback. Operations delegate to executors; executors do not own computational identity.

```mermaid
classDiagram
    class GpuDispatchCore {
        +execute()
        +dispatch_async() TimelinePoint
        +record_stages(stages)
        calculate_dispatch_size()
    }
    class GpuExecutionContext {
        <<abstract>>
        extract_inputs() channels
        collect_gpu_outputs() Datum
    }
    class ShaderExecutionContext {
        +input() output() in_out() push()
        +set_multipass(count, updater)
    }
    class TextureExecutionContext {
        +stage_container() stage_image()
        +OutputMode
    }
    class WordPairExecutionContext {
        +stage doubles as uvec2 words
        +order_keyed()
    }
    GpuDispatchCore <|-- GpuExecutionContext
    GpuExecutionContext <|-- ShaderExecutionContext
    GpuExecutionContext <|-- TextureExecutionContext
    ShaderExecutionContext <|-- WordPairExecutionContext
    GpuDispatchCore *-- GpuResourceManager
    GpuDispatchCore ..> GpuBufferBinding : declares
```


### What is built on GpuDispatchCore

`GpuDispatchCore` has few subclasses and a great many users. The way to read the executor directory is by the three roles things play around it.

**Contexts** are the classes that derive from it:

```mermaid
flowchart TD
    CORE["GpuDispatchCore"] --> GEC["GpuExecutionContext"]
    GEC --> SEC["ShaderExecutionContext"]
    GEC --> TEC["TextureExecutionContext"]
    GEC --> IEC["InferenceExecutionContext"]
    SEC --> WPC["WordPairExecutionContext"]
    WPC --> FFT["FftContext"]
    WPC --> SRC["SegmentedReductionContext"]
```

**Stage builders** are free functions that return a `DependencyStage` for `record_stages`. A stage is a config, a `stage_fn` that sets push constants and data on whichever context runs it, and a workgroup count that is fixed or written by an earlier stage. Because the stages run on any context, one context hosts a whole algorithm, and a recording turns a list of them into one submission. These are the builders in the tree:

| Builder | Stage it records |
|---|---|
| `WordPairMap` | One exactly rounded double operation per element (`Add`, `Mul`, `Div`, `Sqrt`, `ToFloat32`) |
| `StockhamFft` | An FFT of any power of two length, in doubles |
| `LaggedPair` | Pairwise sums over a window for a range of lags, the autocorrelation pass |
| `OverlapAdd` | Weighted overlap add of frames |
| `ComplexMultiplyAccumulate` | Sums of complex products, exactly rounded |
| `SegmentedArgMax` | The first maximum of each segment and its index |
| `IntervalScanStage` | The hysteresis scan of the interval extractor, on device memory |
| `TensorKernels::Stages` | One stage for each kind of model layer: convolution, linear, LSTM, attention, normalisation, pooling, resize and more |

Most builders come in two forms. One stages host data. The other, the resident form, carries device addresses in its push constants (`addressed_push`), so its input is whatever an earlier stage left in a shared buffer. That second form is how a chain of stages passes data with no host copy.

**Compositions** own contexts and call builders on them. `WindowPasses`, `SpectralChain` and `ConvolutionChain` each give what their `Kinesis::Discrete` counterpart gives, in doubles on word pairs. They create their contexts on the first call that needs one, so they can be constructed before a device exists, and they block. `InferenceExecutionContext` runs any `InferenceGraph`: it uploads the weights, plans the memory and records the stages of every layer. `VisionGpuContexts` is a fixed set of `TextureExecutionContext`s, one for every GPU image operation shape, run by the stateful `VisionGpuExecutor`.

Subclass a context only to change how data is extracted or reconstructed. To add an algorithm, write a stage builder. To add a trained model, read its PyTorch export with `read_exported_model` ([Inference Guide](Inference-Guide.md)). Everything else is configuration.

### GpuComputeConfig

```cpp
GpuComputeConfig cfg;
cfg.shader_path        = "my_pass.comp";
cfg.workgroup_size     = { 256, 1, 1 };
cfg.push_constant_size = sizeof(MyPC);
```

`cfg.entry_point` is the function to start at, `main` unless you say otherwise. A SPIR-V file may hold several, as HLSL and Slang compilers write it, each with its own workgroup size, bindings and push constants. One context runs any of them: name another with `swap_shader`, or in the config of a stage. A GLSL source starts at the function you name when it has no `main`. All functions of one GLSL source share its workgroup size and its one push constant block.

### GpuExecutionContext\<InputType, OutputType\>

Abstract type-parameterised shell over `GpuDispatchCore`. Handles the two type boundaries:
- `extract_inputs()` - converts `Datum<InputType>` to flat double channels for dispatch.
- `collect_gpu_outputs()` - reconstructs `Datum<OutputType>` from `GpuChannelResult`.

Subclass this only for custom channel layout or non-numeric input (e.g. image-only shaders). All standard buffer and image shaders use the concrete subclasses.

To size a dispatch other than one thread per element, such as a 2D or 3D grid, override `calculate_dispatch_size()`.

### Queues

`GpuDispatchCore` takes a `compute_isolated` flag, which defaults to `true`. Isolated work runs on a distinct compute queue when the device has one, and otherwise on the graphics queue. Shared work always uses the graphics queue. `GpuResourceManager` enforces the rule that matters in practice: **image bindings and image transitions require `compute_isolated=false`**. It throws otherwise, because image transitions do not yet run on the compute queue. `TextureExecutionContext` sets this for you. Pure buffer contexts keep the default.

### Multi-stage dispatch

Beyond the single-shot `execute()` / `dispatch_async()` pair, `GpuDispatchCore` runs several shader passes together.

`record_stages(stages)` runs an ordered sequence of `DependencyStage` values on one core instance. Each stage supplies its own `GpuComputeConfig` and a `stage_fn` that stages data and push constants, and every stage is followed by a barrier, so a stage sees the writes of every earlier one. A stage with `concurrent` set runs at the same time as the one before it, with no barrier between them, and the next one that does not waits for all of them. Set it where stages write apart and read nothing another of them writes, such as the same pass over several parts of a buffer. Many small stages spend most of their time on barriers, so it pays most there. With a recording attached (see [Sharing a recording and its buffers](#sharing-a-recording-and-its-buffers)), nothing is submitted until the recording is; without one, each stage is submitted and awaited on its own. Use it when several shader passes with different configs need to run back to back without allocating a separate executor per pass.

`set_multipass(count, updater)` repeats one shader for `count` passes with the push constants updated between them.

### Sharing a recording and its buffers

Contexts that cooperate on one result can share a `GpuDispatchRecorder`, one command buffer that every context appends to. It is submitted at a readback or an explicit `submit()`, and nothing waits between stages: a barrier after each recorded dispatch keeps the order. Contexts that share a recording must agree on `compute_isolated`.

A buffer written by one context can be read by another with no copy and no CPU hop. The owner declares it with `ensure_shared_buffer`, and the reader makes its own binding resolve to it with `import_shared(set, binding, source, source_set, source_binding, element_type)`. The import is a live alias: if the owner reallocates, the reader follows it. `shared_buffer_info` reports the element type, size and a generation that increases on each reallocation, for a consumer that holds a device address and needs to know it went stale. Sharing is read-only by convention, and the reader cannot grow the buffer.

```mermaid
flowchart LR
    subgraph REC["one GpuDispatchRecorder, one command buffer"]
        direction LR
        A["context A<br/>owns the buffer<br/>ensure_shared_buffer"] -- "barrier" --> B["context B<br/>import_shared<br/>reads the same buffer"] -- "barrier" --> C["context C"]
    end
    REC --> S["submit(), or a readback"]
    S --> H["the host sees only what a context reads back"]
```

A shared binding is uploaded with `upload_shared_raw`. Staging host data into a binding that resolves to a shared buffer writes the context's own buffer, which the shader does not read.

Several operations use this. `WaveformAnalyzer` uploads each chunk once for all of its passes, and `VadAnalyzer::record` leaves its probabilities on the device for `IntervalExtractor::submit_resident`. See [GPU operations in the library](#gpu-operations-in-the-library).

**Across recordings.** `import_shared` joins contexts of one recording. `hand_over_shared(set, binding, next)` crosses from one recording to another, on whichever queues the two use: it submits this recording and the next one waits for it on the GPU, owns the buffer and reads it by device address. The host copies nothing and waits for nothing. Only compute writes and compute reads are synchronised. A buffer last written by a host upload or a fill, or read by another stage such as a vertex shader, is not covered, and the writer finds the old contents undefined after the handover.

**Keeping rendering moving.** Rendering and host image uploads wait for every submission noted as produced, on every queue, so a long compute submission can hold back each frame even on its own queue. `GpuDispatchRecorder::set_host_consumed` marks a recording whose results only the host reads, and `CommandRelay` then leaves its submissions out of that wait.

**Written once by the host.** `device_tensor(values)` and `device_records<T>(structs)`, in `Executors/DeviceData.hpp`, put values on the device in a buffer that belongs to no context. Nothing writes it again, so any context may import it without sharing a recording, and importing another one at the same binding takes its place. With nothing else staged, a dispatch has one invocation for each element or struct in it.

```cpp
const auto table = device_tensor(tensor);
context->import_shared(0, 1, upload_of(*table), GpuBufferBinding::ElementType::FLOAT32);
model.set(input, { 1, 1, 600 }, table);
```

**As a tensor.** `shared_tensor(slot, shape, name)`, or the form that takes an owner and a binding, makes a `Kakshya::TensorContainer` that holds the shared allocation on the device. Nothing is copied. The first host read, such as `view()`, `access()` or a copy, waits for what writes the buffer and reads it once. Until then it is a live view of the buffer, and `device_address()` lets a GPU consumer use it without any read. Vision returns its heatmaps, scores, embeddings and label maps this way. A `SharedSeries` follows a shared buffer whose owner replaces it or refills it with a new shape, for a plot or a consumer that holds the buffer across calls.

### ShaderExecutionContext\<InputType, OutputType\>

Concrete executor for SSBO buffer shaders. Fluent API assigns binding indices sequentially unless an explicit index is provided. Explicit and sequential calls may be mixed: explicit calls set the binding; auto-index calls append after the highest index so far.

```cpp
auto exec = std::make_shared<ShaderExecutionContext<>>(
    GpuComputeConfig { "graph_build.comp", { 256, 1, 1 }, sizeof(GraphBuildPC) });

// Sequential auto-index (0, 1, 2, 3):
exec->input(positions, GpuBufferBinding::ElementType::PASSTHROUGH)
     .input(attributes)
     .output(k_max_edges * 2 * sizeof(float))
     .output(sizeof(uint32_t), GpuBufferBinding::ElementType::UINT32)
     .push(pc);

// Explicit indices when slot order cannot be inferred:
exec->input(0, positions, GpuBufferBinding::ElementType::PASSTHROUGH)
     .in_out(1, scratch)
     .output(2, output_bytes);
```

Fluent methods:

| Method | Direction | Data |
|---|---|---|
| `input(data, type)` / `input(binding, data, type)` | INPUT | Pre-staged from vector. |
| `input(binding, type)` | INPUT | No pre-staged data; sourced from `Datum` at dispatch. |
| `in_out(data, type)` / `in_out(binding, data, type)` | INPUT_OUTPUT | Uploads and reads back. |
| `in_out(type)` / `in_out(binding, type)` | INPUT_OUTPUT | No pre-staged data. |
| `output(byte_size, type)` / `output(binding, byte_size, type)` | OUTPUT | Allocates output buffer. |
| `push(struct_or_value)` | Push constant | Copies into push constant block. |
| `set_multipass(count, updater)` | CHAINED mode | Batches `count` passes; `updater(pass_index, pc_ptr)` called per pass. |
| `set_skip_readback(binding, skip)` | - | Keeps one auxiliary output on the GPU. |

`ElementType` values:

| Value | Meaning |
|---|---|
| `FLOAT32` | Default. Double channels are cast to float. |
| `UINT32`, `INT32` | Variant bytes are reinterpreted as that integer type. |
| `PASSTHROUGH` | Raw variant bytes, no cast. The caller pre-stages `INPUT`/`INPUT_OUTPUT` data. |
| `IMAGE_STORAGE`, `IMAGE_SAMPLED` | Image bindings, used by `TextureExecutionContext`. |
| `VEC2_U32` | One double per binding element, as two 32-bit words, low word first. See [Doubles without fp64 on the device](#doubles-without-fp64-on-the-device). |
| `FLOAT64` | A raw 64-bit double binding. It needs a device with `shaderFloat64`, as the native double path of `AudioComputeProcessor` does. |

Structured vector data goes through `DataVariant` at the `Datum` level, not through the binding's element type.

**Synchronous dispatch:**
```cpp
auto result = exec->execute(input_datum, ExecutionContext{});
// result.data: primary buffer readback (std::vector<double>)
```

**Output readback from named bindings:**
```cpp
auto edge_data = ShaderExecutionContext<>::read_output<float>(result, 2);
auto count     = ShaderExecutionContext<>::read_output<uint32_t>(result, 3)[0];
```

**Asynchronous dispatch:**
```cpp
const auto point = exec->dispatch_async(input_datum);
Portal::Graphics::get_command_relay().wait_for(point);
auto raw = exec->collect_result();
```

`execute()` stages the inputs, sizes and submits the dispatch, waits, and reads back each binding unless `skip_auto_readback` is set:

```mermaid
sequenceDiagram
    participant U as Caller
    participant X as Executor
    participant G as GPU

    U->>X: execute(datum, ctx)
    X->>G: stage inputs, dispatch, wait
    G-->>X: results
    X->>X: read back each binding unless skip_auto_readback
    X-->>U: Datum
```

The asynchronous form returns before the work finishes. `wait_for(point)` blocks until it has completed, and `is_complete(point)` asks without waiting:

```mermaid
sequenceDiagram
    participant U as Caller
    participant X as Executor
    participant R as CommandRelay

    U->>X: dispatch_async(datum)
    X-->>U: TimelinePoint
    loop until complete
        U->>R: is_complete(point)
    end
    U->>X: collect_result()
```


### TextureExecutionContext

Executor for shaders operating on `VkImage`. Does not use the double-channel extraction path. Binding 0 is always the output storage image (`IMAGE_STORAGE`); the input sampled image lands at `image_binding` (default 1). Additional SSBOs may be declared via `aux_bindings`. Texture contexts dispatch on the graphics queue, since image transitions do not yet run on the compute queue.

```cpp
TextureExecutionContext ctx(
    GpuComputeConfig { "warp.comp", { 16, 16, 1 }, sizeof(WarpPC) },
    Portal::Graphics::ImageFormat::RGBA8,
    TextureExecutionContext::OutputMode::CONTAINER,
    /*image_binding=*/1,
    /*aux_bindings=*/{ /* additional GpuBufferBindings */ });
```

Output modes:

| Mode | Description |
|---|---|
| `CONTAINER` | Downloads result into `TextureContainer`. Retrieved via `execute()` or `collect_container_result()`. |
| `SCALAR` | SSBO readback only; no image download. Retrieved via `collect_result()`. |
| `IMAGE` | Transitions output image to shader-read layout only; zero readback cost. Retrieved via `get_output_image(0)`. |

```mermaid
flowchart TD
    Q{"What do you need<br/>on the CPU?"}
    Q -- "the image pixels" --> C["CONTAINER<br/>downloads into a TextureContainer"]
    Q -- "only SSBO scalars" --> S["SCALAR<br/>collect_result()"]
    Q -- "nothing, a render pass reads it next" --> I["IMAGE<br/>shader-read layout, zero readback<br/>get_output_image(0)"]
```


Staging input:
```cpp
// From a TextureContainer, explicit layer:
ctx.stage_container(my_container, /*layer=*/0);

// From a raw VKImage (render-pass output, camera frame):
ctx.stage_image(vk_image, sampler);  // must be in eShaderReadOnlyOptimal

// Via Datum::container field; context resolves on dispatch:
DataIO input;
input.container = texture_container;
ctx.set_input_layer(frame_index);
auto result = ctx.execute(input, ExecutionContext{});
```

Async path:
```cpp
const auto point = ctx.dispatch_async(input);
Portal::Graphics::get_command_relay().wait_for(point);
auto result = ctx.collect_container_result();  // CONTAINER mode
auto raw    = ctx.collect_result();             // SCALAR mode
```

---

## Doubles without fp64 on the device

MayaFlux computes in doubles on the CPU. The GPU path does not need `shaderFloat64`, so a double is carried to the device as two 32-bit words, and the shader does the arithmetic on those words.

`WordPairExecutionContext` is a `ShaderExecutionContext` whose numeric input is staged as one `VEC2_U32` element per double, low word first. Its constructor takes the config, the binding list, and a flag that selects what is staged:

```cpp
auto exec = std::make_shared<WordPairExecutionContext>(
    GpuComputeConfig { "sort_pass.comp", { 256, 1, 1 }, sizeof(PC) },
    bindings,
    /*order_key=*/true);
```

- `order_key = true` stages each double's **order key**, a 64-bit word whose unsigned order is the numeric order. A shader can compare keys with integer operations and get exact double ordering.
- `order_key = false` stages the IEEE 754 bits unchanged, for arithmetic shaders that decode them.

The primary output of a dispatch is kept as raw words, and in IEEE mode it is also decoded to doubles.

Arithmetic on word pairs is exactly rounded: addition, multiplication, division and square root (`WordPairMap` with `WordPairOp`) return the IEEE 754 binary64 result rounded to nearest even. `WordPairOp::ToFloat32` converts a result to a float32 buffer, so a double-precision stage can feed a float32 consumer, such as a network, on the device with no host copy.

Two rules follow from this:

- `ShaderSpec` cannot declare a double. `ShaderFoundry::load_shader` rejects any spec with a `FLOAT64` or `VEC*_F64` binding or push constant, returning `INVALID_SHADER` rather than emitting a float shader. Double-precision work uses the word-pair path.
- The library's exact kernels are written as SPIR-V assembly emitted from `ShaderSpec`, not GLSL, and the word pair is the only double path. The float32 kernels that run trained models (see [Speech and model operations](#speech-and-model-operations)) are the exception, shipped as `.comp` files in `data/shaders`, apart from the three that work element by element. Those are `StridedMap`, `StridedPair` and an addressed `Elementwise`.

---

## Declarative Shaders (ShaderSpec)

`Portal::Graphics::ShaderSpec` is a code-first alternative to hand-written `.comp` files. `ShaderFoundry::load_shader(const ShaderSpec&)` emits SPIR-V assembly directly via `VKShaderModule::emit_spirv_asm()`, no GLSL or shaderc toolchain involved.

```cpp
auto spec = Portal::Graphics::ShaderSpec::Assemble{}
    .ssbo("sig", BindingDirection::InOut, Kakshya::GpuDataFormat::FLOAT32)
    .pc("gain")
    .pc("offset")
    .op(KernelOp::ScaleOffset)
    .build();
```

`BindingSlot` declares one SSBO or image binding:

```cpp
struct BindingSlot {
    std::string name;
    BindingDirection direction;
    Kakshya::GpuDataFormat format;
    Kakshya::DataModality modality { Kakshya::DataModality::SCALAR_F32 };
    uint32_t set { 0 };
    uint32_t binding_index { 0 };
};
```

`KernelTemplate` selects the shader body shape:

- `Elementwise` - one thread per element.
- `Reduction` - shared-memory tree reduction to a scalar.
- `Stencil` - neighbourhood reads with a radius in push constants.
- `GeometryEmit` - writes into a vertex SSBO with an atomic counter.
- `BitonicSort` - bitonic sort network, one thread per element.
- `Convolve2D` - 2D convolution, kernel weights in an SSBO.
- `Scan` - inclusive prefix scan, double-buffered.
- `SegmentedReduction` - one workgroup per segment over word-pair doubles. Input and output are `VEC2_U32`, with push constants for length, stride and offset. The combine is `Sum`, `Max` or `Min`, applied after a `ReductionMap` (`Identity`, `Abs`, `Square`).
- `FFT` - radix-2 transform of word-pair doubles, one workgroup per window, many windows in a dispatch, from 2 to 2048 points in shared memory. The output is complex bins, power bins, or a projection onto weight rows (`SpectrumOutput`). `StockhamFft` is the builder for a longer transform, any power of two, as stages over device memory.
- `LaggedPair` - for every lag in a range, the sum over a window of a pairwise map of `x[i]` and `x[i + lag]` (`Product`, `SignChange`, `AbsDifference`, optionally mean-centred), as word-pair doubles. This is the autocorrelation pass.
- `WordPairMap` - one IEEE double operation per element on word-pair doubles: `Add`, `Mul`, `Div`, `Sqrt`, or `ToFloat32`, each rounded to nearest even.
- `SegmentedArgMax` - the first maximum of each segment of word-pair doubles and its index, one workgroup per segment.
- `StridedMap` - a function of `scale * x + shift` over runs of floats at any stride, through device addresses. It also copies, cuts and places.
- `StridedPair` - two float tensors of up to four axes combined into one, through device addresses. A stride of 0 repeats an element along its axis.

An `Elementwise` spec that is `addressed()` combines two sequences of floats `a` and `b` into `result` through device addresses, with one push constant, `count`. Threads past the last element write nothing, so values may lie side by side in one buffer. `TensorKernels/Specs.hpp` has ready configs of all three for a stage of your own.

`KernelOp` selects a named operation the emitter lowers to SPIR-V opcodes deterministically:

- Arithmetic: `Scale`, `ScaleOffset`, `Fma`, `Offset`, `Clip`, `Abs`, `Negate`, `Floor`, `Ceil`, `Round`, `Trunc`, `Fract`, `Sqrt`, `InverseSqrt`.
- Transcendental: `Sin`, `Cos`, `Tan`, `Asin`, `Acos`, `Atan`, `Sinh`, `Cosh`, `Tanh`, `Exp`, `Exp2`, `Log`, `Log2`.
- Two-SSBO: `Add`, `Multiply`, `Mix`, `Sub`, `Pow`, `Atan2`, `Min`, `MaxTwo`, `Step`, `SmoothStep`.
- Reduction: `Sum`, `Max`, `ScanSum` (inclusive prefix sum), `MaxIndex` (maximum and its index).
- Index: `IndexScale` (`out[i] = float(i) * a[i]`, the only op that uses the invocation index as an operand).
- Image body: `CompareGE`, `CompareGEPreserve`, `ChannelDot`, `ChannelReplicate`.
- Stencil: `WeightedBlend` (float formats only).
- `StridedPair` and an addressed `Elementwise`: `Add`, `Sub`, `Multiply`, `Divide`, `MaxTwo`, `Min`, `Equal`, `Greater`, `CompareGE`, `Atan2`, `FloorDivide`, `Remainder`, and `Fill` in `StridedPair` alone.
- `StridedMap`: `ScaleOffset`, `Abs`, `Sqrt`, `Exp`, `Log`, `Tanh`, `Clip`, `Pow`, `Relu`, `Sigmoid`, `Gelu`, `GeluTanh`, `Silu`, `Hardswish`, `Elu`, `LeakyRelu`, `Softplus`.

For a custom kernel body not covered by `KernelOp`, `MF_KERNEL` stringifies a lambda at the call site and parses it into parameter names and a body. Parameter names must match the binding and push constant field names declared on the enclosing `ShaderSpec`, in declaration order. The lambda is never evaluated, only its text.

```cpp
.kernel(MF_KERNEL([](float* sig, float gain, uint32_t i) {
    sig[i] *= gain;
}))
```

A buffer can hold structs. `records<T>` declares a struct that has `MF_DESCRIBE` in the kernel, members by their names:

```cpp
auto spec = ShaderSpec::Assemble {}
                .records<Boid>("boids", BindingDirection::InOut)
                .pc("dt")
                .kernel(MF_KERNEL([](Boid* boids, float dt, uint32_t i) {
                    boids[i].position += boids[i].velocity * dt;
                }))
                .build();
ShaderExecutionContext<> context(config_from_spec(spec), bindings_from_spec(spec));
context.set_binding_data(0, Kakshya::pack_gpu_records<Boid>(boids));
context.set_output_size(0, boids.size() * Kakshya::gpu_record_layout<Boid>().stride);
context.push(1.0F / 60.0F);
```

Numbers, GLM vectors, `glm::mat4`, rotations, enums and arrays of these go to the device. A double becomes a float, and a 64-bit whole number a `uvec2`. Text, lists and nested structs are left out. `Kakshya::unpack_gpu_records` fills the structs again from what was read back, and leaves those members as they were.

### Bridging ShaderSpec to Yantra executors

`ShaderSpecBinding.hpp` adapts `ShaderSpec` output to the `GpuBufferBinding` vocabulary used by `GpuResourceManager` and any `GpuExecutionContext` subclass:

```cpp
auto bindings = bindings_from_spec(spec);   // std::vector<GpuBufferBinding>
```

Directions and element types follow the spec's `BindingDirection` and `GpuDataFormat`.

Use `bindings_from_spec` alongside a `GpuComputeConfig` derived from the compiled `ShaderSpec` to configure any concrete executor without depending on a specific executor type or writing GLSL.

```mermaid
flowchart LR
    A["ShaderSpec::Assemble<br/>ssbo, pc, op"] --> B["build()"]
    B --> C["ShaderFoundry::load_shader(spec)<br/>emit_spirv_asm"]
    C --> D["SPIR-V module"]
    B --> E["bindings_from_spec(spec)"]
    E --> F["vector of GpuBufferBinding"]
    D --> G["GpuComputeConfig"]
    F --> H["any GpuExecutionContext"]
    G --> H
```


## Operation Layer

Operations own computational identity, typed configuration, and the implementation for each target they run on. Executors are infrastructure that operations delegate to.

### ComputeOperation\<InputType, OutputType\>

Base template. Subclass for fully custom operations.

```cpp
template <ComputeData Input, ComputeData Output>
class ComputeOperation {
protected:
    virtual output_type operation_function(const input_type& input) = 0;
    virtual output_type apply_operation_internal(const input_type& input, const ExecutionContext& context);

public:
    output_type apply_operation(const input_type& input);

    void set_pre_execution_hook(const OperationHookCallback&);
    void set_post_execution_hook(const OperationHookCallback&);

    void set_config(Config config);
    const Config& config() const;

    void add_dependency(std::shared_ptr<Op> operation);
    void add_dependency(std::shared_ptr<Op> operation, Member member);
    void hold(Record record);
};
```

`apply_operation` routes on `ExecutionContext::mode` inside `apply_operation_internal`. `ASYNC` waits on `apply_operation_async`, `PARALLEL` and `CHAINED` go to their own paths, and `SYNC` and `DEPENDENCY` run `apply_hooks`, which calls `operation_function` between the pre- and post-execution hooks. A GPU class overrides `apply_operation_internal` and dispatches through its executor instead, so its hooks run only if it calls them.

```mermaid
flowchart TD
    A["apply_operation(input)"] --> M{"context.mode"}
    M -- "SYNC, DEPENDENCY" --> H1["apply_hooks"]
    H1 --> CPU["pre hook, operation_function, post hook"]
    M -- "ASYNC" --> AS["apply_operation_async(input).get()"]
    M -- "PARALLEL" --> PA["apply_operation_parallel"]
    M -- "CHAINED" --> CH["apply_operation_chained"]
    M -- "GPU class overrides apply_operation_internal" --> GPU["executor.execute(input, context)"]
    CPU --> R["return output"]
    AS --> R
    PA --> R
    CH --> R
    GPU --> R
```

#### Records beside the data

An operation may read more than its data. What it reads beside it is a struct on the facets of the `Datum`, found by its type: the analysis an analyzer left, or one of your own.

| Call | What it does |
|---|---|
| `needs<Record>()` | In a constructor, says that a run reads this record. Read it with `record_for<Record>(input)` |
| `hold(record)` | Keeps a record for every run whose data carries none of its type |
| `add_dependency(operation)` | Runs another operation over the same input first, and brings over the records it leaves. It may give any type of data |
| `add_dependency(operation, &Record::member)` | The same, and puts the data it gives in that member |
| `chain.keep(&Record::member)` | Puts the chain's data in a member and goes on. `take` is the way back |

Dependencies run however the operation is run: alone, or in a matrix, a chain, a pipeline or a grammar.

A grammar or a registry chooses an operation only where the records it needs are: carried by the data, in the call's `ExecutionContext`, held, or left by a dependency. A record in the call's context is held from then on.

```mermaid
classDiagram
    class ComputeOperation {
        <<abstract>>
        #operation_function(input) output
        #apply_operation_internal(input, ctx) output
        +apply_operation(input) output
    }
    ComputeOperation <|-- Transformer
    ComputeOperation <|-- Sorter
    ComputeOperation <|-- Extractor
    ComputeOperation <|-- Analyzer
    Transformer <|-- MathematicalTransformer
    Transformer <|-- SpectralTransformer
    Transformer <|-- TemporalTransformer
    Transformer <|-- ConvolutionTransformer
    Transformer <|-- GpuTransformer
    Sorter <|-- StandardSorter
    Sorter <|-- BitonicSorter
    Extractor <|-- FeatureExtractor
    Analyzer <|-- EnergyAnalyzer
    Analyzer <|-- StatisticalAnalyzer
    Analyzer <|-- SpectralAnalyzer
    Analyzer <|-- VisionAnalyzer
```


### Family types

Each family base has one override point for its CPU path:

| Type | Override |
|---|---|
| `Transformer<In, Out>` | `transform_implementation()` |
| `Sorter<In, Out>` | `sort_implementation()` |
| `Extractor<In, Out>` | `extract_implementation()` |
| `Analyzer<In, Out>` | `analyze_implementation()` |

The CPU classes of each family, and the GPU classes beside them, are listed in [The operation map](#the-operation-map).

A CPU operation is configured through its config struct:

```cpp
MathematicalTransformerConfig cfg;
cfg.gain_factor = 2.0;
auto gain = std::make_shared<MathematicalTransformer<>>(cfg);
```

---

## The operation map

An operation is picked by an enum selection and a config, not by calling a function. That is why the same grammar can hold a CPU implementation and its GPU twin, and why an operation can be listed, configured and run from a view as easily as from code. The map below is by family. Each operation's modes are the members of its enum, and its config struct holds the rest of its settings.

| Family | Operation | Modes or what it does | Runs on |
|---|---|---|---|
| Analyzer | `EnergyAnalyzer`, `GpuEnergyAnalyzer` | `RMS`, `PEAK`, `SPECTRAL`, `ZERO_CROSSING`, `HARMONIC`, `POWER`, `DYNAMIC_RANGE` | CPU, Vulkan |
| Analyzer | `StatisticalAnalyzer` | `MEAN`, `VARIANCE`, `STD_DEV`, `SKEWNESS`, `KURTOSIS`, `MIN`, `MAX`, `MEDIAN`, `RANGE`, `PERCENTILE`, `MODE`, `MAD`, `CV`, `SUM`, `COUNT`, `ENTROPY`, `ZSCORE` | CPU |
| Analyzer | `WaveformAnalyzer` | `LEVEL`, `CROSSING_RATE`, `PERIODICITY`, `PERIOD`, `FREQUENCY`, `PEAK`, `DC_OFFSET`, `CREST_FACTOR`, `HARMONICITY`, `LEVEL_CHANGE`, `PERIOD_CHANGE` | Vulkan |
| Analyzer | `SpectralAnalyzer` | `TOTAL_POWER`, `CENTROID`, `FLUX` | Vulkan |
| Analyzer | `WindowedKernelAnalyzer` | Your own kernel, once per window | Vulkan |
| Analyzer | `VadAnalyzer`, `PhonemeAnalyzer`, `PitchAnalyzer` | Learned speech and pitch models (`InferenceAnalyzer` is their base) | Vulkan |
| Analyzer | `VisionAnalyzer`, `PoseAnalyzer`, `PoseMotionAnalyzer` | A configured `VisionQuery`; body pose; joint velocities, angles and finger bends | Vulkan |
| Transformer | `InferenceOperation` | Any model exported from PyTorch, by the name of its file ([Inference Guide](Inference-Guide.md)) | Vulkan |
| Transformer | `MathematicalTransformer` | `GAIN`, `OFFSET`, `POWER`, `LOGARITHMIC`, `EXPONENTIAL`, `TRIGONOMETRIC`, `QUANTIZE`, `NORMALIZE`, `POLYNOMIAL` | CPU |
| Transformer | `SpectralTransformer`, `GpuSpectralTransformer` | `FREQUENCY_SHIFT`, `PITCH_SHIFT`, `SPECTRAL_FILTER`, `HARMONIC_ENHANCE`, `SPECTRAL_GATE`, `INVERT`, `TIME_STRETCH`, `SELECTION_GAIN` | CPU, Vulkan |
| Transformer | `TemporalTransformer` | `TIME_REVERSE`, `TIME_STRETCH`, `DELAY`, `FADE_IN_OUT`, `SLICE`, `INTERPOLATE`, `PITCH_SYNCHRONOUS` | CPU |
| Transformer | `ConvolutionTransformer`, `GpuConvolutionTransformer` | `DIRECT_CONVOLUTION`, `CROSS_CORRELATION`, `MATCHED_FILTER`, `DECONVOLUTION`, `AUTO_CORRELATION` | CPU, Vulkan |
| Transformer | `TensorConverter` | Element type conversion and quantization of a tensor | CPU |
| Transformer | `GpuTransformer` | Whatever its executor dispatches, GPU only | Vulkan |
| Transformer | `ScatterTransformer`, `ContourTransformer` | Granular realisation: `ScatterQuantity`, `ContourQuantity` | CPU |
| Extractor | `FeatureExtractor`, `GpuFeatureExtractor` | `HIGH_ENERGY_DATA`, `PEAK_DATA`, `OUTLIER_DATA`, `HIGH_SPECTRAL_DATA`, `ABOVE_MEAN_DATA`, `OVERLAPPING_WINDOWS`, `ZERO_CROSSING_DATA`, `SILENCE_DATA`, `ONSET_DATA`, `ONSET_PIECES`, `QUIET_PIECES`; answers regions and cuts signals into pieces | CPU, Vulkan |
| Extractor | `IntervalExtractor` | Hysteresis scan of score sequences, as a stream | Vulkan |
| Extractor | `SpeechSegmenter`, `PhonemeExtractor` | Speech intervals with optional voicing and pitch; phonemes of a recording with `ALL`, `VOWELS` or `CONSONANTS` | Vulkan |
| Extractor | `VisionExtractor` | `Crop`, `Sample`, `Patches`, `Crops`, `SampleRegions`, `SamplePoints`, `Silhouettes`, `Equalize`, `Expose`, `Edges`, `MotionMask`, `Annotate`, `SelectElement` | Vulkan |
| Sorter | `StandardSorter`, `BitonicSorter` | Comparison sort on the CPU; exact bitonic sort of numeric channels | CPU, Vulkan |
| Sorter | `RegionKeySorter`, `RegionSelector` | Order regions by a weighted score of values set on them; order, keep, rank by likeness or gather by values measured on what they cover | CPU, Vulkan above a size |
| Sorter | `GrainSorter` | `GrainOrder`: walk, shuffle, follow, interleave, repeat, mirror, thin | CPU |

The word-pair builders, the tensor kernels and the models of the executor layer are not rows in this table. They are what these operations are built from. The table maps kernel idioms to operations again in the [OpenCL migration guide](OpenCL-Migration.md#before-you-write-a-kernel).

### How an operation is found

- **The `supports` list.** An operation class declares the config structs it accepts as `using supports`. Each config that has a method, operation or algorithm selector is registered under the enum that selector takes. A config without one leaves the class constructible but invisible to a grammar signature.
- **The registry.** `OperationRegistry` is explicitly owned. `add<Op>(priority, assets)` catalogs a class for every config it supports, and adding a class twice changes nothing. `make_default_registry()` holds the library's own operations. The model operations are added on request, and so are Granular's (`add_operations`), so a program that does not use them does not carry them. `resolve(signature)` returns the bindings that accept a signature and config type, each with its erased input and output contracts, a new instance with default settings, a tree of its configs, and the files its default settings read, with those that are missing.
- **Forms.** `add_forms<Op, Forms...>()` registers one class over several kinds of data with one set of settings. The default analyzers and transformers read tensors, composite records and mesh assemblies this way, and the data sorter reads tensors. A binding takes the form that matches the type of its input.
- **Chains and pools.** `FluentExecutor` is executor agnostic and its `take()` makes a member of a result record the data for the next link. `OperationPool` is a thread-safe pool of named instances. `FunctionalOperation` wraps one callable as an operation for a one-off idea. `ComputationSignature` keeps the ordered enum selections of a grammar stage with their types and values.
- **Configs are trees.** Any operation's `config()` is an accessor tree. `ConfigView` shows one in a window and `OperationsView` lists every registered operation to pick from, so a settings panel needs no code written for a particular operation.

---

## GPU operations in the library

GPU work is a class on a GPU target, not a flag on a CPU class. These are the ones in the tree:

| Class | Target | What it does |
|---|---|---|
| `BitonicSorter` | `targets::vulkan` | Exact GPU sort of numeric channels. Orders by order key, so it matches a stable CPU sort, with `-0.0 == +0.0` and NaN last (first when descending). Declines custom comparators, which are host code. Registered beside `StandardSorter`. |
| `SpectralAnalyzer` | `targets::vulkan` | Windowed spectral descriptors per window: `TOTAL_POWER`, `CENTROID`, `FLUX`. Tapers, transforms and reduces on the device, so only a few doubles per window return. Window size is a power of two from 2 to 2048. `record` leaves the descriptors on the device for a following stage. |
| `WaveformAnalyzer` | `targets::vulkan` | Time-domain descriptors per window, exact in double: level, crossing rate, peak, DC offset, crest factor, and the strength, period and frequency of the best repetition lag in a searched range. It measures the waveform and claims nothing about what the sound is. Can keep the full autocorrelation rows as a tensor. |
| `IntervalExtractor` | `targets::vulkan` | Where a score sequence stays engaged: hysteresis thresholds, minimum run and gap, padding, a maximum run, and a gate column, with each column's settings of its own. Gives half-open sample intervals. It is stateful, so successive calls continue one stream, and `submit`, `ready` and `collect` run it without blocking. |
| `WindowedKernelAnalyzer` | `targets::vulkan` | Runs your own kernel once per window of one to four float sequences, either as a GLSL body or a whole `.comp`, optionally with a workgroup of lanes per window. Float32. Not registered by default. |
| `FftContext` | (executor) | Batched exact FFT of doubles, one dispatch of the `FFT` template. Outputs complex bins, power bins, or a projection. An inverse context scales by one over the point count. |
| `SegmentedReductionContext` | (executor) | One workgroup per segment, over word-pair doubles, with `Sum`, `Max` or `Min`. |
| `SegmentedArgMax` | (executor) | The first maximum of each segment and its index, over word-pair doubles. |
| `GpuTransformer` | `targets::vulkan` | GPU-only transformer. It dispatches through its own executor by overriding `apply_operation_internal`, has no CPU path, and errors if the executor is not ready. It is not registered by default. |

`BitonicSorter` is what `RegionKeySorter`'s GPU path uses. When `RegionKeySorterConfig::gpu_sort_threshold` is above zero and the region count reaches it, the sorter orders its scores with a `BitonicSorter`.

The other Vulkan classes are `GpuEnergyAnalyzer`, `GpuFeatureExtractor`, `GpuSpectralTransformer` and `GpuConvolutionTransformer`, each the device candidate for the CPU class of the same family, and the model analyzers and extractors in the next sections. The full list by family is in [The operation map](#the-operation-map).

The spectral analyzer's output is a plain `Datum` of descriptors, so grammar rules can choose it by fitness exactly as they choose a CPU analyzer.

---

## Speech and model operations

Some operations run a trained model. A model is a set of weights read as a `Kakshya::TensorSet` and a graph that the library runs with its own float32 Vulkan kernels (convolution, normalisation, attention, LSTM, softmax and others, in `Yantra/Executors/TensorKernels`). There is no external runtime. The weights are not part of the library: they arrive with a Weave project, and `IOManager::load_tensors` reads them. The operations below take the weights in their constructor, are not in the default registry because they need them, and refuse weights of the wrong shape with the reason.

| Class | What it does |
|---|---|
| `VadAnalyzer` | Silero voice activity: one speech probability per 512 samples of 16 kHz audio, or a PyTorch export of your own by its `stream` setting, as `PitchAnalyzer` and `SpeechSegmenter` take one too ([Inference Guide](Inference-Guide.md#running-beside-everything-else)). A stream, so state carries between calls; `reset()` starts a new recording and `flush_tail` includes the last partial chunk. |
| `PhonemeAnalyzer` | A HuBERT model with an English phoneme head: a distribution over 39 phonemes per 20 ms frame, with the recognised phonemes as events. One call takes an utterance of up to 30 s. |
| `SpeechSegmenter` | The speech intervals of a whole recording, from `VadAnalyzer` and `IntervalExtractor`. With `SpeechSettings::measure` it also gives each interval's voiced fraction and median pitch. |
| `PhonemeExtractor` | The phonemes of a whole recording: finds speech, then runs the phoneme model on each speech interval. Outputs records (`CompositeArray`), regions (`RegionGroup`) or the audio of the selected phonemes. |

```mermaid
flowchart LR
    IN["a recording<br/>MayaFlux::record, or a file"] --> RS["resample to 16 kHz"]
    RS --> SEG["SpeechSegmenter<br/>VadAnalyzer, IntervalExtractor"]
    SEG --> SP["speech intervals"]
    SP --> PH["PhonemeExtractor<br/>one phoneme run per interval"]
    PH --> EV["recognised phonemes, each with a range"]
    EV --> REC["records, CompositeArray"]
    EV --> G{"gate on, selection VOWELS?"}
    G -- yes --> TR["vowel ranges trimmed<br/>to voiced stretches"] --> OUT["regions, or audio"]
    G -- no --> OUT
```

The models run at 16 kHz and refuse other rates. Convert first with `Kinesis::Discrete::resample`, or `Resampler` for a stream.

```cpp
auto weights = get_io_manager()->load_tensors("data/tensors/silero/silero_vad_16k.safetensors");

SpeechSegmenterConfig config;
config.speech.padding = 160;
AudioSpeechSegmenter voices(*weights, config);

auto speech = voices.extract_data(samples_at_16k);
```

An operation holds the weights it is given until its model is on the device, which the first use puts it on. Pass a large set with `std::move` when nothing else needs it, and it is never copied. `PhonemeAnalyzer` also takes a `std::shared_ptr<const TensorSet>` that several share.

`SpeechSettings` holds the thresholds, minimum run and silence, padding and maximum run of the speech scan, all in samples. Padding, threshold and `min_silence` are what tighten or loosen the edges.

`PhonemeExtractor` selects with `config.method` (`ALL`, `VOWELS` or `CONSONANTS`). Phoneme ranges are estimates: the model emits a phoneme on one frame, so a range runs from one recognised phoneme to the next. The boundary between two phonemes was measured against forced alignments at a median error of about 12 ms, and the range of a phoneme the model missed is absorbed by its neighbours. `config.gate` trims vowel ranges to the stretches where the waveform is periodic, which drops bursts and hiss that the boundaries let in. It is off by default, applies to the audio and region outputs, and does not remove voiced consonants such as m or n.

```cpp
PhonemeExtractorConfig config;
config.method = PhonemeSelection::VOWELS;
config.gate.enabled = true;

AudioPhonemeExtractor vowels(*vad_weights, *phoneme_weights, config);
auto audio = vowels.extract_data(samples_at_16k);
```

Both extractors block until the result is ready and must not run on the audio thread. To record the input first, see `MayaFlux::record` in `API/Rigs.hpp`: it captures a live input channel into a `DynamicSoundStream` for a set time.

To keep a result on the device instead, `VadAnalyzer::record` leaves the probabilities in a device buffer, and an `IntervalExtractor` on the same recording reads them with `bind_scores` and `submit_resident`, so no probability returns to the host.

---

## Models on tensor kernels

The speech models above are one family of six. All of them run on the library's own float32 kernels with no external runtime, and their weights are not part of the library. Each is an `InferenceGraph`, or a few of them on one recording, run by an `InferenceExecutionContext`, in `Yantra/Inference/Models`.

To bring a model of your own, export it from PyTorch and read the file with `read_exported_model`. The [Inference Guide](Inference-Guide.md) goes from there to streams, chains and kernels of your own.

| Model | What goes in and what comes out | Operations that use it |
|---|---|---|
| `SileroVadModel` | 16 kHz samples in, one speech probability per 512 samples, as a stream | `VadAnalyzer`, `SpeechSegmenter` |
| `HubertPhonemeModel` | An utterance in, a distribution over 39 ARPABET phonemes per 20 ms frame | `PhonemeAnalyzer`, `PhonemeExtractor` |
| `SwiftF0Model` | 16 kHz samples in, one frame of pitch scores and a confidence every 256 samples, as a stream | `PitchAnalyzer` |
| `DinoV2Model` | An image in, a feature per 14 pixel patch, and labels out of the linear heads trained on it | `VisionAnalyzer` (classify, embed, segment) |
| `VitPoseModel` | The person crops of a frame in, 17 joints for each, or 133 points with the whole body head | `PoseAnalyzer` |
| `TrackOnModel` | Frames in, chosen points followed by what they look like over a DINOv2 backbone | `VisionAnalyzer` tracking |

The stream models keep their state between calls and run without blocking. A call that starts work returns, `ready()` says when it is done and `collect()` takes the result. The extractors that take a whole recording block until the result is ready and must not run on the audio thread. Results of the vision models are held tensors, so reading one is the host's choice.

---

## The Vision lane

Vision is the widest family in Yantra and has its own guide, [Vision](Vision.md). In outline:

- **A `VisionQuery` asks.** It is a set of intents, such as finding elements, tracking objects, detecting features and edges, or estimating motion, each with defaults and parameters. The learned steps are `Classify`, `Embed`, class masks, `EstimateDepth`, `DetectAnomaly` (what departs from a learned baseline), pose and point tracking.
- **A `VisionSequence` is what runs.** It is an ordered list of `VisionOp` steps (grayscale and colour conversion, thresholds, blurs, edges, morphology, connected components, contours, Harris response, peaks, keypoint tracking, dense optical flow, and more) that `VisionAnalyzer` resolves from the query and `VisionGpuExecutor` runs on a fixed set of image contexts. The analyzer is stateful, because tracks and flow atlases persist from frame to frame, so a grammar keeps its choice of it.
- **Every intermediate is an image.** The `VisionExtractor` turns what the analyzer found into pictures to keep: crops, samples, patches, silhouettes, edges, a motion mask, annotation lines, the selected element. Results that are not pictures are library data: boxes, scores and motion as tensors, and people and their joints in a mesh assembly.
- **`VisionMatrix` and `VisionWorkflow` run it.** The matrix holds one analyzer for a query and, when an extraction mode is set, one extractor. The workflow runs a query live over a camera, a video file or a dynamic stream, delivers each frame's extraction into a texture buffer or a growing collection, or feeds a layer stream, paced by `LiveConfig`. Its static methods run to completion on the calling thread.

---

## Audio on the GPU under AUDIO_PARALLEL

Child `AudioBuffer`s under the `AUDIO_PARALLEL` unit are mixed by that unit, which publishes its root to the audio callback. Two buffer processors put a GPU step into a child's processing. Both are default processors of a child buffer, installed with `set_default_processor`.

**`AudioComputeProcessor`** runs a compute shader over one audio block, synchronously, on the graphics thread's processing cycle.

- The child's samples go to an owned host-visible storage buffer, bound as `block` at set 0, binding 0. The shader is dispatched and the result is read back into the child.
- The dispatch size comes from the block's frame count, not its byte size.
- `native_f64` selects the sample format the shader reads. `true` requires `shaderFloat64` on the device. `false` reads the samples as `uvec2` word pairs, which works everywhere.
- The shader is validated and prewarmed on attach. A dispatch that does not run leaves the child cleared, so a failure is silence, not stale audio.

```cpp
auto proc = std::make_shared<AudioComputeProcessor>("shaders/gain.comp", /*native_f64=*/false);
child->set_default_processor(proc);
```

**`AudioContextProcessor`** is the non-blocking form. It runs a `WordPairExecutionContext` over the child without waiting for the GPU.

- Each call stages the child's samples into one of `depth` contexts and dispatches asynchronously. The child receives the result of the call made `depth` calls earlier, so output lags input by `depth` blocks and nothing waits on the device.
- A call whose result is not yet complete yields a silent child. The late result is discarded, and an earlier block is never replayed.
- Contexts come from a factory, so every in-flight job owns its buffers. The default staging writes the samples to binding 0 as word pairs and reads the primary output back at the same size. A stage function replaces it when the shader takes other inputs.
- `missed()` counts calls whose output was silent although a result was due. A run of misses is logged once, when it starts.

```cpp
auto proc = std::make_shared<AudioContextProcessor>(
    []() { return std::make_shared<WordPairExecutionContext>(cfg, bindings, /*order_key=*/false); },
    /*depth=*/2);
child->set_default_processor(proc);
```

The root that `AUDIO_PARALLEL` publishes to the output is a triple buffer. The graphics thread writes the next block while the audio callback reads the last complete one, so the callback never sees a block that is zeroed or half-summed.

---

## Orchestration Layer


```mermaid
flowchart LR
    subgraph P["ComputationPipeline: fixed sequence"]
        direction LR
        p0["input"] --> pg["grammar rules, if any"] --> p1["OpA"] --> p2["OpB"] --> p3["output"]
    end
    subgraph M["ComputeMatrix: arbitrary composition"]
        direction LR
        m0["input"] --> mA["OpA"]
        m0 --> mB["OpB"]
        mA --> mj["execute_parallel"]
        mB --> mj
        mj --> mr["r1, r2"]
        m0 -.->|"with_async"| mt["chain on a worker thread"]
        mt -.->|"completion callback"| md["Datum result"]
    end
    subgraph G["GrammarAwareComputeMatrix"]
        direction LR
        g0["input"] --> gr["best matching rule"] --> gm["rule runs, result is the output"]
    end
```

### ComputeMatrix

Instance-local execution engine. Create via `ComputeMatrix::create()` (returns `shared_ptr`).

**Add and retrieve operations:**
```cpp
auto matrix = ComputeMatrix::create();
matrix->add_operation("filter", my_op);
auto op = matrix->get_operation<MyOp>("filter");
auto op = matrix->create_operation<MyOp>("name", ctor_args...);
```

**Direct execution:**
```cpp
auto result   = matrix->execute<MyOp>(input);
auto future   = matrix->execute_async<MyOp>(input);
auto results  = matrix->execute_batch<MyOp>(inputs);
auto [r1, r2] = matrix->execute_parallel<InputType, OpA, OpB>(input);
```

**Two-op type-safe chain:**
```cpp
auto result = matrix->execute_chain<OpA, OpB, InputT, MidT, OutputT>(input);
auto result = matrix->execute_chain_named<OpA, OpB, In, Mid, Out>("name_a", "name_b", input);
```

**Fluent chain (synchronous):**
```cpp
auto result = matrix->with(start_data)
                     .then<OpA>("name_a")
                     .then<OpB>()
                     .to_io();
```

**Fluent chain (asynchronous):**

The matrix owns the `std::future` internally. The chain lambda runs on a background thread. `drain_async()` and the destructor guarantee completion before destruction. Retained futures are tracked by `Parallel::AsyncGroup`, which keeps exceptions instead of dropping them: `get_last_error()` reports a chain failure.

```cpp
matrix->with_async(
    input_datum,
    [](auto chain) {
        return chain.then<OpA>("name_a")
                    .then<OpB>("name_b")
                    .to_io();
    },
    [&](Datum<Result> result) {
        // called on worker thread
        my_result = std::move(result);
    });
```

`GrammarAwareComputeMatrix` is a `ComputeMatrix` subclass that carries a `ComputationGrammar`. Retrieve it with `get_grammar()`, replace it with `set_grammar()`, or add a rule with `add_grammar_rule()` / `create_grammar_rule()`.

### ComputationPipeline\<InputType, OutputType\>

Sequential engine. Grammar rules (if any) are evaluated before the named operation chain runs.

```cpp
auto pipeline = std::make_shared<ComputationPipeline<>>();

pipeline->create_operation<MathematicalTransformer<>>("gain", gain_cfg)
         .create_operation<SpectralTransformer<>>("spectrum");

auto result = pipeline->process(input, ExecutionContext{});
```

The data may change its type on the way. `InputType` is what the first operation takes and `OutputType` what the last gives:

```cpp
ComputationPipeline<std::vector<Kakshya::DataVariant>, Kakshya::RegionGroup> voices;
voices.create_operation<MathematicalTransformer<>>("gain", gain_cfg)
      .create_operation<RegionPhonemeExtractor>("phonemes");

const Kakshya::RegionGroup spoken = voices.process(input).data;
```

An operation that does not take what the one before it gives is refused with `std::invalid_argument` when it is added. After a removal that leaves a gap, `process` refuses before anything runs.

Settings are passed when an operation is created. To change one afterwards, use `configure_operation<Op>(name, configurator)`, which hands the operation to the callback as its concrete type.

### ComputationGrammar

A grammar resolves an ordered **signature** to one rule per stage. A signature is a sequence of enum selections, usually the operation enums joined with `|`:

```cpp
auto grammar = ComputationGrammar::assemble(
    MathematicalOperation::GAIN | TemporalOperation::TIME_REVERSE | MathematicalOperation::GAIN,
    { quiet, TemporalTransformerConfig {}, loud });

auto out = grammar->process(input);
```

`assemble` takes the configs positionally, one per stage. Overloads take an explicit `OperationRegistry`; the ones without one use `make_default_registry()`. The registry catalogs which operation implements each selection, and for a selection with several candidates the grammar picks by target, permit and fitness.

To build rules by hand, use `ComputationGrammar::Builder`. `uses()` pins a stage to an instance, which is how `Granular::Grains` builds its grammar from an empty registry:

```cpp
auto builder = ComputationGrammar::Builder(std::make_shared<const OperationRegistry>());
builder.rule(ExtractionMethod::OVERLAPPING_WINDOWS).uses(std::make_shared<ContainerGroupFeatureExtractor>(windows))
       .rule(SelectionMethod::ORDER).uses(std::make_shared<RegionSelector>(order))
       .rule(Granular::ScatterQuantity::SPACED).uses(std::make_shared<Granular::ScatterTransformer>(spacing));
auto grammar = builder.build();
```

Builder methods: `rule(signature[, OperationConfig])`, `when(matcher)`, `on(target)`, `priority(n)`, `switch_margin(m)`, `uses(op)`, `build()`.

`process<Out>(input, signature, ctx)` resolves a signature directly and returns the final output as `Datum<Out>`:

```cpp
auto regions = grammar->process<Kakshya::RegionGroup>(input, signature);
```

Rules can also be named and added one at a time:

```cpp
grammar->create_rule("gain_only")
    .matches(MathematicalOperation::GAIN)
    .uses(gain_op)
    .with_priority(80)
    .with_description("Gain for every double channel")
    .matches_type<std::vector<double>>()
    .build();
```

Rule-level queries and removal:

```cpp
auto best   = grammar->find_best_match(input_any, ctx);           // -> std::optional<Rule>
auto result = grammar->execute_rule("gain_only", input_any, ctx); // -> std::optional<std::any>
bool exists = grammar->has_rule("gain_only");
grammar->remove_rule("gain_only");
```

`execute_with_grammar` on a `GrammarAwareComputeMatrix` runs only the single best matching rule and returns its result. `set_switch_margin` and `reset_choices` control the remembered per-stage choices described in [Targets, permits and fitness](#targets-permits-and-fitness).

---

## Workflows

Workflows are complete pipelines built on `ComputeMatrix` + `ComputationGrammar`. They are not the only way to use Yantra; they are the reference pattern for how to compose the layers into a self-contained processing unit.

### Granular

A grain is a unit of any representation: a stretch of samples, a run of spectral frames, a piece of a contour. Granular cuts material into grains, arranges them and realizes them. Nothing in it is a fixed pipeline: each step is an ordinary operation, so they compose in a grammar, pipeline or matrix like any other, and a Voiced view picks them like any other.

| Step | Operations |
|---|---|
| Cut | `FeatureExtractor` with a `RegionGroup` output: windows, `ONSET_PIECES`, `QUIET_PIECES` and every other method |
| Choose and order | `RegionSelector` (by values measured on the samples), `RegionKeySorter` (by values set on each region), `Granular::GrainSorter` (walks, shuffles, likeness paths, repeats, mirrors, thinning) |
| Realize | `Granular::ScatterTransformer` (grains placed through time and across outputs, then sounded), `Granular::ContourTransformer` (the sound's gestures moved to where the order puts them) |

Granular's own operations are not in `make_default_registry()`. Add them with `registry.add<Granular::GrainSorter>()` and the rest, and a grammar resolves them by `GrainOrder`, `ScatterQuantity` or `ContourQuantity`.

`Granular::Grains` is the way in. Each call adds one stage, checked as it is added, and the endings run them:

```cpp
auto rising = Granular::Grains(sound).windows(4800, 4800).select().joined().to_container();
rising | Audio;

auto cloud = Granular::Grains(sound)
                 .cut(onsets)
                 .order(shuffle)
                 .spaced(0.02)
                 .to_stream();

auto grains = Granular::Grains(sound).windows(1024, 512).select().found();
const auto* selection = grains.facets.get<RegionSelection>();
```

It starts from a sound to cut, or from grains already cut (`Granular::Grains(RegionGroupIO { group, stream })`). A grain is a region of a group, or a segment of a source region: `Granular::SegmentGrains` takes segments, each carrying values of its own and a cache of what it covers, and every operation above has a segment form beside its group form (`SegmentSelector`, `SegmentKeySorter`, `SegmentGrainSorter`, `SegmentScatterTransformer`, `SegmentContourTransformer`, `ContainerSegmentFeatureExtractor`), which copies each segment whole. `grammar()` gives the stages as a grammar, the same form `OperationsView::grammar()` gives back. `found()` stops before the sounding stage and keeps every record. `to_stream_async` and `to_container_async` run on a thread of their own, kept by a `Parallel::AsyncGroup<>` you hold, and hand the result to a callback on that thread.

```mermaid
flowchart LR
    SRC["sound"] --> CUT["cut / windows<br/>FeatureExtractor"]
    G0["grains already cut"] --> SEL
    CUT --> SEL["select / sort / order<br/>any number"]
    SEL --> F["found()<br/>RegionGroup and records"]
    SEL --> R["contour / scatter / joined / spaced"]
    R --> S["to_stream()<br/>to_container()"]
```

### Voiced

`Voiced::VoicedWorkflow` holds audio streams as material. It needs no view. `add()` holds a stream, and everything made from one is held as another: `samples()` gives a source's channels as a `Datum` for any operation, pipeline, matrix or grammar, and `splice()` or `add()` takes what comes back. Regions are `Kakshya::RegionGroup`s on the source. Taps, `play()`, curves, `mark()` and `apply()` work the same with a view or without one.

```cpp
auto voiced = std::make_shared<Voiced::VoicedWorkflow>(get_scheduler(), get_buffer_manager());
const auto audio = voiced->add(get_io_manager()->load_audio_bounded("res/audio.wav", 48000 * 30, true), "audio");
const auto fifth = voiced->splice(audio, grammar->process(voiced->samples(audio)), "fifth");
voiced->show();
```

`show()` needs `Portal::Forma` running. Each stream opens as an `AudioPlayer`: waveform, regions, time axis, playhead and play controls. The editor adds a spectrogram and the pitch heard, a stack of edits that can each be applied up to or on its own, a time map editor for each tap, and operations picked by name from the registry and run as a pipeline, a matrix or a grammar. Analyzer methods can be plotted over the stream, results arrive as tables with plots, and regions, lanes or voices can be rendered to files. With a view, a source that `add()`, `splice()`, `place()` or `apply()` makes is measured on another thread and held on a later frame, so it must not be read for its spectrum, pitch or peak until then.

### The shared views

The views that Voiced and Granular draw with are in `Workflows/Common` and can be used on their own.

| Part | What it is |
|---|---|
| `AudioSource`, `AudioSubject` | A stream held as something to measure, mark, edit and play, apart from whatever shows it |
| `AudioPlayer`, `AudioEditor` | The waveform with regions and transport; the same with spectrogram, pitch and curves drawn over it |
| `AnalysisView`, `StackView` | Every method of every audio analyzer in columns; the edits waiting on a source |
| `ConfigView`, `ConfigWindow` | The values of any accessor tree, such as an operation's `config()`, with a note for each value saying what it does |
| `OperationsView`, `OperationsWindow` | Every operation to pick from, those picked, and the configs of the one chosen, run as a pipeline, a matrix or a grammar |
| `RegionView`, `TimeMapEditor`, `TreeWindow` | A region group as boxes along a stretch of frames; a time map as a curve to shape; any accessor tree in a window of its own |
| `CaptureSubject`, `CaptureView` | What to capture from and how, kept as a recipe so a take can be made again |

### Vision

`VisionMatrix` and `VisionWorkflow` are described under [The Vision lane](#the-vision-lane) and in [Vision](Vision.md).

---

## Writing a Compute Shader for Yantra

SSBO shaders: `set = 0` for all compute bindings. Small per-dispatch scalars go in push constants.

```glsl
#version 450
layout(local_size_x = 256) in;

layout(set = 0, binding = 0) readonly  buffer InBuf  { float data[]; } in_buf;
layout(set = 0, binding = 1) writeonly buffer OutBuf { float data[]; } out_buf;

layout(push_constant) uniform PC {
    uint  n_elements;
    float scale;
} pc;

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= pc.n_elements) return;
    out_buf.data[idx] = in_buf.data[idx] * pc.scale;
}
```

Image shaders consumed by `TextureExecutionContext`: binding 0 is the output storage image, binding 1 (or `image_binding`) is the input sampled image.

```glsl
#version 450
layout(local_size_x = 16, local_size_y = 16) in;

layout(set = 0, binding = 0, rgba8) uniform writeonly image2D out_image;
layout(set = 0, binding = 1)        uniform sampler2D  in_image;

layout(push_constant) uniform PC { float strength; } pc;

void main() {
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    vec4  src   = texelFetch(in_image, coord, 0);
    imageStore(out_image, coord, src * pc.strength);
}
```

---

## Decision Reference

**Which executor?**

| Data | Executor |
|---|---|
| `float`/`int` SSBOs, or `glm::vec*` via `PASSTHROUGH` | `ShaderExecutionContext` |
| Doubles, exactly, on a device without `shaderFloat64` | `WordPairExecutionContext`, or a `FFT` / `SegmentedReduction` template |
| `VkImage` (sampled or storage) | `TextureExecutionContext` |
| Custom AoS/SoA buffer layout | Subclass `GpuExecutionContext`; override `extract_inputs()` and `collect_gpu_outputs()`. |
| 2D/3D dispatch grid | Override `calculate_dispatch_size()` in the subclass. |

**Which operation?**

| Situation | Type |
|---|---|
| CPU implementation | Subclass the family base and override its `*_implementation()`. |
| GPU implementation of an algorithm that also has a CPU one | A separate class on `targets::vulkan`, next to the CPU class. The grammar chooses by target and fitness. |
| GPU-only; no CPU path | `GpuTransformer` (its executor is the only path). |
| Multiple passes over the same dispatch (bitonic sort, iterative refinement) | Any operation + `set_multipass(count, updater)` on the executor. |

**Which orchestrator?**

| Situation | Orchestrator |
|---|---|
| Linear fixed sequence | `ComputationPipeline` |
| Branching, parallelism, fluent chaining, async | `ComputeMatrix` |
| Dynamic operation selection on data properties | `GrammarAwareComputeMatrix` + `ComputationGrammar` |
| Single shader; no operation abstraction needed | `exec->execute(datum, ctx)` directly |

```mermaid
flowchart TD
    S{"Single shader,<br/>no operation abstraction?"}
    S -- yes --> E["exec->execute(datum, ctx)"]
    S -- no --> O{"Runs on a GPU?"}
    O -- "no" --> U["CPU family base"]
    O -- "yes, with a CPU path too" --> UG["separate GPU class on targets::vulkan"]
    O -- "yes, GPU only" --> GO["GpuTransformer or a GPU class"]
    U --> ORC{"How are operations composed?"}
    UG --> ORC
    GO --> ORC
    ORC -- "linear, fixed" --> CP["ComputationPipeline"]
    ORC -- "branch, parallel, async" --> CM["ComputeMatrix"]
    ORC -- "selected by the data" --> GM["GrammarAwareComputeMatrix"]
```

```mermaid
flowchart TD
    D{"What does the shader read and write?"}
    D -- "float, int or uint SSBOs, vec* through PASSTHROUGH" --> D1["ShaderExecutionContext"]
    D -- "doubles" --> D4["WordPairExecutionContext"]
    D -- "VkImage" --> D2["TextureExecutionContext"]
    D -- "custom buffer layout" --> D3["subclass GpuExecutionContext"]
```

**What am I adding?**

| I want to add | Write |
|---|---|
| A kernel over a few buffers | A `.comp` file, a `ShaderSpec`, or an `MF_KERNEL` body, run on a `ShaderExecutionContext` |
| A kernel once per window of a sequence | A `WindowedKernelAnalyzer` config |
| An algorithm of several passes | A stage builder returning `DependencyStage`s, run with `record_stages` on any context, with a resident form that takes device addresses |
| A trained model | Two lines of Python to export it, and `read_exported_model`. See the [Inference Guide](Inference-Guide.md) |
| A one-off idea | A `FunctionalOperation` |
| A reusable analysis, transform, extraction or sort | A family class with a config struct, registered with `registry.add<Op>()`, and a Vulkan twin on `targets::vulkan` if it has a device form |
| One class over several kinds of data | `registry.add_forms<Op, Forms...>()` |

**When to subclass vs. configure:**

Subclass `GpuExecutionContext` only for custom data extraction or reconstruction. Subclass `GpuDispatchCore` only for custom dispatch sizing or staging not covered by the fluent API. Everything else is configuration, a stage builder or a registration.
