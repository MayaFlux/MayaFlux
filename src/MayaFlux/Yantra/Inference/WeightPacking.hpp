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
 * @struct BatchNormFold
 * @brief What a batch normalisation does with its running statistics: x * scale + shift for each channel.
 *
 * An inference graph needs no kernel for it. After a layer it goes into the layer's weights and bias, and
 * before one into the columns of its weights.
 */
struct BatchNormFold {
    std::vector<double> scale;
    std::vector<double> shift;
};

/**
 * @brief Work out the scale and shift of a batch normalisation.
 * @param gamma Learned scale, one per channel.
 * @param beta Learned shift.
 * @param mean Running mean.
 * @param variance Running variance.
 * @throws std::invalid_argument When the sizes do not agree.
 */
[[nodiscard]] inline BatchNormFold batch_norm_fold(std::span<const float> gamma, std::span<const float> beta,
    std::span<const float> mean, std::span<const float> variance, double epsilon = 1.0e-5)
{
    const size_t channels = gamma.size();
    if (channels == 0 || beta.size() != channels || mean.size() != channels || variance.size() != channels) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "batch_norm_fold: the sizes do not agree");
    }
    BatchNormFold fold { .scale = std::vector<double>(channels), .shift = std::vector<double>(channels) };
    for (size_t c = 0; c < channels; ++c) {
        fold.scale[c] = static_cast<double>(gamma[c]) / std::sqrt(static_cast<double>(variance[c]) + epsilon);
        fold.shift[c] = static_cast<double>(beta[c]) - static_cast<double>(mean[c]) * fold.scale[c];
    }
    return fold;
}

/**
 * @brief Fold a batch normalisation that follows a layer into the layer's weights and bias.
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
    const auto fold = batch_norm_fold(gamma, beta, mean, variance, epsilon);
    const size_t channels = gamma.size();
    if (weights.size() % channels != 0 || (!bias.empty() && bias.size() != channels)) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix,
            std::source_location::current(), "fold_batch_norm: the sizes do not agree");
    }
    const size_t row = weights.size() / channels;
    for (size_t c = 0; c < channels; ++c) {
        const auto scale = static_cast<float>(fold.scale[c]);
        for (size_t i = 0; i < row; ++i) {
            weights[c * row + i] *= scale;
        }
        if (!bias.empty()) {
            bias[c] = (bias[c] - mean[c]) * scale + beta[c];
        }
    }
}

/**
 * @brief How much the four samples around a place count in PyTorch's cubic interpolation, from the one before the last whole place on.
 * @param t How far the place is past that whole one, from 0 to 1.
 */
[[nodiscard]] inline std::array<double, 4> cubic_weights(double t) noexcept
{
    constexpr double a = -0.75;
    const auto near = [](double x) { return ((a + 2.0) * x - (a + 3.0)) * x * x + 1.0; };
    const auto far = [](double x) { return ((a * x - 5.0 * a) * x + 8.0 * a) * x - 4.0 * a; };
    return { far(t + 1.0), near(t), near(1.0 - t), far(2.0 - t) };
}

/**
 * @brief A Fourier transform as the weights of a layer: the cosines of each bin, [bins, points], and then its sines.
 * @param bins Bins from 0 on.
 * @param points Points of the transform.
 * @param window What each point is weighed with, points long.
 * @param bin_scale What each bin is multiplied with. Empty for 1.
 */
[[nodiscard]] inline std::vector<float> fourier_rows(uint64_t bins, uint64_t points, std::span<const double> window, std::span<const double> bin_scale = {})
{
    std::vector<float> rows(2 * bins * points);
    for (uint64_t bin = 0; bin < bins; ++bin) {
        for (uint64_t at = 0; at < points; ++at) {
            const uint64_t turned = bin * at % points;
            const double angle = 2.0 * std::numbers::pi * static_cast<double>(turned) / static_cast<double>(points);
            const double factor = bin_scale.empty() ? window[at] : window[at] * bin_scale[bin];
            rows[bin * points + at] = static_cast<float>(factor * std::cos(angle));
            rows[(bins + bin) * points + at] = static_cast<float>(factor * std::sin(angle));
        }
    }
    return rows;
}

} // namespace MayaFlux::Yantra::TensorKernels
