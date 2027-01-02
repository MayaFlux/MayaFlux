# IO in MayaFlux

How files come into MayaFlux and how data goes back out. This guide covers the `IO` module: what formats it reads and writes, what each call returns, and which thread does the work. For how GPU data reaches the CPU at all, see the [CPU-GPU IO map](GPU-CPU-IO-Map.md). This guide starts where that one stops.

Everything here was read from the headers and `.cpp` files of `src/MayaFlux/IO`. Snippets were not compiled.

## Two ways in

| Surface | Use it for | Threading |
|---|---|---|
| `IO::IOManager` | The normal route. It owns readers, writers, captures and the save queue, and it wires loaded data into buffers. Reach it with `get_io_manager()` from `API/Depot.hpp`. | Loads run on the caller. Every `save_*` returns once the work is queued. |
| Free functions in `IO` (`save_image`, `download_image`, `save_volume`, `save_mesh`) | Shutdown flushes, tests, tools that have no `IOManager`. | Synchronous. The call returns when the file is written. |
| `API/Depot.hpp` (`save_image`, `save_mesh`, `save_volume`, `save_spatial`, `save_composite`, `save_audio`) | A file dialog in front of the same calls. | The dialog blocks until the user confirms or cancels. |

## What each format family reads and writes

Extensions below come from the registered readers and writers, not from the file headers.

| Family | Reads | Writes | Notes |
|---|---|---|---|
| Sound | Any container FFmpeg opens (`SoundFileReader`) | `SoundFileWriter`, codec by `AVCodecID` or `SoundWriteOptions` | `load_audio`, `load_audio_bounded`, `create_writer`, `write`, `capture_output` |
| Video | `VideoFileReader` through FFmpeg | `VideoFileWriter` | `load_video` can also extract the audio half. Cameras come in through `open_camera` |
| Image | png, jpg, jpeg, bmp, tga, psd, gif, hdr, pnm, ppm, pgm, webp, tif, tiff, dds, ktx2, exr | `FFmpegImageWriter` for every extension the build's FFmpeg can encode, `EXRWriter` for exr | Decoding goes through FFmpeg. stb is no longer used. DDS and KTX2 can stay block compressed through to the GPU |
| Model | gltf, glb, obj, fbx, ply, stl, dae, 3ds, x3d, blend (`ModelReader`) | dae, obj, stl, ply, 3ds, gltf, glb, fbx, x3d, json (`AssimpModelWriter`); abc (`AlembicModelWriter`) | Into a `MeshAssemblyContainer` carrying the node tree, materials, skins and animation. Alembic archives are read as spatial streams, below |
| Spatial | Alembic archives (`SpatialReader`) | `SpatialCapture`, `save_spatial_snapshot` | Meshes, cameras and assemblies as sequences of frames |
| Volume | OpenVDB `.vdb` (`VolumeReader`), single files or numbered sequences | `VDBWriter` | Files are read and written whole |
| Tensors | safetensors, npy, npz, and PyTorch `pt`, `pth`, `ckpt`, `pt2` | `save_tensors` for the formats that have a writer | See Tensors below |
| Composite | xml, csv, tsv | `XmlWriter`, `DelimitedTextWriter` | Rows and hierarchies bound to described records |

A format is added by registering a reader or writer with the matching registry (`FileReaderRegistry`, `ImageWriterRegistry`, `ModelWriterRegistry`, `TensorFormatRegistry`). Nothing else changes.

## Loading

```cpp
auto io = get_io_manager();

auto sound   = io->load_audio("take.wav");
auto video   = io->load_video("clip.mp4");
auto picture = io->load_image("photo.exr");
auto meshes  = io->load_mesh("scene.glb");
auto net     = io->load_mesh_network("scene.glb");
auto volume  = io->load_volume("smoke.vdb");
```

