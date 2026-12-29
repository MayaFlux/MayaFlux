#include "IOTransitions.hpp"

#include "MayaFlux/IO/FileReader.hpp"
#include "MayaFlux/IO/Image/ImageReader.hpp"
#include "MayaFlux/IO/Model/ModelReader.hpp"
#include "MaterialMaps.hpp"

#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyParts.hpp"
#include "MayaFlux/Nodes/Network/MeshSlot.hpp"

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
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"

#include "MayaFlux/Kinesis/ColorSpace.hpp"
#include "MayaFlux/Kakshya/NDData/SmallFloat.hpp"
#include "MayaFlux/Kakshya/Utils/PixelStorage.hpp"

#include "MayaFlux/IO/Model/ModelExport.hpp"
#include "MayaFlux/IO/Model/ModelWriter.hpp"

#include "MayaFlux/IO/Image/ImageWriter.hpp"

#include "MayaFlux/IO/Volume/VolumeTransfer.hpp"
#include "MayaFlux/IO/Volume/VolumeWriter.hpp"

#include "MayaFlux/IO/Spatial/SpatialTransfer.hpp"

#include "MayaFlux/IO/Tensor/NpzFormat.hpp"
#include "MayaFlux/Kakshya/NDData/Tensor.hpp"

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

    constexpr uint32_t k_layer_images = static_cast<uint32_t>(k_table_maps.size());
    constexpr uint32_t k_first_maps = 6;
    constexpr uint32_t k_layer_values = 49;
    constexpr uint32_t k_shading_value = 15;
    constexpr uint32_t k_sets_value = 22;
    constexpr uint32_t k_later_maps_value = 23;
    constexpr uint32_t k_further_sets = 3;

    /** @brief The first of the two values placing the map at a position. */
    constexpr size_t map_value(uint32_t position)
    {
        return position < k_first_maps ? 3 + 2 * static_cast<size_t>(position)
                                       : k_later_maps_value + 2 * static_cast<size_t>(position - k_first_maps);
    }

    struct ResolvedTextures {
        std::unordered_map<std::string, std::shared_ptr<Core::VKImage>> images;
        IO::ImageReader reader;
        /** Pixels made from older maps, kept so that their addresses name them throughout. */
        std::vector<std::shared_ptr<const Kakshya::ImageData>> made;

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
        if (texture.encoded) {
            return std::format("{}", static_cast<const void*>(texture.encoded.get()));
        }
        return texture.image
            ? std::format("{}", static_cast<const void*>(texture.image.get()))
            : texture.path;
    }

    std::shared_ptr<Core::VKImage> upload_layer(const Kakshya::ImageData& stored, bool colour)
    {
        using Kakshya::ImageFormat;
        auto& loom = Portal::Graphics::get_texture_manager();

        if (Kakshya::block_bytes(stored.format) > 0) {
            return loom.create_2d(stored.width, stored.height, Kakshya::with_srgb(stored.format, colour),
                stored.data(), stored.mip_levels);
        }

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

    /**
     * The channel a normal position states: 0 for a map holding all three, 1 for
     * two unsigned channels and 2 for two signed ones, whose third is rebuilt.
     */
    float normal_layout(const std::shared_ptr<Core::VKImage>& image)
    {
        if (!image) {
            return 0.0F;
        }
        const auto format = Portal::Graphics::TextureLoom::from_vulkan_format(image->get_format());
        if (format == Kakshya::ImageFormat::BC5) {
            return 1.0F;
        }
        return format == Kakshya::ImageFormat::BC5_SNORM ? 2.0F : 0.0F;
    }

    /** @brief How a table samples a texture: what its file states, over the table's default. */
    Portal::Graphics::SamplerConfig table_sampler(const Kakshya::MeshAssemblyTexture& texture)
    {
        using Portal::Graphics::FilterMode;
        const auto mode = [](Kakshya::MeshAssemblyFilter filter) {
            return filter == Kakshya::MeshAssemblyFilter::Nearest ? FilterMode::NEAREST : FilterMode::LINEAR;
        };

        auto sampler = Buffers::LayerTable::default_sampler();
        if (texture.mag_filter) {
            sampler.mag_filter = mode(*texture.mag_filter);
        }
        if (texture.min_filter) {
            sampler.min_filter = mode(*texture.min_filter);
        }
        if (texture.mip_filter == Kakshya::MeshAssemblyMipFilter::None) {
            sampler.enable_mipmaps = false;
        } else if (texture.mip_filter) {
            const auto between = texture.mip_filter == Kakshya::MeshAssemblyMipFilter::Nearest
                ? FilterMode::NEAREST
                : FilterMode::LINEAR;
            if (between != sampler.min_filter) {
                sampler.mip_filter = between;
            }
        }
        if (sampler.min_filter == FilterMode::NEAREST || sampler.mag_filter == FilterMode::NEAREST) {
            sampler.max_anisotropy = 1.0F;
            sampler.lod_bias = 0.0F;
        }
        return sampler;
    }

    /** @brief The filters a sampler states where it departs from the table's default. */
    void read_sampler(const Portal::Graphics::SamplerConfig& sampler, Kakshya::MeshAssemblyTexture& texture)
    {
        using Portal::Graphics::FilterMode;
        if (sampler == Buffers::LayerTable::default_sampler()) {
            return;
        }
        const auto filter = [](FilterMode mode) {
            return mode == FilterMode::NEAREST ? Kakshya::MeshAssemblyFilter::Nearest : Kakshya::MeshAssemblyFilter::Linear;
        };
        texture.mag_filter = filter(sampler.mag_filter);
        texture.min_filter = filter(sampler.min_filter);
        if (!sampler.enable_mipmaps) {
            texture.mip_filter = Kakshya::MeshAssemblyMipFilter::None;
        } else {
            texture.mip_filter = sampler.mip_filter.value_or(sampler.min_filter) == FilterMode::NEAREST
                ? Kakshya::MeshAssemblyMipFilter::Nearest
                : Kakshya::MeshAssemblyMipFilter::Linear;
        }
    }

    /** @brief The samplers of a material's table entry, one per image position. */
    std::vector<Portal::Graphics::SamplerConfig> entry_samplers(const Kakshya::MeshAssemblyMaterial& material)
    {
        const auto* held = material.facets.get<Kakshya::MeshAssemblyMaps>();
        const auto maps = held ? *held : Kakshya::MeshAssemblyMaps {};

        std::vector<Portal::Graphics::SamplerConfig> samplers;
        for (const auto& map : k_table_maps) {
            samplers.push_back(table_sampler((maps.*map.member).value_or(Kakshya::MeshAssemblyTexture {})));
        }
        return samplers;
    }

    /** @brief One channel of a pixel as a share of its range. */
    float channel_share(const Kakshya::ImageData& pixels, size_t pixel, uint32_t channel)
    {
        const size_t at = pixel * pixels.channels + std::min(channel, pixels.channels - 1U);
        if (const auto* narrow = pixels.as_uint8()) {
            return static_cast<float>((*narrow)[at]) / 255.0F;
        }
        if (const auto* wide = pixels.as_uint16()) {
            return pixels.format == Kakshya::ImageFormat::RGBA16F
                ? Kakshya::half_to_float((*wide)[at])
                : static_cast<float>((*wide)[at]) / 65535.0F;
        }
        return (*pixels.as_float())[at];
    }

    /** @brief The first number a material's properties hold under a key. */
    std::optional<float> stated_number(const Kakshya::MeshAssemblyProperties* properties, std::string_view key)
    {
        if (!properties) {
            return std::nullopt;
        }
        for (const auto& entry : properties->entries) {
            if (entry.key != key) {
                continue;
            }
            if (const auto* held = std::get_if<std::vector<float>>(&entry.value); held && !held->empty()) {
                return held->front();
            }
            if (const auto* held = std::get_if<std::vector<double>>(&entry.value); held && !held->empty()) {
                return static_cast<float>(held->front());
            }
        }
        return std::nullopt;
    }

    /** @brief Whether the channels of an image differ, as those of a normal map do and a height map's do not. */
    bool is_coloured(const Kakshya::ImageData& pixels)
    {
        if (pixels.channels < 3) {
            return false;
        }
        constexpr float k_apart = 0.05F;
        const size_t count = static_cast<size_t>(pixels.width) * pixels.height;
        for (size_t pixel = 0; pixel < count; ++pixel) {
            const float red = channel_share(pixels, pixel, 0);
            if (std::abs(red - channel_share(pixels, pixel, 1)) > k_apart
                || std::abs(red - channel_share(pixels, pixel, 2)) > k_apart) {
                return true;
            }
        }
        return false;
    }

    /** @brief The tangent space normals of a height map that repeats, green up the image. */
    Kakshya::ImageData normals_of_height(const Kakshya::ImageData& height, float scale)
    {
        constexpr float k_slope_per_texel = 4.0F;
        auto out = *Kakshya::ImageData::allocate(height.width, height.height, 4, Kakshya::ImageFormat::RGBA8);
        auto& bytes = *out.as_uint8();
        const auto at = [&height](uint32_t x, uint32_t y) {
            return channel_share(height, static_cast<size_t>(y) * height.width + x, 0);
        };
        for (uint32_t y = 0; y < height.height; ++y) {
            const uint32_t above = (y + height.height - 1) % height.height;
            const uint32_t below = (y + 1) % height.height;
            for (uint32_t x = 0; x < height.width; ++x) {
                const float right = at((x + 1) % height.width, y) - at((x + height.width - 1) % height.width, y);
                const float up = at(x, above) - at(x, below);
                const glm::vec3 normal = glm::normalize(glm::vec3(
                    glm::vec2(-right, -up) * (0.5F * k_slope_per_texel * scale), 1.0F));
                const size_t pixel = (static_cast<size_t>(y) * height.width + x) * 4;
                for (uint32_t c = 0; c < 3; ++c) {
                    bytes[pixel + c] = static_cast<uint8_t>(
                        std::lround((normal[static_cast<int>(c)] * 0.5F + 0.5F) * 255.0F));
                }
                bytes[pixel + 3] = 255;
            }
        }
        return out;
    }

    /** @brief The roughness of a Blinn-Phong exponent that a shininess map shares out of @p most. */
    Kakshya::ImageData roughness_of_shininess(const Kakshya::ImageData& shininess, float most)
    {
        auto out = *Kakshya::ImageData::allocate(shininess.width, shininess.height, 4, Kakshya::ImageFormat::RGBA8);
        auto& bytes = *out.as_uint8();
        const size_t count = static_cast<size_t>(shininess.width) * shininess.height;
        for (size_t pixel = 0; pixel < count; ++pixel) {
            const float exponent = std::max(channel_share(shininess, pixel, 0), 0.0F) * most;
            const float roughness = std::pow(2.0F / (exponent + 2.0F), 0.25F);
            const auto held = static_cast<uint8_t>(std::lround(std::clamp(roughness, 0.0F, 1.0F) * 255.0F));
            std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(pixel * 4), 3, held);
            bytes[pixel * 4 + 3] = 255;
        }
        return out;
    }

    /**
     * @brief Give the maps older lighting models name the positions that draw them,
     *        where a material leaves those empty.
     *
     * Specular tints reflectance, reflection stands as metalness, ambient as
     * occlusion unless it is the colour map again, shininess becomes roughness and
     * a height map becomes normals, or is taken as them where it is coloured.
     */
    void take_older_maps(Kakshya::MeshAssemblyMaps& maps, const Kakshya::MeshAssemblyProperties* properties,
        const std::filesystem::path& directory, ResolvedTextures& resolved)
    {
        const auto older = [&maps](std::string_view use) -> const Kakshya::MeshAssemblyTexture* {
            const auto found = std::ranges::find_if(maps.others,
                [use](const auto& held) { return held.use == use && held.index == 0; });
            return found == maps.others.end() ? nullptr : &found->texture;
        };
        const auto pixels_of = [&](const Kakshya::MeshAssemblyTexture& texture) {
            return texture_pixels(texture, directory, resolved.reader, false);
        };
        const auto holding = [&resolved](Kakshya::MeshAssemblyTexture texture, Kakshya::ImageData pixels) {
            resolved.made.push_back(std::make_shared<const Kakshya::ImageData>(std::move(pixels)));
            texture.image = resolved.made.back();
            texture.encoded = nullptr;
            return texture;
        };

        if (const auto* held = older("Specular"); held && !maps.specular_color) {
            maps.specular_color = *held;
        }
        if (const auto* held = older("Reflection"); held && !maps.metalness) {
            maps.metalness = *held;
        }
        if (const auto* held = older("Ambient"); held && !maps.occlusion
            && !(maps.base_color && texture_identity(*held) == texture_identity(*maps.base_color))
            && !(maps.base_color && held->path == maps.base_color->path)) {
            maps.occlusion = *held;
        }
        if (const auto* held = older("Shininess"); held && !maps.roughness) {
            if (const auto pixels = pixels_of(*held)) {
                constexpr float k_exponent = 1000.0F;
                const float stated = stated_number(properties, "$mat.shininess").value_or(0.0F);
                maps.roughness = holding(*held, roughness_of_shininess(*pixels, stated > 0.0F ? stated : k_exponent));
            }
        }
        if (const auto* held = older("Height"); held && !maps.normal) {
            if (const auto pixels = pixels_of(*held)) {
                if (is_coloured(*pixels)) {
                    maps.normal = *held;
                } else {
                    const float scale = stated_number(properties, "$tex.bumpmult")
                                            .value_or(stated_number(properties, "$mat.bumpscaling").value_or(1.0F));
                    maps.normal = holding(*held, normals_of_height(*pixels, scale));
                }
            }
        }
    }

    Buffers::LayerTable::Entry layer_entry(const Kakshya::MeshAssemblyMaterial& material,
        const std::filesystem::path& directory, ResolvedTextures& resolved)
    {
        const auto* held_maps = material.facets.get<Kakshya::MeshAssemblyMaps>();
        auto maps = held_maps ? *held_maps : Kakshya::MeshAssemblyMaps {};
        if (!maps.base_color && !material.diffuse_embedded && !material.diffuse_path.empty()) {
            maps.base_color = Kakshya::MeshAssemblyTexture { .path = material.diffuse_path };
        }
        take_older_maps(maps, material.facets.get<Kakshya::MeshAssemblyProperties>(), directory, resolved);

        const auto image_of = [&](const std::optional<Kakshya::MeshAssemblyTexture>& texture,
                                  bool colour) -> std::shared_ptr<Core::VKImage> {
            if (!texture) {
                return nullptr;
            }
            const std::string key = (colour ? "colour\n" : "data\n") + texture_identity(*texture);
            if (const auto found = resolved.images.find(key); found != resolved.images.end()) {
                return found->second;
            }
            const auto pixels = texture_pixels(*texture, directory, resolved.reader,
                Portal::Graphics::get_texture_manager().supports_block_compression());
            if (!pixels) {
                MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                    "make_layer_table: no image for '{}' of material '{}'", texture->path, material.name);
            }
            auto image = pixels ? upload_layer(*pixels, colour) : nullptr;
            resolved.images.emplace(key, image);
            return image;
        };

        std::shared_ptr<Core::VKImage> base;
        if (const auto cut = cutout_pixels(material, directory, resolved.reader)) {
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

        const bool legacy = names("$clr.diffuse") && !names("$clr.base");
        if (legacy && maps.opacity && surface.base_color.a <= 0.0F) {
            surface.base_color.a = 1.0F;
        }
        const auto stated = [&](std::string_view key) {
            return held_surface && (!legacy || names(key));
        };
        const auto factor = [&](std::string_view key, float value, bool mapped) {
            return stated(key) ? value : (mapped ? 1.0F : -1.0F);
        };
        const float metallic = factor("$mat.metallicFactor", surface.metallic, maps.metalness.has_value());
        const float roughness = factor("$mat.roughnessFactor", surface.roughness, maps.roughness.has_value());
        if (legacy && maps.emissive && !names("$clr.emissive")) {
            surface.emissive = glm::vec3(1.0F);
        }

        Buffers::LayerTable::Entry entry;
        entry.first.push_back(std::move(base));
        for (uint32_t position = 1; position < k_layer_images; ++position) {
            const auto& map = k_table_maps[position];
            entry.first.push_back(image_of(maps.*map.member, map.colour));
        }

        entry.second.assign(k_layer_values, glm::vec4(0.0F));
        entry.second[0] = surface.base_color;
        entry.second[1] = glm::vec4(surface.emissive, surface.alpha_cutoff);
        entry.second[2] = glm::vec4(metallic, roughness, static_cast<float>(surface.alpha),
            surface.double_sided ? 1.0F : 0.0F);
        entry.second[k_shading_value] = glm::vec4(surface.normal_scale, surface.occlusion_strength,
            surface.unlit ? 1.0F : 0.0F, surface.transmission);
        entry.second[16] = glm::vec4(surface.ior, surface.thickness, surface.attenuation_distance, surface.specular);
        entry.second[17] = glm::vec4(surface.specular_color, surface.clearcoat);
        entry.second[18] = glm::vec4(surface.clearcoat_roughness, surface.clearcoat_normal_scale,
            surface.sheen_roughness, surface.anisotropy);
        entry.second[19] = glm::vec4(surface.sheen_color, surface.anisotropy_rotation);
        entry.second[20] = glm::vec4(surface.attenuation_color, surface.iridescence);
        entry.second[21] = glm::vec4(surface.iridescence_ior, surface.iridescence_thickness_min,
            surface.iridescence_thickness_max, surface.dispersion);

        const bool packed = maps.metalness && maps.roughness
            && texture_identity(*maps.metalness) == texture_identity(*maps.roughness);
        std::vector<uint32_t> sets;
        for (uint32_t position = 0; position < k_layer_images; ++position) {
            const auto shown = (maps.*k_table_maps[position].member).value_or(Kakshya::MeshAssemblyTexture {});
            float channel = 0.0F;
            if (position == 1 || position == 12) {
                channel = normal_layout(entry.first[position]);
            } else if (packed && (position == 2 || position == 3)) {
                channel = position == 2 ? 2.0F : 1.0F;
            }

            uint32_t slot = 0;
            if (shown.uv_set > 0) {
                const auto found = std::ranges::find(sets, shown.uv_set);
                if (found != sets.end()) {
                    slot = static_cast<uint32_t>(found - sets.begin()) + 1;
                } else if (sets.size() < k_further_sets) {
                    sets.push_back(shown.uv_set);
                    slot = static_cast<uint32_t>(sets.size());
                } else {
                    MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                        "make_layer_table: material '{}' names more than {} further UV sets, so its {} map uses the first",
                        material.name, k_further_sets, k_table_maps[position].name);
                }
            }

            const auto transform = shown.transform.value_or(Kakshya::MeshAssemblyUvTransform {});
            entry.second[map_value(position)] = glm::vec4(transform.linear[0], transform.linear[1]);
            entry.second[map_value(position) + 1] = glm::vec4(transform.offset,
                static_cast<float>(shown.wrap_u) + 4.0F * static_cast<float>(shown.wrap_v),
                channel + 4.0F * static_cast<float>(slot));
        }
        for (size_t i = 0; i < sets.size(); ++i) {
            entry.second[k_sets_value][static_cast<glm::length_t>(i)] = static_cast<float>(sets[i]);
        }
        return entry;
    }

}

