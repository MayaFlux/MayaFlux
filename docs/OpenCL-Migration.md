# OpenCL to Yantra: Concept Map and Migration

Both systems dispatch compute kernels on the GPU. The structural difference is that OpenCL exposes buffer handles, queue management and kernel arguments as explicit objects you manage. Yantra wraps those concerns inside executors and operations, so you describe what the computation is rather than how to stage and synchronise it.

## Why Yantra over OpenCL

The raw dispatch capability is comparable. Everything else is not.

- **Vulkan 1.4 directly.** Yantra sits on MayaFlux's Vulkan backend, not a compatibility layer that reduces to the lowest common denominator across vendors. Compute and rendering use the same command infrastructure, so they share synchronisation primitives, memory and pipeline barriers without translation.

- **The rest of MayaFlux is already there.** A compute result is a `Datum`. It can go straight to a node graph, into a buffer that drives a `GraphicsRoutine`, to a `SoundRoutine` on the next buffer cycle, or to `IOManager` for file output. There is no serialisation step, no format conversion and no glue code. An OpenCL program lives outside this: it reads and writes memory that you then thread back into whatever runtime embeds it.

- **Kinesis is already written.** Kinesis is MayaFlux's pure-math library: discrete algorithms (spectral transforms, convolution, sorting, tapering, extraction), spatial indexing (`SpatialIndex`, proximity graphs, hit testing), geometry (marching cubes, motion curves, morphology, 2D geometry, primitives), stochastic functions and more. All of it is callable from an operation's CPU path. You compose from what exists instead of implementing and maintaining an FFT or a sort.

