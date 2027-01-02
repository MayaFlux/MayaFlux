#pragma once

#include "SharedSeries.hpp"

/**
 * @file DeviceData.hpp
 * @brief Tensors put on the device, for models, shaders and plots to read where they lie.
 */

namespace MayaFlux::Yantra {

/**
 * @brief Put a tensor on the device, in its own element type.
 *
 * The result is taken with no further copy by a model, when it is float32, by a plot through
 * tensor_series, by a shader binding through upload_of, and by anything that takes a device
 * address. Use it for what is read again and again. What is given to a model once can go to
 * it as it is.
 *
 * @param values The tensor. One with strides is made dense.
 * @return A tensor held on the device, of the same name, shape and axes. Null when it holds no elements or no
 *         device is available.
 */
[[nodiscard]] inline std::shared_ptr<Kakshya::TensorContainer> device_tensor(const Kakshya::TensorAccess& values)
{
    auto upload = values.gpu_view();
    std::optional<Kakshya::TensorData> dense;
    if (upload.data == nullptr) {
        dense = Kakshya::TensorData::copy_of(values);
        const auto access = dense ? dense->access() : std::nullopt;
        if (!access) {
            return nullptr;
        }
        upload = access->gpu_view();
    }

    auto element = GpuBufferBinding::ElementType::UINT32;
    if (upload.format == Kakshya::GpuDataFormat::FLOAT32) {
        element = GpuBufferBinding::ElementType::FLOAT32;
    } else if (upload.format == Kakshya::GpuDataFormat::INT32) {
        element = GpuBufferBinding::ElementType::INT32;
    } else if (upload.format == Kakshya::GpuDataFormat::FLOAT64) {
        element = GpuBufferBinding::ElementType::FLOAT64;
    }
    const auto slot = SharedSlot::holding({ static_cast<const std::byte*>(upload.data), upload.bytes }, element);
    if (!slot) {
        return nullptr;
    }

    auto spec = values.spec();
    spec.strides.clear();
    spec.byte_offset = 0;
    spec.device = {};
    return Kakshya::TensorContainer::holding(std::move(spec),
        { .address = slot.address(), .keep = slot.hold(), .read = slot.reader(), .work = std::make_shared<WrittenOnce>(slot) });
}

/** @brief As above. A tensor that is on the device already is given back as it is. */
[[nodiscard]] inline std::shared_ptr<Kakshya::TensorContainer> device_tensor(const std::shared_ptr<Kakshya::TensorContainer>& tensor)
{
    if (!tensor || tensor->is_held()) {
        return tensor;
    }
    const auto values = tensor->view();
    return values ? device_tensor(*values) : nullptr;
}

/**
 * @brief The buffer of a tensor that device_tensor uploaded, for a binding of a shader.
 * @code
 * context->import_shared(0, 1, upload_of(*tensor), GpuBufferBinding::ElementType::FLOAT32);
 * @endcode
 * @return Empty for any other tensor.
 */
[[nodiscard]] inline SharedSlot upload_of(const Kakshya::TensorContainer& tensor)
{
    const auto written = std::dynamic_pointer_cast<WrittenOnce>(tensor.device_work());
    return written ? written->slot() : SharedSlot {};
}

/**
 * @brief A tensor held on the device as what plots read: a record for each place along its first axis.
 *
 * What writes it must have been submitted before the frame that draws it, as for shared_series.
 * @return Empty for a tensor that is not on the device, or is neither float32 nor float64.
 */
[[nodiscard]] inline Portal::Forma::Plot::SeriesSource tensor_series(const Kakshya::TensorContainer& tensor)
{
    const auto& spec = tensor.spec();
    const auto format = spec.dtype.gpu_format();
    const uint64_t count = tensor.get_total_elements();
    if (tensor.device_address() == 0 || count == 0 || count > std::numeric_limits<uint32_t>::max()
        || (format != Kakshya::GpuDataFormat::FLOAT32 && format != Kakshya::GpuDataFormat::FLOAT64)) {
        return {};
    }
    const auto records = static_cast<uint32_t>(spec.shape.empty() ? 1 : spec.shape.front());
    const uint32_t width = static_cast<uint32_t>(count) / records;
    return { .address = tensor.device_address(), .hold = tensor.device_hold(), .format = *format, .records = records, .width = width, .record_stride = width };
}

} // namespace MayaFlux::Yantra
