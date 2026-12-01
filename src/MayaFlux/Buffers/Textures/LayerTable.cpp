#include "LayerTable.hpp"

#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/Staging/StagingUtils.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
#include "MayaFlux/Kakshya/NDData/MeshAssemblyData.hpp"
#include "MayaFlux/Kakshya/Utils/PixelStorage.hpp"
#include "MayaFlux/Portal/Graphics/PrimitiveMill.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Buffers {

namespace {

    constexpr uint32_t k_no_reference = 0xFFFFFFFFU;
    constexpr uint32_t k_layer_bits = 24;
    constexpr uint32_t k_layer_mask = (1U << k_layer_bits) - 1U;
    constexpr uint32_t k_max_layers = 2048;
    constexpr size_t k_word_bytes = 4 * sizeof(uint32_t);

    bool refuse(const char* reason)
    {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init, "LayerTable: {}", reason);
        return false;
    }

    struct Source {
        std::shared_ptr<Core::VKImage> image;
        Portal::Graphics::ImageFormat format {};
        uint32_t width {};
        uint32_t height {};
        bool compressed {};
        Portal::Graphics::SamplerConfig sampler;
    };

    struct Group {
        Portal::Graphics::ImageFormat format {};
        uint32_t width {};
        uint32_t height {};
        uint32_t levels {};
        Portal::Graphics::SamplerConfig sampler;
        std::vector<size_t> sources;
    };

    /**
     * Groups of sources that can share an array. Compressed sources share one only
     * when format, size and level count agree. Others do too, unless merged, when
     * one format shares one array at its largest size. Sources sampled
     * differently never share.
     */
    std::vector<Group> group_sources(const std::vector<Source>& sources, bool merged)
    {
        std::vector<Group> groups;
        for (size_t i = 0; i < sources.size(); ++i) {
            const Source& source = sources[i];
            const uint32_t levels = source.compressed ? source.image->get_mip_levels() : 0;
            const bool stretch = merged && !source.compressed;

            auto group = std::ranges::find_if(groups, [&](const Group& held) {
                return held.format == source.format && held.levels == levels && held.sampler == source.sampler
                    && held.sources.size() < k_max_layers
                    && (stretch || (held.width == source.width && held.height == source.height));
            });
            if (group == groups.end()) {
                groups.push_back({ .format = source.format,
                    .width = source.width,
                    .height = source.height,
                    .levels = levels,
                    .sampler = source.sampler,
                    .sources = {} });
                group = std::prev(groups.end());
            }
            group->width = std::max(group->width, source.width);
            group->height = std::max(group->height, source.height);
            group->sources.push_back(i);
        }
        return groups;
    }

}

Portal::Graphics::SamplerConfig LayerTable::default_sampler()
{
    return { .max_anisotropy = 16.0F, .enable_mipmaps = true, .lod_bias = -1.0F };
}

std::shared_ptr<LayerTable> LayerTable::create(const std::vector<Entry>& entries, uint32_t max_extent,
    const std::vector<std::vector<Portal::Graphics::SamplerConfig>>& samplers)
{
    if (entries.empty()) {
        refuse("no entries");
        return nullptr;
    }

    const size_t images = entries.front().first.size();
    const size_t values = entries.front().second.size();
    const bool even = std::ranges::all_of(entries, [images, values](const Entry& entry) {
        return entry.first.size() == images && entry.second.size() == values;
    });
    if (!even) {
        refuse("the entries differ in their number of images or values");
        return nullptr;
    }

    std::shared_ptr<LayerTable> table(new LayerTable());
    table->m_entry_count = static_cast<uint32_t>(entries.size());
    table->m_images_per_entry = static_cast<uint32_t>(images);
    table->m_values_per_entry = static_cast<uint32_t>(values);

    if (!table->build_arrays(entries, max_extent, samplers) || !table->build_records(entries)) {
        return nullptr;
    }
    constexpr std::array<uint8_t, 4> clear {};
    table->m_backdrop = Portal::Graphics::get_texture_manager().create_2d(
        1, 1, Portal::Graphics::ImageFormat::RGBA8, clear.data());
    if (!table->m_backdrop) {
        refuse("the backdrop stand-in could not be created");
        return nullptr;
    }
    return table;
}