void write_keyed_entry(Buffers::LayerTable& table, uint32_t entry,
    const Kakshya::MeshAssemblyMaterial& material, std::span<const Kakshya::MeshAssemblyMotion> motions)
{
    auto values = table.get_values(entry);
    if (values.size() != k_layer_values) {
        return;
    }
    const auto* held_surface = material.facets.get<Kakshya::MeshAssemblySurface>();
    const auto surface = held_surface ? *held_surface : Kakshya::MeshAssemblySurface {};
    const auto* maps = material.facets.get<Kakshya::MeshAssemblyMaps>();
    const auto colour = [](glm::vec4& into, const glm::vec3& from) { into = glm::vec4(from, into.w); };

    using Value = Kakshya::MeshAssemblyValue;
    for (const auto& motion : motions) {
        for (const auto& track : motion.tracks) {
            if (track.index != entry || Kakshya::target_of(track.value) != Kakshya::MeshAssemblyTarget::Material) {
                continue;
            }
            switch (track.value) {
            case Value::BaseColor:
                values[0] = surface.base_color;
                break;
            case Value::Emissive:
                colour(values[1], surface.emissive);
                break;
            case Value::AlphaCutoff:
                values[1].w = surface.alpha_cutoff;
                break;
            case Value::Metallic:
                values[2].x = surface.metallic;
                break;
            case Value::Roughness:
                values[2].y = surface.roughness;
                break;
            case Value::NormalScale:
                values[k_shading_value].x = surface.normal_scale;
                break;
            case Value::OcclusionStrength:
                values[k_shading_value].y = surface.occlusion_strength;
                break;
            case Value::Transmission:
                values[k_shading_value].w = surface.transmission;
                break;
            case Value::Ior:
                values[16].x = surface.ior;
                break;
            case Value::Thickness:
                values[16].y = surface.thickness;
                break;
            case Value::AttenuationDistance:
                values[16].z = surface.attenuation_distance;
                break;
            case Value::Specular:
                values[16].w = surface.specular;
                break;
            case Value::SpecularColor:
                colour(values[17], surface.specular_color);
                break;
            case Value::Clearcoat:
                values[17].w = surface.clearcoat;
                break;
            case Value::ClearcoatRoughness:
                values[18].x = surface.clearcoat_roughness;
                break;
            case Value::ClearcoatNormalScale:
                values[18].y = surface.clearcoat_normal_scale;
                break;
            case Value::SheenRoughness:
                values[18].z = surface.sheen_roughness;
                break;
            case Value::Anisotropy:
                values[18].w = surface.anisotropy;
                break;
            case Value::SheenColor:
                colour(values[19], surface.sheen_color);
                break;
            case Value::AnisotropyRotation:
                values[19].w = surface.anisotropy_rotation;
                break;
            case Value::AttenuationColor:
                colour(values[20], surface.attenuation_color);
                break;
            case Value::Iridescence:
                values[20].w = surface.iridescence;
                break;
            case Value::IridescenceIor:
                values[21].x = surface.iridescence_ior;
                break;
            case Value::IridescenceThicknessMin:
                values[21].y = surface.iridescence_thickness_min;
                break;
            case Value::IridescenceThicknessMax:
                values[21].z = surface.iridescence_thickness_max;
                break;
            case Value::Dispersion:
                values[21].w = surface.dispersion;
                break;
            case Value::UvOffset:
            case Value::UvRotation:
            case Value::UvScale: {
                const auto* wanted = maps ? Kakshya::map_at(*maps, track.map) : nullptr;
                if (!wanted || !*wanted) {
                    break;
                }
                const auto transform = (*wanted)->transform.value_or(Kakshya::MeshAssemblyUvTransform {});
                for (uint32_t position = 0; position < k_layer_images; ++position) {
                    const auto member = k_table_maps[position].member;
                    if (member && &(maps->*member) == wanted) {
                        values[map_value(position)] = glm::vec4(transform.linear[0], transform.linear[1]);
                        values[map_value(position) + 1].x = transform.offset.x;
                        values[map_value(position) + 1].y = transform.offset.y;
                    }
                }
                break;
            }
            default:
                break;
            }
        }
    }
    table.set_values(entry, values);
}

