#include "GpuDataFormat.hpp"

namespace MayaFlux::Kakshya {

size_t gpu_data_format_bytes(GpuDataFormat fmt) noexcept
{
    switch (fmt) {
    case GpuDataFormat::UINT8:
        return 1;
    case GpuDataFormat::UINT16:
        return 2;
    case GpuDataFormat::FLOAT32:
    case GpuDataFormat::INT32:
    case GpuDataFormat::UINT32:
        return 4;
    case GpuDataFormat::FLOAT64:
    case GpuDataFormat::VEC2_F32:
    case GpuDataFormat::VEC2_U32:
        return 8;
    case GpuDataFormat::VEC3_F32:
        return 12;
    case GpuDataFormat::VEC4_F32:
    case GpuDataFormat::VEC2_F64:
        return 16;
    case GpuDataFormat::VEC3_F64:
        return 24;
    case GpuDataFormat::VEC4_F64:
        return 32;
    case GpuDataFormat::MAT4_F32:
        return 64;
    default:
        return 0;
    }
}

size_t gpu_data_format_align(GpuDataFormat fmt) noexcept
{
    switch (fmt) {
    case GpuDataFormat::UINT8:
        return 1;
    case GpuDataFormat::UINT16:
        return 2;
    case GpuDataFormat::FLOAT32:
    case GpuDataFormat::INT32:
    case GpuDataFormat::UINT32:
        return 4;
    case GpuDataFormat::FLOAT64:
    case GpuDataFormat::VEC2_F32:
    case GpuDataFormat::VEC2_U32:
        return 8;
    case GpuDataFormat::VEC3_F32:
    case GpuDataFormat::VEC4_F32:
    case GpuDataFormat::MAT4_F32:
    case GpuDataFormat::VEC2_F64:
        return 16;
    case GpuDataFormat::VEC3_F64:
    case GpuDataFormat::VEC4_F64:
        return 32;
    default:
        return 0;
    }
}

size_t gpu_data_format_components(GpuDataFormat fmt) noexcept
{
    switch (fmt) {
    case GpuDataFormat::FLOAT32:
    case GpuDataFormat::FLOAT64:
    case GpuDataFormat::INT32:
    case GpuDataFormat::UINT32:
    case GpuDataFormat::UINT8:
    case GpuDataFormat::UINT16:
        return 1;
    case GpuDataFormat::VEC2_F32:
    case GpuDataFormat::VEC2_F64:
    case GpuDataFormat::VEC2_U32:
        return 2;
    case GpuDataFormat::VEC3_F32:
    case GpuDataFormat::VEC3_F64:
        return 3;
    case GpuDataFormat::VEC4_F32:
    case GpuDataFormat::VEC4_F64:
        return 4;
    case GpuDataFormat::MAT4_F32:
        return 16;
    default:
        return 0;
    }
}

GpuBlockLayout gpu_block_layout(std::span<const GpuDataFormat> fields)
{
    GpuBlockLayout layout;
    layout.offsets.reserve(fields.size());

    size_t end = 0;
    size_t widest = 4;
    for (const GpuDataFormat field : fields) {
        const size_t align = gpu_data_format_align(field);
        if (align == 0) {
            layout.offsets.push_back(static_cast<uint32_t>(end));
            continue;
        }

        end = (end + align - 1) / align * align;
        layout.offsets.push_back(static_cast<uint32_t>(end));
        end += gpu_data_format_bytes(field);
        widest = std::max(widest, align);
    }

    layout.size = static_cast<uint32_t>((end + widest - 1) / widest * widest);
    return layout;
}

GpuRecordLayout gpu_record_layout(std::string_view name, std::vector<GpuRecordField> fields)
{
    const auto up = [](size_t value, size_t align) { return (value + align - 1) / align * align; };
    size_t end = 0;
    size_t widest = 4;
    for (auto& field : fields) {
        const size_t align = std::max<size_t>(gpu_data_format_align(field.format), 1);
        const size_t bytes = gpu_data_format_bytes(field.format);
        const size_t begin = up(end, align);
        field.offset = static_cast<uint32_t>(begin);
        end = begin + (field.count > 0 ? up(bytes, align) * field.count : bytes);
        widest = std::max(widest, align);
    }
    return { .name = name, .fields = std::move(fields), .stride = static_cast<uint32_t>(up(end, widest)), .alignment = static_cast<uint32_t>(widest) };
}

size_t gpu_value_write(const GpuValue& value, std::span<std::byte> out) noexcept
{
    return std::visit([&](const auto& held) -> size_t {
        if (out.size() < sizeof(held)) {
            return 0;
        }
        std::memcpy(out.data(), &held, sizeof(held));
        return sizeof(held);
    },
        value);
}

namespace {

    template <typename Component>
    void store_components(std::span<const double> components, std::byte* out) noexcept
    {
        for (size_t i = 0; i < components.size(); ++i) {
            const Component converted = saturate_cast<Component>(components[i]);
            std::memcpy(out + i * sizeof(Component), &converted, sizeof(Component));
        }
    }

} // namespace

bool pack_gpu_components(
    GpuDataFormat dst,
    std::span<const double> components,
    std::span<std::byte> out) noexcept
{
    if (components.size() != gpu_data_format_components(dst) || out.size() < gpu_data_format_bytes(dst)) {
        return false;
    }

    switch (dst) {
    case GpuDataFormat::FLOAT32:
    case GpuDataFormat::VEC2_F32:
    case GpuDataFormat::VEC3_F32:
    case GpuDataFormat::VEC4_F32:
    case GpuDataFormat::MAT4_F32:
        store_components<float>(components, out.data());
        return true;
    case GpuDataFormat::FLOAT64:
    case GpuDataFormat::VEC2_F64:
    case GpuDataFormat::VEC3_F64:
    case GpuDataFormat::VEC4_F64:
        store_components<double>(components, out.data());
        return true;
    case GpuDataFormat::INT32:
        store_components<int32_t>(components, out.data());
        return true;
    case GpuDataFormat::UINT32:
    case GpuDataFormat::VEC2_U32:
        store_components<uint32_t>(components, out.data());
        return true;
    case GpuDataFormat::UINT8:
        store_components<uint8_t>(components, out.data());
        return true;
    case GpuDataFormat::UINT16:
        store_components<uint16_t>(components, out.data());
        return true;
    default:
        return false;
    }
}

} // namespace MayaFlux::Kakshya