- `load_audio_bounded(path, max_frames, truncate)` refuses a longer file, or cuts it when `truncate` is true.
- `load_image(path, options, region)` decodes with explicit channels and encoding through `ImageDecodeOptions`, and can crop to a `Kakshya::Region`.
- `load_mesh` returns one `MeshBuffer` per mesh with `setup_processors()` done. `setup_rendering()` is yours. `load_mesh_network` builds a `MeshNetwork` whose slots follow the file's node tree. A `TextureResolver` lets you supply textures the file only names.
- `load_volume` returns a seeded `VolumeGridBuffer`. Setup and simulation wiring stay with the caller.
- Loaders hand back data and wire it into buffers. They do not start anything on the audio or graphics clock.

## Tensors and model weights

Tensors are named, typed arrays. This is how network weights reach Yantra.

```cpp
auto weights = io->load_tensors("data/tensors/silero/silero_vad_16k.safetensors");

auto reader = io->open_tensor_reader("model.safetensors");
for (const auto& spec : reader->describe()) { }
auto one = reader->read("encoder.0.weight");

auto tensors = io->load_tensor_containers("features.npz");
io->save_tensors({ context.tensor(output) }, "result.safetensors");
```

- `open_tensor_reader` parses only the file's index. `describe()` and `tensor_metadata()` answer without reading tensor data, and `read(name)` loads one tensor, so a large checkpoint can be inspected and read selectively. `TensorReadOptions::names` does the same through `load_tensors`.
- `load_tensor_containers` gives each tensor in a `TensorContainer`, which operations and models take as input. `load_tensors` gives one `TensorSet`, for weights, with the file's metadata.
- `save_tensors` takes a `TensorSet` or a list of containers and writes before it returns. A container whose tensor is still on the device is read first. A container without a name is stored as `arr_0`, `arr_1` and so on, by its place in the list.
- `choose_tensors` and the free function `save_tensors` do the same through a file dialog.
- Elements come back at their native type with byte order converted to the host's.
- The format is chosen by extension, or by the `format` argument. A file that is a `torch.save` archive is recognised by content even without a `pt`, `pth` or `ckpt` extension.
- PyTorch checkpoints are read without running their pickle. Element types the reader cannot represent are reported, not dropped silently.
- `open_raw_tensor_reader(path, entries)` reads a headerless file when you supply the layout.

## Saving

Every `IOManager::save_*` returns `true` once the work is queued, or `false` at once for a null argument. The GPU download, where there is one, and the encode both run on a worker thread. This is the part earlier notes had wrong: the download does not happen on your thread.

```cpp
io->save_image(texture_buffer, "frame.png");
io->save_mesh(assembly, "scene.glb");
io->save_volume(volume, "state.vdb");
io->wait_for_pending_saves();
```

- A failure on the worker is logged through the journal, not returned. `true` means queued, not written.
- `wait_for_pending_saves()` blocks until every queued save has finished. `stop()` and `shutdown()` call it, so queued saves are not lost at exit.
- Do not call `wait_for_pending_saves()` from the audio thread.
- `save_image` takes a `VKImage`, a `TextureBuffer`, a `TextBuffer` or an `ImageData` you already hold. Only layer 0 and mip 0 are downloaded.
- `save_mesh` takes a `MeshBuffer`, `MeshData` vectors, a `MeshAssemblyContainer`, a `MeshNetwork` or a `ComputeMeshBuffer`. Mesh buffers are CPU authoritative, so there is nothing to download for them. Only `ComputeMeshBuffer` is read back from the device. `save_mesh_snapshot` takes a path pattern and writes a timestamped file.
- `save_volume` accepts a `VolumeGridBuffer` (with optional field names) or `VolumeData`. A scalar field lands as a scalar, a `vec4` stride field is gathered into `glm::vec3` and expanded again on upload. Other strides, and fields that were never declared, are skipped with an error.
- `ImageWriteOptions`, `ModelWriteOptions`, `VolumeWriteOptions` and `SoundWriteOptions` carry the per format choices.
- Tensors, composites and spatial snapshots are saved with `save_tensors`, `save_composite` and `save_spatial_snapshot`.

### Writing several files as one

`IO::StagedFileSet` writes into a staging directory and moves the set into place on `commit()`. If any `write(name, fn, error)` fails, `commit` does not publish, so a half written set never replaces a good one. Use it when files only make sense together, such as a mesh and its textures.

