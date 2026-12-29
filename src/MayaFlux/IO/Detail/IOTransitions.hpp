#pragma once

namespace MayaFlux::Core {
class VKImage;
}

namespace MayaFlux::Kakshya {
struct MeshAssemblyMaterial;
struct MeshAssemblyMotion;
class VideoFileContainer;
class SoundFileContainer;
class CameraContainer;
class StreamContainer;
struct VolumeData;
struct MeshData;
struct MeshAssemblyMaterial;
}

namespace MayaFlux::Buffers {
class BufferManager;
class VideoContainerBuffer;
class SoundContainerBuffer;
class VolumeGridBuffer;
class ComputeMeshBuffer;
class LayerTable;
}

namespace MayaFlux::Nodes::Network {
struct MeshSlot;
}

namespace MayaFlux::Vruta {
class TaskScheduler;
}

namespace MayaFlux::Kakshya {
struct ImageData;
}

namespace MayaFlux::IO {
using ImageData = Kakshya::ImageData;
struct ModelWriteOptions;
struct ImageWriteOptions;
struct VolumeWriteOptions;
struct SpatialCaptureSource;
struct SpatialWriteOptions;
class VolumeCapture;
class SpatialCapture;
class SpatialCache;
}

namespace MayaFlux::IO::Detail {

using TextureResolver = std::function<std::shared_ptr<Core::VKImage>(const std::string& path)>;

void configure_video_container(
    const std::shared_ptr<Kakshya::VideoFileContainer>& container, uint32_t frame_rate);

void configure_audio_container(
    const std::shared_ptr<Kakshya::SoundFileContainer>& container, uint32_t buffer_size);

void configure_camera_container(
    const std::shared_ptr<Kakshya::CameraContainer>& container, uint64_t reader_id);

MAYAFLUX_API TextureResolver make_default_resolver(const std::string& filepath);

using MaterialResolver = std::function<std::shared_ptr<Core::VKImage>(const Kakshya::MeshAssemblyMaterial&)>;

/**
 * @brief The image of an assembly material, found beside the file it came from.
 *
 * A cut out material gets its colour with the opacity map as alpha. Otherwise the
 * diffuse path is tried as written, then in a textures folder beside the file,
 * then beside the file itself. Textures the file embeds are not read. The holds
 * on the images are released with the last copy of the resolver, so whatever
 * binds one must retain it.
 */
MAYAFLUX_API MaterialResolver make_material_resolver(const std::string& filepath);

/**
 * @brief A LayerTable of an imported asset's materials, for the layered shaders.
 *
 * Entry n is material n, and one blank entry follows them for what has no material.
 *
 * Each entry has nineteen images (base colour with any opacity map as alpha, normal,
 * metalness, roughness, emissive, occlusion, transmission, thickness, specular, specular
 * colour, clearcoat, clearcoat roughness, clearcoat normal, sheen colour, sheen roughness,
 * anisotropy, iridescence, iridescence thickness, lightmap) and 49 values, laid out as
 * include/layer_surface.glsl reads them: the surface's factors, up to three further UV sets,
 * and for each image the two columns of its UV matrix, then its UV offset, wrap u plus four
 * times wrap v, and colour channel plus four times the place of its UV set among the three. A
 * negative metallic or roughness leaves the renderer's. The UV values apply to stored
 * coordinates as matrix * uv + offset.
 *
 * Maps of older lighting models fill what a material leaves empty: specular tints
 * reflectance, reflection stands as metalness, ambient as occlusion unless it is the
 * colour map, shininess becomes roughness, and a height map becomes normals, or is
 * taken as them where it is coloured. Displacement maps are not in the table: a split mesh
 * is moved by them (Kakshya::MeshRefinement).
 *
 * A base colour factor multiplies its image. A diffuse colour from a format
 * without one (FBX, OBJ) is replaced by the image, keeping only its opacity.
 *
 * Embedded textures are used, and named ones are looked for as written, in a
 * textures folder and beside the file. 8 bit colour is uploaded as sRGB, 16 bit
 * colour is decoded to float, and float colour and all data are kept as stored.
 *
 * @param materials The materials of the assembly read from the file.
 * @param model_path The file they came from.
 * @param max_extent Largest width or height of an image. Zero keeps the sources'.
 * @return nullptr for no materials or a table that cannot be made.
 */
MAYAFLUX_API std::shared_ptr<Buffers::LayerTable> make_layer_table(
    const std::vector<Kakshya::MeshAssemblyMaterial>& materials,
    const std::string& model_path,
    uint32_t max_extent = 0);

/**
 * @brief Write into an entry of a make_layer_table table the values a material has for what motions key.
 * @param table The table.
 * @param entry The entry, which is the material's index.
 * @param material The material as it is to be drawn.
 * @param motions Only the values their tracks key for this material are written.
 */
MAYAFLUX_API void write_keyed_entry(Buffers::LayerTable& table, uint32_t entry,
    const Kakshya::MeshAssemblyMaterial& material, std::span<const Kakshya::MeshAssemblyMotion> motions);

/**
 * @brief Make a table's draws able to show every factor its motions key.
 *
 * A factor at the value that switches its part of the surface off, such as no clearcoat, is
 * moved off it by an amount that does not show, so the part is drawn once a track raises it.
 * Call before the table is bound.
 */
MAYAFLUX_API void prime_keyed_entries(Buffers::LayerTable& table, std::span<const Kakshya::MeshAssemblyMotion> motions);

/** @brief Whether a table has the images and values make_layer_table gives each entry. */
MAYAFLUX_API bool holds_materials(const Buffers::LayerTable& table);

/**
 * @brief The material an entry of a make_layer_table table draws, read back from it.
 *
 * Images are carried as 8 bit pixels at the table's size, float colour encoded as
 * sRGB. Metalness and roughness come back packed into one image, green and blue.
 * Values written since the table was made are kept. Blocking.
 *
 * @return nullopt for the blank entry, one past it, or a table of another layout.
 */
MAYAFLUX_API std::optional<Kakshya::MeshAssemblyMaterial> read_layer_material(
    const Buffers::LayerTable& table, uint32_t entry);

/**
 * @brief Write what a buffer samples to one .npz file: a LayerTable of any layout and loose
 *        images, either of which may be absent.
 *
 * Images are held as pixels in their own formats, block compressed ones with every mip level, and
 * a table's with the values and sampling it has now. Blocking.
 *
 * @return false, with the reason logged, where there is nothing to write or it cannot be read or written.
 */
MAYAFLUX_API bool write_layer_file(const std::string& path,
    const std::shared_ptr<Buffers::LayerTable>& table,
    const std::vector<std::shared_ptr<Core::VKImage>>& textures = {});

/** @brief A table, or null, and loose images, null where none was. */
using LayerFile = std::pair<std::shared_ptr<Buffers::LayerTable>, std::vector<std::shared_ptr<Core::VKImage>>>;

/**
 * @brief The table and images of a file write_layer_file() wrote, made again.
 *
 * The caller holds each image and releases it with TextureLoom::release_image.
 * @return nullopt, with the reason logged, where the file or one of its images cannot be made.
 */
MAYAFLUX_API std::optional<LayerFile> read_layer_file(const std::string& path);

/**
 * @brief Write the split surfaces of mesh slots to one .npz file: each slot's refinement with
 *        any displacement, the vertices it holds, its coarse rest vertices and its further
 *        vertex sets.
 *
 * A slot without a refinement is held as empty, so slots keep their places.
 * @return false, with the reason logged, where no slot has a refinement or the file cannot be written.
 */
MAYAFLUX_API bool write_surface_file(const std::string& path, std::span<const Nodes::Network::MeshSlot> slots);

/**
 * @brief The slots of a file write_surface_file() wrote, with only what it holds filled.
 * @return nullopt, with the reason logged, where the file or one of its refinements cannot be made.
 */
MAYAFLUX_API std::optional<std::vector<Nodes::Network::MeshSlot>> read_surface_file(const std::string& path);

std::shared_ptr<Buffers::VideoContainerBuffer> create_video_container_buffer(
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::StreamContainer>& container);

std::vector<std::shared_ptr<Buffers::SoundContainerBuffer>> create_audio_container_buffers(
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::SoundFileContainer>& container);

std::shared_ptr<Buffers::VolumeGridBuffer> create_volume_grid_buffer(
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const Kakshya::VolumeData& volume_data);

bool execute_mesh_write(
    const std::string& filepath,
    const std::vector<Kakshya::MeshData>& meshes,
    const ModelWriteOptions& options);

bool execute_image_write(
    const std::string& filepath,
    const ImageData& data,
    const ImageWriteOptions& options);

bool execute_volume_write(
    const std::string& filepath,
    const Kakshya::VolumeData& data,
    const VolumeWriteOptions& options);

bool execute_mesh_snapshot(
    const std::shared_ptr<Buffers::ComputeMeshBuffer>& buffer,
    const std::string& path_pattern,
    const ModelWriteOptions& options);

bool execute_spatial_snapshot(
    const std::string& path_pattern,
    const std::vector<SpatialCaptureSource>& sources);

std::unique_ptr<VolumeCapture> create_volume_capture(
    Vruta::TaskScheduler& scheduler,
    const std::shared_ptr<Buffers::VolumeGridBuffer>& volume,
    const std::string& path_pattern,
    const std::vector<std::string>& field_names,
    const VolumeWriteOptions& options,
    std::function<bool(Kakshya::VolumeData&&, const std::string&, const VolumeWriteOptions&)> save_fn,
    uint32_t max_frames,
    uint64_t frame_interval);

std::unique_ptr<SpatialCapture> create_spatial_capture(
    Vruta::TaskScheduler& scheduler,
    const std::shared_ptr<SpatialCache>& cache,
    std::vector<SpatialCaptureSource> sources,
    uint32_t max_frames,
    uint64_t frame_interval,
    const SpatialWriteOptions& options);

} // namespace MayaFlux::IO::Detail
