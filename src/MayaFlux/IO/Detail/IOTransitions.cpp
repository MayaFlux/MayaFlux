#include "IOTransitions.hpp"

#include "MayaFlux/IO/FileReader.hpp"
#include "MayaFlux/IO/Image/ImageReader.hpp"
#include "MayaFlux/IO/Model/ModelReader.hpp"

#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"

#include "MayaFlux/Kakshya/Processors/ContiguousAccessProcessor.hpp"
#include "MayaFlux/Kakshya/Processors/FrameAccessProcessor.hpp"
#include "MayaFlux/Kakshya/Source/CameraContainer.hpp"
#include "MayaFlux/Kakshya/Source/SoundFileContainer.hpp"
#include "MayaFlux/Kakshya/Source/VideoFileContainer.hpp"
#include "MayaFlux/Kakshya/StreamContainer.hpp"
#include "MayaFlux/Kakshya/NDData/MeshData.hpp"
#include "MayaFlux/Kakshya/NDData/VolumeData.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Container/SoundContainerBuffer.hpp"
#include "MayaFlux/Buffers/Container/VideoContainerBuffer.hpp"
#include "MayaFlux/Buffers/State/VolumeGridBuffer.hpp"
#include "MayaFlux/Buffers/Textures/LayerTable.hpp"

#include "MayaFlux/Kinesis/ColorSpace.hpp"

#include "MayaFlux/IO/Model/ModelExport.hpp"
#include "MayaFlux/IO/Model/ModelWriter.hpp"

#include "MayaFlux/IO/Image/ImageWriter.hpp"

#include "MayaFlux/IO/Volume/VolumeTransfer.hpp"
#include "MayaFlux/IO/Volume/VolumeWriter.hpp"

#include "MayaFlux/IO/Spatial/SpatialTransfer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

namespace MayaFlux::IO::Detail {

void configure_video_container(
    const std::shared_ptr<Kakshya::VideoFileContainer>& container, uint32_t m_frame_rate)
{
    auto existing = std::dynamic_pointer_cast<Kakshya::FrameAccessProcessor>(
        container->get_default_processor());

    if (existing) {
        existing->set_global_fps(m_frame_rate);
        existing->set_auto_advance(true);
        MF_DEBUG(Journal::Component::API, Journal::Context::ContainerProcessing,
            "Configured existing FrameAccessProcessor");
    } else {
        auto processor = std::make_shared<Kakshya::FrameAccessProcessor>();
        processor->set_global_fps(m_frame_rate);
        processor->set_auto_advance(true);
        container->set_default_processor(processor);
        MF_DEBUG(Journal::Component::API, Journal::Context::ContainerProcessing,
            "Created and set FrameAccessProcessor");
    }
}

void configure_audio_container(
    const std::shared_ptr<Kakshya::SoundFileContainer>& container, uint32_t buffer_size)
{
    container->set_memory_layout(Kakshya::MemoryLayout::ROW_MAJOR);

    const std::vector<uint64_t> output_shape = {
        buffer_size,
        container->get_num_channels()
    };

    auto existing = std::dynamic_pointer_cast<Kakshya::ContiguousAccessProcessor>(
        container->get_default_processor());

    if (existing) {
        existing->set_output_size(output_shape);
        existing->set_auto_advance(true);
        MF_DEBUG(Journal::Component::API, Journal::Context::ContainerProcessing,
            "Configured existing ContiguousAccessProcessor");
    } else {
        auto processor = std::make_shared<Kakshya::ContiguousAccessProcessor>();
        processor->set_output_size(output_shape);
        processor->set_auto_advance(true);
        container->set_default_processor(processor);
        MF_DEBUG(Journal::Component::API, Journal::Context::ContainerProcessing,
            "Created and set ContiguousAccessProcessor");
    }
}

void configure_camera_container(
    const std::shared_ptr<Kakshya::CameraContainer>& container, uint64_t reader_id)
{
    container->setup_io(reader_id);
    container->mark_ready_for_processing(true);
}

namespace {

    struct ResolvedTextures {
        std::unordered_map<std::string, std::shared_ptr<Core::VKImage>> images;

        ~ResolvedTextures()
        {
            auto& loom = Portal::Graphics::get_texture_manager();
            for (const auto& [path, image] : images) {
                loom.release_image(image);
            }
        }
    };

    /** @brief What tells one texture of a model from another. */
    std::string texture_identity(const Kakshya::MeshAssemblyTexture& texture)
    {
        return texture.image
            ? std::format("{}", static_cast<const void*>(texture.image.get()))
            : texture.path;
    }

