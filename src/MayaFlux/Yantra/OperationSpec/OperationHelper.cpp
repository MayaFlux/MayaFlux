#include "OperationHelper.hpp"

#include "MayaFlux/Kakshya/NDData/EigenInsertion.hpp"
#include "MayaFlux/Kakshya/NDData/TensorConvert.hpp"
#include "MayaFlux/Kinesis/Discrete/OrderKey.hpp"
#include "MayaFlux/Transitive/Protocol/BinaryBuffer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Yantra {

Kakshya::ComplexConversionStrategy OperationHelper::s_complex_strategy = Kakshya::ComplexConversionStrategy::MAGNITUDE;

namespace detail {

    std::pair<uint64_t, uint64_t> matrix_shape(const DataStructureInfo& info)
    {
        const auto& dimensions = info.dimensions;
        const bool channel_first = dimensions.size() == 2
            && dimensions[0].role == Kakshya::DataDimension::Role::CHANNEL
            && dimensions[1].role != Kakshya::DataDimension::Role::CHANNEL;
        return { dimensions[channel_first ? 1 : 0].size,
            dimensions[channel_first ? 0 : 1].size };
    }

    Kakshya::MatrixInterpretation modality_to_interpretation(
        Kakshya::DataModality modality,
        std::type_index original_type)
    {
        switch (modality) {
        case Kakshya::DataModality::VERTEX_POSITIONS_3D:
        case Kakshya::DataModality::VERTEX_NORMALS_3D:
        case Kakshya::DataModality::VERTEX_TANGENTS_3D:
        case Kakshya::DataModality::VERTEX_COLORS_RGB:
            return Kakshya::MatrixInterpretation::VEC3;

        case Kakshya::DataModality::TEXTURE_COORDS_2D:
            return Kakshya::MatrixInterpretation::VEC2;

        case Kakshya::DataModality::VERTEX_TANGENTS_4D:
        case Kakshya::DataModality::VERTEX_COLORS_RGBA:
            return Kakshya::MatrixInterpretation::VEC4;

        case Kakshya::DataModality::TRANSFORMATION_MATRIX:
            return Kakshya::MatrixInterpretation::MAT4;

        case Kakshya::DataModality::SPECTRAL_2D:
            return Kakshya::MatrixInterpretation::COMPLEX;

        default:
            break;
        }

        if (original_type == std::type_index(typeid(std::vector<glm::vec2>))) {
            return Kakshya::MatrixInterpretation::VEC2;
        }
        if (original_type == std::type_index(typeid(std::vector<glm::vec3>))) {
            return Kakshya::MatrixInterpretation::VEC3;
        }
        if (original_type == std::type_index(typeid(std::vector<glm::vec4>))) {
            return Kakshya::MatrixInterpretation::VEC4;
        }
        if (original_type == std::type_index(typeid(std::vector<glm::mat4>))) {
            return Kakshya::MatrixInterpretation::MAT4;
        }
        if (original_type == std::type_index(typeid(std::vector<std::complex<double>>))
            || original_type == std::type_index(typeid(std::vector<std::complex<float>>))) {
            return Kakshya::MatrixInterpretation::COMPLEX;
        }

        return Kakshya::MatrixInterpretation::SCALAR;
    }

    size_t interpretation_row_count(Kakshya::MatrixInterpretation interp)
    {
        switch (interp) {
        case Kakshya::MatrixInterpretation::SCALAR:
            return 1;
        case Kakshya::MatrixInterpretation::COMPLEX:
        case Kakshya::MatrixInterpretation::VEC2:
            return 2;
        case Kakshya::MatrixInterpretation::VEC3:
            return 3;
        case Kakshya::MatrixInterpretation::VEC4:
            return 4;
        case Kakshya::MatrixInterpretation::MAT4:
            return 16;
        case Kakshya::MatrixInterpretation::AUTO:
            return 1;
        }
        return 1;
    }

} // namespace detail