## Recording over time

Captures tick on the scheduler and write one file or one numbered sequence. Each returns an id for its stop call.

| Capture | Start | Stop |
|---|---|---|
| Audio output | `capture_output(path, codec or options)` | `stop_audio_capture(id)` |
| A window as video | `capture_window(window, path, fps, codec)` | `stop_video_capture(id)` or `stop_capture(window)` |
| Volume frames | `capture_volume(volume, pattern, fields, options, max_frames, frame_interval)` | `stop_volume_capture(id)` |
| Spatial sources into one Alembic archive | `capture_spatial(path, sources, max_frames, frame_interval, options)` | `stop_spatial_capture(id)` |

Stopping an audio or video capture hands the writer's close to the same save queue, so `wait_for_pending_saves()` covers it. Stopping a volume capture destroys the capture on the calling thread and does not go through that queue. `get_*_capture_ids()` lists what is running.

### Recording points and curves, and playing them back

`capture_spatial` writes what a network draws, sample after sample, into one Alembic file. Stop the capture before you open the file: the archive is finished when its last capture stops.

```cpp
auto io = get_io_manager();
auto id = io->capture_spatial("swarm.abc", { IO::make_network_geometry_source("swarm", buffer) });
// ... let it run ...
io->stop_spatial_capture(id);
```

`open_spatial` takes the same name and gives the frames back. The buffer is sized from the largest frame, and a reflow plays them.

```cpp
auto frames = io->open_spatial("swarm.abc");
auto replay = vega.RecordedGeometryBuffer(*frames->max_vertex_count(), frames->topology(),
                  Kinesis::SamplerBounds { .min = glm::vec3(-1.0F), .max = glm::vec3(1.0F) })
    | Graphics;
replay->setup_rendering({ .target_window = window });

auto reflow = create_spatial_reflow(frames, replay)
                  .course({ .in = 0.0, .out = 4.0, .edge = Kriya::CourseEdge::Loop })
                  .start();
```

Keep the reflow for as long as it should play. Its courses set speed, direction, range and looping while it runs.

**When each frame was taken** is written into the file, and it is yours to choose on both sides.

- A capture writes its real spacing, so the file plays at the speed it was recorded, here and in other programs. Pass `{ .times = Kinesis::TimeSampling::uniform(1.0) }` as the options for one second a frame, or any other sampling, evenly spaced or not. The spacing is the frame clock's: frames dropped while recording do not show in it.
- `open_spatial` uses the times in the file unless you give your own: `open_spatial("swarm.abc", "swarm", Kinesis::TimeSampling::uniform(1.0 / 30.0))`. The file is not changed.
- A file you write yourself with `IO::SpatialCache` has one second a sample unless you call `set_times` for the stream before its first sample.

A file can hold several streams, each with its own times. A network with several operators writes one stream for each, named after the source and the operator, and `open_spatial` then needs the stream's name.

## Composite files: XML and delimited text

`load_composite` and `open_composite_reader` read xml, csv and tsv into a `CompositeContainer` or row by row. The reader takes an optional `CompositeLayout`, and `batch_size` bounds how much of a large file is held. XML binds elements and attributes to described records (`DescribedRecords`, `XmlDocument`), and `XmlDocument` owns the parsed rows and hierarchy. `open_composite_writer` and `save_composite` go the other way.

## What IO does not do

- It does not stream per frame. Loads and saves are one shot. Per-frame data flow belongs to the buffer and container layers.
- `IOManager::save_*` does not report write failure through its return value.
- `MeshData` has no GPU download step except for `ComputeMeshBuffer`.
- It does not own your window. `capture_window` reads from the display service.

## Where to go next

- Getting GPU memory to the CPU in the first place: [GPU-CPU-IO-Map.md](GPU-CPU-IO-Map.md).
- What tensors become once loaded, and the models that consume them: [GPGPU-Guide.md](GPGPU-Guide.md). Running a model of your own from them: [Inference-Guide.md](Inference-Guide.md).