void prime_keyed_entries(Buffers::LayerTable& table, std::span<const Kakshya::MeshAssemblyMotion> motions)
{
    static constexpr float k_unseen = 1.0e-5F;
    using Value = Kakshya::MeshAssemblyValue;
    for (const auto& motion : motions) {
        for (const auto& track : motion.tracks) {
            if (Kakshya::target_of(track.value) != Kakshya::MeshAssemblyTarget::Material) {
                continue;
            }
            const auto entry = static_cast<uint32_t>(track.index);
            auto values = table.get_values(entry);
            if (values.size() != k_layer_values) {
                continue;
            }
            const auto raise = [](float& value) { value = std::max(value, k_unseen); };
            switch (track.value) {
            case Value::Transmission:
                raise(values[k_shading_value].w);
                break;
            case Value::Ior:
                values[16].x += values[16].x == 1.5F ? k_unseen : 0.0F;
                break;
            case Value::Specular:
                values[16].w -= values[16].w == 1.0F ? k_unseen : 0.0F;
                break;
            case Value::Clearcoat:
                raise(values[17].w);
                break;
            case Value::SheenColor:
                raise(values[19].x);
                break;
            case Value::Anisotropy:
                raise(values[18].w);
                break;
            case Value::Iridescence:
                raise(values[20].w);
                break;
            default:
                continue;
            }
            table.set_values(entry, values);
        }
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
    std::vector<std::vector<Portal::Graphics::SamplerConfig>> samplers;
    entries.reserve(materials.size() + 1);
    samplers.reserve(materials.size() + 1);
    for (const auto& material : materials) {
        entries.push_back(layer_entry(material, directory, resolved));
        samplers.push_back(entry_samplers(material));
    }
    entries.push_back(layer_entry({}, directory, resolved));

    return Buffers::LayerTable::create(entries, max_extent, samplers);
}

namespace {

    /** @brief Four channel pixels as 8 bit, float colour encoded as sRGB. */
    std::optional<Kakshya::ImageData> eight_bit(const Kakshya::ImageData& pixels, bool colour)
    {
        using Kakshya::ImageFormat;
        if (pixels.channels != 4 || !pixels.is_consistent()) {
            return std::nullopt;
        }
        auto out = Kakshya::ImageData::allocate(pixels.width, pixels.height, 4, ImageFormat::RGBA8);
        if (!out) {
            return std::nullopt;
        }
        auto& bytes = *out->as_uint8();
        if (const auto* narrow = pixels.as_uint8()) {
            bytes = *narrow;
            return out;
        }

        const bool half = pixels.format == ImageFormat::RGBA16F;
        const bool linear = colour && (half || pixels.as_float());
        std::visit([&](const auto& held) {
            using Element = typename std::decay_t<decltype(held)>::value_type;
            for (size_t i = 0; i < held.size(); ++i) {
                float value {};
                if constexpr (std::is_same_v<Element, uint16_t>) {
                    value = half ? Kakshya::half_to_float(held[i]) : static_cast<float>(held[i]) / 65535.0F;
                } else {
                    value = static_cast<float>(held[i]);
                }
                value = std::isfinite(value) ? std::clamp(value, 0.0F, 1.0F) : 0.0F;
                if (linear && i % 4 != 3) {
                    value = Kinesis::linear_to_srgb(glm::vec3(value)).x;
                }
                bytes[i] = static_cast<uint8_t>(value * 255.0F + 0.5F);
            }
        }, pixels.pixels);
        return out;
    }

    /** @brief A two channel normal map as 8 bit, with the third channel rebuilt. */
    std::optional<Kakshya::ImageData> rebuilt_normal(const Kakshya::ImageData& pixels, bool signed_channels)
    {
        if (pixels.channels != 4 || !pixels.is_consistent()) {
            return std::nullopt;
        }
        auto out = Kakshya::ImageData::allocate(pixels.width, pixels.height, 4, Kakshya::ImageFormat::RGBA8);
        if (!out) {
            return std::nullopt;
        }
        auto& bytes = *out->as_uint8();
        const auto* narrow = pixels.as_uint8();
        const auto* wide = pixels.as_uint16();
        if (!narrow && !wide) {
            return std::nullopt;
        }

        const auto encoded = [](float value) {
            return static_cast<uint8_t>(std::clamp(value * 0.5F + 0.5F, 0.0F, 1.0F) * 255.0F + 0.5F);
        };
        for (size_t at = 0; at < bytes.size(); at += 4) {
            const auto read = [&](size_t channel) {
                const float held = narrow
                    ? static_cast<float>((*narrow)[at + channel]) / 255.0F
                    : Kakshya::half_to_float((*wide)[at + channel]);
                return signed_channels ? held : held * 2.0F - 1.0F;
            };
            const glm::vec2 across(read(0), read(1));
            bytes[at] = encoded(across.x);
            bytes[at + 1] = encoded(across.y);
            bytes[at + 2] = encoded(std::sqrt(std::max(1.0F - glm::dot(across, across), 0.0F)));
            bytes[at + 3] = 255;
        }
        return out;
    }

    /** @brief The wrap modes, filters and UV transform an entry states for a position. */
    Kakshya::MeshAssemblyTexture layer_texture(const std::vector<glm::vec4>& values, uint32_t position,
        std::string name, Kakshya::ImageData image, const std::optional<Portal::Graphics::SamplerConfig>& sampler)
    {
        const glm::vec4 linear = values[map_value(position)];
        const glm::vec4 sampling = values[map_value(position) + 1];
        const auto wraps = static_cast<uint32_t>(sampling.z);

        Kakshya::MeshAssemblyTexture texture {
            .path = std::move(name),
            .image = std::make_shared<const Kakshya::ImageData>(std::move(image)),
            .wrap_u = static_cast<Kakshya::MeshAssemblyWrap>(wraps % 4U),
            .wrap_v = static_cast<Kakshya::MeshAssemblyWrap>(wraps / 4U)
        };
        if (const uint32_t slot = static_cast<uint32_t>(sampling.w) / 4U; slot > 0 && slot <= k_further_sets) {
            texture.uv_set = static_cast<uint32_t>(values[k_sets_value][static_cast<glm::length_t>(slot - 1)]);
        }
        if (sampler) {
            read_sampler(*sampler, texture);
        }

        const Kakshya::MeshAssemblyUvTransform transform {
            .linear = { glm::vec2(linear.x, linear.y), glm::vec2(linear.z, linear.w) },
            .offset = { sampling.x, sampling.y }
        };
        if (transform.linear != glm::mat2(1.0F) || transform.offset != glm::vec2(0.0F)) {
            texture.transform = transform;
        }
        return texture;
    }

    /** @brief One image holding roughness in green and metalness in blue, each from its own channel. */
    Kakshya::ImageData pack_response(const std::optional<Kakshya::ImageData>& metalness, uint32_t metal_channel,
        const std::optional<Kakshya::ImageData>& roughness, uint32_t rough_channel)
    {
        const uint32_t width = std::max(metalness ? metalness->width : 1U, roughness ? roughness->width : 1U);
        const uint32_t height = std::max(metalness ? metalness->height : 1U, roughness ? roughness->height : 1U);
        auto packed = *Kakshya::ImageData::allocate(width, height, 4, Kakshya::ImageFormat::RGBA8);
        auto& out = *packed.as_uint8();

        const auto read = [width, height](const std::optional<Kakshya::ImageData>& from,
                              uint32_t channel, uint32_t x, uint32_t y) -> uint8_t {
            if (!from) {
                return 255;
            }
            const size_t column = static_cast<size_t>(x) * from->width / width;
            const size_t row = static_cast<size_t>(y) * from->height / height;
            return (*from->as_uint8())[(row * from->width + column) * 4 + std::min(channel, 3U)];
        };
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const size_t at = (static_cast<size_t>(y) * width + x) * 4;
                out[at] = 255;
                out[at + 1] = read(roughness, rough_channel, x, y);
                out[at + 2] = read(metalness, metal_channel, x, y);
                out[at + 3] = 255;
            }
        }
        return packed;
    }

}