DataStructureInfo OperationHelper::reconcile_structure(
    const std::vector<std::vector<double>>& channels, const DataStructureInfo& source)
{
    using Dimension = Kakshya::DataDimension;
    using Role = Dimension::Role;
    auto result = source;
    const uint64_t count = channels.size();
    const uint64_t length = channels.empty() ? 0 : channels.front().size();
    const bool rectangular = std::ranges::all_of(channels,
        [length](const auto& channel) { return channel.size() == length; });

    if (!rectangular) {
        const int channel_axis = Kakshya::find_dimension_by_role(result.dimensions, Role::CHANNEL);
        auto dimension = channel_axis >= 0 ? result.dimensions[channel_axis] : Dimension::channel(count);
        dimension.size = count;
        dimension.stride = 1;
        result.dimensions = { std::move(dimension) };
        result.modality = Kakshya::DataModality::TENSOR_ND;
        return result;
    }

    if (result.dimensions.empty()) {
        return result;
    }

    int channel_axis = Kakshya::find_dimension_by_role(result.dimensions, Role::CHANNEL);
    int sample_axis = -1;
    if (result.dimensions.size() == 1 && result.dimensions[0].role != Role::CHANNEL
        && result.dimensions[0].role != Role::CUSTOM) {
        sample_axis = 0;
    } else if (result.dimensions.size() == 2 && channel_axis >= 0) {
        const int other = channel_axis == 0 ? 1 : 0;
        if (result.dimensions[other].role != Role::CHANNEL && result.dimensions[other].role != Role::CUSTOM)
            sample_axis = other;
    }

    if (sample_axis < 0)
        return result;

    auto& sample_dimension = result.dimensions[sample_axis];
    const uint64_t components = sample_dimension.grouping ? sample_dimension.grouping->count : 1;
    if (components == 0 || length % components != 0) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Result length does not match the dimension's component grouping");
    }
    const uint64_t elements = length / components;
    const uint64_t old_elements = sample_dimension.size;
    sample_dimension.size = elements;

    if (channel_axis >= 0) {
        auto& channel_dimension = result.dimensions[channel_axis];
        const uint64_t old_count = channel_dimension.size;
        const uint64_t old_sample_stride = sample_dimension.stride;
        const uint64_t old_channel_stride = channel_dimension.stride;
        if (old_elements > 1 && old_channel_stride == old_elements * old_sample_stride)
            channel_dimension.stride = elements * old_sample_stride;
        if (old_count > 1 && old_sample_stride == old_count * old_channel_stride)
            sample_dimension.stride = count * old_channel_stride;
        channel_dimension.size = count;
    } else if (count > 1) {
        result.dimensions.emplace_back(Dimension::channel(count));
        if (result.modality == Kakshya::DataModality::AUDIO_1D)
            result.modality = Kakshya::DataModality::AUDIO_MULTICHANNEL;
    }

    return result;
}

Eigen::MatrixXd OperationHelper::recreate_eigen_matrix(
    const std::vector<std::vector<double>>& columns,
    const DataStructureInfo& structure_info)
{
    if (columns.empty()) {
        return {};
    }

    if (structure_info.dimensions.size() >= 2) {
        const auto [expected_rows, expected_cols] = detail::matrix_shape(structure_info);

        if (columns.size() != expected_cols) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                "Column count doesn't match dimension info. Expected {}, got {}", expected_cols, columns.size());
        }
        if (!columns.empty() && columns[0].size() != expected_rows) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                "Row count doesn't match dimension info. Expected {}, got {}", expected_rows, columns[0].size());
        }

        return create_eigen_matrix(columns);
    }

    return create_eigen_matrix(columns);
}

Eigen::MatrixXd OperationHelper::recreate_eigen_matrix(
    const std::vector<std::span<const double>>& spans,
    const DataStructureInfo& structure_info)
{
    if (spans.empty()) {
        return {};
    }

    if (structure_info.dimensions.size() >= 2) {
        const auto [expected_rows, expected_cols] = detail::matrix_shape(structure_info);

        if (spans.size() != expected_cols) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                "Column count doesn't match dimension info. Expected {}, got {}", expected_cols, spans.size());
        }
        if (!spans.empty() && spans[0].size() != expected_rows) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                "Row count doesn't match dimension info. Expected {}, got {}", expected_rows, spans[0].size());
        }
    }

    return create_eigen_matrix(spans);
}

std::vector<uint8_t> OperationHelper::encode_word_pairs(std::span<const double> values,
    size_t padded_words, bool order_key, bool complement)
{
    const size_t count = std::max(padded_words, values.size());
    std::vector<uint8_t> bytes(count * sizeof(uint64_t));
    for (size_t i = 0; i < count; ++i) {
        uint64_t word = ~uint64_t { 0 };
        if (i < values.size()) {
            word = order_key
                ? Kinesis::Discrete::order_key(values[i])
                : std::bit_cast<uint64_t>(values[i]);
            word = complement ? ~word : word;
        }
        Transitive::Protocol::store_le_u64(bytes.data() + i * sizeof(uint64_t), word);
    }
    return bytes;
}