    std::shared_ptr<Core::VKImage> upload_layer(const Kakshya::ImageData& stored, bool colour)
    {
        using Kakshya::ImageFormat;
        auto& loom = Portal::Graphics::get_texture_manager();

        if (colour && stored.format == ImageFormat::RGBA16) {
            const auto* wide = stored.as_uint16();
            auto linear = Kakshya::ImageData::allocate(stored.width, stored.height, 4, ImageFormat::RGBA32F);
            if (!wide || !linear) {
                return nullptr;
            }
            Kinesis::srgb_decode_u16(*wide, *linear->as_float(), 4);
            return loom.create_2d(linear->width, linear->height, linear->format, linear->data());
        }

        const auto format = colour && stored.format == ImageFormat::RGBA8 ? ImageFormat::RGBA8_SRGB : stored.format;
        return loom.create_2d(stored.width, stored.height, format, stored.data());
    }

    Buffers::LayerTable::Entry layer_entry(const Kakshya::MeshAssemblyMaterial& material,
        const std::filesystem::path& directory, ResolvedTextures& resolved)
    {
        const auto* held_maps = material.facets.get<Kakshya::MeshAssemblyMaps>();
        auto maps = held_maps ? *held_maps : Kakshya::MeshAssemblyMaps {};
        if (!maps.base_color && !material.diffuse_embedded && !material.diffuse_path.empty()) {
            maps.base_color = Kakshya::MeshAssemblyTexture { .path = material.diffuse_path };
        }

        const auto image_of = [&](const std::optional<Kakshya::MeshAssemblyTexture>& texture,
                                  bool colour) -> std::shared_ptr<Core::VKImage> {
            if (!texture) {
                return nullptr;
            }
            const std::string key = (colour ? "colour\n" : "data\n") + texture_identity(*texture);
            if (const auto found = resolved.images.find(key); found != resolved.images.end()) {
                return found->second;
            }
            const auto pixels = texture_pixels(*texture, directory);
            if (!pixels) {
                MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                    "make_layer_table: no image for '{}' of material '{}'", texture->path, material.name);
            }
            auto image = pixels ? upload_layer(*pixels, colour) : nullptr;
            resolved.images.emplace(key, image);
            return image;
        };

        std::shared_ptr<Core::VKImage> base;
        if (const auto cut = cutout_pixels(material, directory)) {
            base = upload_layer(*cut, true);
            resolved.images.emplace("cutout\n" + std::to_string(resolved.images.size()), base);
        } else {
            base = image_of(maps.base_color, true);
        }

        const auto* held_surface = material.facets.get<Kakshya::MeshAssemblySurface>();
        auto surface = held_surface ? *held_surface : Kakshya::MeshAssemblySurface {};
        if (surface.alpha == Kakshya::MeshAssemblyAlpha::Opaque && maps.opacity) {
            surface.alpha = Kakshya::MeshAssemblyAlpha::Mask;
        }

        const auto* properties = material.facets.get<Kakshya::MeshAssemblyProperties>();
        const auto names = [properties](std::string_view key) {
            return properties && std::ranges::any_of(properties->entries, [key](const auto& held) {
                return held.key == key;
            });
        };
        if (base && names("$clr.diffuse") && !names("$clr.base")) {
            surface.base_color = glm::vec4(1.0F, 1.0F, 1.0F, surface.base_color.a);
        }

        Buffers::LayerTable::Entry entry;
        entry.first = {
            std::move(base),
            image_of(maps.normal, false),
            image_of(maps.metalness, false),
            image_of(maps.roughness, false),
            image_of(maps.emissive, true),
            image_of(maps.occlusion, false)
        };
        entry.second = {
            surface.base_color,
            glm::vec4(surface.emissive, surface.alpha_cutoff),
            glm::vec4(surface.metallic, surface.roughness, static_cast<float>(surface.alpha), 0.0F)
        };

        const bool packed = maps.metalness && maps.roughness
            && texture_identity(*maps.metalness) == texture_identity(*maps.roughness);
        const std::array positions {
            std::pair { &maps.base_color, 0.0F },
            std::pair { &maps.normal, 0.0F },
            std::pair { &maps.metalness, packed ? 2.0F : 0.0F },
            std::pair { &maps.roughness, packed ? 1.0F : 0.0F },
            std::pair { &maps.emissive, 0.0F },
            std::pair { &maps.occlusion, 0.0F }
        };
        for (const auto& [texture, channel] : positions) {
            const auto shown = texture->value_or(Kakshya::MeshAssemblyTexture {});
            const auto transform = shown.transform.value_or(Kakshya::MeshAssemblyUvTransform {});
            entry.second.emplace_back(transform.offset, transform.scale);
            entry.second.emplace_back(transform.rotation,
                static_cast<float>(shown.wrap_u), static_cast<float>(shown.wrap_v), channel);
        }
        return entry;
    }

}