bool holds_materials(const Buffers::LayerTable& table)
{
    return table.images_per_entry() == k_layer_images && table.values_per_entry() == k_layer_values;
}

std::optional<Kakshya::MeshAssemblyMaterial> read_layer_material(
    const Buffers::LayerTable& table, uint32_t entry)
{
    if (!holds_materials(table) || entry + 1 >= table.entry_count()) {
        return std::nullopt;
    }

    const auto values = table.get_values(entry);
    const auto name = "layer" + std::to_string(entry);
    const auto pixels = [&table, entry](uint32_t position, bool colour) -> std::optional<Kakshya::ImageData> {
        const auto held = table.download_image(entry, position);
        return held ? eight_bit(*held, colour) : std::nullopt;
    };
    const auto texture = [&](uint32_t position, bool colour) -> std::optional<Kakshya::MeshAssemblyTexture> {
        auto image = pixels(position, colour);
        if (!image) {
            return std::nullopt;
        }
        return layer_texture(values, position, name + "_" + std::to_string(position), std::move(*image),
            table.sampler_of(entry, position));
    };

    Kakshya::MeshAssemblyMaps maps;
    const auto normal_map = [&](uint32_t position) -> std::optional<Kakshya::MeshAssemblyTexture> {
        const auto channels = static_cast<uint32_t>(values[map_value(position) + 1].w) % 4U;
        if (channels == 0) {
            return texture(position, false);
        }
        const auto held = table.download_image(entry, position);
        auto rebuilt = held ? rebuilt_normal(*held, channels == 2) : std::nullopt;
        return rebuilt
            ? std::optional(layer_texture(values, position, name + "_" + std::to_string(position),
                  std::move(*rebuilt), table.sampler_of(entry, position)))
            : std::nullopt;
    };
    for (uint32_t position = 0; position < k_layer_images; ++position) {
        if (position == 2 || position == 3) {
            continue;
        }
        const auto& map = k_table_maps[position];
        maps.*map.member = position == 1 || position == 12 ? normal_map(position) : texture(position, map.colour);
    }

    constexpr uint32_t metal = 2;
    constexpr uint32_t rough = 3;
    const auto metal_channel = static_cast<uint32_t>(values[map_value(metal) + 1].w) % 4U;
    const auto rough_channel = static_cast<uint32_t>(values[map_value(rough) + 1].w) % 4U;
    const auto metal_at = table.location(entry, metal);
    const auto rough_at = table.location(entry, rough);
    if (metal_at && metal_at == rough_at && metal_channel == 2 && rough_channel == 1) {
        maps.roughness = texture(rough, false);
        maps.metalness = maps.roughness;
    } else if (metal_at || rough_at) {
        auto packed = pack_response(pixels(metal, false), metal_channel, pixels(rough, false), rough_channel);
        maps.roughness = layer_texture(values, rough_at ? rough : metal, name + "_response", std::move(packed),
            table.sampler_of(entry, rough_at ? rough : metal));
        maps.metalness = maps.roughness;
    }

    Kakshya::MeshAssemblyMaterial material { .name = name };
    material.facets.set(Kakshya::MeshAssemblySurface {
        .base_color = values[0],
        .metallic = values[2].x < 0.0F ? 0.0F : values[2].x,
        .roughness = values[2].y < 0.0F ? 0.5F : values[2].y,
        .emissive = glm::vec3(values[1]),
        .alpha_cutoff = values[1].w,
        .alpha = static_cast<Kakshya::MeshAssemblyAlpha>(static_cast<int>(values[2].z)),
        .double_sided = values[2].w != 0.0F,
        .normal_scale = values[k_shading_value].x,
        .occlusion_strength = values[k_shading_value].y,
        .unlit = values[k_shading_value].z != 0.0F,
        .ior = values[16].x,
        .transmission = values[k_shading_value].w,
        .thickness = values[16].y,
        .attenuation_distance = values[16].z,
        .attenuation_color = glm::vec3(values[20]),
        .specular = values[16].w,
        .specular_color = glm::vec3(values[17]),
        .clearcoat = values[17].w,
        .clearcoat_roughness = values[18].x,
        .clearcoat_normal_scale = values[18].y,
        .sheen_color = glm::vec3(values[19]),
        .sheen_roughness = values[18].z,
        .anisotropy = values[18].w,
        .anisotropy_rotation = values[19].w,
        .iridescence = values[20].w,
        .iridescence_ior = values[21].x,
        .iridescence_thickness_min = values[21].y,
        .iridescence_thickness_max = values[21].z,
        .dispersion = values[21].w });
    if (maps.base_color) {
        material.diffuse_path = maps.base_color->path;
        material.diffuse_embedded = true;
    }
    if (std::ranges::any_of(k_table_maps, [&maps](const auto& map) { return (maps.*map.member).has_value(); })) {
        material.facets.set(std::move(maps));
    }
    return material;
}