std::vector<double> OperationHelper::decode_word_pairs(std::span<const uint8_t> bytes)
{
    std::vector<double> values(bytes.size() / sizeof(uint64_t));
    for (size_t i = 0; i < values.size(); ++i) {
        values[i] = Transitive::Protocol::load_le_double(bytes.data() + i * sizeof(uint64_t));
    }
    return values;
}

Kakshya::DataVariant OperationHelper::reconstruct_data_variant_from_double(const std::vector<double>& double_data,
    const DataStructureInfo& structure_info)
{
    if (double_data.empty()) {
        return Kakshya::DataVariant { std::vector<double> {} };
    }

    auto interp = detail::modality_to_interpretation(
        structure_info.modality, structure_info.original_type);

    if (interp == Kakshya::MatrixInterpretation::SCALAR) {
        if (structure_info.original_type == std::type_index(typeid(std::vector<float>))) {
            std::vector<float> float_data;
            float_data.reserve(double_data.size());
            std::ranges::transform(double_data, std::back_inserter(float_data),
                [](double v) { return static_cast<float>(v); });
            return Kakshya::DataVariant { std::move(float_data) };
        }

        if (structure_info.original_type == std::type_index(typeid(std::vector<uint8_t>))) {
            std::vector<uint8_t> u8_data;
            u8_data.reserve(double_data.size());
            std::ranges::transform(double_data, std::back_inserter(u8_data),
                [](double v) { return static_cast<uint8_t>(std::clamp(v, 0.0, 255.0)); });
            return Kakshya::DataVariant { std::move(u8_data) };
        }

        if (structure_info.original_type == std::type_index(typeid(std::vector<uint16_t>))) {
            std::vector<uint16_t> u16_data;
            u16_data.reserve(double_data.size());
            std::ranges::transform(double_data, std::back_inserter(u16_data),
                [](double v) { return static_cast<uint16_t>(std::clamp(v, 0.0, 65535.0)); });
            return Kakshya::DataVariant { std::move(u16_data) };
        }

        if (structure_info.original_type == std::type_index(typeid(std::vector<uint32_t>))) {
            std::vector<uint32_t> u32_data;
            u32_data.reserve(double_data.size());
            std::ranges::transform(double_data, std::back_inserter(u32_data),
                [](double v) { return static_cast<uint32_t>(std::max(v, 0.0)); });
            return Kakshya::DataVariant { std::move(u32_data) };
        }

        return Kakshya::DataVariant { double_data };
    }

    size_t rows = detail::interpretation_row_count(interp);

    if (double_data.size() % rows != 0) {
        return Kakshya::DataVariant { double_data };
    }

    /**
     * interleave_channels (called before this function) produces
     * sample-major layout: [x0,y0,z0, x1,y1,z1, ...].
     * Eigen default storage is column-major.  With rows=components
     * and cols=elements, Eigen::Map reads column 0 as [x0,y0,z0],
     * column 1 as [x1,y1,z1], which matches the interleaved order.
     */
    auto r = static_cast<Eigen::Index>(rows);
    auto c = static_cast<Eigen::Index>(double_data.size() / rows);

    Eigen::Map<const Eigen::MatrixXd> mapped(double_data.data(), r, c);

    return Kakshya::from_eigen_matrix(mapped, interp);
}

namespace {

    /** How the channels of a tensor lie: outer runs of every channel in turn, inner elements each. */
    struct ChannelRuns {
        uint64_t outer { 1 };
        uint64_t channels { 1 };
        uint64_t inner { 1 };
    };

