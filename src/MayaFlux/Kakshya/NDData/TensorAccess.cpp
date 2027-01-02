#include "TensorAccess.hpp"

#include "ImageData.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Kakshya {

namespace {

    bool holds_half_floats(ImageFormat format)
    {
        return format == ImageFormat::R16F || format == ImageFormat::RG16F || format == ImageFormat::RGBA16F;
    }

}

std::optional<TensorAccess> as_tensor_access(
    std::span<const std::byte> storage, const TensorSpec& spec, bool read_only)
{
    if (const auto reason = spec.diagnose(); !reason.empty()) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_tensor_access: {}", reason);
        return std::nullopt;
    }
    if (!spec.device.is_host_accessible()) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_tensor_access: tensor '{}' lives on a device the host cannot read", spec.name);
        return std::nullopt;
    }

    const auto range = spec.byte_range();
    if (!range || range->second > storage.size()) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_tensor_access: tensor '{}' needs {} bytes but {} are available",
            spec.name, range ? range->second : 0, storage.size());
        return std::nullopt;
    }

    return TensorAccess(storage, spec, read_only);
}

std::optional<TensorAccess> as_tensor_access(const ImageData& image)
{
    const bool whole = image.mip_levels == 1 && image.is_consistent()
        && image.element_count() == size_t { image.width } * image.height * image.channels;
    if (!whole || image.element_count() == 0) {
        MF_ERROR(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_tensor_access: an image of {} by {} by {} does not hold its pixels one by one", image.width, image.height, image.channels);
        return std::nullopt;
    }
    const auto dtype = image.as_uint8() ? TensorDType::of<uint8_t>()
        : image.as_float()              ? TensorDType::of<float>()
        : holds_half_floats(image.format) ? TensorDType::float16()
                                          : TensorDType::of<uint16_t>();
    auto spec = TensorSpec::contiguous(dtype, { image.height, image.width, image.channels }, "pixels");
    spec.axes = { DataDimension::spatial(image.height, 'y'), DataDimension::spatial(image.width, 'x'), DataDimension::channel(image.channels) };
    return as_tensor_access({ static_cast<const std::byte*>(image.data()), image.byte_size() }, spec);
}

uint64_t TensorAccess::element_count() const noexcept
{
    return m_spec.element_count().value_or(0);
}

const std::byte* TensorAccess::element_data() const noexcept
{
    if (element_count() == 0 || m_storage.empty())
        return nullptr;
    return m_storage.data() + m_spec.byte_offset;
}

std::span<const std::byte> TensorAccess::bytes() const noexcept
{
    const auto* first = element_data();
    if (!first || !m_spec.is_contiguous())
        return {};
    const auto size = m_spec.dtype.storage_bytes(element_count());
    return size ? std::span<const std::byte>(first, *size) : std::span<const std::byte> {};
}

TensorGpuView TensorAccess::gpu_view() const noexcept
{
    const auto raw = bytes();
    return { .data = raw.data(), .bytes = raw.size(), .format = m_spec.dtype.gpu_format() };
}

}