bool LayerTable::build_arrays(const std::vector<Entry>& entries, uint32_t max_extent,
    const std::vector<std::vector<Portal::Graphics::SamplerConfig>>& samplers)
{
    auto& loom = Portal::Graphics::get_texture_manager();
    const auto clamped = [max_extent](uint32_t extent) {
        return max_extent != 0 ? std::min(extent, max_extent) : extent;
    };

    std::vector<Source> sources;
    std::vector<size_t> shown;
    std::map<std::pair<const Core::VKImage*, size_t>, size_t> placed;
    std::vector<Portal::Graphics::SamplerConfig> kinds { default_sampler() };
    constexpr size_t k_absent = std::numeric_limits<size_t>::max();
    shown.reserve(static_cast<size_t>(m_entry_count) * m_images_per_entry);

    for (size_t index = 0; index < entries.size(); ++index) {
        for (size_t position = 0; position < entries[index].first.size(); ++position) {
            const auto& image = entries[index].first[position];
            if (!image) {
                shown.push_back(k_absent);
                continue;
            }
            const auto sampler = index < samplers.size() && position < samplers[index].size()
                ? samplers[index][position]
                : default_sampler();
            auto kind = std::ranges::find(kinds, sampler);
            if (kind == kinds.end()) {
                kind = kinds.insert(kinds.end(), sampler);
            }
            const std::pair key { static_cast<const Core::VKImage*>(image.get()),
                static_cast<size_t>(std::distance(kinds.begin(), kind)) };

            if (const auto found = placed.find(key); found != placed.end()) {
                shown.push_back(found->second);
                continue;
            }

            const auto format = Portal::Graphics::TextureLoom::readable_format(image);
            if (!format || image->get_aspect_flags() != vk::ImageAspectFlagBits::eColor) {
                return refuse("a source is not a readable single layer 2D color image");
            }

            Source source {
                .image = image,
                .format = *format,
                .width = clamped(image->get_width()),
                .height = clamped(image->get_height()),
                .compressed = Kakshya::block_bytes(*format) > 0,
                .sampler = sampler
            };
            if (source.compressed
                && (source.width != image->get_width() || source.height != image->get_height())) {
                source.format = Kakshya::decompressed_format(source.format);
                source.compressed = false;
            }

            placed.emplace(key, sources.size());
            shown.push_back(sources.size());
            sources.push_back(std::move(source));
        }
    }

    auto groups = group_sources(sources, false);
    if (groups.size() > k_arrays) {
        groups = group_sources(sources, true);
    }
    if (groups.size() > k_arrays) {
        for (auto& source : sources) {
            if (source.compressed) {
                source.format = Kakshya::decompressed_format(source.format);
                source.compressed = false;
            }
        }
        groups = group_sources(sources, true);
    }
    if (groups.size() > k_arrays) {
        for (auto& source : sources) {
            source.sampler = default_sampler();
        }
        groups = group_sources(sources, true);
    }
    if (groups.size() > k_arrays) {
        return refuse("the sources have more formats than a table holds");
    }

    std::vector<uint32_t> references(sources.size(), k_no_reference);

    for (const auto& group : groups) {
        const bool compressed = Kakshya::block_bytes(group.format) > 0;
        const auto layers = std::max(static_cast<uint32_t>(group.sources.size()), 2U);
        uint32_t levels = compressed
            ? group.levels
            : static_cast<uint32_t>(std::bit_width(std::max(group.width, group.height)));

        auto array = loom.create_2d_array(group.width, group.height, layers, group.format, nullptr, levels);
        if (array && !compressed && levels > 1 && !loom.can_blit(array, array, Portal::Graphics::FilterMode::LINEAR)) {
            loom.release_image(array);
            levels = 1;
            array = loom.create_2d_array(group.width, group.height, layers, group.format);
        }
        if (!array) {
            return refuse("an array image could not be created");
        }

        const auto array_index = m_used_arrays;
        m_formats.at(m_used_arrays) = group.format;
        m_samplers.at(m_used_arrays) = group.sampler;
        m_arrays.at(m_used_arrays++) = array;

        for (uint32_t layer = 0; layer < group.sources.size(); ++layer) {
            const Source& source = sources[group.sources[layer]];
            references[group.sources[layer]] = (array_index << k_layer_bits) | layer;

            if (compressed) {
                if (!loom.copy_layer(source.image, array, 0, layer)) {
                    return refuse("a source could not be copied into its array");
                }
                continue;
            }

            auto filter = Portal::Graphics::FilterMode::LINEAR;
            if (!loom.can_blit(source.image, array, filter)) {
                if (source.image->get_width() != group.width || source.image->get_height() != group.height) {
                    return refuse("a source cannot be resampled in its format");
                }
                filter = Portal::Graphics::FilterMode::NEAREST;
            }
            if (!loom.blit_layer(source.image, array, { .dst_layer = layer, .filter = filter })) {
                return refuse("a source could not be copied into its array");
            }
        }

        if (!compressed && levels > 1 && !loom.generate_mipmaps(array)) {
            return refuse("the mip levels of an array could not be generated");
        }
    }

    m_references.reserve(shown.size());
    for (const size_t source : shown) {
        m_references.push_back(source == k_absent ? k_no_reference : references[source]);
    }

    if (m_used_arrays < k_arrays) {
        m_placeholder = loom.create_2d_array(1, 1, 2, Portal::Graphics::ImageFormat::RGBA8);
        if (!m_placeholder) {
            return refuse("the placeholder array could not be created");
        }
        std::fill(m_arrays.begin() + m_used_arrays, m_arrays.end(), m_placeholder);
        std::fill(m_samplers.begin() + m_used_arrays, m_samplers.end(), default_sampler());
    }
    return true;
}