- **A catalogue, not only a dispatcher.** Yantra ships analyzers, transformers, extractors and sorters with many modes each, GPU candidates beside their CPU classes, an image analysis lane with dozens of operations, and neural network runners that execute whole models from a weights file. The table in [Before you write a kernel](#before-you-write-a-kernel) lists them. In OpenCL each of those is a kernel you write or a library you link.

- **Expression scales with the problem.** A single shader that transforms a buffer is a few lines with the fluent executor API. A multi-pass pipeline with grammar-driven operation selection, async reconstruction and overlap-add output is the same types composed differently. The grammar system lets you describe decision logic as data rather than nested conditionals, so it can be inspected, changed and tested apart from the operations it selects.

- **Direction of travel.** OpenCL is in maintenance mode, and the ecosystem has fragmented across vendor extensions, SYCL, HIP and Metal Compute. Vulkan compute is where the industry has consolidated, and MayaFlux builds on it directly. Mesh and task shader stages are already recognised by the shader loader.

- **Lila.** The JIT live coding environment evaluates C++ that Yantra can express: executor configuration, operation construction, grammar rule registration and matrix chain composition. You can change a processing pipeline at runtime with no recompile and no restart.

---

## Concept map

| OpenCL | Yantra | Notes |
|---|---|---|
| `cl_program` / kernel source | `.comp` GLSL file compiled to SPIR-V | `GpuComputeConfig::shader_path`, or a `shader_id` from `load_shader`. A `ShaderSpec` generates one without a file. |
| `cl_command_queue` | Implicit in `GpuDispatchCore` | Managed by `GpuResourceManager` |
| `clCreateBuffer` | `exec->input(data)` / `output(bytes)` / `in_out(data)` | Staging is automatic on `execute()` |
| `clSetKernelArg` | Fluent binding calls on the executor | Bindings by direction and index |
| Push constants / kernel scalars | `exec->push(struct)` | Copies the struct into the push constant block |
| `NDRange` / work-group size | `GpuComputeConfig::workgroup_size` plus automatic dispatch sizing | Override `calculate_dispatch_size()` for non-1D grids |
| `clEnqueueNDRangeKernel` | `exec->execute(datum, ctx)` | Synchronous: stages, dispatches and reads back |
| `clEnqueueNDRangeKernel` (non-blocking) | `exec->dispatch_async(datum)` | Returns a `Core::TimelinePoint` |
| Events / fences | `CommandRelay::is_complete(point)` or `wait_for(point)` | Then call `collect_result()`. A point is a value, with nothing to release |
| `clEnqueueReadBuffer` | Automatic in `execute()`; `collect_result()` after `dispatch_async` | `execute()`: primary output in `result.data`, named bindings via `read_output<T>(result, binding)`. `collect_result()`: `GpuChannelResult` with `primary` floats and `aux` bytes keyed by binding. |
| `double` kernels (`cl_khr_fp64`) | `VEC2_U32` word pairs | A double travels as two 32-bit words and the shader computes on them with exactly rounded add, multiply, divide and square root, so it needs no `shaderFloat64`. See the [Yantra Compute Guide](GPGPU-Guide.md) |
| `CL_MEM_READ_ONLY` | `GpuBufferBinding::Direction::INPUT` | |
| `CL_MEM_WRITE_ONLY` | `GpuBufferBinding::Direction::OUTPUT` | |
| `CL_MEM_READ_WRITE` | `GpuBufferBinding::Direction::INPUT_OUTPUT` | |
| `clCreateImage2D` / image kernel args | `TextureExecutionContext` | Manages `VkImage` lifecycle, staging and layout transitions |
| Multiple kernels in sequence | `ComputationPipeline` or the `ComputeMatrix` fluent chain | |
| Several different kernels, one submission, with barriers | `GpuDispatchCore::record_stages(stages)` with `DependencyStage` values | Each `DependencyStage` carries its own config and `stage_fn`, and every stage is followed by a barrier. Workgroup counts come from `explicit_groups` or a GPU-written `indirect_groups` |
| Multi-pass loop with per-pass kernel arg updates | `set_multipass(count, updater)` | Batched through `GpuResourceManager::dispatch_batched`. `CHAINED_INDIRECT` gates each pass's workgroup count with a GPU-written buffer of `INDIRECT` usage |
| Event dependencies between kernels | `ComputeMatrix` async chain | `with_async(input, chain_lambda, on_complete)` |
| One queue, several operations feeding each other | A shared `GpuDispatchRecorder` and `import_shared` | Contexts append to one command buffer with a barrier after each dispatch, and a reader aliases the owner's buffer with no copy. See the [CPU-GPU IO map](GPU-CPU-IO-Map.md) |
| `clReleaseMemObject` / `clReleaseKernel` | RAII, nothing to release by hand | |
| A kernel library you wrote or bought (clBLAS, clFFT, Boost.Compute) | Operations: analyzers, transformers, extractors, sorters, model runners | Pick by name and config instead of writing the kernel. See [Before you write a kernel](#before-you-write-a-kernel) |
| Built-in math functions in a kernel | `KernelOp` in a `ShaderSpec` | `Sin`, `Exp`, `Log`, `Tanh`, `Sqrt`, `Fma`, `Mix`, `SmoothStep` and more, with no GLSL |
| Weights and tensors of a network | `Kakshya::TensorSet`, read from safetensors, npy, npz or a PyTorch checkpoint | `pack_weights` converts to float32 and `InferenceExecutionContext` uploads those of a graph. See the [CPU-GPU IO map](GPU-CPU-IO-Map.md) |
| Sharing a `cl_mem` between two queues | `GpuResourceManager::hand_over_shared` | Compute writes and compute reads only. The host waits for nothing |
| Choosing the queue, and keeping a long compute job from stalling the frame | `compute_isolated` on the context or recording, and `GpuDispatchRecorder::set_host_consumed` | `set_host_consumed` marks results that only the host reads, so rendering does not wait on that submission |

The five steps below, and what each replaces:

```mermaid
flowchart LR
    S1["Step 1: the shader<br/>GLSL, or a ShaderSpec<br/><i>replaces the kernel source</i>"] --> S2["Step 2: configure<br/>GpuComputeConfig, ShaderExecutionContext<br/><i>replaces context, program, build</i>"]
    S2 --> S3["Step 3: bind<br/>input, output, in_out, push<br/><i>replaces clSetKernelArg</i>"]
    S3 --> S4["Step 4: execute<br/>execute, or dispatch_async<br/><i>replaces enqueue and finish</i>"]
    S4 --> S5["Step 5: read<br/>result.data, read_output, collect_result<br/><i>replaces clEnqueueReadBuffer</i>"]
```


---

## Step 1: Write the shader in GLSL

Yantra uses Vulkan-style GLSL compute shaders compiled to SPIR-V. All buffer bindings use `set = 0`. Small per-dispatch scalars go in push constants.

**OpenCL kernel:**
```opencl
__kernel void multiply(__global float* in, __global float* out, float scale, uint n) {
    uint idx = get_global_id(0);
    if (idx < n) out[idx] = in[idx] * scale;
}
```

**Yantra GLSL (`multiply.comp`):**
```glsl
#version 450
layout(local_size_x = 256) in;

layout(set = 0, binding = 0) readonly  buffer InBuf  { float data[]; } in_buf;
layout(set = 0, binding = 1) writeonly buffer OutBuf { float data[]; } out_buf;

layout(push_constant) uniform PC {
    float scale;
    uint  n;
} pc;

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= pc.n) return;
    out_buf.data[idx] = in_buf.data[idx] * pc.scale;
}
```

Key substitutions:

- `__global` becomes `layout(set=0, binding=N) buffer`.
- `get_global_id(0)` becomes `gl_GlobalInvocationID.x`.
- Kernel scalar arguments become push constant fields.

### Other ways to create the shader

A `.comp` file is one of four routes to a compiled shader. `ShaderFoundry::load_shader` returns a `ShaderID` for all of them, and an executor can take that ID directly through `GpuComputeConfig::shader_id`, which wins over `shader_path` when both are set.

| Route | You write | Compiled with |
|---|---|---|
| GLSL file | `foo.comp` (`.spv` also loads) | `shaderc`, or loaded as-is for `.spv` |
| GLSL source string | `foundry.load_shader("#version 460 ...", ShaderStage::COMPUTE)` | `shaderc` |
| `ShaderSpec` with a `KernelOp` | A declarative description: bindings, push constants, a named operation | SPIR-V assembly via SPIRV-Tools, no GLSL involved |
| `ShaderSpec` with `MF_KERNEL` | The same description plus a C++-looking lambda body | Generated GLSL, then `shaderc` |

**A shader name is a path, so the search order applies.** A bare filename is resolved against the project and working-directory shader folders first, then the library's. A project shader of the same name overrides a shipped one, with a warning. Use `add_include_directory` and `add_define` on the foundry for `#include` paths and preprocessor definitions, and `hot_reload` to recompile a file.

**Several kernels in one file.** As with `clCreateKernel(program, "name")`, you can name the function to start at: `foundry.load_shader("kernels.spv", ShaderStage::COMPUTE, "blur")`, or `GpuComputeConfig::entry_point`. SPIR-V made from HLSL or Slang holds them by name. A GLSL source with no `main` works too, with one workgroup size and one push constant block for all of its functions.

For drawing, a shader in a `RenderConfig` is a file name, or a name and a function: `.fragment_shader = { "ribbons.spv", "shade_wet" }`. The setters of `RenderProcessor` take the same.

#### ShaderSpec: shaders without GLSL

`ShaderSpec` is a plain value type that describes a compute shader. `ShaderFoundry::load_shader(spec)` generates, compiles and caches it by content hash, so the same spec returns the same `ShaderID` at no cost. The result is always a compute shader with entry point `main`. It is the closest thing to OpenCL's built-in functions: you name the operation instead of writing the kernel.

```cpp
using namespace Portal::Graphics;

auto spec = ShaderSpec::Assemble {}
    .ssbo("sig", BindingDirection::InOut, Kakshya::GpuDataFormat::FLOAT32)
    .pc("gain")
    .pc("offset")
    .op(KernelOp::ScaleOffset)
    .build();
```

The builder takes:

- **`ssbo(name, direction, format)`** for a storage buffer, **`texture(name)`** for a sampled image and **`storage_image(name, direction)`** for a storage image. Bindings are numbered in declaration order.
- **`pc(name)`** or **`pc(name, format)`** for a push constant field. The default format is float, and fields are consumed in declaration order as operands.
- **`tmpl(KernelTemplate)`** for the shape of the kernel: `Elementwise` (the default), `Reduction`, `Stencil`, `GeometryEmit`, `BitonicSort`, `Convolve2D`, `Scan`, `SegmentedReduction` (word-pair doubles, one workgroup per segment) `FFT` (radix-2 transform of word-pair doubles, one workgroup per window), `LaggedPair` (a pairwise map summed over a window for a range of lags, the autocorrelation pass), `WordPairMap` (one exactly rounded double operation per element) or `SegmentedArgMax` (the maximum of each segment and its index). The word-pair templates use `points`, `spectrum` and `descriptors` (`FFT`), `map` (`SegmentedReduction`), `pair_map` and `centred` (`LaggedPair`) and `word_op` (`WordPairMap`) on the builder.
- **`op(KernelOp)`** for the operation. The families are arithmetic (`Scale`, `ScaleOffset`, `Fma`, `Clip`, `Abs`, `Sqrt`, ...), transcendental (`Sin`, `Exp`, `Log`, `Tanh`, ...), two-buffer (`Add`, `Multiply`, `Mix`, `Pow`, `SmoothStep`, ...), reductions and scans (`Sum`, `Max`, `MaxIndex`, `ScanSum`), image operations (`CompareGE`, `ChannelDot`, ...) and the stencil blend `WeightedBlend`.
- **`workgroup(x, y, z)`** to override the default `{ 256, 1, 1 }`.

To run a spec through an executor, `Yantra/Executors/ShaderSpecBinding.hpp` derives both halves for you, so the executor's binding indices always match the spec:

```cpp
auto cfg      = config_from_spec(spec);
auto bindings = bindings_from_spec(spec);

auto exec = std::make_shared<ShaderExecutionContext<>>(cfg, bindings);
```

`config_from_spec` loads the shader and fills in `shader_id`, `workgroup_size` and `push_constant_size`.

#### ShaderSpec with MF_KERNEL: your own body

When no named operation fits, supply the kernel body as a lambda. `MF_KERNEL` captures the lambda's text. It is never executed as C++, and its body is placed into generated GLSL.

```cpp
auto spec = ShaderSpec::Assemble {}
    .ssbo("sig", BindingDirection::InOut, Kakshya::GpuDataFormat::FLOAT32)
    .pc("gain")
    .kernel(MF_KERNEL([](float* sig, float gain, uint32_t i) {
        sig[i] = sig[i] * gain;
    }))
    .build();
```

The lambda parameter names must match the declared bindings first, then the push constant fields, in declaration order. An optional trailing `uint32_t i` is the invocation index. When a kernel is set, `op` is ignored. `.function(return_type, name, params, body)` adds helper functions before `main()`, and needs a kernel because only the GLSL path supports them.

#### Choosing a route

- A shader you will read, edit and keep in version control is a `.comp` file.
- A pointwise, reduction or scan operation that already has a `KernelOp` is a `ShaderSpec`. It needs no GLSL.
- A short custom body over a few buffers is `MF_KERNEL`.
- Anything that needs shared-memory choreography beyond the built-in templates belongs in a `.comp` file.

```mermaid
flowchart TD
    D{"What are you writing?"}
    D -- "a shader to read, edit and keep" --> F[".comp file"]
    D -- "shared memory beyond the built-in templates" --> F
    D -- "a GLSL string built in code" --> G["load_shader with a source string"]
    D -- "a pointwise, reduction or scan that has a KernelOp" --> SP["ShaderSpec with op"]
    D -- "a short custom body over a few buffers" --> MK["ShaderSpec with MF_KERNEL"]

    F --> SC["shaderc"]
    G --> SC
    SP --> ASM["SPIR-V assembly<br/>no GLSL involved"]
    MK --> GL["generated GLSL"] --> SC
    SC --> ID["ShaderID<br/>cached by content"]
    ASM --> ID
    ID --> CFG["GpuComputeConfig::shader_id"]
```


---

## Step 2: Configure the executor

`GpuComputeConfig` and `ShaderExecutionContext` replace `clCreateContext`, `clCreateProgramWithSource` and `clBuildProgram`. The engine initialises the GPU context, so you never manage a device or queue.

```cpp
#include <MayaFlux/Yantra/Executors/ShaderExecutionContext.hpp>

GpuComputeConfig cfg;
cfg.shader_path        = "multiply.comp";
cfg.workgroup_size     = { 256, 1, 1 };
cfg.push_constant_size = sizeof(MyPC);

auto exec = std::make_shared<ShaderExecutionContext<>>(cfg);
```

---

## Step 3: Bind buffers

The fluent binding API replaces `clSetKernelArg`. Indices increment sequentially unless you give one explicitly.

```cpp
std::vector<float> input_data = ...;

struct MyPC { float scale; uint32_t n; } pc { 2.0f, (uint32_t)input_data.size() };

exec->input(input_data, GpuBufferBinding::ElementType::FLOAT32)
     .output(input_data.size() * sizeof(float), GpuBufferBinding::ElementType::FLOAT32)
     .push(pc);
```

`ElementType` controls how the staging layer interprets the data before upload: `FLOAT32`, `UINT32`, `INT32`, `PASSTHROUGH`, `IMAGE_STORAGE`, `IMAGE_SAMPLED`, `VEC2_U32` and `FLOAT64`. `VEC2_U32` stages each double as two 32-bit words, which is how doubles reach a device without `shaderFloat64`. `FLOAT64` is a raw double binding. There is no `ElementType` for `vec3` or `vec4`. For `glm::vec3` positions or other structured types, use `PASSTHROUGH` and pre-stage the raw bytes directly to bypass the double-conversion path.

For in-place modification, replace an `input` and `output` pair with `in_out`:

```cpp
exec->in_out(data, GpuBufferBinding::ElementType::FLOAT32);
```

---

## Step 4: Execute

The default `ShaderExecutionContext<>` takes and returns a `DataIO`, which is a `Datum` of `DataVariant`s.

**Synchronous** (replaces `clEnqueueNDRangeKernel` plus `clFinish`):

```cpp
DataIO input_datum(std::vector<Kakshya::DataVariant> { std::move(input_data) });
auto result = exec->execute(input_datum, ExecutionContext {});
```

`execute()` handles staging, dispatch sizing from the element count, submission and readback in one call.

**Asynchronous** (replaces enqueue plus event polling):

```cpp
auto& relay = Portal::Graphics::get_command_relay();

const auto point = exec->dispatch_async(input_datum);
// ... do other work ...
relay.wait_for(point);

auto raw = exec->collect_result();
```

`relay.is_complete(point)` asks without waiting. There is nothing to release. An empty point means that nothing was submitted, and it counts as complete, so test the point itself to tell the two apart.

```mermaid
flowchart LR
    A["dispatch_async(datum)"] --> B["TimelinePoint"]
    B --> C{"is_complete?"}
    C -- "no, do other work" --> C
    C -- yes --> D["collect_result()"]
```


---

## Step 5: Read results

After `execute()`, the primary output is `result.data[0]`, a `DataVariant`. Float, `uint8`, `uint16` and `uint32` input comes back in its native vector type. Anything else comes back as `std::vector<double>`.

```cpp
auto floats = std::get<std::vector<float>>(result.data[0]);
```

Auxiliary output bindings, when you declare several output buffers:

```cpp
auto edge_data = ShaderExecutionContext<>::read_output<float>(result, 2);
auto count     = ShaderExecutionContext<>::read_output<uint32_t>(result, 3)[0];
```

After `dispatch_async`, `collect_result()` returns a `GpuChannelResult` instead: `raw.primary` is the primary output as floats and `raw.aux[binding]` is the raw bytes of an auxiliary output. `read_output` applies to the `Datum` that `execute()` returns, not to this struct.

---

## Pattern translations

### In-place modification

```opencl
// OpenCL: same cl_mem as both input and output
clSetKernelArg(kernel, 0, sizeof(cl_mem), &buf);
```

```cpp
// Yantra:
exec->in_out(data, GpuBufferBinding::ElementType::FLOAT32);
```

### Multiple kernels in sequence

```opencl
// OpenCL: manual event chain
clEnqueueNDRangeKernel(queue, kernel_a, ..., nullptr, nullptr, &event_a);
clEnqueueNDRangeKernel(queue, kernel_b, ..., 1, &event_a, &event_b);
```

```cpp
// Yantra: ComputationPipeline (sequential, fixed order)
auto pipeline = std::make_shared<ComputationPipeline<>>();
// GpuTransformer takes the configured executor for its pass
pipeline->add_operation(std::make_shared<GpuTransformer<>>(pass_a_exec), "pass_a")
         .add_operation(std::make_shared<GpuTransformer<>>(pass_b_exec), "pass_b");
auto result = pipeline->process(input, ExecutionContext {});

// Or: ComputeMatrix fluent chain (composable, async-capable)
auto result = matrix->with(input)
                     .then<PassAOp>("pass_a")
                     .then<PassBOp>("pass_b")
                     .to_io();
```

When the passes are different shaders that should run back to back on one executor, with barriers between them, use `GpuDispatchCore::record_stages`. It takes a list of `DependencyStage`s, each with its own `GpuComputeConfig` and a `stage_fn` that sets up bindings, data and push constants. Every stage is followed by a barrier, so each sees the writes of the stages before it. Workgroup counts come from `explicit_groups`, or from `indirect_groups` when an earlier stage writes them on the GPU. With a recording attached, the stages join it; otherwise each is submitted and awaited on its own.

```mermaid
flowchart TD
    Q{"More than one dispatch?"}
    Q -- "the same shader, new arguments each pass" --> MP["set_multipass(count, updater)<br/>batched through dispatch_batched"]
    MP -- "workgroup count written by the GPU" --> CI["CHAINED_INDIRECT"]
    Q -- "different shaders on one executor,<br/>barriers between them" --> DEP["record_stages<br/>a list of DependencyStage"]
    Q -- "separate operations, each with its own result" --> OPS{"Shape?"}
    OPS -- "fixed order" --> CP["ComputationPipeline"]
    OPS -- "composable, or async with a callback" --> CM["ComputeMatrix fluent chain, with_async"]
```


### Multi-pass dispatch (such as bitonic sort)

```opencl
// OpenCL: loop over clEnqueueNDRangeKernel with updated kernel args
for (uint32_t pass = 0; pass < n_passes; ++pass) {
    clSetKernelArg(kernel, 0, sizeof(uint32_t), &pass);
    clEnqueueNDRangeKernel(queue, kernel, ...);
}
```

```cpp
// Yantra: set_multipass on the executor
exec->in_out(data, GpuBufferBinding::ElementType::FLOAT32)
     .set_multipass(n_passes, [](uint32_t pass, void* pc_ptr) {
         static_cast<MyPC*>(pc_ptr)->pass_index = pass;
     });
auto result = exec->execute(input_datum, ExecutionContext {});
```

`set_multipass` switches the context to `ExecutionMode::CHAINED`, which dispatches through `GpuResourceManager::dispatch_batched`. Passes are grouped according to `ChainedParams::passes_per_batch` rather than issued one at a time from your loop. `CHAINED_INDIRECT` is the variant where a GPU-written buffer of `INDIRECT` usage supplies the workgroup count for each pass, so the GPU can decide how much work the next pass does.

### Image processing

```opencl
// OpenCL: cl_image2D creation, image kernel args, explicit format
cl_image_format fmt = { CL_RGBA, CL_FLOAT };
cl_mem img_in  = clCreateImage2D(ctx, CL_MEM_READ_ONLY, &fmt, w, h, 0, nullptr, &err);
cl_mem img_out = clCreateImage2D(ctx, CL_MEM_WRITE_ONLY, &fmt, w, h, 0, nullptr, &err);
```

```cpp
// Yantra: TextureExecutionContext manages VkImage lifecycle
TextureExecutionContext tex_ctx(
    GpuComputeConfig { "image_pass.comp", { 16, 16, 1 }, sizeof(MyPC) },
    Portal::Graphics::ImageFormat::RGBA8);

tex_ctx.stage_container(my_texture_container, /*layer=*/0);
auto result = tex_ctx.execute(DataIO {}, ExecutionContext {});
// result.container holds the output TextureContainer
```

Binding 0 is the output storage image and the input sampled image lands at `image_binding` (default 1). `OutputMode::IMAGE` keeps the result on the GPU for the next shader instead of downloading it.

### Processing a sub-range

OpenCL passes an offset and a count as kernel arguments and does the arithmetic itself. Yantra carries slice intent on the data instead. A `Region` such as `Region::time_span(1000, 2000)` describes the slice, a `Datum<Region>` (`RegionIO`) or a `RegionGroup` carries it between operations, and a container-backed `Datum` keeps the source it points into. Operations that work on regions are covered in the [Yantra Compute Guide](GPGPU-Guide.md). A raw executor, by contrast, sizes its dispatch from the element count of what you give it, so a sub-range there means giving it the sub-range.

---

## Before you write a kernel

Most OpenCL code is a kernel written because the library did not have it. Yantra is built the other way round: a large set of operations exists, each with typed configuration and a mode enum, and a kernel of your own is the last resort. Look here first. The lists below are the members of the enums today.

Each operation declares where it can run (`targets::cpu`, `targets::vulkan`). A class with a `Gpu` prefix is the Vulkan candidate for a CPU class and takes the same config. A grammar or a matrix chooses between them by fitness, so the choice is not made at the call site.

| The kernel you would write | Operation | Modes in the config | Runs on |
|---|---|---|---|
| Pointwise map: scale, offset, pow, log, exp, trig, polynomial | `MathematicalTransformer` | `GAIN`, `OFFSET`, `POWER`, `LOGARITHMIC`, `EXPONENTIAL`, `TRIGONOMETRIC`, `QUANTIZE`, `NORMALIZE`, `POLYNOMIAL` | CPU. For the device use a `KernelOp` in a `ShaderSpec`, or `GpuTransformer` |
| Reduction and statistics | `StatisticalAnalyzer` | `MEAN`, `VARIANCE`, `STD_DEV`, `SKEWNESS`, `KURTOSIS`, `MIN`, `MAX`, `MEDIAN`, `RANGE`, `PERCENTILE`, `MODE`, `MAD`, `CV`, `SUM`, `COUNT`, `ENTROPY`, `ZSCORE` | CPU |
| Energy per window | `EnergyAnalyzer`, `GpuEnergyAnalyzer` | `RMS`, `PEAK`, `SPECTRAL`, `ZERO_CROSSING`, `HARMONIC`, `POWER`, `DYNAMIC_RANGE` | CPU and Vulkan |
| One reduction per segment, and arg max | `SegmentedReductionContext`, `SegmentedArgMax` | `Sum`, `Max`, `Min`, and the first maximum with its index | Vulkan, exact in double |
| Time-domain descriptors per window | `WaveformAnalyzer` | `LEVEL`, `CROSSING_RATE`, `PERIODICITY`, `PERIOD`, `FREQUENCY`, `PEAK`, `DC_OFFSET`, `CREST_FACTOR`, `HARMONICITY`, `LEVEL_CHANGE`, `PERIOD_CHANGE` | Vulkan |
| Spectral descriptors per window | `SpectralAnalyzer` | `TOTAL_POWER`, `CENTROID`, `FLUX` | Vulkan |
| Your own kernel, once per window | `WindowedKernelAnalyzer` | A GLSL body or a whole `.comp`, over one to four sequences | Vulkan |
| Sort | `BitonicSorter` for numbers, `StandardSorter` for comparisons, `RegionKeySorter` and `RegionSelector` for regions | `RegionSelector` orders, keeps, ranks by likeness or gathers by measured value | Vulkan for the bitonic sort |
| FFT of any power of two | `FftContext`, `StockhamFft`, `SpectralChain` | Batched windows, complex, power or projected output, inverse | Vulkan, in doubles on word pairs |
| Spectral edit and resynthesis | `SpectralTransformer`, `GpuSpectralTransformer` | `FREQUENCY_SHIFT`, `PITCH_SHIFT`, `SPECTRAL_FILTER`, `HARMONIC_ENHANCE`, `SPECTRAL_GATE`, `INVERT`, `TIME_STRETCH`, `SELECTION_GAIN` | CPU and Vulkan |
| Convolution and correlation | `ConvolutionTransformer`, `GpuConvolutionTransformer`, `ConvolutionChain` | `DIRECT_CONVOLUTION`, `CROSS_CORRELATION`, `MATCHED_FILTER`, `DECONVOLUTION`, `AUTO_CORRELATION` | CPU and Vulkan |
| Time-domain edits | `TemporalTransformer` | `TIME_REVERSE`, `TIME_STRETCH`, `DELAY`, `FADE_IN_OUT`, `SLICE`, `INTERPOLATE`, `PITCH_SYNCHRONOUS` | CPU |
| Find the interesting parts | `FeatureExtractor`, `GpuFeatureExtractor` | `HIGH_ENERGY_DATA`, `PEAK_DATA`, `OUTLIER_DATA`, `HIGH_SPECTRAL_DATA`, `ABOVE_MEAN_DATA`, `OVERLAPPING_WINDOWS`, `ZERO_CROSSING_DATA`, `SILENCE_DATA`, `ONSET_DATA`, `ONSET_PIECES`, `QUIET_PIECES` | CPU and Vulkan |
| Hysteresis thresholding of a score sequence | `IntervalExtractor` | Minimum run and gap, padding, a maximum run, a gate | Vulkan, as a stream |
| Exact double arithmetic with no `cl_khr_fp64` | `WordPairMap`, `LaggedPair`, `OverlapAdd`, `ComplexMultiplyAccumulate` | One exactly rounded operation per element, lagged sums, weighted overlap add | Vulkan |
| Image filters, edges, morphology, labelling, flow | `VisionAnalyzer` over a `VisionSequence` | `VisionOp`: `RgbaToGray`, `RgbaToHsv`, `GrayToRgba`, `Downsample2x`, `Threshold`, `ThresholdAdaptive`, `ThresholdOtsu`, `NormalizeInplace`, `NormalizeRange`, `GaussianBlur`, `FilterSeparable`, `Sobel`, `Scharr`, `Canny`, `Erode`, `Dilate`, `Open`, `Close`, `MorphGradient`, `ConnectedComponents`, `FindContours`, `HarrisResponse`, `ExtractPeaks`, `TrackKeypoints`, `Snapshot`, `OpticalFlowDense`, `Confine` | Vulkan, through `VisionGpuExecutor` |
| What to take from an image result | `VisionExtractor` | `Crop`, `Sample`, `Patches`, `Crops`, `SampleRegions`, `SamplePoints`, `Silhouettes`, `Equalize`, `Expose`, `Edges`, `MotionMask`, `Annotate`, `SelectElement` | Vulkan |
| Neural network layers | `TensorKernels`: `nn_conv1d`, `nn_conv1d_grouped`, `nn_conv2d`, `nn_linear`, `nn_recurrent`, attention (scores, mix, tiled forms), `nn_deform_attention`, `nn_softmax`, `nn_normalize`, `nn_max_pool`, `nn_resize`, `nn_pixel_shuffle` and more | Layer descriptions and push layouts in `Layers.hpp` and `Layouts.hpp`, run by the stages in `Stages.hpp` | Vulkan, float32 |
| Whole networks | `SileroVadModel`, `HubertPhonemeModel`, `SwiftF0Model`, `DinoV2Model`, `VitPoseModel`, `TrackOnModel`, with `VadAnalyzer`, `PhonemeAnalyzer`, `PitchAnalyzer`, `PoseAnalyzer` and the speech extractors on top | Weights come from a file the config names | Vulkan |
| Granular synthesis | `Granular::Grains` over `GrainSorter`, `ScatterTransformer`, `ContourTransformer` | `GrainOrder`, `ScatterQuantity`, `ContourQuantity` | CPU |

Three points matter when you move from OpenCL.

- **Operations are found by name and by config, not by function.** `OperationRegistry` connects an enum vocabulary, a config struct and an implementation, and `make_default_registry()` holds the built-in ones. The model operations and Granular's are added to a registry on request, so a program that does not use them does not carry them.
- **The fluent chain and the grammar compose them.** `ComputeMatrix` chains operations, a `ComputationGrammar` chooses among them by rule and fitness, and `FluentExecutor` chains any executor. A multi-kernel OpenCL pipeline is usually one of these and no kernel at all.
- **Your own kernel still has a place.** `WindowedKernelAnalyzer` runs a body you supply over every window. `FunctionalOperation` wraps a callable as an operation for a one-off idea. A `ShaderSpec` or a `.comp` file, as in the steps above, is the escape hatch when none of this fits.

---

## Raw GPU access: below the Yantra layer

Yantra's executor API assumes data flows through `Datum` and that you want staging, dispatch sizing and readback managed for you. When that does not fit, MayaFlux exposes two lower levels. Reach for them for custom struct layouts, outputs that never come back to the CPU, geometry written straight into a vertex buffer, or dispatch tightly coupled to the frame loop.

### ComputeProcessor: buffer-attached compute

`ComputeProcessor` (in `MayaFlux::Buffers`) extends `ShaderProcessor` and attaches to a `VKBuffer` as a processor in a `BufferProcessingChain`. It owns a compute pipeline, a descriptor set layout and the dispatch logic. Bindings are declared by name in `ShaderConfig::bindings` and resolved against named `VKBuffer`s. The descriptor set is rebuilt when a buffer or binding changes, and dispatch is triggered by the chain's process cycle instead of a `Datum` call.

This is the right level when the compute output is the buffer's own content: the GPU writes into the vertex buffer directly, with no readback and no `Datum` envelope. `SDFMeshProcessor` is the canonical example.

- It dispatches `mc_emit.comp`, which writes triangle vertices directly into a `Usage::VERTEX` buffer.
- It then reads back only the atomic vertex counter, from a host-visible buffer, to learn the vertex count.
- The corner grid it reads is either evaluated on the CPU (`Kinesis::SpatialField`) or, in GPU-field mode, by `SDFFieldProcessor` running as a preprocessor on the GPU.
- Either way, no CPU copy of vertex data exists.

```cpp
// SDFMeshProcessor bindings, declared once at construction:
m_config.bindings["sdf_grid"]   = ShaderBinding(0, 0, vk::DescriptorType::eStorageBuffer);
m_config.bindings["edge_table"] = ShaderBinding(0, 1, vk::DescriptorType::eStorageBuffer);
m_config.bindings["tri_table"]  = ShaderBinding(0, 2, vk::DescriptorType::eStorageBuffer);
m_config.bindings["vertices"]   = ShaderBinding(0, 3, vk::DescriptorType::eStorageBuffer);
m_config.bindings["counter"]    = ShaderBinding(0, 4, vk::DescriptorType::eStorageBuffer);

set_dispatch_mode(ShaderDispatchConfig::DispatchMode::MANUAL);
```

For a custom processor, subclass `ComputeProcessor` and configure it in the constructor:

```cpp
class MyFieldProcessor : public ComputeProcessor {
public:
    MyFieldProcessor()
        : ComputeProcessor("my_field.comp", 64)
    {
        m_config.push_constant_size = sizeof(MyPC);
        m_config.bindings["input_ssbo"]  = ShaderBinding(0, 0, vk::DescriptorType::eStorageBuffer);
        m_config.bindings["output_ssbo"] = ShaderBinding(0, 1, vk::DescriptorType::eStorageBuffer);
        set_workgroup_size(64, 1, 1);
        set_dispatch_mode(ShaderDispatchConfig::DispatchMode::ELEMENT_COUNT);
    }

protected:
    std::array<uint32_t, 3> calculate_dispatch_size(
        const std::shared_ptr<VKBuffer>& buffer) override
    {
        auto n = buffer->get_dimensions()[0].size;
        return { (uint32_t)((n + 63) / 64), 1, 1 };
    }
};

auto processor = std::make_shared<MyFieldProcessor>();
processor->bind_buffer("input_ssbo",  input_vk_buf);
processor->bind_buffer("output_ssbo", output_vk_buf);
output_vk_buf->set_default_processor(processor);
```

`calculate_dispatch_size` is the override point for a 3D grid, a custom stride or any sizing that is not the element count. The default `ELEMENT_COUNT` mode derives its count from `get_dimensions()[0].size`.

`DescriptorBindingsProcessor` goes further. It binds node outputs (scalar, vector, matrix or structured) directly to UBO and SSBO descriptors, so node graph values reach shader uniforms every frame with no manual staging.

```cpp
using Portal::Graphics::DescriptorRole;

auto dbp = std::make_shared<DescriptorBindingsProcessor>(shader_config);
dbp->bind_scalar_node("freq",     freq_node,     "params",    0, DescriptorRole::UNIFORM);
dbp->bind_vector_node("spectrum", spectrum_node, "spec_data", 0, DescriptorRole::STORAGE);
```

Dispatch modes available on `ComputeProcessor`:

| Mode | Behaviour |
|---|---|
| `ELEMENT_COUNT` | Groups = ceil(element count / workgroup_x). The default. |
| `BUFFER_SIZE` | Groups = ceil(byte size / workgroup_x). |
| `MANUAL` | Fixed group counts set with `set_manual_dispatch(x, y, z)`. |
| `CUSTOM` | A lambda: `(shared_ptr<VKBuffer>) -> array<uint32_t, 3>`. |

### ComputePress: raw Vulkan compute

`Portal::Graphics::ComputePress` is the compute-specific command layer. It records into `CommandRelay` command buffers and handles pipeline creation (including auto-reflection from SPIR-V), descriptor set allocation, push constant upload, and `vkCmdDispatch` and `vkCmdDispatchIndirect`. Use it for full control over command recording, barriers, or indirect dispatch driven by a GPU-side buffer.

```cpp
#include <MayaFlux/Portal/Graphics/ComputePress.hpp>

using namespace Portal::Graphics;

auto& press   = get_compute_press();
auto& foundry = get_shader_foundry();
auto& relay   = get_command_relay();

// Create a pipeline with an explicit descriptor layout:
auto shader_id   = foundry.load_shader("my_kernel.comp");
auto pipeline_id = press.create_pipeline(
    shader_id,
    { { DescriptorBindingInfo { .set = 0, .binding = 0, .type = vk::DescriptorType::eStorageBuffer },
        DescriptorBindingInfo { .set = 0, .binding = 1, .type = vk::DescriptorType::eStorageBuffer } } },
    sizeof(MyPC));

// Or auto-reflect from SPIR-V:
auto pipeline_id = press.create_pipeline_auto(shader_id, sizeof(MyPC));

// Allocate descriptors for this pipeline:
auto ds_ids = press.allocate_pipeline_descriptors(pipeline_id);

// Point them at real buffers:
foundry.update_descriptor_buffer(ds_ids[0], 0, vk::DescriptorType::eStorageBuffer,
    input_vk_buf->get_buffer(), 0, input_vk_buf->get_size());
foundry.update_descriptor_buffer(ds_ids[0], 1, vk::DescriptorType::eStorageBuffer,
    output_vk_buf->get_buffer(), 0, output_vk_buf->get_size());

// Record and dispatch:
auto cmd_id = relay.begin_commands(CommandRelay::CommandBufferType::COMPUTE);

MyPC pc { .n_elements = count, .scale = 2.0f };
press.bind_all(cmd_id, pipeline_id, ds_ids, &pc, sizeof(pc));
press.dispatch(cmd_id, (count + 255) / 256, 1, 1);

relay.submit_and_wait(cmd_id);
```

`bind_all()` chains `bind_pipeline`, `bind_descriptor_sets` and `push_constants` in one call. `dispatch_indirect` takes its dimensions from a GPU-side buffer. `update_descriptor_buffers` writes several slots in one Vulkan call, and `record_sequence` records several pipeline dispatches into one open command buffer with a barrier between consecutive stages. For work that should not block, `submit_async` returns a point, as `dispatch_async` does.

### Which level to use

| Situation | Level |
|---|---|
| Data in a `Datum`, result back to the CPU or into a container | Yantra `ShaderExecutionContext` |
| Output stays GPU-resident in a `VKBuffer` (vertex data, field buffers) | `ComputeProcessor` subclass |
| Node outputs must drive shader uniforms every frame | `DescriptorBindingsProcessor` |
| Full command control, indirect dispatch, or barriers between passes | `ComputePress` directly |

The levels are not isolated. A `ComputeProcessor` can share `VKBuffer`s with a Yantra executor that reads them back into a `Datum` for analysis. A `ComputePress` dispatch can write into a buffer that a `GraphicsRoutine` binds as a vertex input in the same frame. The infrastructure is shared and only the abstraction level differs.

```mermaid
flowchart TD
    Y["Yantra executor<br/>GpuResourceManager"] --> CP["ComputePress"]
    P["ComputeProcessor<br/>on a VKBuffer"] --> CP
    D["direct calls"] --> CP
    CP --> SF["ShaderFoundry, CommandRelay, Vulkan"]
```


For how data moves between the CPU and GPU at each level, see the [CPU-GPU IO map](GPU-CPU-IO-Map.md).

---

## What Yantra does not replace

Yantra is not limited to offline work. The stream models (`SileroVadModel`, `HubertPhonemeModel`, `SwiftF0Model`) keep state between calls and run without blocking, and `VisionWorkflow` can run a vision query over a live stream and deliver each frame's extraction to a buffer or a container. What Yantra does not do is decide when. It does not schedule itself against the audio callback or the frame clock. It does not cover:

- **Dispatch timing.** A scheduled coroutine, a `GraphicsRoutine` or a `GpuComputeNode` decides when work is submitted. Yantra's calls are made from there. A call that waits on a fence, such as a synchronous `execute()` or a whole-recording extractor, must not run on the audio thread.

- **Rendering pipelines.** The graphics side is `Portal::Graphics` with `RenderFlow`, vertex and fragment shaders, and the buffer rendering subsystem.

- **Per-cycle buffer processing as the main path.** For a shader that runs against a buffer every audio block or frame and never reads back, use a `ComputeProcessor` on a `VKBuffer` (above). Yantra's executors read back by default.

Yantra's data types (`Datum`, containers, `DataVariant`, tensors) cross between these layers freely. See the [CPU-GPU IO map](GPU-CPU-IO-Map.md) for how each one reaches the device.