namespace {

    constexpr size_t k_sampler_fields = 12;
    constexpr uint32_t k_no_image = std::numeric_limits<uint32_t>::max();

    template <typename T>
    bool add_tensor(Kakshya::TensorSet& set, std::span<const T> values, std::vector<uint64_t> shape, std::string name)
    {
        auto tensor = Kakshya::TensorData::from_values<T>(values, std::move(shape), std::move(name));
        if (tensor) {
            set.tensors.push_back(std::move(*tensor));
        }
        return tensor.has_value();
    }

    /** @brief Hold an image's pixels in a set under the next free index. */
    bool add_image(Kakshya::TensorSet& set, uint32_t index, const Kakshya::ImageData& pixels, uint32_t levels)
    {
        const std::string name = "image" + std::to_string(index);
        const std::array<uint32_t, 5> info { pixels.width, pixels.height, pixels.channels,
            static_cast<uint32_t>(pixels.format), levels };
        const std::span bytes(static_cast<const uint8_t*>(pixels.data()), pixels.byte_size());
        return add_tensor<uint8_t>(set, bytes, { bytes.size() }, name)
            && add_tensor<uint32_t>(set, info, { info.size() }, name + "_info");
    }

    std::array<float, k_sampler_fields> sampler_fields(const Portal::Graphics::SamplerConfig& sampler)
    {
        return { static_cast<float>(sampler.mag_filter), static_cast<float>(sampler.min_filter),
            static_cast<float>(sampler.address_mode_u), static_cast<float>(sampler.address_mode_v),
            static_cast<float>(sampler.address_mode_w), sampler.max_anisotropy,
            sampler.enable_mipmaps ? 1.0F : 0.0F,
            sampler.mip_filter ? static_cast<float>(*sampler.mip_filter) : -1.0F,
            static_cast<float>(sampler.border_color), sampler.lod_bias, sampler.min_lod, sampler.max_lod };
    }