bool LayerTable::build_records(const std::vector<Entry>& entries)
{
    const size_t stride = static_cast<size_t>(stride_words()) * k_word_bytes;
    const size_t bytes = k_word_bytes + std::max(m_entry_count * stride, k_word_bytes);

    std::vector<uint8_t> records(bytes, 0);
    auto* mapped = records.data();

    const std::array<uint32_t, 4> header {
        m_entry_count, m_images_per_entry, m_values_per_entry, stride_words()
    };
    std::memcpy(mapped, header.data(), sizeof(header));

    for (uint32_t entry = 0; entry < m_entry_count; ++entry) {
        uint8_t* at = mapped + k_word_bytes + entry * stride;
        if (m_images_per_entry > 0) {
            std::vector<uint32_t> references(static_cast<size_t>(reference_words()) * 4, k_no_reference);
            std::copy_n(m_references.begin() + static_cast<std::ptrdiff_t>(entry) * m_images_per_entry,
                m_images_per_entry, references.begin());
            std::memcpy(at, references.data(), references.size() * sizeof(uint32_t));
        }
        if (m_values_per_entry > 0) {
            std::memcpy(at + reference_words() * k_word_bytes, entries[entry].second.data(),
                m_values_per_entry * sizeof(glm::vec4));
        }
    }

    m_records_address = allocate_address_slot(m_records, records.data(), records.size());
    return m_records_address != 0 || refuse("the records could not be held");
}

uint8_t* LayerTable::values_of(uint32_t entry) const
{
    auto* mapped = static_cast<uint8_t*>(m_records.mapped_ptr);
    if (!mapped || entry >= m_entry_count) {
        return nullptr;
    }
    return mapped + k_word_bytes
        + (static_cast<size_t>(entry) * stride_words() + reference_words()) * k_word_bytes;
}

bool LayerTable::set_values(uint32_t entry, std::span<const glm::vec4> values)
{
    uint8_t* at = values_of(entry);
    if (!at || values.size() > m_values_per_entry) {
        return false;
    }
    std::memcpy(at, values.data(), values.size_bytes());
    return true;
}

std::vector<glm::vec4> LayerTable::get_values(uint32_t entry) const
{
    const uint8_t* at = values_of(entry);
    if (!at) {
        return {};
    }
    std::vector<glm::vec4> values(m_values_per_entry);
    std::memcpy(values.data(), at, values.size() * sizeof(glm::vec4));
    return values;
}

std::optional<std::pair<uint32_t, uint32_t>> LayerTable::location(uint32_t entry, uint32_t position) const
{
    if (entry >= m_entry_count || position >= m_images_per_entry) {
        return std::nullopt;
    }
    const uint32_t reference = m_references[static_cast<size_t>(entry) * m_images_per_entry + position];
    if (reference == k_no_reference) {
        return std::nullopt;
    }
    return std::pair { reference >> k_layer_bits, reference & k_layer_mask };
}

std::optional<Portal::Graphics::SamplerConfig> LayerTable::sampler_of(uint32_t entry, uint32_t position) const
{
    const auto at = location(entry, position);
    if (!at) {
        return std::nullopt;
    }
    return m_samplers.at(at->first);
}

