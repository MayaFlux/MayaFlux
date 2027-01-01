#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/Tensor.hpp"
#include "MayaFlux/Kakshya/NDData/TensorConvert.hpp"

/**
 * @file WeightPacking.hpp
 * @brief Checking a set of tensors against what a model needs, and packing it into one run of float32.
 *
 * check_tensors says whether a set holds the tensors a model lists by name and
 * shape, and pack_weights converts them to float32 and lays them out one after
 * another in the order listed. upload_packed_weights puts the result on a device.
 */

namespace MayaFlux::Yantra::TensorKernels {

/**
 * @struct TensorRequirement
 * @brief One tensor a model needs.
 */
struct TensorRequirement {
    std::string name;
    std::vector<uint64_t> shape;
};

namespace detail {

    [[nodiscard]] inline std::string shape_text(const std::vector<uint64_t>& shape)
    {
        std::string text = "[";
        for (size_t i = 0; i < shape.size(); ++i) {
            text += (i > 0 ? ", " : "") + std::to_string(shape[i]);
        }
        return text + "]";
    }

    [[nodiscard]] inline size_t element_count(const std::vector<uint64_t>& shape)
    {
        size_t count = 1;
        for (const uint64_t extent : shape) {
            count *= extent;
        }
        return count;
    }

}

/**
 * @brief Whether a set holds every required tensor with the required shape.
 * @param weights Candidate tensors.
 * @param required What the model needs.
 * @return Empty when it does, otherwise the first missing tensor or shape mismatch, in the order of required.
 */
[[nodiscard]] inline std::string check_tensors(const Kakshya::TensorSet& weights, std::span<const TensorRequirement> required)
{
    for (const auto& need : required) {
        const auto* tensor = weights.find(need.name);
        if (tensor == nullptr) {
            return std::format("missing tensor '{}'", need.name);
        }
        if (tensor->spec().shape != need.shape) {
            return std::format("tensor '{}' has shape {} but {} is required",
                need.name, detail::shape_text(tensor->spec().shape), detail::shape_text(need.shape));
        }
    }
    return {};
}

/**
 * @brief The elements of a tensor as float32 in C order.
 * @return The values, or why there are none, worded to follow the tensor's name.
 */
[[nodiscard]] inline std::expected<std::vector<float>, std::string> float32_values(const Kakshya::TensorData& tensor)
{
    std::optional<std::vector<float>> values;
    if (tensor.spec().dtype == Kakshya::TensorDType::of<float>()) {
        values = tensor.to_vector<float>();
    } else if (const auto view = tensor.access()) {
        auto converted = Kakshya::convert_tensor(*view, Kakshya::TensorDType::of<float>());
        if (!converted) {
            return std::unexpected(std::format("cannot become float32: {}", converted.error()));
        }
        values = converted->to_vector<float>();
    }
    if (!values || values->size() != detail::element_count(tensor.spec().shape)) {
        return std::unexpected("could not be read as float32");
    }
    return std::move(*values);
}

/**
 * @brief The elements of any view of a tensor as float32 in C order, strided or of another element type.
 * @return The values, or why there are none, worded to follow the tensor's name.
 */
[[nodiscard]] inline std::expected<std::vector<float>, std::string> float32_values(const Kakshya::TensorAccess& view)
{
    if (const auto dense = view.as<float>(); !dense.empty()) {
        return std::vector<float>(dense.begin(), dense.end());
    }
    const auto converted = Kakshya::convert_tensor(view, Kakshya::TensorDType::of<float>());
    if (!converted) {
        return std::unexpected(std::format("cannot become float32: {}", converted.error()));
    }
    return float32_values(*converted);
}

/**
 * @brief Hand the elements of a tensor as float32 in C order to a function, without a copy where they already are that.
 * @param view Tensor to read.
 * @param use Called once with the values, which are gone when it returns.
 * @return Empty when use was called, otherwise why not, worded to follow the tensor's name.
 */
template <typename Use>
[[nodiscard]] std::string with_float32(const Kakshya::TensorAccess& view, Use&& use)
{
    if (const auto dense = view.as<float>(); !dense.empty()) {
        std::forward<Use>(use)(dense);
        return {};
    }
    const auto converted = Kakshya::convert_tensor(view, Kakshya::TensorDType::of<float>());
    if (!converted) {
        return std::format("cannot become float32: {}", converted.error());
    }
    const auto held = converted->access();
    const auto values = held ? held->as<float>() : std::span<const float> {};
    if (values.empty()) {
        return "could not be read as float32";
    }
    std::forward<Use>(use)(values);
    return {};
}

/**
 * @brief The elements a layout picks out of a run of values, in C order: a cut, or the axes in another order.
 * @param values The run.
 * @param layout Shape, strides and offset over it.
 * @return Empty when the layout reaches outside the run.
 */
[[nodiscard]] inline std::vector<float> float32_values(std::span<const float> values, const Kakshya::TensorSpec& layout)
{
    const auto view = Kakshya::as_tensor_access(std::as_bytes(values), layout);
    return view ? float32_values(*view).value_or(std::vector<float> {}) : std::vector<float> {};
}

/**
 * @brief A matrix [rows, columns] as [columns, rows].
 * @return Empty when the matrix has another number of elements.
 */
[[nodiscard]] inline std::vector<float> transposed(std::span<const float> matrix, size_t rows, size_t columns)
{
    if (matrix.size() != rows * columns) {
        return {};
    }
    std::vector<float> out(matrix.size());
    for (size_t row = 0; row < rows; ++row) {
        for (size_t column = 0; column < columns; ++column) {
            out[column * rows + row] = matrix[row * columns + column];
        }
    }
    return out;
}

/**
 * @struct PackedWeights
 * @brief The required tensors as float32 in one run, in the order they were required.
 */
struct PackedWeights {
    std::vector<float> values;
    /** Element offset of each required tensor in values. */
    std::vector<size_t> offsets;