    /** The one CHANNEL axis of a tensor among the others, or one channel of everything. */
    ChannelRuns channel_runs(const Kakshya::TensorSpec& spec)
    {
        std::optional<size_t> channel_axis;
        const auto dimensions = spec.dimensions();
        for (size_t i = 0; i < dimensions.size(); ++i) {
            if (dimensions[i].role != Kakshya::DataDimension::Role::CHANNEL) {
                continue;
            }
            if (channel_axis) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                    std::source_location::current(), "The tensor has more than one CHANNEL axis, so its channels are ambiguous");
            }
            channel_axis = i;
        }
        ChannelRuns runs;
        for (size_t i = 0; i < spec.shape.size(); ++i) {
            if (channel_axis && i == *channel_axis) {
                runs.channels = spec.shape[i];
            } else if (channel_axis && i < *channel_axis) {
                runs.outer *= spec.shape[i];
            } else {
                runs.inner *= spec.shape[i];
            }
        }
        return runs;
    }

    /** A tensor that holds something, or nothing for one of no elements. */
    std::optional<Kakshya::TensorAccess> readable(const Kakshya::TensorData& tensor)
    {
        const auto& spec = tensor.spec();
        const auto count = spec.element_count();
        if (!count || !spec.is_valid()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Cannot extract channels from an invalid tensor: {}", spec.diagnose());
        }
        if (*count == 0) {
            return std::nullopt;
        }
        auto access = tensor.access();
        if (!access) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "The tensor holds no readable storage");
        }
        return access;
    }

    /** Every element in C order as this type. */
    template <typename T>
    std::vector<T> values_as(const Kakshya::TensorAccess& access, const Kakshya::TensorSpec& spec, Kakshya::ComplexConversionStrategy strategy)
    {
        std::vector<T> values;
        const auto fold = [&]<typename Complex>() {
            const auto dense = Kakshya::TensorData::copy_of(access);
            const auto view = dense ? dense->access() : std::nullopt;
            if (!view) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                    std::source_location::current(), "The complex tensor could not be read");
            }
            const auto elements = view->template as<Complex>();
            std::vector<Complex> held(elements.begin(), elements.end());
            std::ignore = Kakshya::convert_data(std::span(held), values, strategy);
        };
        if (spec.dtype.is<std::complex<double>>()) {
            fold.template operator()<std::complex<double>>();
            return values;
        }
        if (spec.dtype.is<std::complex<float>>()) {
            fold.template operator()<std::complex<float>>();
            return values;
        }

        const auto converted = Kakshya::convert_tensor(access, Kakshya::TensorDType::of<T>());
        if (!converted) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "The tensor cannot be read as {}: {}", std::same_as<T, double> ? "double" : "float32", converted.error());
        }
        const auto view = converted->access();
        const auto elements = view ? view->template as<T>() : std::span<const T> {};
        if (elements.size() != *spec.element_count()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "The converted tensor holds {} values for {} elements", elements.size(), *spec.element_count());
        }
        values.assign(elements.begin(), elements.end());
        return values;
    }

    template <typename T>
    std::shared_ptr<std::vector<std::vector<T>>> split_channels(std::vector<T> values, const ChannelRuns& runs)
    {
        auto owner = std::make_shared<std::vector<std::vector<T>>>();
        if (runs.channels == 1) {
            owner->push_back(std::move(values));
            return owner;
        }
        owner->assign(runs.channels, std::vector<T>(runs.outer * runs.inner));
        for (uint64_t o = 0; o < runs.outer; ++o) {
            for (uint64_t c = 0; c < runs.channels; ++c) {
                std::copy_n(values.begin() + static_cast<std::ptrdiff_t>((o * runs.channels + c) * runs.inner), runs.inner,
                    (*owner)[c].begin() + static_cast<std::ptrdiff_t>(o * runs.inner));
            }
        }
        return owner;
    }

    /** A channel as another arithmetic type, its source left as it is. */
    template <typename To, typename From>
    std::vector<To> converted_channel(const std::vector<From>& channel, Kakshya::ComplexConversionStrategy strategy)
    {
        std::vector<To> out;
        std::ignore = Kakshya::convert_data(std::span<From>(const_cast<From*>(channel.data()), channel.size()), out, strategy);
        return out;
    }

}

NumericChannels OperationHelper::extract_tensor_channels(const Kakshya::TensorData& tensor)
{
    const auto access = readable(tensor);
    if (!access) {
        return NumericChannels {};
    }
    auto values = values_as<double>(*access, tensor.spec(), s_complex_strategy);
    auto owner = split_channels(std::move(values), channel_runs(tensor.spec()));
    NumericChannels::Spans spans;
    spans.reserve(owner->size());
    for (auto& channel : *owner) {
        spans.emplace_back(channel.data(), channel.size());
    }
    return NumericChannels { std::move(spans), std::move(owner) };
}