std::optional<Kakshya::ImageData> LayerTable::download_image(
    uint32_t entry, uint32_t position, bool keep_blocks) const
{
    const auto at = location(entry, position);
    if (!at) {
        return std::nullopt;
    }

    auto& loom = Portal::Graphics::get_texture_manager();
    const auto& array = m_arrays.at(at->first);
    if (keep_blocks && Kakshya::block_bytes(m_formats.at(at->first)) > 0) {
        const auto copy = copy_image(entry, position);
        if (!copy) {
            return std::nullopt;
        }
        auto blocks = loom.download_image(copy, vk::ImageLayout::eShaderReadOnlyOptimal,
            vk::PipelineStageFlagBits2::eFragmentShader, true);
        loom.release_image(copy);
        if (blocks) {
            blocks->format = m_formats.at(at->first);
        }
        return blocks;
    }
    auto layer = loom.create_2d(array->get_width(), array->get_height(),
        Kakshya::decompressed_format(m_formats.at(at->first)));
    if (!layer) {
        return std::nullopt;
    }

    std::optional<Kakshya::ImageData> pixels;
    if (loom.blit_layer(array, layer, { .src_layer = at->second, .filter = Portal::Graphics::FilterMode::NEAREST })) {
        pixels = loom.download_image(layer);
    }
    loom.release_image(layer);
    return pixels;
}

namespace {

    constexpr uint32_t k_surface_images = 19;
    constexpr uint32_t k_surface_values = 49;

}

bool LayerTable::blends(std::optional<uint32_t> entry) const
{
    constexpr uint32_t k_alpha_value = 2;
    constexpr float k_blend_mode = 2.0F;

    if (m_images_per_entry != k_surface_images || m_values_per_entry != k_surface_values) {
        return false;
    }

    const auto holds = [this](uint32_t index) {
        const auto values = get_values(index);
        return values.size() > k_alpha_value && values[k_alpha_value].z == k_blend_mode;
    };
    if (entry) {
        return holds(*entry);
    }
    return std::ranges::any_of(std::views::iota(0U, m_entry_count), holds);
}

bool LayerTable::transmits(std::optional<uint32_t> entry) const
{
    if (m_images_per_entry != k_surface_images || m_values_per_entry != k_surface_values) {
        return false;
    }

    const auto holds = [this](uint32_t index) {
        const auto values = get_values(index);
        return values.size() == k_surface_values && values[15].w > 0.0F && values[15].z == 0.0F;
    };
    if (entry) {
        return holds(*entry);
    }
    return std::ranges::any_of(std::views::iota(0U, m_entry_count), holds);
}

uint32_t LayerTable::surface_features() const
{
    constexpr uint32_t k_reflectance = 1;
    constexpr uint32_t k_coat = 2;
    constexpr uint32_t k_sheen = 4;
    constexpr uint32_t k_anisotropy = 8;
    constexpr uint32_t k_film = 16;
    constexpr uint32_t k_transmission = 32;
    constexpr uint32_t k_specular_map = 8;
    constexpr uint32_t k_specular_color_map = 9;

    if (m_images_per_entry != k_surface_images || m_values_per_entry != k_surface_values) {
        return 0;
    }

    uint32_t features = 0;
    for (uint32_t entry = 0; entry < m_entry_count; ++entry) {
        const auto values = get_values(entry);
        if (values.size() != k_surface_values) {
            continue;
        }
        if (values[16].x != 1.5F || values[16].w != 1.0F || glm::vec3(values[17]) != glm::vec3(1.0F)
            || location(entry, k_specular_map) || location(entry, k_specular_color_map)) {
            features |= k_reflectance;
        }
        features |= values[17].w > 0.0F ? k_coat : 0U;
        features |= glm::vec3(values[19]) != glm::vec3(0.0F) ? k_sheen : 0U;
        features |= values[18].w > 0.0F ? k_anisotropy : 0U;
        features |= values[20].w > 0.0F ? k_film : 0U;
        features |= values[15].w > 0.0F ? k_transmission : 0U;
    }
    return features;
}

std::shared_ptr<Core::VKImage> LayerTable::copy_image(uint32_t entry, uint32_t position) const
{
    const auto at = location(entry, position);
    if (!at) {
        return nullptr;
    }

    auto& loom = Portal::Graphics::get_texture_manager();
    const auto& array = m_arrays.at(at->first);
    auto copy = loom.create_2d(array->get_width(), array->get_height(),
        Kakshya::with_srgb(m_formats.at(at->first), false), nullptr, array->get_mip_levels());
    if (copy && !loom.copy_layer(array, copy, at->second, 0)) {
        loom.release_image(copy);
        return nullptr;
    }
    return copy;
}

