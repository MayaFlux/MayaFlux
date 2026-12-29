#pragma once

#include "MayaFlux/Kakshya/Source/DynamicVideoStream.hpp"
#include "MayaFlux/Kinesis/VertexSampler.hpp"
#include "MayaFlux/Kriya/Earshot.hpp"
#include "MayaFlux/Kriya/MeshReflow.hpp"
#include "MayaFlux/Kriya/MotionReflow.hpp"
#include "MayaFlux/Kriya/SpatialReflow.hpp"
#include "MayaFlux/Kriya/VolumeReflow.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"

/**
 * @file API/Rigs.hpp
 * @brief Pre-assembled, purpose-built signal flow configurations.
 *
 * Each function in this file constructs, wires, and returns a fully built
 * pipeline object ready for immediate use. The caller receives a live rig
 * with no further assembly required: IO, buffering, scheduling, and output
 * routing are resolved internally using engine globals.
 *
 * These are convenience entry points. Direct construction of the underlying
 * types (SamplingPipeline, BufferPipeline, etc.) remains available for cases
 * that require non-default configuration before build().
 */

namespace MayaFlux {

namespace Kriya {
    class MeshAssemblyRealization;
    struct MeshAssemblyRealizedPart;
    class SamplingPipeline;
    class TapSetBuilder;
    class ChimeraBuilder;
    class BufferPipeline;
    class CaptureBuilder;
}

namespace Kakshya {
    class DynamicSoundStream;
}

namespace Buffers {
    class AudioBuffer;
    class RecordedGeometryBuffer;
    class TextureArrayBuffer;
    class VolumeGridBuffer;
}

namespace Yantra::Vision {
    class VisionWorkflow;
}

/**
 * @brief Construct a built SamplingPipeline from an audio file.
 *
 * Loads the file into a DynamicSoundStream via SoundFileReader::load_bounded,
 * constructs a SamplingPipeline with engine globals (BufferManager,
 * TaskScheduler, buffer size), calls build(), and returns the result.
 *
 * The returned sampler is ready for play() and play_continuous() calls.
 * Voice slots are allocated on demand via load().
 *
 * @param filepath    Path to the audio file (any FFmpeg-supported format).
 * @param num_samples Number of samples to load from the file (default: 48000 * 5).
 * @param truncate    Truncate stream to num_samples if true (default: true).
 * @param channel     Output channel index (default: 0).
 * @param max_dur_ms  Optional maximum duration to build the pipeline for (in milliseconds).
                      Defaults to 0 which is infinite (the pipeline will run until the sampler is destroyed).
 * @return Built SamplingPipeline, or nullptr if the file could not be loaded.
 *
 * @code
 * auto kick = MayaFlux::create_sampler("kick.wav");
 * kick->play(0, kick->slice_from_stream());
 *
 * auto pad = MayaFlux::create_sampler("pad.wav");
 * pad->load(0, pad->slice_from_stream()).speed = 0.5;
 * pad->play_continuous(0);
 * @endcode
 */
MAYAFLUX_API std::shared_ptr<Kriya::SamplingPipeline> create_sampler(
    const std::string& filepath, uint32_t num_samples = 48000 * 5, bool truncate = true,
    uint32_t channel = 0, uint64_t max_dur_ms = 0);

/**
 * @brief Construct a built SamplingPipeline from a file picked in a dialog.
 *
 * Same as the path form, with the file chosen in a native open-file dialog.
 *
 * @code
 * auto sampler = MayaFlux::create_sampler();
 * @endcode
 *
 * @return Built SamplingPipeline, or nullptr if nothing was chosen or loaded.
 */
MAYAFLUX_API std::shared_ptr<Kriya::SamplingPipeline> create_sampler(
    uint32_t num_samples = 48000 * 5, bool truncate = true,
    uint32_t channel = 0, uint64_t max_dur_ms = 0);

/**
 * @brief Construct a built SamplingPipeline from an existing DynamicSoundStream.
 *
 * Allows multiple SamplingPipeline instances to share a single loaded stream,
 * one per output channel, without re-reading the file. The stream is typically
 * obtained from a previously created sampler via get_stream(), or loaded
 * directly via get_io_manager()->load_audio_bounded().
 *
 * @code
 * auto ch0 = MayaFlux::create_sampler("res/audio.wav", 48000 * 5);
 * auto ch1 = MayaFlux::create_sampler_from_stream(ch0->get_stream(), 1);
 * auto ch2 = MayaFlux::create_sampler_from_stream(ch0->get_stream(), 2);
 * @endcode
 *
 * @param stream     Loaded DynamicSoundStream to share.
 * @param channel    Output channel index (default: 0).
 * @param max_dur_ms Optional maximum duration in milliseconds. 0 for infinite.
 * @return Built SamplingPipeline, or nullptr if stream is null.
 */
MAYAFLUX_API std::shared_ptr<Kriya::SamplingPipeline> create_sampler_from_stream(
    std::shared_ptr<Kakshya::DynamicSoundStream> stream,
    uint32_t channel = 0, uint64_t max_dur_ms = 0);

/**
 * @brief Construct one built SamplingPipeline per channel from an audio file.
 *
 * Loads the file once into a shared DynamicSoundStream, then constructs one
 * SamplingPipeline per channel. All pipelines share the same stream with no
 * redundant IO. max_channels = 0 uses all channels available in the file.
 *
 * @code
 * auto ch = MayaFlux::create_samplers("res/stereo.wav", 48000 * 5);
 * ch[0]->play(0, ch[0]->slice_from_stream());
 * ch[1]->play(0, ch[1]->slice_from_stream());
 * @endcode
 *
 * @param filepath     Path to the audio file (any FFmpeg-supported format).
 * @param num_samples  Number of samples to load (default: 48000 * 5).
 * @param truncate     Truncate stream to num_samples if true (default: true).
 * @param max_dur_ms   Optional maximum duration in milliseconds. 0 for infinite.
 * @param max_channels Maximum channels to create pipelines for. 0 = all available.
 * @return Vector of built SamplingPipelines, one per channel. Empty on load failure.
 */
MAYAFLUX_API std::vector<std::shared_ptr<Kriya::SamplingPipeline>> create_samplers(
    const std::string& filepath, uint32_t num_samples = 48000 * 5, bool truncate = true,
    uint64_t max_dur_ms = 0, uint32_t max_channels = 0);

/**
 * @brief Construct one built SamplingPipeline per channel from a file picked in a dialog.
 *
 * Same as the path form, with the file chosen in a native open-file dialog.
 *
 * @return One pipeline per channel. Empty if nothing was chosen or loaded.
 */
MAYAFLUX_API std::vector<std::shared_ptr<Kriya::SamplingPipeline>> create_samplers(
    uint32_t num_samples = 48000 * 5, bool truncate = true,
    uint64_t max_dur_ms = 0, uint32_t max_channels = 0);

/**
 * @brief Begin describing several taps that read one audio file.
 *
 * Loads the file like create_sampler and returns a builder. Each tap() adds a
 * tap with its own entry time, speed, direction, level and channel, and
 * start() plays them. Keep the resulting TapSet alive for as long as it should
 * sound.
 *
 * @code
 * auto taps = MayaFlux::create_tap_set("res/h.wav")
 *     .tap().speed(1.0)
 *     .tap().enters_after(2.0).speed(3.0 / 2.0).level(0.8)
 *     .tap().enters_after(4.0).speed(2.0).backward().level(0.6)
 *     .start();
 * @endcode
 *
 * @param filepath    Path to the audio file (any FFmpeg-supported format).
 * @param num_samples Number of samples to load from the file (default: 48000 * 5).
 * @param truncate    Truncate stream to num_samples if true (default: true).
 * @return Builder. If the file cannot be loaded, start() returns an empty TapSet.
 */
MAYAFLUX_API Kriya::TapSetBuilder create_tap_set(
    const std::string& filepath, uint32_t num_samples = 48000 * 5, bool truncate = true);

/**
 * @brief Begin describing several taps that read a file picked in a dialog.
 *
 * Same as the path form, with the file chosen in a native open-file dialog.
 *
 * @return Builder. If nothing is chosen or loaded, start() returns an empty TapSet.
 */
MAYAFLUX_API Kriya::TapSetBuilder create_tap_set(
    uint32_t num_samples = 48000 * 5, bool truncate = true);

/**
 * @brief Begin describing several taps that read an existing DynamicSoundStream.
 *
 * Like create_tap_set, but reads a stream already in memory, for example one
 * shared with a sampler or filled by a recording.
 *
 * @param stream Source stream.
 * @return Builder. A null stream makes start() return an empty TapSet.
 */
MAYAFLUX_API Kriya::TapSetBuilder create_tap_set_from_stream(
    std::shared_ptr<Kakshya::DynamicSoundStream> stream);

/**
 * @brief Follow an input channel as it arrives. Audio input must be enabled.
 *
 * To follow any other audio buffer, pass the buffer instead.
 *
 * Set up its capture, operations and hooks, then call start(). Keep the result
 * alive for as long as it should listen.
 *
 * @code{.cpp}
 * auto earshot = MayaFlux::create_earshot(0);
 * earshot->capture().with_window(1024, 0.75F);
 * earshot->hook(analyzer, [](const auto& spectrum) { });
 * earshot->start();
 * @endcode
 */
MAYAFLUX_API std::shared_ptr<Kriya::Earshot> create_earshot(uint32_t input_channel);

/** @brief As create_earshot for a channel, following any audio buffer. See Kriya::Earshot for how it is read. */
MAYAFLUX_API std::shared_ptr<Kriya::Earshot> create_earshot(const std::shared_ptr<Buffers::AudioBuffer>& source);

/** @brief As create_earshot for several input channels heard together. */
MAYAFLUX_API std::shared_ptr<Kriya::Earshot> create_earshot(const std::vector<uint32_t>& input_channels);

/** @brief As create_earshot for several buffers heard together, a channel each. */
MAYAFLUX_API std::shared_ptr<Kriya::Earshot> create_earshot(const std::vector<std::shared_ptr<Buffers::AudioBuffer>>& sources);

/**
 * @brief Begin assembling the layers of a TextureArrayBuffer from what feeds each.
 *
 * A layer holds a still image or file, a GPU image copied every frame, or a moment
 * of a ring that is being recorded, read at a lag or played freely. start() begins
 * feeding on the frame clock. Keep the resulting Chimera alive for as long as it
 * should run.
 *
 * @code{.cpp}
 * auto chimera = MayaFlux::create_chimera(array)
 *                    .layer().from("res/eye.png").params({ 0.3F, 0.4F, 0.2F, 0.F })
 *                    .layer().from(ring).lag(0.5).smooth().level(0.6)
 *                    .start();
 * @endcode
 *
 * The builder comes with a pipeline made from the engine's managers. Reach it with
 * get_pipeline(), replace it with use_pipeline(), or record into it with record()
 * and read its stream with from_pipeline().
 *
 * @param buffer Array buffer whose layers are fed.
 * @return Builder. A null buffer makes start() return an empty Chimera.
 */
MAYAFLUX_API Kriya::ChimeraBuilder create_chimera(
    std::shared_ptr<Buffers::TextureArrayBuffer> buffer);

/**
 * @brief Begin a Chimera over an array buffer made and drawn here.
 *
 * The buffer is made from the spec and starts to render when start() runs, after the
 * layers' params and layer_data() are in place. Show the window after this call.
 *
 * @code{.cpp}
 * auto chimera = MayaFlux::create_chimera(
 *                    { .width = 1280, .height = 720, .ring_frames = 4 },
 *                    { .target_window = window, .fragment_shader = "texture_array_ghost.frag" })
 *                    .layer_data()
 *                    .record(Kriya::BufferOperation::capture_to_stream(io, camera, 240))
 *                    .layer().from_pipeline().lag(0.0)
 *                    .start();
 * @endcode
 *
 * @param spec   Extent and format of every layer; ring_frames is the layer count.
 * @param render How the array is drawn.
 * @param fit    How a frame of another extent is fitted, or nullopt to drop it.
 * @return Builder.
 */
MAYAFLUX_API Kriya::ChimeraBuilder create_chimera(
    const Kakshya::VideoStreamSpec& spec,
    Portal::Graphics::RenderConfig render,
    std::optional<Portal::Graphics::FitMode> fit = Portal::Graphics::FitMode::STRETCH);

/**
 * @brief Make a layered texture buffer that draws to a window.
 *
 * For writing its layers through pipeline routes or by hand. A Chimera over the
 * result is create_chimera(buffer).
 *
 * @param spec   Extent and format of every layer; ring_frames is the layer count.
 * @param render How the array is drawn.
 * @param fit    How a frame of another extent is fitted, or nullopt to drop it.
 * @param mode   Mode number passed to the fragment shader.
 * @return The buffer, already in the buffer manager.
 */
MAYAFLUX_API std::shared_ptr<Buffers::TextureArrayBuffer> create_texture_array(
    const Kakshya::VideoStreamSpec& spec,
    const Portal::Graphics::RenderConfig& render,
    std::optional<Portal::Graphics::FitMode> fit = Portal::Graphics::FitMode::STRETCH,
    uint32_t mode = 0);

/**
 * @brief Make a circular stream that keeps the most recent seconds of a signal.
 *
 * The stream runs at the engine sample rate. Fill it with record_into and read
 * it with taps that use lag, or copy its recent past with snapshot.
 *
 * @param seconds  How much of the past to keep.
 * @param channels Number of channels.
 * @return The ring, or nullptr if it would be empty.
 */
MAYAFLUX_API std::shared_ptr<Kakshya::DynamicSoundStream> create_ring(
    double seconds, uint32_t channels = 1);

/**
 * @brief Record a signal into one channel of a stream, a block at a time.
 *
 * Captures @p source every cycle and appends each block at the stream's write
 * head for @p channel, wrapping if the stream is a ring. A stereo ring needs a
 * call per channel. Keep the returned pipeline alive for as long as the
 * recording should run.
 *
 * @code
 * auto ring = MayaFlux::create_ring(10.0);
 * auto recorder = MayaFlux::record_into(ring,
 *     Kriya::BufferOperation::capture_file_from(get_io_manager(), "res/audio.wav"));
 * auto taps = MayaFlux::create_tap_set_from_stream(ring)
 *     .tap().lag(0.05)
 *     .tap().lag(Kinesis::TimeMaps::linear(0.3, 4.0, 30.0)).level(0.6)
 *     .start();
 * @endcode
 *
 * @param stream  Stream to record into.
 * @param source  What to capture, for example from capture_file_from, capture_input_from or capture_from.
 * @param channel Channel of the stream that receives the signal.
 * @return The running pipeline, or nullptr if the stream is null.
 */
MAYAFLUX_API std::shared_ptr<Kriya::BufferPipeline> record_into(
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    Kriya::CaptureBuilder source, uint32_t channel = 0);

/**
 * @brief Record a live buffer into one channel of a stream.
 *
 * Works for any buffer that something else already processes each cycle, such as
 * a node buffer, a supplied buffer or an input listener. For a buffer nobody
 * processes, pass a capture with on_capture_processing() to the other overload.
 *
 * @param stream  Stream to record into.
 * @param buffer  Buffer to read each cycle.
 * @param channel Channel of the stream that receives the signal.
 * @return The running pipeline, or nullptr if the stream or buffer is null.
 */
MAYAFLUX_API std::shared_ptr<Kriya::BufferPipeline> record_into(
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    const std::shared_ptr<Buffers::AudioBuffer>& buffer, uint32_t channel = 0);

/**
 * @brief Record several sources into consecutive channels of a stream.
 *
 * Source i goes to channel i, so a stereo ring is two sources. Each source gets
 * its own pipeline, because one pipeline spends a cycle per capture.
 *
 * @param stream  Stream to record into.
 * @param sources What to capture, one per channel starting at channel 0.
 * @return One running pipeline per source, in order. Empty if the stream is null.
 */
MAYAFLUX_API std::vector<std::shared_ptr<Kriya::BufferPipeline>> record_into(
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    std::vector<Kriya::CaptureBuilder> sources);

/**
 * @brief Record a live input channel into a stream for a number of seconds.
 *
 * Kriya::record on the engine's managers, with the length rounded up to
 * whole audio cycles. The pipeline ends itself when the time is up.
 *
 * @code
 * auto [pipeline, listener] = MayaFlux::record(take, 0, 8.0);
 * @endcode
 *
 * To record again into the same listener once it has ended, use record_into
 * with the listener. The stream keeps appending.
 *
 * @code
 * auto again = MayaFlux::record_into(take, listener, 0, 8.0);
 * @endcode
 *
 * @param monitor Output channel to also hear the input on, or none.
 * @return The running pipeline and the listener buffer, or two null pointers if the stream is null or seconds is not positive.
 */
MAYAFLUX_API std::pair<std::shared_ptr<Kriya::BufferPipeline>, std::shared_ptr<Buffers::AudioBuffer>> record(
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    uint32_t input_channel, double seconds, std::optional<uint32_t> monitor = std::nullopt, uint32_t channel = 0);

/**
 * @brief Record a live input channel into a stream for a number of seconds, through a listener buffer you supply.
 *
 * Like record, for a listener that already exists, such as the one record returned.
 *
 * @return The running pipeline, or null if the listener or stream is null or seconds is not positive.
 */
MAYAFLUX_API std::shared_ptr<Kriya::BufferPipeline> record_into(
    const std::shared_ptr<Kakshya::DynamicSoundStream>& stream,
    const std::shared_ptr<Buffers::AudioBuffer>& listener,
    uint32_t input_channel, double seconds, std::optional<uint32_t> monitor = std::nullopt, uint32_t channel = 0);

/**
 * @brief Begin a reflow that plays a volume sequence into a volume buffer.
 *
 * Every field of each frame replaces the buffer's field (volume_sink), on the engine's
 * frame clock once start() runs. The builder takes the rest of its description from
 * ReflowBuilder: courses, selection, frame operations. Keep the Reflow start() returns
 * alive for as long as it should play, and steer it through its courses.
 *
 * @code{.cpp}
 * auto sequence = IO::open_volume_sequence(
 *     { .pattern = "smoke.{:04}.vdb", .count = 96 }, *Kinesis::TimeSampling::uniform(1.0 / 24.0),
 *     IO::LatticeSource::Union);
 * auto first = sequence->read(0);
 * auto volume = vega.VolumeGridBuffer(first->lattice, IO::volume_field_decls(*first)) | Graphics;
 * auto reflow = MayaFlux::create_volume_reflow(sequence, volume)
 *                   .course({ .in = 0.0, .out = 4.0, .edge = Kriya::CourseEdge::Loop })
 *                   .start();
 * reflow->courses().front()->speed(0.5);
 * @endcode
 *
 * @param source The frames to play, such as a SequenceContainer<VolumeData>.
 * @param volume The buffer to write, made for those frames (vega.VolumeGridBuffer).
 * @return Builder. A null source or buffer makes build() and start() return nullptr.
 */
MAYAFLUX_API Kriya::VolumeReflowBuilder create_volume_reflow(
    std::shared_ptr<const Kakshya::FrameSource<Kakshya::VolumeData>> source,
    const std::shared_ptr<Buffers::VolumeGridBuffer>& volume);

/**
 * @brief Begin a reflow that plays an Alembic stream into a recorded geometry buffer.
 *
 * Each frame replaces the buffer's geometry (spatial_sink), on the engine's frame clock once
 * start() runs. The builder takes the rest of its description from ReflowBuilder: courses,
 * selection, frame operations. Keep the Reflow start() returns alive for as long as it
 * should play, and steer it through its courses.
 *
 * @code{.cpp}
 * auto frames = IO::SpatialFileFrames::create("swarm.abc");
 * auto buffer = vega.RecordedGeometryBuffer(*frames->max_vertex_count(), frames->topology(),
 *     Kinesis::SamplerBounds { .min = glm::vec3(-4.0F), .max = glm::vec3(4.0F) }) | Graphics;
 * buffer->setup_rendering({ .target_window = window });
 * auto reflow = MayaFlux::create_spatial_reflow(frames, buffer)
 *                   .course({ .edge = Kriya::CourseEdge::Loop })
 *                   .start();
 * @endcode
 *
 * @param source The frames to play, such as an IO::SpatialFileFrames or a SequenceContainer<SpatialData>.
 * @param buffer The buffer to show them in, made for those frames (vega.RecordedGeometryBuffer).
 * @return Builder. A null source makes build() and start() return nullptr.
 */
MAYAFLUX_API Kriya::SpatialReflowBuilder create_spatial_reflow(
    std::shared_ptr<const Kakshya::FrameSource<Kakshya::SpatialData>> source,
    const std::shared_ptr<Buffers::RecordedGeometryBuffer>& buffer);

/**
 * @brief Begin a reflow that plays mesh frames into a mesh buffer.
 *
 * Each frame replaces the buffer's geometry (mesh_sink), on the engine's frame clock once
 * start() runs. Frames may differ in size and connectivity; the buffer uploads indices only
 * when they change, and starts empty if made from MeshData::empty(). The builder takes the
 * rest of its description from ReflowBuilder: courses, selection, frame operations. Keep the
 * Reflow start() returns alive for as long as it should play, and steer it through its courses.
 *
 * @code{.cpp}
 * auto frames = Kakshya::ResidentFrames<Kakshya::MeshData>::create(times, std::move(meshes));
 * auto buffer = std::make_shared<Buffers::MeshBuffer>(Kakshya::MeshData::empty()) | Graphics;
 * buffer->setup_rendering({ .target_window = window });
 * auto reflow = MayaFlux::create_mesh_reflow(frames, buffer)
 *                   .course({ .edge = Kriya::CourseEdge::Loop })
 *                   .start();
 * @endcode
 *
 * @param source The frames to play, such as a ResidentFrames of MeshData.
 * @param buffer The buffer to show them in.
 * @return Builder. A null source makes build() and start() return nullptr.
 */
MAYAFLUX_API Kriya::MeshReflowBuilder create_mesh_reflow(
    std::shared_ptr<const Kakshya::FrameSource<Kakshya::MeshData>> source,
    const std::shared_ptr<Buffers::MeshBuffer>& buffer);

/**
 * @brief Begin a reflow that plays a motion into a realized assembly.
 *
 * Each frame places every part of the realization (placement_sink), on the engine's frame
 * clock once start() runs. The builder takes the rest of its description from ReflowBuilder:
 * courses, routes, frame operations such as placement_edit. Keep the Reflow start() returns
 * alive for as long as it should play, and steer it through its courses. To place one
 * network or one part, or to add sinks, give Kriya::MotionReflowBuilder the sink instead.
 *
 * @code{.cpp}
 * auto frames = Kakshya::MeshAssemblyMotionFrames::create(assembly, 0);
 * auto reflow = MayaFlux::create_motion_reflow(frames, realization)
 *                   .course({ .edge = Kriya::CourseEdge::Loop })
 *                   .start();
 * @endcode
 *
 * @param source The motion to play, such as a MeshAssemblyMotionFrames or MeshAssemblyRestFrames.
 * @param realization The assembly to place, whose rows are those of the motion.
 * @return Builder. A null source or realization makes build() and start() return nullptr.
 */
MAYAFLUX_API Kriya::MotionReflowBuilder create_motion_reflow(
    const std::shared_ptr<const Kakshya::SampledFrames<Kakshya::MeshAssemblyLocals>>& source,
    const std::shared_ptr<Kriya::MeshAssemblyRealization>& realization);

/**
 * @brief A vision workflow running on the engine's managers.
 *
 * Its live runs stop when the returned workflow is destroyed. Include
 * WorkflowIncludes.hpp to call it.
 *
 * @code
 * auto vision = MayaFlux::create_vision_workflow();
 * auto edges = vision->process_to_buffer({
 *     .source = camera,
 *     .query = { .intents = VisionIntent::DetectEdges },
 *     .extract = VisionExtractMode::Edges,
 *     .render = { .target_window = window },
 * });
 * @endcode
 */
MAYAFLUX_API std::shared_ptr<Yantra::Vision::VisionWorkflow> create_vision_workflow();

/**
 * @brief Register the buffers and networks of a realized assembly, set up their rendering and show their first shots.
 *
 * The network of every part of meshes and every part of instances is registered with the visual rate
 * node graph, since it is the network's own processing that composes the placements a sink writes into
 * the slots and instances. Every buffer of every part is added to the graphics buffers, then given the RenderConfig the
 * callable answers for it, then the sources of points and curves show their first shot (show_rest).
 * What a reflow plays afterwards, the placement sink and the lanes, is yours to start.
 *
 * Bind materials (MeshAssemblyRealization::bind_layer_table or bind_materials) before this, as the
 * buffers read them when they are set up.
 *
 * @code{.cpp}
 * auto level = Kriya::MeshAssemblyRealization::create(assembly, { .partition = Kakshya::Partitions::instanced(4) });
 * MayaFlux::present_realization(level, [window](const Kriya::MeshAssemblyRealizedPart&, size_t) {
 *     return Portal::Graphics::RenderConfig { .target_window = window };
 * });
 * @endcode
 *
 * @param realization The realization to show. Null does nothing.
 * @param config The RenderConfig for a part, and for a part of points or curves also the index of the
 *        buffer in the part (the slot, or the row's place in the part's rows), so every one can draw
 *        its own way. Called once for each buffer.
 * @return How many buffers were shown.
 */
MAYAFLUX_API size_t present_realization(
    const std::shared_ptr<Kriya::MeshAssemblyRealization>& realization,
    const std::function<Portal::Graphics::RenderConfig(const Kriya::MeshAssemblyRealizedPart&, size_t)>& config);

} // namespace MayaFlux