    /**
     * @brief Device address of one tensor, given the address of the uploaded buffer.
     * @param buffer Device address of the buffer upload_packed_weights filled.
     * @param index Position of the tensor in the requirements.
     */
    [[nodiscard]] uint64_t address(uint64_t buffer, size_t index) const noexcept
    {
        return buffer + offsets[index] * sizeof(float);
    }
};

/**
 * @brief Convert the required tensors to float32 and lay them out in the order of required.
 * @param weights Tensors to read. Other element types than float32 are converted.
 * @param required What the model needs.
 * @return The packed values, or the reason: what check_tensors says, or the tensor that cannot become float32.
 */
[[nodiscard]] inline std::expected<PackedWeights, std::string> pack_weights(
    const Kakshya::TensorSet& weights, std::span<const TensorRequirement> required)
{
    if (std::string reason = check_tensors(weights, required); !reason.empty()) {
        return std::unexpected(std::move(reason));
    }

    PackedWeights packed;
    packed.offsets.reserve(required.size());
    for (const auto& need : required) {
        const auto* tensor = weights.find(need.name);
        const auto values = float32_values(*tensor);
        if (!values) {
            return std::unexpected(std::format("tensor '{}' {}", need.name, values.error()));
        }
        packed.offsets.push_back(packed.values.size());
        packed.values.insert(packed.values.end(), values->begin(), values->end());
    }
    return packed;
}

/**
 * @brief Fold a batch normalisation that follows a layer into the layer's weights and bias.
 *
 * With the running statistics an inference graph uses, normalising the output
 * of a layer is the same as scaling its weights and shifting its bias, so no
 * kernel is needed for it.
 *
 * @param weights Weights of the layer, output channel major: equal runs, one per output channel.
 * @param bias Bias of the layer, one per output channel, zeros where it had none. Empty to scale weights only.
 * @param gamma Learned scale of the normalisation, one per output channel.
 * @param beta Learned shift.
 * @param mean Running mean.
 * @param variance Running variance.
 * @throws std::invalid_argument When the sizes do not agree.
 */
inline void fold_batch_norm(std::span<float> weights, std::span<float> bias, std::span<const float> gamma,
    std::span<const float> beta, std::span<const float> mean, std::span<const float> variance, float epsilon = 1.0e-5F)
{
    const size_t channels = gamma.size();
    if (channels == 0 || weights.size() % channels != 0 || beta.size() != channels || mean.size() != channels
        || variance.size() != channels || (!bias.empty() && bias.size() != channels)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "fold_batch_norm: the sizes do not agree");
    }
    const size_t row = weights.size() / channels;
    for (size_t c = 0; c < channels; ++c) {
        const auto scale = static_cast<float>(gamma[c] / std::sqrt(static_cast<double>(variance[c]) + epsilon));
        for (size_t i = 0; i < row; ++i) {
            weights[c * row + i] *= scale;
        }
        if (!bias.empty()) {
            bias[c] = (bias[c] - mean[c]) * scale + beta[c];
        }
    }
}

} // namespace MayaFlux::Yantra::TensorKernels