std::vector<uint32_t> LayerTable::pack_extra_uvs(std::span<const UvPart> parts)
{
    size_t sets = 0;
    size_t vertices = 0;
    for (const auto& [records, held] : parts) {
        sets = std::max(sets, held ? held->uvs.size() : 0);
        vertices += records.size();
    }

    std::vector<uint32_t> stream { static_cast<uint32_t>(sets), static_cast<uint32_t>(vertices), 0, 0 };
    stream.reserve(4 + std::max<size_t>(vertices * sets, 1) * 2);
    for (const auto& [records, held] : parts) {
        for (size_t vertex = 0; sets > 0 && vertex < records.size(); ++vertex) {
            for (size_t set = 0; set < sets; ++set) {
                const bool carried = held && set < held->uvs.size() && held->uvs[set].size() == records.size();
                const glm::vec2 uv = carried ? held->uvs[set][vertex] : records[vertex].uv;
                stream.push_back(std::bit_cast<uint32_t>(uv.x));
                stream.push_back(std::bit_cast<uint32_t>(uv.y));
            }
        }
    }
    if (stream.size() == 4) {
        stream.resize(6, 0);
    }
    return stream;
}

bool LayerTable::upload_extra_uvs(const std::shared_ptr<VKBuffer>& owner, std::span<const uint32_t> stream)
{
    if (!owner || stream.empty()) {
        return false;
    }

    auto& bindings = owner->get_engine_context().ssbo_bindings;
    const auto bound = std::ranges::find_if(bindings, [](const auto& binding) {
        return binding.set == 0 && binding.binding == k_uv_stream_binding;
    });

    auto& slots = owner->get_buffer_resources().back_buffers;
    auto held = bound == bindings.end()
        ? slots.end()
        : std::ranges::find(slots, bound->buffer_info.buffer, &VKBufferResources::GenerationSlot::buffer);
    if (held == slots.end()) {
        held = slots.emplace(slots.end());
    }

    if (allocate_address_slot(*held, stream.data(), stream.size_bytes()) == 0) {
        if (bound != bindings.end()) {
            bindings.erase(bound);
        }
        return false;
    }

    Portal::Graphics::DescriptorBindingInfo info;
    info.set = 0;
    info.binding = k_uv_stream_binding;
    info.type = vk::DescriptorType::eStorageBuffer;
    info.buffer_info = vk::DescriptorBufferInfo { held->buffer, 0, stream.size_bytes() };

    if (bound != bindings.end()) {
        *bound = info;
    } else {
        bindings.push_back(info);
    }
    return true;
}

void LayerTable::declare_bindings(ShaderConfig& config) const
{
    const uint64_t address = m_records_address;
    config.specialization_constants[k_records_constant] = static_cast<uint32_t>(address);
    config.specialization_constants[k_records_constant + 1] = static_cast<uint32_t>(address >> 32U);
    config.specialization_constants[k_features_constant] = surface_features();

    config.bindings["extraUvs"] = ShaderBinding(
        0, k_uv_stream_binding, vk::DescriptorType::eStorageBuffer);
    config.bindings["millSources"] = ShaderBinding(
        0, Portal::Graphics::PrimitiveMill::k_source_binding, vk::DescriptorType::eStorageBuffer);

    for (uint32_t i = 0; i < k_arrays; ++i) {
        config.bindings["layerArray" + std::to_string(i)] = ShaderBinding(
            0, k_first_array_binding + i, vk::DescriptorType::eCombinedImageSampler);
    }
    config.bindings["layerBackdrop"] = ShaderBinding(
        0, k_backdrop_binding, vk::DescriptorType::eCombinedImageSampler);
}

void LayerTable::bind_arrays(const std::shared_ptr<RenderProcessor>& renderer,
    const std::optional<Portal::Graphics::SamplerConfig>& sampler) const
{
    for (uint32_t i = 0; i < k_arrays; ++i) {
        renderer->bind_texture({ .image = m_arrays.at(i),
            .sampler = sampler.value_or(m_samplers.at(i)),
            .binding = k_first_array_binding + i });
    }
    renderer->bind_texture({ .image = m_backdrop, .binding = k_backdrop_binding });
}

LayerTable::~LayerTable()
{
    auto& loom = Portal::Graphics::get_texture_manager();
    for (uint32_t i = 0; i < m_used_arrays; ++i) {
        loom.release_image(m_arrays.at(i));
    }
    loom.release_image(m_placeholder);
    loom.release_image(m_backdrop);

    retire_slot(m_records);
}

} // namespace MayaFlux::Buffers