    Portal::Graphics::SamplerConfig sampler_from(std::span<const float, k_sampler_fields> fields)
    {
        using Portal::Graphics::AddressMode;
        using Portal::Graphics::FilterMode;
        Portal::Graphics::SamplerConfig sampler;
        sampler.mag_filter = static_cast<FilterMode>(static_cast<int>(fields[0]));
        sampler.min_filter = static_cast<FilterMode>(static_cast<int>(fields[1]));
        sampler.address_mode_u = static_cast<AddressMode>(static_cast<int>(fields[2]));
        sampler.address_mode_v = static_cast<AddressMode>(static_cast<int>(fields[3]));
        sampler.address_mode_w = static_cast<AddressMode>(static_cast<int>(fields[4]));
        sampler.max_anisotropy = fields[5];
        sampler.enable_mipmaps = fields[6] != 0.0F;
        if (fields[7] >= 0.0F) {
            sampler.mip_filter = static_cast<FilterMode>(static_cast<int>(fields[7]));
        }
        sampler.border_color = static_cast<Portal::Graphics::BorderColor>(static_cast<int>(fields[8]));
        sampler.lod_bias = fields[9];
        sampler.min_lod = fields[10];
        sampler.max_lod = fields[11];
        return sampler;
    }

    template <typename T>
    std::optional<std::vector<T>> tensor_values(IO::NpzReader& reader, const std::string& name)
    {
        const auto tensor = reader.read(name);
        return tensor ? tensor->to_vector<T>() : std::nullopt;
    }

    std::shared_ptr<Core::VKImage> read_image_entry(IO::NpzReader& reader, uint32_t index)
    {
        const std::string name = "image" + std::to_string(index);
        const auto info = tensor_values<uint32_t>(reader, name + "_info");
        const auto bytes = tensor_values<uint8_t>(reader, name);
        if (!info || info->size() != 5 || !bytes) {
            return nullptr;
        }
        const auto format = static_cast<Kakshya::ImageFormat>((*info)[3]);
        const uint32_t levels = (*info)[4];
        auto pixels = Kakshya::ImageData::allocate((*info)[0], (*info)[1], (*info)[2], format,
            Kakshya::block_bytes(format) > 0 ? levels : 1U);
        if (!pixels || pixels->byte_size() != bytes->size()) {
            return nullptr;
        }
        std::memcpy(pixels->data(), bytes->data(), bytes->size());
        return Portal::Graphics::get_texture_manager().create_2d(
            pixels->width, pixels->height, format, pixels->data(), levels);
    }

}

bool write_layer_file(const std::string& path, const std::shared_ptr<Buffers::LayerTable>& table,
    const std::vector<std::shared_ptr<Core::VKImage>>& textures)
{
    const auto failed = [&path](std::string_view reason) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "write_layer_file: '{}': {}", path, reason);
        return false;
    };
    if (!table && textures.empty()) {
        return failed("there is no table and no texture");
    }

    Kakshya::TensorSet set;
    uint32_t held = 0;
    bool complete = true;

    if (table) {
        const uint32_t entries = table->entry_count();
        const uint32_t images = table->images_per_entry();
        const uint32_t values = table->values_per_entry();
        const std::array<uint32_t, 3> shape { entries, images, values };
        complete = add_tensor<uint32_t>(set, shape, { shape.size() }, "table");

        std::vector<float> numbers;
        std::vector<uint32_t> references;
        std::vector<float> samplers;
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> placed;
        for (uint32_t entry = 0; entry < entries; ++entry) {
            for (const auto& value : table->get_values(entry)) {
                numbers.insert(numbers.end(), { value.x, value.y, value.z, value.w });
            }
            for (uint32_t position = 0; position < images; ++position) {
                const auto fields = sampler_fields(
                    table->sampler_of(entry, position).value_or(Buffers::LayerTable::default_sampler()));
                samplers.insert(samplers.end(), fields.begin(), fields.end());

                const auto at = table->location(entry, position);
                if (!at) {
                    references.push_back(k_no_image);
                    continue;
                }
                const auto [found, added] = placed.try_emplace(*at, held);
                if (added) {
                    const auto pixels = table->download_image(entry, position, true);
                    if (!pixels) {
                        return failed("an image of the table cannot be read");
                    }
                    complete = complete && add_image(set, held++, *pixels, pixels->mip_levels);
                }
                references.push_back(found->second);
            }
        }
        if (!numbers.empty()) {
            complete = complete && add_tensor<float>(set, numbers, { numbers.size() }, "table_values");
        }
        if (!references.empty()) {
            complete = complete && add_tensor<uint32_t>(set, references, { references.size() }, "table_images")
                && add_tensor<float>(set, samplers, { samplers.size() }, "table_samplers");
        }
    }

    std::vector<uint32_t> loose;
    std::unordered_map<const Core::VKImage*, uint32_t> placed;
    for (const auto& texture : textures) {
        if (!texture) {
            loose.push_back(k_no_image);
            continue;
        }
        const auto [found, added] = placed.try_emplace(texture.get(), held);
        if (added) {
            auto& loom = Portal::Graphics::get_texture_manager();
            const auto pixels = loom.download_image(texture, vk::ImageLayout::eShaderReadOnlyOptimal,
                vk::PipelineStageFlagBits2::eFragmentShader, true);
            if (!pixels) {
                return failed("a texture cannot be read");
            }
            complete = complete && add_image(set, held++, *pixels, texture->get_mip_levels());
        }
        loose.push_back(found->second);
    }
    if (!loose.empty()) {
        complete = complete && add_tensor<uint32_t>(set, loose, { loose.size() }, "textures");
    }

    if (!complete) {
        return failed("its contents cannot be held as tensors");
    }
    IO::NpzWriter writer;
    return writer.write(path, set) || failed(writer.get_last_error());
}