std::shared_ptr<Buffers::LayerTable> make_layer_table(
    const std::vector<Kakshya::MeshAssemblyMaterial>& materials,
    const std::string& model_path,
    uint32_t max_extent)
{
    if (materials.empty()) {
        return nullptr;
    }

    const auto directory = std::filesystem::path(FileReader::resolve_path(model_path)).parent_path();
    ResolvedTextures resolved;

    std::vector<Buffers::LayerTable::Entry> entries;
    entries.reserve(materials.size() + 1);
    for (const auto& material : materials) {
        entries.push_back(layer_entry(material, directory, resolved));
    }
    entries.push_back(layer_entry({}, directory, resolved));

    return Buffers::LayerTable::create(entries, max_extent);
}

TextureResolver make_default_resolver(const std::string& filepath)
{
    const auto base_dir = std::filesystem::path(filepath).parent_path();
    return [base_dir, resolved = std::make_shared<ResolvedTextures>()](const std::string& raw) -> std::shared_ptr<Core::VKImage> {
        auto tex_path = FileReader::resolve_path((base_dir / raw).generic_string());
        const auto found = resolved->images.find(tex_path);
        if (found != resolved->images.end()) {
            return found->second;
        }
        auto image = IO::ImageReader::load_texture(tex_path);
        resolved->images.emplace(std::move(tex_path), image);
        return image;
    };
}

MaterialResolver make_material_resolver(const std::string& filepath)
{
    const auto base_dir = std::filesystem::path(filepath).parent_path();
    return [base_dir, model = FileReader::resolve_path(filepath), resolved = std::make_shared<ResolvedTextures>()](
               const Kakshya::MeshAssemblyMaterial& material) -> std::shared_ptr<Core::VKImage> {
        if (auto cut = IO::ModelReader::load_cutout_texture(material, model)) {
            resolved->images.emplace("\ncutout" + std::to_string(resolved->images.size()), cut);
            return cut;
        }
        if (material.diffuse_embedded) {
            const auto* maps = material.facets.get<Kakshya::MeshAssemblyMaps>();
            const auto pixels = maps && maps->base_color ? maps->base_color->image : nullptr;
            if (!pixels) {
                return nullptr;
            }
            const std::string key = "\nembedded" + material.diffuse_path;
            if (const auto found = resolved->images.find(key); found != resolved->images.end()) {
                return found->second;
            }
            auto image = Portal::Graphics::get_texture_manager().create_2d(
                pixels->width, pixels->height, pixels->format, pixels->data());
            resolved->images.emplace(key, image);
            return image;
        }
        if (material.diffuse_path.empty()) {
            return nullptr;
        }

        std::string named = material.diffuse_path;
        std::ranges::replace(named, '\\', '/');
        const auto leaf = std::filesystem::path(named).filename();

        auto tex_path = FileReader::resolve_path((base_dir / named).generic_string());
        for (const auto& elsewhere : { base_dir / "textures" / leaf, base_dir / leaf }) {
            if (std::filesystem::exists(tex_path)) {
                break;
            }
            tex_path = FileReader::resolve_path(elsewhere.generic_string());
        }

        const auto found = resolved->images.find(tex_path);
        if (found != resolved->images.end()) {
            return found->second;
        }
        auto image = IO::ImageReader::load_texture(tex_path);
        resolved->images.emplace(std::move(tex_path), image);
        return image;
    };
}

std::shared_ptr<Buffers::VideoContainerBuffer> create_video_container_buffer(
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::StreamContainer>& container)
{
    return buffer_manager->create_graphics_buffer<Buffers::VideoContainerBuffer>(
        Buffers::ProcessingToken::GRAPHICS_BACKEND,
        container);
}

std::vector<std::shared_ptr<Buffers::SoundContainerBuffer>> create_audio_container_buffers(
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<Kakshya::SoundFileContainer>& container)
{
    std::vector<std::shared_ptr<Buffers::SoundContainerBuffer>> created_buffers;

    const uint32_t num_channels = container->get_num_channels();
    created_buffers.reserve(num_channels);

    for (uint32_t channel = 0; channel < num_channels; ++channel) {
        auto container_buffer = buffer_manager->create_audio_buffer<Buffers::SoundContainerBuffer>(
            Buffers::ProcessingToken::AUDIO_BACKEND,
            channel,
            container,
            channel);

        container_buffer->initialize();
        created_buffers.push_back(std::move(container_buffer));
    }

    return created_buffers;
}