FloatChannels OperationHelper::extract_tensor_floats(const Kakshya::TensorData& tensor)
{
    const auto access = readable(tensor);
    if (!access) {
        return {};
    }
    const auto runs = channel_runs(tensor.spec());
    std::vector<std::span<const float>> spans;
    spans.reserve(runs.channels);

    const auto dense = access->as<float>();
    if (dense.size() == *tensor.spec().element_count() && (runs.outer == 1 || runs.channels == 1)) {
        const auto length = static_cast<size_t>(runs.outer * runs.inner);
        for (uint64_t c = 0; c < runs.channels; ++c) {
            spans.push_back(dense.subspan(static_cast<size_t>(c) * length, length));
        }
        return spans;
    }

    const auto owner = split_channels(values_as<float>(*access, tensor.spec(), s_complex_strategy), runs);
    spans.assign(owner->begin(), owner->end());
    return { std::move(spans), owner };
}

FloatChannels OperationHelper::extract_float_channels(std::span<const Kakshya::DataVariant> variants, std::shared_ptr<const void> owner)
{
    struct Kept {
        std::shared_ptr<const void> source;
        std::vector<std::vector<float>> converted;
    };
    const auto kept = std::make_shared<Kept>();
    kept->source = std::move(owner);
    kept->converted.reserve(variants.size());

    std::vector<std::span<const float>> spans;
    spans.reserve(variants.size());
    for (const auto& variant : variants) {
        spans.push_back(std::visit([&]<typename T>(const std::vector<T>& channel) -> std::span<const float> {
            if constexpr (std::same_as<T, float>) {
                return channel;
            } else {
                return kept->converted.emplace_back(converted_channel<float>(channel, s_complex_strategy));
            }
        },
            variant));
    }
    return { std::move(spans), kept };
}

NativeChannels OperationHelper::extract_native_channels(std::span<const Kakshya::DataVariant> variants, std::shared_ptr<const void> owner)
{
    struct Kept {
        std::shared_ptr<const void> source;
        std::vector<Kakshya::DataVariant> folded;
    };
    const auto kept = std::make_shared<Kept>();
    kept->source = std::move(owner);
    kept->folded.reserve(variants.size());

    std::vector<Kakshya::DataSpanVariant> spans;
    spans.reserve(variants.size());
    for (const auto& variant : variants) {
        spans.push_back(std::visit([&]<typename T>(const std::vector<T>& channel) -> Kakshya::DataSpanVariant {
            if constexpr (ComplexData<T>) {
                return extract_native_data(kept->folded.emplace_back(converted_channel<typename T::value_type>(channel, s_complex_strategy)));
            } else {
                return std::span<const T>(channel);
            }
        },
            variant));
    }
    return { std::move(spans), kept };
}

namespace {

    template <typename T>
    constexpr size_t field_components = 1;

    template <GlmType T>
    constexpr size_t field_components<T> = static_cast<size_t>(T::length());

    /**
     * @brief Call visit with the field's type when it is one read as channels.
     * @return Whether it was.
     */
    template <typename... Types, typename Visit>
    bool visit_field_of(const Kakshya::CompositeField& field, Visit&& visit)
    {
        return ((field.type == typeid(Types) ? (visit.template operator()<Types>(), true) : false) || ...);
    }

    template <typename Visit>
    bool visit_numeric_field(const Kakshya::CompositeField& field, Visit&& visit)
    {
        return visit_field_of<int8_t, int16_t, int32_t, int64_t, uint8_t, uint16_t, uint32_t, uint64_t,
            float, double, glm::vec2, glm::vec3, glm::vec4>(field, std::forward<Visit>(visit));
    }

    NumericChannels owning_channels(std::vector<std::vector<double>> columns)
    {
        auto owner = std::make_shared<std::vector<std::vector<double>>>(std::move(columns));
        NumericChannels::Spans spans;
        spans.reserve(owner->size());
        for (auto& column : *owner) {
            spans.emplace_back(column.data(), column.size());
        }
        return NumericChannels { std::move(spans), std::move(owner) };
    }