bool write_surface_file(const std::string& path, std::span<const Nodes::Network::MeshSlot> slots)
{
    const auto failed = [&path](std::string_view reason) {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "write_surface_file: '{}': {}", path, reason);
        return false;
    };
    if (std::ranges::none_of(slots, [](const auto& slot) { return slot.refinement != nullptr; })) {
        return failed("no slot has a refinement");
    }

    Kakshya::TensorSet set;
    bool complete = true;
    const auto words = [&](std::span<const uint32_t> values, const std::string& name) {
        if (!values.empty()) {
            complete = complete && add_tensor<uint32_t>(set, values, { values.size() }, name);
        }
    };
    const auto numbers = [&](std::span<const float> values, const std::string& name) {
        if (!values.empty()) {
            complete = complete && add_tensor<float>(set, values, { values.size() }, name);
        }
    };
    const auto weights = [&](const Kinesis::VertexWeights& held, const std::string& name) {
        words(held.offsets, name + "_offsets");
        words(held.sources, name + "_sources");
        numbers(held.weights, name + "_weights");
    };

    const std::array<uint32_t, 1> count { static_cast<uint32_t>(slots.size()) };
    words(count, "slots");

    for (size_t i = 0; i < slots.size(); ++i) {
        const auto& slot = slots[i];
        if (!slot.refinement) {
            continue;
        }
        const auto& tables = slot.refinement->tables();
        const std::string at = "s" + std::to_string(i) + "_";
        const std::array<uint32_t, 2> info { tables.coarse_count, tables.smooth_normals ? 1U : 0U };
        words(info, at + "info");
        weights(tables.shape, at + "shape");
        weights(tables.surface, at + "surface");
        words(tables.pairs.offsets, at + "pair_offsets");
        words(tables.pairs.neighbours, at + "pair_neighbours");
        words(tables.faces.sizes, at + "face_sizes");
        words(tables.faces.corners, at + "face_corners");
        words(tables.face_vertex, at + "face_vertex");
        words(tables.coarse_triangles, at + "coarse_triangles");
        numbers(tables.heights, at + "heights");
        if (!tables.heights.empty()) {
            weights(tables.around, at + "around");
        }

        if (slot.node) {
            const auto& drawn = slot.node->get_mesh_vertices();
            std::vector<uint32_t> held(drawn.size() * sizeof(Kakshya::MeshVertex) / sizeof(uint32_t));
            std::memcpy(held.data(), drawn.data(), held.size() * sizeof(uint32_t));
            words(held, at + "drawn");
            words(slot.node->get_mesh_indices(), at + "drawn_triangles");
        }
        if (slot.coarse_rest) {
            const auto& rest = *slot.coarse_rest;
            std::vector<uint32_t> held(rest.size() * sizeof(Kakshya::MeshVertex) / sizeof(uint32_t));
            std::memcpy(held.data(), rest.data(), held.size() * sizeof(uint32_t));
            words(held, at + "coarse_rest");
        }
        if (slot.vertex_sets) {
            const auto flat = [&](const auto& values, const std::string& name) {
                std::vector<float> held(values.size() * sizeof(values[0]) / sizeof(float));
                std::memcpy(held.data(), values.data(), held.size() * sizeof(float));
                numbers(held, name);
            };
            const std::array<uint32_t, 2> sets { static_cast<uint32_t>(slot.vertex_sets->uvs.size()),
                static_cast<uint32_t>(slot.vertex_sets->colors.size()) };
            words(sets, at + "sets");
            for (size_t k = 0; k < slot.vertex_sets->uvs.size(); ++k) {
                flat(slot.vertex_sets->uvs[k], at + "uv" + std::to_string(k));
            }
            for (size_t k = 0; k < slot.vertex_sets->colors.size(); ++k) {
                flat(slot.vertex_sets->colors[k], at + "color" + std::to_string(k));
            }
        }
    }

    if (!complete) {
        return failed("its contents cannot be held as tensors");
    }
    IO::NpzWriter writer;
    return writer.write(path, set) || failed(writer.get_last_error());
}

