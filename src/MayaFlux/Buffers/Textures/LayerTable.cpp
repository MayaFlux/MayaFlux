#include "LayerTable.hpp"

#include "MayaFlux/Buffers/Shaders/RenderProcessor.hpp"
#include "MayaFlux/Buffers/VKBuffer.hpp"
#include "MayaFlux/Core/Backends/Graphics/Vulkan/VKImage.hpp"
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

    struct Group {
        Portal::Graphics::ImageFormat format {};
        vk::Format native {};
        uint32_t width {};
        uint32_t height {};
        std::vector<std::shared_ptr<Core::VKImage>> sources;
    };

    bool refuse(const char* reason)
    {
        MF_ERROR(Journal::Component::Buffers, Journal::Context::Init, "LayerTable: {}", reason);
        return false;
    }

}

std::shared_ptr<LayerTable> LayerTable::create(const std::vector<Entry>& entries, uint32_t max_extent)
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

    if (!table->build_arrays(entries, max_extent) || !table->build_records(entries)) {
        return nullptr;
    }
    return table;
}

bool LayerTable::build_arrays(const std::vector<Entry>& entries, uint32_t max_extent)
{
    auto& loom = Portal::Graphics::get_texture_manager();

    std::vector<Group> groups;
    std::unordered_map<const Core::VKImage*, uint32_t> placed;
    m_references.reserve(static_cast<size_t>(m_entry_count) * m_images_per_entry);

    for (const auto& entry : entries) {
        for (const auto& image : entry.first) {
            if (!image) {
                m_references.push_back(k_no_reference);
                continue;
            }
            if (const auto found = placed.find(image.get()); found != placed.end()) {
                m_references.push_back(found->second);
                continue;
            }

            const auto format = Portal::Graphics::TextureLoom::readable_format(image);
            if (!format || image->get_aspect_flags() != vk::ImageAspectFlagBits::eColor) {
                return refuse("a source is not a readable single layer 2D color image");
            }

            auto group = std::ranges::find(groups, image->get_format(), &Group::native);
            if (group == groups.end()) {
                if (groups.size() == k_arrays) {
                    return refuse("the sources have more formats than a table holds");
                }
                groups.push_back({ .format = *format, .native = image->get_format() });
                group = std::prev(groups.end());
            }
            if (group->sources.size() == k_max_layers) {
                return refuse("one format has more images than an array has layers");
            }

            const auto array = static_cast<uint32_t>(std::distance(groups.begin(), group));
            const uint32_t reference = (array << k_layer_bits) | static_cast<uint32_t>(group->sources.size());
            group->width = std::max(group->width, image->get_width());
            group->height = std::max(group->height, image->get_height());
            group->sources.push_back(image);
            placed.emplace(image.get(), reference);
            m_references.push_back(reference);
        }
    }

    for (const auto& group : groups) {
        const uint32_t width = max_extent != 0 ? std::min(group.width, max_extent) : group.width;
        const uint32_t height = max_extent != 0 ? std::min(group.height, max_extent) : group.height;
        const auto layers = std::max(static_cast<uint32_t>(group.sources.size()), 2U);

        auto array = loom.create_2d_array(width, height, layers, group.format);
        if (!array) {
            return refuse("an array image could not be created");
        }
        m_formats.at(m_used_arrays) = group.format;
        m_arrays.at(m_used_arrays++) = array;

        for (uint32_t layer = 0; layer < group.sources.size(); ++layer) {
            const auto& source = group.sources[layer];
            auto filter = Portal::Graphics::FilterMode::LINEAR;
            if (!loom.can_blit(source, array, filter)) {
                if (source->get_width() != width || source->get_height() != height) {
                    return refuse("a source cannot be resampled in its format");
                }
                filter = Portal::Graphics::FilterMode::NEAREST;
            }
            if (!loom.blit_layer(source, array, { .dst_layer = layer, .filter = filter })) {
                return refuse("a source could not be copied into its array");
            }
        }
    }

    if (m_used_arrays < k_arrays) {
        m_placeholder = loom.create_2d_array(1, 1, 2, Portal::Graphics::ImageFormat::RGBA8);
        if (!m_placeholder) {
            return refuse("the placeholder array could not be created");
        }
        std::fill(m_arrays.begin() + m_used_arrays, m_arrays.end(), m_placeholder);
    }
    return true;
}

bool LayerTable::build_records(const std::vector<Entry>& entries)
{
    const auto service = Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>();
    if (!service) {
        return refuse("no buffer service");
    }

    const size_t stride = static_cast<size_t>(stride_words()) * k_word_bytes;
    const size_t bytes = k_word_bytes + std::max(m_entry_count * stride, k_word_bytes);

    auto records = std::make_shared<VKBuffer>(bytes, VKBuffer::Usage::STORAGE_BDA, Kakshya::DataModality::UNKNOWN);
    service->initialize_buffer(records);

    auto* mapped = static_cast<uint8_t*>(records->get_mapped_ptr());
    if (!mapped) {
        return refuse("the records could not be mapped");
    }
    std::memset(mapped, 0, bytes);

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

    m_records = std::move(records);
    return true;
}

uint8_t* LayerTable::values_of(uint32_t entry) const
{
    auto* mapped = m_records ? static_cast<uint8_t*>(m_records->get_mapped_ptr()) : nullptr;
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

std::optional<Kakshya::ImageData> LayerTable::download_image(uint32_t entry, uint32_t position) const
{
    const auto at = location(entry, position);
    if (!at) {
        return std::nullopt;
    }

    auto& loom = Portal::Graphics::get_texture_manager();
    const auto& array = m_arrays.at(at->first);
    auto layer = loom.create_2d(array->get_width(), array->get_height(), m_formats.at(at->first));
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

void LayerTable::declare_bindings(ShaderConfig& config) const
{
    const uint64_t address = m_records->get_device_address();
    config.specialization_constants[k_records_constant] = static_cast<uint32_t>(address);
    config.specialization_constants[k_records_constant + 1] = static_cast<uint32_t>(address >> 32U);

    for (uint32_t i = 0; i < k_arrays; ++i) {
        config.bindings["layerArray" + std::to_string(i)] = ShaderBinding(
            0, k_first_array_binding + i, vk::DescriptorType::eCombinedImageSampler);
    }
}

void LayerTable::bind_arrays(const std::shared_ptr<RenderProcessor>& renderer) const
{
    for (uint32_t i = 0; i < k_arrays; ++i) {
        renderer->bind_texture({ .image = m_arrays.at(i), .binding = k_first_array_binding + i });
    }
}

LayerTable::~LayerTable()
{
    auto& loom = Portal::Graphics::get_texture_manager();
    for (uint32_t i = 0; i < m_used_arrays; ++i) {
        loom.release_image(m_arrays.at(i));
    }
    loom.release_image(m_placeholder);

    if (m_records && m_records->is_initialized()) {
        if (const auto service = Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>()) {
            service->retire_buffer(m_records);
        }
    }
}

} // namespace MayaFlux::Buffers