std::shared_ptr<Buffers::VolumeGridBuffer> create_volume_grid_buffer(
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const Kakshya::VolumeData& volume_data)
{
    const auto decls = IO::volume_field_decls(volume_data);

    auto buffer = buffer_manager->create_graphics_buffer<Buffers::VolumeGridBuffer>(
        Buffers::ProcessingToken::GRAPHICS_BACKEND,
        volume_data.lattice, decls);

    if (!buffer)
        return nullptr;

    if (!IO::upload_volume(volume_data, buffer))
        return nullptr;

    return buffer;
}

bool execute_mesh_write(
    const std::string& filepath,
    const std::vector<Kakshya::MeshData>& meshes,
    const ModelWriteOptions& options)
{
    auto writer = ModelWriterRegistry::instance().create_writer(filepath);
    if (!writer) {
        MF_ERROR(Journal::Component::API, Journal::Context::FileIO,
            "save_mesh: no writer registered for '{}'", filepath);
        return false;
    }

    const bool ok = writer->write(filepath, meshes, options);
    if (!ok) {
        MF_ERROR(Journal::Component::API, Journal::Context::FileIO,
            "save_mesh: writer failed for '{}': {}", filepath, writer->get_last_error());
    } else {
        MF_INFO(Journal::Component::API, Journal::Context::FileIO,
            "save_mesh: wrote '{}'", filepath);
    }
    return ok;
}

bool execute_image_write(
    const std::string& filepath,
    const ImageData& data,
    const ImageWriteOptions& options)
{
    auto writer = ImageWriterRegistry::instance().create_writer(filepath);
    if (!writer) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_image task: no writer registered for '{}'", filepath);
        return false;
    }
    const bool ok = writer->write(filepath, data, options);
    if (!ok) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_image task: writer failed for '{}': {}",
            filepath, writer->get_last_error());
    } else {
        MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
            "save_image task: wrote '{}'", filepath);
    }
    return ok;
}

bool execute_volume_write(
    const std::string& filepath,
    const Kakshya::VolumeData& data,
    const VolumeWriteOptions& options)
{
    auto writer = VolumeWriterRegistry::instance().create_writer(filepath);
    if (!writer) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_volume task: no writer registered for '{}'", filepath);
        return false;
    }
    const bool ok = writer->write(filepath, data, options);
    if (!ok) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO,
            "save_volume task: writer failed for '{}': {}",
            filepath, writer->get_last_error());
    } else {
        MF_INFO(Journal::Component::IO, Journal::Context::FileIO,
            "save_volume task: wrote '{}'", filepath);
    }
    return ok;
}

bool execute_mesh_snapshot(
    const std::shared_ptr<Buffers::ComputeMeshBuffer>& buffer,
    const std::string& path_pattern,
    const ModelWriteOptions& options)
{
    return IO::save_mesh_snapshot(buffer, path_pattern, options);
}

bool execute_spatial_snapshot(
    const std::string& path_pattern,
    const std::vector<SpatialCaptureSource>& sources)
{
    return IO::save_spatial_snapshot(path_pattern, sources);
}

std::unique_ptr<VolumeCapture> create_volume_capture(
    Vruta::TaskScheduler& scheduler,
    const std::shared_ptr<Buffers::VolumeGridBuffer>& volume,
    const std::string& path_pattern,
    const std::vector<std::string>& field_names,
    const VolumeWriteOptions& options,
    std::function<bool(Kakshya::VolumeData&&, const std::string&, const VolumeWriteOptions&)> save_fn,
    uint32_t max_frames,
    uint64_t frame_interval)
{
    auto capture = std::make_unique<VolumeCapture>(
        scheduler, volume, path_pattern, field_names, options, std::move(save_fn));

    capture->start(max_frames, frame_interval);
    return capture;
}

std::unique_ptr<SpatialCapture> create_spatial_capture(
    Vruta::TaskScheduler& scheduler,
    const std::shared_ptr<SpatialCache>& cache,
    std::vector<SpatialCaptureSource> sources,
    uint32_t max_frames,
    uint64_t frame_interval)
{
    auto capture = std::make_unique<SpatialCapture>(scheduler, cache, std::move(sources));
    capture->start(max_frames, frame_interval);
    return capture;
}

} // namespace MayaFlux::IO::Detail