std::optional<std::vector<Nodes::Network::MeshSlot>> read_surface_file(const std::string& path)
{
    const auto failed = [&path](std::string_view reason) -> std::optional<std::vector<Nodes::Network::MeshSlot>> {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "read_surface_file: '{}': {}", path, reason);
        return std::nullopt;
    };
    IO::NpzReader reader;
    if (!reader.open(path)) {
        return failed(reader.get_last_error());
    }
    const auto described = reader.describe();
    bool complete = true;
    const auto held = [&]<typename T>(std::type_identity<T>, const std::string& name) -> std::vector<T> {
        if (std::ranges::none_of(described, [&name](const auto& spec) { return spec.name == name; })) {
            return {};
        }
        auto values = tensor_values<T>(reader, name);
        complete = complete && values.has_value();
        return values ? std::move(*values) : std::vector<T> {};
    };
    const auto words = [&](const std::string& name) { return held(std::type_identity<uint32_t> {}, name); };
    const auto numbers = [&](const std::string& name) { return held(std::type_identity<float> {}, name); };
    const auto weights = [&](const std::string& name) {
        Kinesis::VertexWeights out;
        out.offsets = words(name + "_offsets");
        out.sources = words(name + "_sources");
        out.weights = numbers(name + "_weights");
        if (out.offsets.empty()) {
            out.offsets = { 0 };
        }
        return out;
    };

    const auto count = words("slots");
    if (count.size() != 1) {
        return failed("it states no slots");
    }
    std::vector<Nodes::Network::MeshSlot> slots(count.front());

    for (size_t i = 0; i < slots.size(); ++i) {
        auto& slot = slots[i];
        const std::string at = "s" + std::to_string(i) + "_";
        const auto info = words(at + "info");
        if (info.size() != 2) {
            continue;
        }
        Kakshya::MeshRefinement::Tables tables;
        tables.coarse_count = info[0];
        tables.smooth_normals = info[1] != 0;
        tables.shape = weights(at + "shape");
        tables.surface = weights(at + "surface");
        tables.pairs.offsets = words(at + "pair_offsets");
        tables.pairs.neighbours = words(at + "pair_neighbours");
        if (tables.pairs.offsets.empty()) {
            return failed("a refinement has no corner pairs");
        }
        tables.faces.sizes = words(at + "face_sizes");
        tables.faces.corners = words(at + "face_corners");
        tables.face_vertex = words(at + "face_vertex");
        tables.coarse_triangles = words(at + "coarse_triangles");
        tables.heights = numbers(at + "heights");
        tables.around = weights(at + "around");
        slot.refinement = Kakshya::MeshRefinement::restore(std::move(tables));
        if (!slot.refinement) {
            return failed("the tables of a refinement do not fit each other");
        }

        if (const auto drawn = words(at + "drawn"); !drawn.empty()) {
            std::vector<Kakshya::MeshVertex> vertices(drawn.size() * sizeof(uint32_t) / sizeof(Kakshya::MeshVertex));
            std::memcpy(vertices.data(), drawn.data(), vertices.size() * sizeof(Kakshya::MeshVertex));
            const auto triangles = words(at + "drawn_triangles");
            const auto mesh = Kakshya::MeshData::from_vertices(vertices, std::span<const uint32_t>(triangles));
            if (!mesh) {
                return failed("the vertices of a slot do not make a mesh");
            }
            slot.node = std::make_shared<Nodes::GpuSync::MeshWriterNode>();
            slot.node->set_mesh(*mesh);
            slot.node->compute_frame();
        }
        if (const auto rest = words(at + "coarse_rest"); !rest.empty()) {
            std::vector<Kakshya::MeshVertex> vertices(rest.size() * sizeof(uint32_t) / sizeof(Kakshya::MeshVertex));
            if (vertices.size() != slot.refinement->coarse_vertex_count()) {
                return failed("the rest vertices of a slot do not fit its refinement");
            }
            std::memcpy(vertices.data(), rest.data(), vertices.size() * sizeof(Kakshya::MeshVertex));
            slot.coarse_rest = std::make_shared<const std::vector<Kakshya::MeshVertex>>(std::move(vertices));
        }
        if (const auto sets = words(at + "sets"); sets.size() == 2) {
            Kakshya::MeshAssemblyVertexSets out;
            const auto shaped = [&](auto& into, const std::string& name) {
                const auto flat = numbers(name);
                into.resize(flat.size() * sizeof(float) / sizeof(into[0]));
                std::memcpy(into.data(), flat.data(), into.size() * sizeof(into[0]));
            };
            out.uvs.resize(sets[0]);
            out.colors.resize(sets[1]);
            for (size_t k = 0; k < out.uvs.size(); ++k) {
                shaped(out.uvs[k], at + "uv" + std::to_string(k));
            }
            for (size_t k = 0; k < out.colors.size(); ++k) {
                shaped(out.colors[k], at + "color" + std::to_string(k));
            }
            slot.vertex_sets = std::make_shared<const Kakshya::MeshAssemblyVertexSets>(std::move(out));
        }
    }
    if (!complete) {
        return failed("a tensor cannot be read");
    }
    return slots;
}

std::optional<LayerFile> read_layer_file(const std::string& path)
{
    const auto failed = [&path](std::string_view reason) -> std::optional<LayerFile> {
        MF_ERROR(Journal::Component::IO, Journal::Context::FileIO, "read_layer_file: '{}': {}", path, reason);
        return std::nullopt;
    };
    IO::NpzReader reader;
    if (!reader.open(path)) {
        return failed(reader.get_last_error());
    }
    const auto described = reader.describe();
    const auto holds = [&described](std::string_view name) {
        return std::ranges::any_of(described, [name](const auto& spec) { return spec.name == name; });
    };

    auto& loom = Portal::Graphics::get_texture_manager();
    std::map<uint32_t, std::shared_ptr<Core::VKImage>> made;
    const auto release = [&] {
        for (const auto& [index, image] : made) {
            loom.release_image(image);
        }
    };
    bool complete = true;
    const auto image_at = [&](uint32_t index) -> std::shared_ptr<Core::VKImage> {
        if (index == k_no_image) {
            return nullptr;
        }
        auto found = made.find(index);
        if (found == made.end()) {
            found = made.emplace(index, read_image_entry(reader, index)).first;
        }
        complete = complete && found->second != nullptr;
        return found->second;
    };

    LayerFile out;
    if (holds("table")) {
        const auto shape = tensor_values<uint32_t>(reader, "table");
        if (!shape || shape->size() != 3) {
            return failed("its table has no shape");
        }
        const size_t entries = (*shape)[0];
        const size_t images = (*shape)[1];
        const size_t values = (*shape)[2];
        const auto numbers = values > 0 ? tensor_values<float>(reader, "table_values") : std::vector<float> {};
        const auto references = images > 0 ? tensor_values<uint32_t>(reader, "table_images") : std::vector<uint32_t> {};
        const auto samplers = images > 0 ? tensor_values<float>(reader, "table_samplers") : std::vector<float> {};
        if (!numbers || !references || !samplers || numbers->size() != entries * values * 4
            || references->size() != entries * images
            || samplers->size() != entries * images * k_sampler_fields) {
            return failed("its table does not fit its shape");
        }

        std::vector<Buffers::LayerTable::Entry> built(entries);
        std::vector<std::vector<Portal::Graphics::SamplerConfig>> sampling(entries);
        for (size_t entry = 0; entry < entries; ++entry) {
            for (size_t position = 0; position < images; ++position) {
                const size_t at = entry * images + position;
                built[entry].first.push_back(image_at((*references)[at]));
                sampling[entry].push_back(sampler_from(
                    std::span<const float, k_sampler_fields>(samplers->data() + at * k_sampler_fields, k_sampler_fields)));
            }
            for (size_t value = 0; value < values; ++value) {
                const float* at = numbers->data() + (entry * values + value) * 4;
                built[entry].second.emplace_back(at[0], at[1], at[2], at[3]);
            }
        }
        if (complete) {
            out.first = Buffers::LayerTable::create(built, 0, sampling);
        }
        release();
        made.clear();
        if (!out.first) {
            return failed("its table cannot be made");
        }
    }

    if (holds("textures")) {
        const auto loose = tensor_values<uint32_t>(reader, "textures");
        if (!loose) {
            return failed("its textures are not listed");
        }
        for (const uint32_t index : *loose) {
            auto image = image_at(index);
            loom.retain_image(image);
            out.second.push_back(std::move(image));
        }
        release();
        if (!complete) {
            for (const auto& image : out.second) {
                loom.release_image(image);
            }
            return failed("one of its images cannot be made");
        }
    }
    return out;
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
            const std::string key = "\nembedded" + material.diffuse_path;
            if (const auto found = resolved->images.find(key); found != resolved->images.end()) {
                return found->second;
            }
            auto& loom = Portal::Graphics::get_texture_manager();
            const auto* maps = material.facets.get<Kakshya::MeshAssemblyMaps>();
            const auto pixels = maps && maps->base_color
                ? texture_pixels(*maps->base_color, base_dir, resolved->reader, loom.supports_block_compression())
                : nullptr;
            if (!pixels) {
                return nullptr;
            }
            auto image = loom.create_2d(
                pixels->width, pixels->height, pixels->format, pixels->data(), pixels->mip_levels);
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
    uint64_t frame_interval,
    const SpatialWriteOptions& options)
{
    auto capture = std::make_unique<SpatialCapture>(scheduler, cache, std::move(sources));
    capture->start(max_frames, frame_interval, options);
    return capture;
}

} // namespace MayaFlux::IO::Detail