    size_t common_length(const std::vector<std::vector<double>>& channels)
    {
        const size_t length = channels.empty() ? 0 : channels.front().size();
        for (const auto& channel : channels) {
            if (channel.size() != length) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                    std::source_location::current(), "Channels of one length are needed, got {} and {}", length, channel.size());
            }
        }
        return length;
    }

    /**
     * @brief Call visit with every vertex position held by an assembly's sources, in source order.
     */
    template <typename Data, typename Visit>
    void for_each_position(Data& data, Visit&& visit)
    {
        for (auto& source : data.sources) {
            if (auto* spatial = std::get_if<Kakshya::SpatialData>(&source.geometry)) {
                for (auto& vertex : spatial->vertices) {
                    visit(reinterpret_cast<std::conditional_t<std::is_const_v<Data>, const std::byte*, std::byte*>>(&vertex.position));
                }
            } else if (auto* mesh = std::get_if<Kakshya::MeshData>(&source.geometry)) {
                auto* bytes = std::get_if<std::vector<uint8_t>>(&mesh->vertex_variant);
                const auto word = mesh->layout.find_word_offset(Kakshya::DataModality::VERTEX_POSITIONS_3D);
                const size_t stride = mesh->layout.stride_bytes;
                if (!bytes || !word || stride == 0) {
                    continue;
                }
                for (size_t at = *word * sizeof(float); at + sizeof(glm::vec3) <= bytes->size(); at += stride) {
                    visit(reinterpret_cast<std::conditional_t<std::is_const_v<Data>, const std::byte*, std::byte*>>(bytes->data() + at));
                }
            }
        }
    }

} // namespace

NumericChannels OperationHelper::extract_composite_channels(const Kakshya::CompositeArray& records)
{
    const size_t rows = records.size();
    if (rows == 0) {
        return NumericChannels {};
    }

    std::vector<std::vector<double>> columns;
    for (const auto& field : records.layout().fields()) {
        visit_numeric_field(field, [&]<typename T>() {
            const size_t first = columns.size();
            columns.resize(first + field_components<T>, std::vector<double>(rows, 0.0));
            for (size_t row = 0; row < rows; ++row) {
                const auto element = records.at(row);
                const auto value = element ? element->template get<T>(field.name) : std::nullopt;
                if (!value) {
                    continue;
                }
                if constexpr (GlmType<T>) {
                    for (size_t c = 0; c < field_components<T>; ++c) {
                        columns[first + c][row] = static_cast<double>((*value)[static_cast<int>(c)]);
                    }
                } else {
                    columns[first][row] = static_cast<double>(*value);
                }
            }
        });
    }

    return columns.empty() ? NumericChannels {} : owning_channels(std::move(columns));
}

Kakshya::CompositeArray OperationHelper::composite_from_channels(
    const std::vector<std::vector<double>>& channels, const Kakshya::CompositeArray& source)
{
    const size_t rows = common_length(channels);
    const bool same_records = rows == source.size();

    Kakshya::CompositeArray records = same_records ? Kakshya::CompositeArray(source)
                                                   : Kakshya::CompositeArray(source.layout());
    if (!same_records) {
        for (size_t row = 0; row < rows; ++row) {
            records.append();
        }
    }

    size_t column = 0;
    for (const auto& field : source.layout().fields()) {
        visit_numeric_field(field, [&]<typename T>() {
            const size_t first = column;
            column += field_components<T>;
            if (column > channels.size() || (std::integral<T> && same_records)) {
                return;
            }
            for (size_t row = 0; row < rows; ++row) {
                if (same_records && !source.at(row)->has(field.name)) {
                    continue;
                }
                T value {};
                if constexpr (GlmType<T>) {
                    for (size_t c = 0; c < field_components<T>; ++c) {
                        value[static_cast<int>(c)] = static_cast<float>(channels[first + c][row]);
                    }
                } else if constexpr (std::integral<T>) {
                    value = static_cast<T>(std::clamp(std::round(channels[first][row]),
                        static_cast<double>(std::numeric_limits<T>::lowest()),
                        static_cast<double>(std::numeric_limits<T>::max())));
                } else {
                    value = static_cast<T>(channels[first][row]);
                }
                records.set(row, field.name, value);
            }
        });
    }

    if (column != channels.size()) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
            "{} channels were given for records that read as {}", channels.size(), column);
    }
    return records;
}

NumericChannels OperationHelper::extract_assembly_positions(
    const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly)
{
    if (!assembly) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Cannot extract positions from null MeshAssemblyContainer");
    }

    std::vector<std::vector<double>> columns(3);
    for_each_position(assembly->get_data(), [&columns](const std::byte* at) {
        glm::vec3 position;
        std::memcpy(&position, at, sizeof(position));
        for (int c = 0; c < 3; ++c) {
            columns[static_cast<size_t>(c)].push_back(static_cast<double>(position[c]));
        }
    });

    return columns.front().empty() ? NumericChannels {} : owning_channels(std::move(columns));
}

std::shared_ptr<Kakshya::MeshAssemblyContainer> OperationHelper::assembly_from_positions(
    const std::vector<std::vector<double>>& channels, const DataStructureInfo& structure_info)
{
    if (!structure_info.assembly_source) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
            "A mesh assembly cannot be built from channels without the assembly they were read from");
    }
    const size_t length = common_length(channels);

    Kakshya::MeshAssemblyData data = structure_info.assembly_source->get_data();
    size_t vertex = 0;
    for_each_position(data, [&](std::byte* at) {
        if (channels.size() == 3 && vertex < length) {
            const glm::vec3 position(static_cast<float>(channels[0][vertex]),
                static_cast<float>(channels[1][vertex]), static_cast<float>(channels[2][vertex]));
            std::memcpy(at, &position, sizeof(position));
        }
        ++vertex;
    });

    if (channels.size() != 3 || vertex != length) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
            "{} channels of {} values were given for an assembly of {} vertices, which reads as 3",
            channels.size(), length, vertex);
    }
    return std::make_shared<Kakshya::MeshAssemblyContainer>(std::move(data));
}

std::shared_ptr<Kakshya::TensorContainer> OperationHelper::tensor_from_channels(
    const std::vector<std::vector<double>>& channels, const DataStructureInfo& structure_info)
{
    using Dimension = Kakshya::DataDimension;
    using Role = Dimension::Role;

    const uint64_t count = channels.size();
    const uint64_t length = channels.empty() ? 0 : channels.front().size();
    for (const auto& channel : channels) {
        if (channel.size() != length) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "A tensor needs channels of one length, got {} and {}", length, channel.size());
        }
    }
    if (count == 0 || length == 0) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "A tensor cannot hold {} channels of {} values", count, length);
    }

    const auto dimensions = reconcile_structure(channels, structure_info).dimensions;
    const int channel_axis = Kakshya::find_dimension_by_role(dimensions, Role::CHANNEL);
    const auto extent_without = [&dimensions](int skipped) {
        uint64_t extent = 1;
        for (size_t i = 0; i < dimensions.size(); ++i) {
            if (static_cast<int>(i) != skipped) {
                extent *= dimensions[i].size;
            }
        }
        return extent;
    };

    std::vector<Dimension> axes;
    int scatter_axis = -1;
    if (channel_axis >= 0 && dimensions[static_cast<size_t>(channel_axis)].size == count
        && extent_without(channel_axis) == length) {
        axes = dimensions;
        scatter_axis = channel_axis;
    } else if (channel_axis < 0 && count == 1 && !dimensions.empty() && extent_without(-1) == length) {
        axes = dimensions;
    } else if (count == 1) {
        axes = { Dimension::time(length) };
    } else {
        axes = { Dimension::channel(count), Dimension::time(length) };
        scatter_axis = 0;
    }

    std::vector<uint64_t> shape;
    shape.reserve(axes.size());
    for (const auto& axis : axes) {
        shape.push_back(axis.size);
    }

    std::vector<double> values(count * length);
    if (scatter_axis < 0) {
        std::ranges::copy(channels.front(), values.begin());
    } else {
        uint64_t outer = 1;
        uint64_t inner = 1;
        for (size_t i = 0; i < shape.size(); ++i) {
            if (static_cast<int>(i) < scatter_axis) {
                outer *= shape[i];
            } else if (static_cast<int>(i) > scatter_axis) {
                inner *= shape[i];
            }
        }
        for (uint64_t c = 0; c < count; ++c) {
            for (uint64_t o = 0; o < outer; ++o) {
                std::copy_n(channels[c].begin() + static_cast<std::ptrdiff_t>(o * inner), inner,
                    values.begin() + static_cast<std::ptrdiff_t>((o * count + c) * inner));
            }
        }
    }

    auto spec = Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<double>(), std::move(shape));
    spec.axes = std::move(axes);
    auto data = Kakshya::TensorData::from_bytes(std::move(spec), std::as_bytes(std::span<const double>(values)));
    if (!data) {
        error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "A tensor could not be built from {} channels of {} values", count, length);
    }
    return std::make_shared<Kakshya::TensorContainer>(std::move(*data));
}


} // namespace MayaFlux::Yantra
