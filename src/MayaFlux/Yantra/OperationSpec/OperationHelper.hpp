#pragma once

#include "MayaFlux/Kakshya/NDData/CompositeAccess.hpp"
#include "MayaFlux/Kakshya/Utils/ContainerUtils.hpp"
#include "MayaFlux/Yantra/Data/DataIO.hpp"

#include "MayaFlux/Kakshya/Utils/DataUtils.hpp"

namespace MayaFlux::Yantra {

/**
 * @struct DataStructureInfo
 * @brief Dimensions, modality, source type, optional Composite field schema, and what the
 *        numeric channels of structured data were read from.
 */
struct DataStructureInfo {
    Kakshya::DataModality modality = Kakshya::DataModality::UNKNOWN;
    std::vector<Kakshya::DataDimension> dimensions;
    std::type_index original_type = std::type_index(typeid(void));
    std::optional<Kakshya::CompositeLayout> composite_layout;
    std::shared_ptr<const Kakshya::CompositeArray> composite_source; ///< Records the channels were read from
    std::shared_ptr<const Kakshya::MeshAssemblyContainer> assembly_source; ///< Assembly the channels were read from

    DataStructureInfo() = default;
    DataStructureInfo(Kakshya::DataModality mod,
        std::vector<Kakshya::DataDimension> dims,
        std::type_index type)
        : modality(mod)
        , dimensions(std::move(dims))
        , original_type(type)
    {
    }
};

/**
 * @class NumericChannels
 * @brief Per-channel double spans produced by numeric extraction, together with the storage behind them.
 *
 * Numeric extraction converts a source into double precision for operations
 * that expect numeric input. When the source already holds doubles the spans
 * view that storage and the owner is empty. When data was converted or built
 * for the call, the owner keeps it alive for as long as this object, or a copy
 * of it, exists. Copying the base vector drops the owner, so keep the
 * NumericChannels itself in scope while its spans are used.
 */
class NumericChannels : public std::vector<std::span<double>> {
public:
    using Spans = std::vector<std::span<double>>;

    NumericChannels() = default;

    NumericChannels(Spans spans) // NOLINT(google-explicit-constructor)
        : Spans(std::move(spans))
    {
    }

    NumericChannels(Spans spans, std::shared_ptr<void> owner)
        : Spans(std::move(spans))
        , m_owner(std::move(owner))
    {
    }

private:
    std::shared_ptr<void> m_owner;
};

/**
 * @class HeldChannels
 * @brief Read only channels, viewed where the source holds them or kept by an owner.
 *
 * As NumericChannels, for data that is read and never written: the owner is empty where the
 * spans view the source, and keeps what was converted or read for the call otherwise.
 * Keep the object itself in scope while its spans are used.
 */
template <typename Span>
class HeldChannels : public std::vector<Span> {
public:
    HeldChannels() = default;

    HeldChannels(std::vector<Span> spans, std::shared_ptr<const void> owner = nullptr) // NOLINT(google-explicit-constructor)
        : std::vector<Span>(std::move(spans))
        , m_owner(std::move(owner))
    {
    }

private:
    std::shared_ptr<const void> m_owner;
};

/** @brief Channels in float32, for what ends on a device or in a model. */
using FloatChannels = HeldChannels<std::span<const float>>;

/** @brief Channels in the element type of their source. */
using NativeChannels = HeldChannels<Kakshya::DataSpanVariant>;

/**
 * @struct CompositeFieldDoubleData
 * @brief Owning double projection of one Composite field with its presence mask.
 *
 * Values for absent elements are zero-filled. Operations must consult presence
 * before interpreting or changing those values. Source structure retains the
 * full record layout for field-level reconstruction.
 */
struct CompositeFieldDoubleData {
    std::vector<double> values;
    std::vector<uint8_t> presence;
    std::vector<Kakshya::DataDimension> dimensions;
    Kakshya::DataModality modality { Kakshya::DataModality::TENSOR_ND };
    DataStructureInfo source_structure;
    std::string field_name;
};

namespace detail {

    /** @brief True for Composite data, or a Datum of it. */
    template <typename T>
    struct is_composite_operation_data : std::bool_constant<CompositeData<T>> { };

    template <ComputeData T>
    struct is_composite_operation_data<Datum<T>> : std::bool_constant<CompositeData<T>> { };

    template <typename T>
    inline constexpr bool is_composite_operation_data_v = is_composite_operation_data<T>::value;

    /** @brief True for data with no native-typed channel extraction: Composite data and mesh assemblies. */
    template <typename T>
    struct is_structured_operation_data
        : std::bool_constant<CompositeData<T> || MeshAssemblyContainerData<T>> { };

    template <ComputeData T>
    struct is_structured_operation_data<Datum<T>>
        : std::bool_constant<CompositeData<T> || MeshAssemblyContainerData<T>> { };

    /** @brief Composite data and mesh assemblies, which have no native-typed channel extraction. */
    template <typename T>
    inline constexpr bool is_structured_operation_data_v = is_structured_operation_data<T>::value;

    /** @brief Names what a Datum carries, or the data itself. */
    template <typename T>
    struct operation_data {
        using type = std::remove_cv_t<T>;
    };

    template <ComputeData T>
    struct operation_data<Datum<T>> {
        using type = T;
    };

    /** @brief What a Datum carries, or the data itself. */
    template <typename T>
    using operation_data_t = typename operation_data<std::remove_cv_t<T>>::type;

    /** @brief Data whose channels are DataVariants: one, several, those of a signal container, or those of its regions. */
    template <typename T>
    inline constexpr bool holds_variants_v = std::same_as<T, Kakshya::DataVariant> || std::same_as<T, std::vector<Kakshya::DataVariant>>
        || std::same_as<T, std::shared_ptr<Kakshya::SignalSourceContainer>> || RegionLike<T>;

}

/**
 * @class OperationHelper
 * @brief Structure and extraction helpers for Yantra operation data.
 *
 * Numeric operations can use this helper to:
 *
 * 1. Convert compatible numeric data to std::vector<double>
 * 2. Process data in double format
 * 3. Reconstruct results back to target ComputeData types
 *
 * Key Features:
 * - Explicit Composite access with field schema and presence-aware projection
 * - Structure preservation via metadata
 * - Configurable complex number handling
 */
class MAYAFLUX_API OperationHelper {
public:
    /** @brief Borrow an owning Composite array without converting its fields. */
    static const Kakshya::CompositeArray& extract_composite_data(
        const Kakshya::CompositeArray& data) noexcept
    {
        return data;
    }

    /**
     * @brief Borrow the array owned by a Composite container.
     * @throws std::invalid_argument If the container is null.
     */
    static const Kakshya::CompositeArray& extract_composite_data(
        const std::shared_ptr<Kakshya::CompositeContainer>& container)
    {
        if (!container) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Cannot extract data from null CompositeContainer");
        }
        return container->get_data();
    }

    /** @brief Borrow Composite data carried by a Datum. */
    template <CompositeData T>
    static const Kakshya::CompositeArray& extract_composite_data(const Datum<T>& datum)
    {
        return extract_composite_data(datum.data);
    }

    /**
     * @brief Borrow Composite records together with their row axis and field layout.
     * @note The returned array reference remains valid only while the source does.
     */
    template <typename T>
        requires detail::is_composite_operation_data_v<T>
    static std::pair<std::reference_wrapper<const Kakshya::CompositeArray>, DataStructureInfo>
    extract_structured_composite(const T& compute_data)
    {
        return { std::cref(extract_composite_data(compute_data)),
            get_structure_info(compute_data) };
    }

    /**
     * @brief Project one exact-type numeric Composite field to compatible NDData.
     * @return Values and a presence mask, or nullopt for a missing or mismatched field.
     */
    template <typename ValueT, typename T>
        requires(detail::is_composite_operation_data_v<T>
            && ArithmeticData<ValueT> && Kakshya::DataVariantElement<ValueT>)
    static std::optional<Kakshya::CompositeProjection> project_composite_field(
        const T& compute_data, std::string_view field_name)
    {
        return extract_composite_data(compute_data).template to_nddata<ValueT>(field_name);
    }

    /**
     * @brief Extract one compatible numeric field for double-based operations.
     * @tparam ValueT Exact field type in the Composite layout.
     * @return Owning values, presence, projected dimensions, and source schema.
     */
    template <typename ValueT, typename T>
        requires(detail::is_composite_operation_data_v<T>
            && ArithmeticData<ValueT> && Kakshya::DataVariantElement<ValueT>)
    static std::optional<CompositeFieldDoubleData> extract_projected_composite_double(
        const T& compute_data, std::string_view field_name)
    {
        auto projection = project_composite_field<ValueT>(compute_data, field_name);
        if (!projection)
            return std::nullopt;

        const auto& values = std::get<std::vector<ValueT>>(projection->values);
        CompositeFieldDoubleData result;
        result.values.reserve(values.size());
        for (const auto value : values)
            result.values.push_back(static_cast<double>(value));
        result.presence = std::get<std::vector<uint8_t>>(std::move(projection->presence));
        result.dimensions = std::move(projection->dimensions);
        result.modality = projection->modality;
        result.source_structure = get_structure_info(compute_data);
        result.field_name = field_name;
        return result;
    }

    /**
     * @brief Copy Composite records and replace one projected numeric field.
     * @tparam ValueT Exact destination field type.
     * @return Updated records, or nullopt for incompatible shape, type, or value.
     * @note Unprojected fields are retained; the mask sets field presence.
     */
    template <typename ValueT, typename T>
        requires(detail::is_composite_operation_data_v<T>
            && ArithmeticData<ValueT> && Kakshya::DataVariantElement<ValueT>)
    static std::optional<Kakshya::CompositeArray> reconstruct_projected_composite(
        const T& compute_data, const CompositeFieldDoubleData& projected)
    {
        const auto& source = extract_composite_data(compute_data);
        if (!projected.source_structure.composite_layout)
            return std::nullopt;

        const auto& original_layout = *projected.source_structure.composite_layout;
        const auto& current_layout = source.layout();
        if (original_layout.stride_bytes() != current_layout.stride_bytes()
            || original_layout.presence_bytes() != current_layout.presence_bytes()
            || original_layout.fields().size() != current_layout.fields().size())
            return std::nullopt;

        for (size_t i = 0; i < current_layout.fields().size(); ++i) {
            const auto& original = original_layout.fields()[i];
            const auto& current = current_layout.fields()[i];
            if (original.name != current.name || original.type != current.type
                || original.offset_bytes != current.offset_bytes
                || original.size_bytes != current.size_bytes)
                return std::nullopt;
        }

        const auto field_index = source.layout().find_field(projected.field_name);
        if (!field_index || source.layout().fields()[*field_index].type != typeid(ValueT)
            || projected.values.size() != source.size()
            || projected.presence.size() != source.size())
            return std::nullopt;

        Kakshya::CompositeArray result(source);
        for (size_t row = 0; row < source.size(); ++row) {
            if (!projected.presence[row]) {
                if (!result.clear(row, projected.field_name))
                    return std::nullopt;
                continue;
            }

            const double value = projected.values[row];
            if constexpr (std::integral<ValueT>) {
                if (!std::isfinite(value) || std::trunc(value) != value
                    || value < static_cast<double>(std::numeric_limits<ValueT>::lowest())
                    || value > static_cast<double>(std::numeric_limits<ValueT>::max()))
                    return std::nullopt;
            } else if constexpr (std::same_as<ValueT, float>) {
                if (std::isfinite(value)
                    && (value < -static_cast<double>(std::numeric_limits<float>::max())
                        || value > static_cast<double>(std::numeric_limits<float>::max())))
                    return std::nullopt;
            }

            if (!result.set(row, projected.field_name, static_cast<ValueT>(value)))
                return std::nullopt;
        }

        return std::optional<Kakshya::CompositeArray>(std::move(result));
    }

    // =========================================================================
    // Composite records and mesh assemblies as channels
    // =========================================================================

    /**
     * @brief The numeric fields of Composite records as double channels, one element a record.
     *
     * Fields are read in layout order: an arithmetic field is one channel and a glm vector
     * field one channel a component. Text, binary, dynamic, compound and list fields are
     * not read. A record without a field reads as zero.
     *
     * @return The channels, which own their storage, or none for no records or no numeric field.
     */
    static NumericChannels extract_composite_channels(const Kakshya::CompositeArray& records);

    /**
     * @brief The vertex positions of a mesh assembly as three double channels, x, y and z.
     *
     * Sources are read in order: the vertices of every mesh and of every points or curves
     * source, each in its own space and once, whatever rows place it.
     *
     * @return The channels, which own their storage, or none when no source holds a vertex.
     * @throws std::invalid_argument If the assembly is null.
     */
    static NumericChannels extract_assembly_positions(
        const std::shared_ptr<Kakshya::MeshAssemblyContainer>& assembly);

    /** @brief Numeric channels of Composite records, as extract_composite_channels. */
    template <CompositeData T>
    static NumericChannels extract_numeric_data(const T& records)
    {
        return extract_composite_channels(extract_composite_data(records));
    }

    /** @brief Numeric channels of a mesh assembly, as extract_assembly_positions. */
    template <MeshAssemblyContainerData T>
    static NumericChannels extract_numeric_data(const T& assembly)
    {
        return extract_assembly_positions(assembly);
    }

    // =========================================================================
    // Tensor data
    // =========================================================================

    /**
     * @brief Borrow the tensor a TensorContainer holds.
     * @throws std::invalid_argument If the container is null.
     */
    static const Kakshya::TensorData& extract_tensor_data(
        const std::shared_ptr<Kakshya::TensorContainer>& container)
    {
        if (!container) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Cannot extract data from null TensorContainer");
        }
        return container->get_data();
    }

    /** @brief Borrow the tensor of a Datum that carries a TensorContainer. */
    template <TensorContainerData T>
    static const Kakshya::TensorData& extract_tensor_data(const Datum<T>& datum)
    {
        return extract_tensor_data(datum.data);
    }

    /**
     * @brief The values of a tensor as double channels.
     *
     * The channels run along the one axis whose role is CHANNEL, and each channel
     * holds the remaining axes in C order. A tensor with no CHANNEL axis is one
     * channel of all its elements in C order. Real element types convert through
     * Kakshya::convert_tensor, so half, bfloat16, float and every integer width
     * work and strided layouts are read through their strides. A complex tensor
     * follows the complex conversion strategy. The values are copied: the tensor
     * is never viewed in place, and the result owns its storage.
     *
     * @param tensor Tensor to read.
     * @return One span per channel, or no channels for a tensor of no elements.
     * @throws std::invalid_argument If the tensor is invalid, its element type does not convert
     *         to double, or more than one axis has the role CHANNEL.
     */
    static NumericChannels extract_tensor_channels(const Kakshya::TensorData& tensor);

    /**
     * @brief Numeric channels of a TensorContainer, as extract_tensor_channels.
     */
    template <typename T>
        requires TensorContainerData<T>
    static NumericChannels extract_numeric_data(const T& container)
    {
        return extract_tensor_channels(extract_tensor_data(container));
    }

    /**
     * @brief Build a float64 tensor container from double channels and the structure of its source.
     *
     * When the structure holds a CHANNEL axis whose size is the number of channels and the other
     * axes multiply to the channel length, the tensor takes that shape and axes and each channel is
     * written back along the channel axis, which inverts extract_tensor_channels. A single channel
     * with no CHANNEL axis takes the source shape when its element count matches. Anything else
     * becomes [channels, length] with a CHANNEL and a TIME axis, or [length] for one channel.
     *
     * @param channels One vector per channel, all of one length and not empty.
     * @param structure_info Structure of the source, reconciled with the result.
     * @throws std::runtime_error If the channels differ in length, or there is nothing to hold.
     */
    static std::shared_ptr<Kakshya::TensorContainer> tensor_from_channels(
        const std::vector<std::vector<double>>& channels, const DataStructureInfo& structure_info);

    /**
     * @brief Build a TensorContainer result from double channels, as tensor_from_channels.
     */
    template <typename T>
        requires TensorContainerData<T>
    static T reconstruct_from_double(const std::vector<std::vector<double>>& double_data,
        const DataStructureInfo& structure_info)
    {
        return tensor_from_channels(double_data, structure_info);
    }

    /**
     * @brief Set global complex conversion strategy
     * @param strategy How to convert complex numbers to doubles
     */
    static inline void set_complex_conversion_strategy(Kakshya::ComplexConversionStrategy strategy) { s_complex_strategy = strategy; }

    /**
     * @brief Get current complex conversion strategy
     * @return Current conversion strategy
     */
    static inline Kakshya::ComplexConversionStrategy get_complex_conversion_strategy() { return s_complex_strategy; }

    /**
     * @brief The picture a container holds, where it lies on the device.
     *
     * A texture, a window, a video or a camera, as Kakshya::to_image gives it. An operation that asks for this
     * before the channels takes pictures and sound through one input type.
     *
     * @param container The container.
     * @param layer Layer of a texture of several.
     * @return Null for any other container, and for one without a frame.
     */
    static std::shared_ptr<Core::VKImage> extract_image(const std::shared_ptr<Kakshya::SignalSourceContainer>& container, size_t layer = 0)
    {
        return container ? Kakshya::to_image(container, layer) : nullptr;
    }

    /**
     * @brief The channels of a signal container: its data, or its processed data once it has been processed.
     * @param container A container that is there.
     * @param process Whether to process it first, where that has not been done.
     */
    static const std::vector<Kakshya::DataVariant>& container_variants(
        const std::shared_ptr<Kakshya::SignalSourceContainer>& container, bool process)
    {
        if (!process) {
            return container->get_data();
        }
        if (container->get_processing_state() != Kakshya::ProcessingState::PROCESSED) {
            container->process_default();
            container->update_processing_state(Kakshya::ProcessingState::PROCESSED);
        }
        return container->get_processed_data();
    }

    /**
     * @brief The values of a tensor as float32 channels, laid out as extract_tensor_channels lays them.
     *
     * A dense float32 tensor whose channels lie one after another is viewed where it is. Any other is converted
     * straight to float32, a complex one by the complex conversion strategy.
     *
     * @throws std::invalid_argument As extract_tensor_channels.
     */
    static FloatChannels extract_tensor_floats(const Kakshya::TensorData& tensor);

    /**
     * @brief Channels of variants as float32. Those that hold floats are viewed, and the source is never written to.
     * @param variants The channels.
     * @param owner What keeps them, when nothing else does.
     */
    static FloatChannels extract_float_channels(
        std::span<const Kakshya::DataVariant> variants, std::shared_ptr<const void> owner = nullptr);

    /**
     * @brief Channels of variants in their own element type, complex ones folded to the real type they are made of.
     * @param variants The channels.
     * @param owner What keeps them, when nothing else does.
     */
    static NativeChannels extract_native_channels(
        std::span<const Kakshya::DataVariant> variants, std::shared_ptr<const void> owner = nullptr);

    /**
     * @brief extract numeric data from single-variant types
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @return One channel of double data. A DataVariant is viewed in place; other
     *         types are converted into storage the result owns.
     */
    template <typename T>
        requires SingleVariant<T>
    static NumericChannels extract_numeric_data(const T& compute_data)
    {
        if constexpr (std::is_same_v<T, Kakshya::DataVariant>) {
            return NumericChannels { NumericChannels::Spans { Kakshya::convert_variant<double>(compute_data, s_complex_strategy) } };
        } else if constexpr (is_eigen_matrix_v<T>) {
            return owned_channel(create_data_variant_from_eigen(compute_data));
        } else {
            return owned_channel(Kakshya::DataVariant { compute_data });
        }
    }

    /**
     * @brief extract numeric data from multi-variant types
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @param needs_processig Whether a container is processed before its data is read
     * @return One span per channel or variant. A container whose variants already hold
     *         doubles is viewed in place; anything else is converted into storage the
     *         result owns, and the container is not modified.
     */
    template <typename T>
        requires((MultiVariant<T> || EigenMatrixLike<T>) && !SingleVariant<T>)
    static NumericChannels extract_numeric_data(const T& compute_data, bool needs_processig = false)
    {
        if constexpr (std::is_same_v<T, std::vector<Kakshya::DataVariant>>) {
            return NumericChannels { Kakshya::convert_variants<double>(compute_data, s_complex_strategy) };
        }

        if constexpr (std::is_same_v<T, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
            return channels_of(container_variants(compute_data, needs_processig));
        }

        if constexpr (is_eigen_matrix_v<T>)
            return extract_from_eigen_matrix(compute_data);

        return NumericChannels {};
    }

    /**
     * @brief extract numeric data from region-like types
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @param container Container to extract data from
     * @return One span per region or segment, backed by storage the result owns
     */
    template <typename T>
        requires RegionLike<T>
    static NumericChannels extract_numeric_data(
        const T& compute_data,
        const std::shared_ptr<Kakshya::SignalSourceContainer>& container)
    {
        if (!container) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ContainerProcessing, std::source_location::current(), "Null container provided for region extraction");
        }

        if constexpr (std::is_same_v<T, Kakshya::Region>) {
            return owned_channels(container->get_region_data(compute_data));

        } else if constexpr (std::is_same_v<T, Kakshya::RegionGroup>) {
            if (compute_data.regions.empty()) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ContainerProcessing, std::source_location::current(), "Empty RegionGroup cannot be extracted");
            }
            return owned_channels(container->get_region_group_data(compute_data));

        } else if constexpr (std::is_same_v<T, std::vector<Kakshya::RegionSegment>>) {
            if (compute_data.empty()) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ContainerProcessing, std::source_location::current(), "Empty RegionSegment vector cannot be extracted");
            }
            return owned_channels(container->get_segments_data(compute_data));
        }
    }

    // =========================================================================
    // Native extraction -- no double coercion
    //
    // extract_native_data returns data in the source's own scalar type.
    // Use this for GPU staging, Kinesis::Vision callers, and any path that
    // should not widen to double.
    //
    // For DataVariant / vector<DataVariant> the native type is runtime-
    // determined; these overloads return DataSpanVariant / vector<DataSpanVariant>
    // so the caller can branch on element_type() exactly as with get_frame().
    //
    // For SignalSourceContainer the native type is queried via value_element_type().
    // For Eigen the native type is T::Scalar.
    // Region types are not supported: region data comes out of containers as
    // DataVariant and is already accessible via the DataVariant overload below.
    // =========================================================================

    /**
     * @brief Extract a single DataVariant as a type-erased span without conversion.
     *
     * Returns a DataSpanVariant whose active alternative matches the variant's
     * native element type. No allocation, no coercion.
     * Call element_type() on the result or use as<E>() when E is known statically.
     *
     * @param variant Source variant.
     * @return DataSpanVariant aliasing the variant's internal storage.
     */
    static Kakshya::DataSpanVariant extract_native_data(const Kakshya::DataVariant& variant)
    {
        return std::visit([](const auto& vec) -> Kakshya::DataSpanVariant {
            return std::span<const typename std::decay_t<decltype(vec)>::value_type>(
                vec.data(), vec.size());
        },
            variant);
    }

    /**
     * @brief Extract a vector of DataVariants as type-erased spans without conversion.
     *
     * One DataSpanVariant per channel/variant in the input. Each span aliases
     * the variant's internal storage; no allocation or coercion.
     *
     * @param variants Source variants.
     * @return Per-channel DataSpanVariants.
     */
    static std::vector<Kakshya::DataSpanVariant> extract_native_data(
        const std::vector<Kakshya::DataVariant>& variants)
    {
        std::vector<Kakshya::DataSpanVariant> result;
        result.reserve(variants.size());
        for (const auto& v : variants)
            result.push_back(extract_native_data(v));
        return result;
    }

    /**
     * @brief Extract native-typed channel spans from a SignalSourceContainer.
     *
     * Queries value_element_type() to determine the native scalar, then
     * retrieves each channel's data as a FrameView (which already carries the
     * native span). Returns one DataSpanVariant per channel; no double coercion.
     *
     * @param container Source container. Must have data.
     * @param use_processed If true, reads processed_data; otherwise raw data.
     * @return Per-channel DataSpanVariants in native element type.
     */
    static std::vector<Kakshya::DataSpanVariant> extract_native_data(
        const std::shared_ptr<Kakshya::SignalSourceContainer>& container,
        bool use_processed = false)
    {
        if (!container || !container->has_data())
            return {};

        const auto& variants = use_processed
            ? container->get_processed_data()
            : container->get_data();

        return extract_native_data(variants);
    }

    /**
     * @brief Extract native-typed column spans from any Eigen matrix.
     *
     * Returns one span per column in T::Scalar, aliasing the matrix's own
     * storage via Eigen::Map. The matrix must outlive the returned spans.
     *
     * @tparam EigenMatrix Any Eigen matrix type. T::Scalar is the native type.
     * @param matrix Source matrix.
     * @return Per-column spans in T::Scalar.
     */
    template <typename EigenMatrix>
        requires is_eigen_matrix_v<EigenMatrix>
    static auto extract_native_data(const EigenMatrix& matrix)
        -> std::vector<std::span<const typename EigenMatrix::Scalar>>
    {
        using Scalar = typename EigenMatrix::Scalar;
        std::vector<std::span<const Scalar>> result;
        result.reserve(static_cast<size_t>(matrix.cols()));

        for (int col = 0; col < matrix.cols(); ++col) {
            result.emplace_back(matrix.col(col).data(), static_cast<size_t>(matrix.rows()));
        }
        return result;
    }

    /**
     * @brief Convert ComputeData to DataVariant format
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @return Vector of DataVariant (one per channel/variant)
     */
    template <typename T>
        requires MultiVariant<T>
    static std::vector<Kakshya::DataVariant> to_data_variant(const T& compute_data)
    {
        if constexpr (std::is_same_v<T, std::vector<Kakshya::DataVariant>>) {
            return compute_data;
        }

        if constexpr (std::is_same_v<T, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
            if (compute_data->get_processing_state() == Kakshya::ProcessingState::PROCESSED) {
                return compute_data->get_processed_data();
            }
            return compute_data->get_data();
        }

        if constexpr (is_eigen_matrix_v<T>) {
            return convert_eigen_matrix_to_variant(compute_data);
        }
    }

    /**
     * @brief Convert region-like ComputeData to DataVariant format
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @param container Container to extract data from
     * @return Vector of DataVariant (one per region/segment)
     */
    template <typename T>
        requires RegionLike<T>
    static std::vector<Kakshya::DataVariant> to_data_variant(
        const T& compute_data,
        const std::shared_ptr<Kakshya::SignalSourceContainer>& container)
    {
        if constexpr (std::is_same_v<T, Kakshya::Region>) {
            return container->get_region_data(compute_data);
        } else if constexpr (std::is_same_v<T, Kakshya::RegionGroup>) {
            return container->get_region_group_data(compute_data);
        } else if constexpr (std::is_same_v<T, std::vector<Kakshya::RegionSegment>>) {
            return container->get_segments_data(compute_data);
        }
    }

    /**
     * @brief Populate DataStructureInfo from a Datum without extracting spans.
     * @tparam T OperationReadyData type.
     * @param compute_data Source Datum.
     * @return DataStructureInfo with original_type, dimensions, modality populated.
     */
    template <OperationReadyData T>
    static DataStructureInfo get_structure_info(const T& compute_data)
    {
        if constexpr (is_IO<T>::value) {
            DataStructureInfo info {};
            info.original_type = std::type_index(typeid(std::decay_t<decltype(compute_data.data)>));
            info.dimensions = compute_data.dimensions;
            info.modality = compute_data.modality;
            if constexpr (CompositeData<std::decay_t<decltype(compute_data.data)>>)
                info.composite_layout = extract_composite_data(compute_data.data).layout();
            return info;
        } else {
            DataStructureInfo info {};
            info.original_type = std::type_index(typeid(T));
            auto [dims, mod] = infer_structure(compute_data);
            info.dimensions = std::move(dims);
            info.modality = mod;
            if constexpr (CompositeData<T>)
                info.composite_layout = extract_composite_data(compute_data).layout();
            return info;
        }
    }

    /**
     * @brief Extract structured double data from Datum container or direct ComputeData with automatic container handling
     * @tparam T OperationReadyData type
     * @param compute_data  or Datum container with data and optional container
     * @return Tuple of [channels, structure_info]. Keep the channels in scope while their spans are used.
     * @throws std::runtime_error if container required but not provided
     */
    template <OperationReadyData T>
    static std::tuple<NumericChannels, DataStructureInfo>
    extract_structured_double(T& compute_data)
    {
        if constexpr (is_IO<T>::value) {
            DataStructureInfo info {};
            info.original_type = std::type_index(typeid(std::decay_t<decltype(compute_data.data)>));
            info.dimensions = compute_data.dimensions;
            info.modality = compute_data.modality;
            keep_source(info, compute_data.data);

            if constexpr (RequiresContainer<std::decay_t<decltype(compute_data.data)>>) {
                const auto source = compute_data.get_container();
                if (!source) {
                    error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ContainerProcessing, std::source_location::current(), "Container is required for region-like data extraction but not provided");
                }
                NumericChannels double_data = extract_numeric_data(compute_data.data, source);
                return std::make_tuple(std::move(double_data), info);
            } else if constexpr (requires { extract_numeric_data(compute_data.data, compute_data.needs_processig()); }) {
                NumericChannels double_data = extract_numeric_data(compute_data.data, compute_data.needs_processig());
                return std::make_tuple(std::move(double_data), info);
            } else {
                NumericChannels double_data = extract_numeric_data(compute_data.data);
                return std::make_tuple(std::move(double_data), info);
            }
        } else {
            DataStructureInfo info {};
            info.original_type = std::type_index(typeid(T));
            NumericChannels double_data = extract_numeric_data(compute_data);
            auto [dimensions, modality] = infer_structure(compute_data);
            info.dimensions = dimensions;
            info.modality = modality;
            keep_source(info, compute_data);

            return std::make_tuple(std::move(double_data), info);
        }
    }

    /**
     * @brief Channels in float32 and the structure of their source, for data that ends on a device or in a model.
     *
     * As extract_structured_double in what a channel is, in processing a container first where the Datum asks
     * for it, and in folding complex numbers. What holds floats already is viewed where it lies, nothing goes
     * through double that does not begin there, and the source is never written to. Numerical analysis takes
     * extract_structured_double.
     *
     * @tparam T OperationReadyData type.
     * @param compute_data Datum or direct ComputeData to read.
     * @return Tuple of [channels, structure_info]. Keep the channels in scope while their spans are used.
     * @throws std::runtime_error When a container is required and there is none.
     * @throws std::invalid_argument As extract_tensor_channels, for a tensor.
     */
    template <OperationReadyData T>
    static std::tuple<FloatChannels, DataStructureInfo>
    extract_structured_float(T& compute_data)
    {
        const auto& data = data_of(compute_data);
        using Data = std::decay_t<decltype(data)>;

        if constexpr (TensorContainerData<Data>) {
            FloatChannels channels = extract_tensor_floats(extract_tensor_data(data));
            return { std::move(channels), source_structure(compute_data) };
        } else if constexpr (detail::holds_variants_v<Data>) {
            FloatChannels channels = with_variants(compute_data, [](auto variants, auto owner) { return extract_float_channels(variants, std::move(owner)); });
            return { std::move(channels), source_structure(compute_data) };
        } else {
            auto [doubles, info] = extract_structured_double(compute_data);
            auto owner = std::make_shared<std::vector<std::vector<float>>>();
            std::vector<std::span<const float>> spans;
            owner->reserve(doubles.size());
            for (const auto& channel : doubles) {
                auto& floats = owner->emplace_back(channel.size());
                std::ranges::transform(channel, floats.begin(), [](double value) { return static_cast<float>(value); });
                spans.emplace_back(floats);
            }
            return { FloatChannels { std::move(spans), std::move(owner) }, std::move(info) };
        }
    }

    /**
     * @brief Channels in the element type of their source and its structure, without double coercion.
     *
     * Mirrors extract_structured_double in structure: the same DataStructureInfo, the same Datum
     * unwrapping, and a container is processed first where the Datum asks for it. Channels come as
     * DataSpanVariant. They view the source, or are kept by the result where they were read for the
     * call, as those of regions are. Complex channels are folded by the complex conversion strategy
     * to the real type they are made of.
     *
     * Use this for what must keep the source's own element type: uint8_t pixels, uint16_t depth, float HDR.
     * Callers branch on element_type() of a FrameView, or ask it for as<E>() where the type is known.
     *
     * @tparam T OperationReadyData type made of DataVariant: variants, a signal container or its regions.
     * @param compute_data Datum or direct ComputeData to read.
     * @return Tuple of [native channels, DataStructureInfo]. Keep the channels in scope while their spans are used.
     * @throws std::runtime_error When a container is required and there is none.
     */
    template <OperationReadyData T>
        requires(detail::holds_variants_v<detail::operation_data_t<T>>)
    static std::tuple<NativeChannels, DataStructureInfo>
    extract_structured_native(T& compute_data)
    {
        NativeChannels channels = with_variants(compute_data, [](auto variants, auto owner) { return extract_native_channels(variants, std::move(owner)); });
        return { std::move(channels), source_structure(compute_data) };
    }

    /**
     * @brief Reconstruct ComputeData type from double vector and structure info
     * @tparam T Target ComputeData type
     * @param double_data Processed double vector
     * @param structure_info Source structure; recognized extents follow the result
     * @return Reconstructed data of type T
     */
    template <ComputeData T>
        requires(!is_IO<T>::value && !CompositeData<T> && !TensorContainerData<T> && !MeshAssemblyContainerData<T>)
    static T reconstruct_from_double(const std::vector<std::vector<double>>& double_data,
        const DataStructureInfo& structure_info)
    {
        if constexpr (std::is_same_v<T, std::vector<std::vector<double>>>) {
            return double_data;
        } else if constexpr (std::is_same_v<T, Eigen::MatrixXd>) {
            return recreate_eigen_matrix(double_data, reconcile_structure(double_data, structure_info));
        } else if constexpr (std::is_same_v<T, std::vector<Kakshya::DataVariant>>) {
            std::vector<Kakshya::DataVariant> variants;
            variants.reserve(double_data.size());
            for (const auto& vec : double_data) {
                variants.emplace_back(vec);
            }
            return variants;
        } else if constexpr (std::is_same_v<T, Kakshya::DataVariant>) {
            auto data = Kakshya::interleave_channels<double>(double_data);
            return reconstruct_data_variant_from_double(data, structure_info);
        } else {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(), "Reconstruction not implemented for target type {}", structure_info.original_type.name());
            return T {};
        }
    }

    /**
     * @brief Reconstruct Datum type from double vector and structure info
     * @tparam T Target Datum type
     * @param double_data Processed double vector
     * @param structure_info Source structure; recognized extents follow the result
     * @return Reconstructed data of type T
     */
    template <typename T>
        requires(is_IO<T>::value && !CompositeArrayData<std::decay_t<decltype(std::declval<T>().data)>>)
    static T reconstruct_from_double(const std::vector<std::vector<double>>& double_data,
        const DataStructureInfo& structure_info)
    {
        using UnderlyingType = std::decay_t<decltype(std::declval<T>().data)>;

        auto result_info = reconcile_structure(double_data, structure_info);
        T io_data;
        io_data.dimensions = result_info.dimensions;
        io_data.modality = result_info.modality;

        if constexpr (std::is_same_v<UnderlyingType, Eigen::MatrixXd>)
            io_data.data = recreate_eigen_matrix(double_data, result_info);
        else
            io_data.data = reconstruct_from_double<UnderlyingType>(double_data, result_info);

        if constexpr (CompositeContainerData<UnderlyingType> || MeshAssemblyContainerData<UnderlyingType>) {
            std::tie(io_data.dimensions, io_data.modality) = infer_structure(io_data.data);
        }

        if (io_data.dimensions.empty()) {
            auto [dimensions, modality] = infer_structure(io_data.data);
            io_data.dimensions = std::move(dimensions);
            if (io_data.modality == Kakshya::DataModality::UNKNOWN)
                io_data.modality = modality;
        }

        return io_data;
    }

    /**
     * @brief Build Composite records from double columns and the field layout in the structure info
     * @tparam T Kakshya::CompositeArray
     * @param double_data One column per numeric field, all of one length: the number of records
     * @param structure_info Carries the layout of the records in composite_layout
     * @return Records in which column i fills the i-th numeric field of the layout, cast to its declared
     *         type. Text, binary and dynamic fields are left absent for the caller to fill, as are
     *         numeric fields beyond the columns given. Where structure_info.composite_source is set,
     *         the columns are those extract_composite_channels read from it: floating point and glm
     *         fields take them, and everything else stays as the source has it.
     * @throws std::runtime_error Without a layout, with columns of unequal length or more columns than numeric fields
     * @throws std::invalid_argument When a value does not fit the integer field it is meant for
     */
    template <typename T>
        requires CompositeArrayData<T>
    static T reconstruct_from_double(const std::vector<std::vector<double>>& double_data,
        const DataStructureInfo& structure_info)
    {
        if (structure_info.composite_source) {
            return composite_from_channels(double_data, *structure_info.composite_source);
        }
        if (!structure_info.composite_layout) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                "Composite records cannot be built from columns without a field layout");
        }
        Kakshya::CompositeArray records(*structure_info.composite_layout);

        const size_t rows = double_data.empty() ? 0 : double_data.front().size();
        for (const auto& column : double_data) {
            if (column.size() != rows) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                    "Composite records need columns of one length, got {} and {}", rows, column.size());
            }
        }
        for (size_t row = 0; row < rows; ++row) {
            records.append();
        }

        size_t column = 0;
        for (const auto& field : records.layout().fields()) {
            if (column == double_data.size()) {
                break;
            }
            if (fill_composite_numeric<int8_t, int16_t, int32_t, int64_t, uint8_t, uint16_t, uint32_t, uint64_t, float, double>(
                    records, field, double_data[column])) {
                ++column;
            }
        }
        if (column != double_data.size()) {
            error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                "{} columns were given for a layout with {} numeric fields", double_data.size(), column);
        }
        return records;
    }

    /**
     * @brief Build a Datum of Composite records from double columns and the field layout in the structure info
     * @tparam T Datum<Kakshya::CompositeArray>
     * @return The records of the CompositeArray overload, with their own inferred structure
     */
    template <typename T>
        requires(is_IO<T>::value && CompositeArrayData<std::decay_t<decltype(std::declval<T>().data)>>)
    static T reconstruct_from_double(const std::vector<std::vector<double>>& double_data,
        const DataStructureInfo& structure_info)
    {
        return T { reconstruct_from_double<Kakshya::CompositeArray>(double_data, structure_info) };
    }

    /** @brief Build a CompositeContainer of the records reconstruct_from_double<CompositeArray> gives. */
    template <typename T>
        requires CompositeContainerData<T>
    static T reconstruct_from_double(const std::vector<std::vector<double>>& double_data,
        const DataStructureInfo& structure_info)
    {
        return std::make_shared<Kakshya::CompositeContainer>(
            reconstruct_from_double<Kakshya::CompositeArray>(double_data, structure_info));
    }

    /**
     * @brief The source assembly with its vertex positions replaced by three channels.
     * @param double_data x, y and z, as extract_assembly_positions lays them.
     * @param structure_info Carries the assembly the channels were read from in assembly_source.
     * @return A new assembly. Its frame sources and region groups are not carried over.
     * @throws std::runtime_error Without a source, or when the channels do not match its vertices.
     */
    template <typename T>
        requires MeshAssemblyContainerData<T>
    static T reconstruct_from_double(const std::vector<std::vector<double>>& double_data,
        const DataStructureInfo& structure_info)
    {
        return assembly_from_positions(double_data, structure_info);
    }

    /**
     * @brief Setup operation buffer from Datum or ComputeData type
     * @tparam T Datum or ComputeData type
     * @param input Datum container or direct ComputeData
     * @param working_buffer Buffer to setup (will be resized)
     * @return Tuple of [working_spans, structure_info]
     */
    template <OperationReadyData T>
    static auto setup_operation_buffer(T& input, std::vector<std::vector<double>>& working_buffer)
    {
        auto [data_spans, structure_info] = extract_structured_double(input);

        if (working_buffer.size() != data_spans.size()) {
            working_buffer.resize(data_spans.size());
        }

        std::vector<std::span<double>> working_spans(working_buffer.size());

        for (size_t i = 0; i < data_spans.size(); i++) {
            working_buffer[i].resize(data_spans[i].size());
            std::ranges::copy(data_spans[i], working_buffer[i].begin());
            working_spans[i] = std::span<double>(working_buffer[i].data(), working_buffer[i].size());
        }

        return std::make_tuple(working_spans, structure_info);
    }

    /**
     * @brief Encode doubles as little-endian 64-bit words, two 32-bit lanes each
     * @param values Doubles to encode
     * @param padded_words Word count to return. Words past values are all ones
     * @param order_key True to encode order keys, false to encode the IEEE 754 bits
     * @param complement Complements every encoded word
     */
    static std::vector<uint8_t> encode_word_pairs(std::span<const double> values,
        size_t padded_words = 0, bool order_key = false, bool complement = false);

    /**
     * @brief Decode little-endian 64-bit words as IEEE 754 doubles
     * @param bytes Words to decode. A trailing partial word is ignored
     */
    static std::vector<double> decode_word_pairs(std::span<const uint8_t> bytes);

private:
    template <typename T>
    static const detail::operation_data_t<T>& data_of(const T& compute_data)
    {
        if constexpr (is_IO<std::remove_cv_t<T>>::value) {
            return compute_data.data;
        } else {
            return compute_data;
        }
    }

    /** @brief The structure extract_structured_double gives with the channels. */
    template <typename T>
    static DataStructureInfo source_structure(const T& compute_data)
    {
        DataStructureInfo info = get_structure_info(compute_data);
        keep_source(info, data_of(compute_data));
        return info;
    }

    /** @brief Call use with the variants the channels are, and with what keeps them where they were read for this. */
    template <typename T, typename Use>
    static auto with_variants(const T& compute_data, Use use)
    {
        using Data = detail::operation_data_t<T>;
        constexpr bool is_datum = is_IO<std::remove_cv_t<T>>::value;
        const auto& data = data_of(compute_data);
        const auto seen = [](const std::vector<Kakshya::DataVariant>& variants) { return std::span<const Kakshya::DataVariant>(variants); };

        if constexpr (std::same_as<Data, Kakshya::DataVariant>) {
            return use(std::span<const Kakshya::DataVariant>(&data, 1), std::shared_ptr<const void> {});
        } else if constexpr (std::same_as<Data, std::vector<Kakshya::DataVariant>>) {
            return use(seen(data), std::shared_ptr<const void> {});
        } else if constexpr (std::same_as<Data, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
            if (!data) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ContainerProcessing,
                    std::source_location::current(), "Cannot extract data from a null container");
            }
            bool process = false;
            if constexpr (is_datum) {
                process = compute_data.needs_processig();
            }
            return use(seen(container_variants(data, process)), std::shared_ptr<const void> {});
        } else {
            static_assert(is_datum, "Regions are read from the container of a Datum");
            const auto source = compute_data.get_container();
            if (!source) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ContainerProcessing,
                    std::source_location::current(), "Container is required for region-like data extraction but not provided");
            }
            const size_t regions = [&]() -> size_t {
                if constexpr (std::same_as<Data, Kakshya::RegionGroup>) {
                    return data.regions.size();
                } else if constexpr (std::same_as<Data, std::vector<Kakshya::RegionSegment>>) {
                    return data.size();
                } else {
                    return 1;
                }
            }();
            if (regions == 0) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::ContainerProcessing,
                    std::source_location::current(), "Regions are needed to extract from, and there are none");
            }
            const auto read = std::make_shared<const std::vector<Kakshya::DataVariant>>(to_data_variant(data, source));
            return use(seen(*read), std::shared_ptr<const void>(read));
        }
    }

    template <typename T>
    static void keep_source(DataStructureInfo& info, const T& data)
    {
        if constexpr (CompositeData<T>) {
            info.composite_source = std::make_shared<const Kakshya::CompositeArray>(extract_composite_data(data));
            info.composite_layout = info.composite_source->layout();
        } else if constexpr (MeshAssemblyContainerData<T>) {
            info.assembly_source = data;
        }
    }

    static Kakshya::CompositeArray composite_from_channels(
        const std::vector<std::vector<double>>& channels, const Kakshya::CompositeArray& source);

    static std::shared_ptr<Kakshya::MeshAssemblyContainer> assembly_from_positions(
        const std::vector<std::vector<double>>& channels, const DataStructureInfo& structure_info);

    template <typename ValueT>
    static bool fill_composite_field(Kakshya::CompositeArray& records, const Kakshya::CompositeField& field,
        const std::vector<double>& column)
    {
        if (field.type != std::type_index(typeid(ValueT))) {
            return false;
        }
        for (size_t row = 0; row < column.size(); ++row) {
            const double value = column[row];
            if constexpr (std::integral<ValueT>) {
                if (!std::isfinite(value) || std::trunc(value) != value
                    || value < static_cast<double>(std::numeric_limits<ValueT>::lowest())
                    || value > static_cast<double>(std::numeric_limits<ValueT>::max())) {
                    error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                        "Value {} of record {} does not fit the integer field '{}'", value, row, field.name);
                }
            }
            records.set(row, field.name, static_cast<ValueT>(value));
        }
        return true;
    }

    template <typename... ValueT>
    static bool fill_composite_numeric(Kakshya::CompositeArray& records, const Kakshya::CompositeField& field,
        const std::vector<double>& column)
    {
        return (fill_composite_field<ValueT>(records, field, column) || ...);
    }

    static DataStructureInfo reconcile_structure(
        const std::vector<std::vector<double>>& channels, const DataStructureInfo& source);

    static Kakshya::ComplexConversionStrategy s_complex_strategy;

    /**
     * @brief Create DataVariant from Eigen matrix/vector
     */
    template <typename EigenType>
    static Kakshya::DataVariant create_data_variant_from_eigen(const EigenType& eigen_data)
    {
        std::vector<double> flat_data;

        if constexpr (EigenType::IsVectorAtCompileTime) {
            flat_data.resize(eigen_data.size());
            for (int i = 0; i < eigen_data.size(); ++i) {
                flat_data[i] = static_cast<double>(eigen_data(i));
            }
        } else {
            flat_data.resize(eigen_data.size());
            int idx = 0;
            for (int i = 0; i < eigen_data.rows(); ++i) {
                for (int j = 0; j < eigen_data.cols(); ++j) {
                    flat_data[idx++] = static_cast<double>(eigen_data(i, j));
                }
            }
        }

        return Kakshya::DataVariant { flat_data };
    }

    /**
     * @brief Infer data structure from ComputeData type
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @return Pair of (dimensions, modality)
     */
    template <typename EigenMatrix>
    static NumericChannels extract_from_eigen_matrix(const EigenMatrix& matrix)
    {
        auto columns = std::make_shared<std::vector<std::vector<double>>>(static_cast<size_t>(matrix.cols()));
        NumericChannels::Spans spans;
        spans.reserve(static_cast<size_t>(matrix.cols()));

        for (int col = 0; col < matrix.cols(); ++col) {
            auto& column = (*columns)[static_cast<size_t>(col)];
            column.resize(static_cast<size_t>(matrix.rows()));
            for (int row = 0; row < matrix.rows(); ++row) {
                column[static_cast<size_t>(row)] = static_cast<double>(matrix(row, col));
            }
            spans.emplace_back(column.data(), column.size());
        }
        return NumericChannels { std::move(spans), std::move(columns) };
    }

    /**
     * @brief Channels of a container's own variants.
     *
     * Variants that already hold doubles are viewed in place. Otherwise the
     * variants are copied and converted, so the container is never rewritten.
     */
    static NumericChannels channels_of(const std::vector<Kakshya::DataVariant>& source)
    {
        const bool all_double = std::ranges::all_of(source, [](const Kakshya::DataVariant& variant) {
            return std::holds_alternative<std::vector<double>>(variant);
        });

        if (all_double) {
            return NumericChannels { Kakshya::convert_variants<double>(source, s_complex_strategy) };
        }
        return owned_channels(std::vector<Kakshya::DataVariant>(source));
    }

    /**
     * @brief Channels of freshly built variants, converted to double and kept alive by the result.
     */
    static NumericChannels owned_channels(std::vector<Kakshya::DataVariant> data)
    {
        auto owner = std::make_shared<std::vector<Kakshya::DataVariant>>(std::move(data));
        auto spans = Kakshya::convert_variants<double>(*owner, s_complex_strategy);
        return NumericChannels { std::move(spans), std::move(owner) };
    }

    /**
     * @brief One channel of a single variant, converted to double and kept alive by the result.
     */
    static NumericChannels owned_channel(Kakshya::DataVariant data)
    {
        auto owner = std::make_shared<Kakshya::DataVariant>(std::move(data));
        auto span = Kakshya::convert_variant<double>(*owner, s_complex_strategy);
        return NumericChannels { NumericChannels::Spans { span }, std::move(owner) };
    }

    /**
     * @brief Extract data from Eigen vector to double span
     */
    /* template <typename EigenVector>
    static std::span<double> extract_from_eigen_vector(const EigenVector& vec)
    {
        thread_local std::vector<double> buffer;
        buffer.clear();
        buffer.resize(vec.size());

        for (int i = 0; i < vec.size(); ++i) {
            buffer[i] = static_cast<double>(vec(i));
        }
        return { buffer.data(), buffer.size() };
    } */

    /**
     * @brief Convert Eigen matrix to DataVariant format
     */
    template <typename EigenMatrix>
    static std::vector<Kakshya::DataVariant> convert_eigen_matrix_to_variant(const EigenMatrix& matrix)
    {
        std::vector<Kakshya::DataVariant> columns(matrix.cols());

        for (int col = 0; col < matrix.cols(); ++col) {
            auto row_indices = std::views::iota(0, matrix.rows());
            auto col_data = row_indices
                | std::views::transform([&](int row) { return static_cast<double>(matrix(row, col)); });
            columns[col] = { std::vector<double>(col_data.begin(), col_data.end()) };
        }
        return columns;
    }

    /**
     * @brief Infer data structure from ComputeData type
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @return Pair of (dimensions, modality)
     */
    template <typename T>
    static Eigen::MatrixXd create_eigen_matrix(const std::vector<std::vector<T>>& columns)
    {
        if (columns.empty()) {
            return {};
        }

        int rows = columns[0].size();
        int cols = columns.size();

        for (const auto& col : columns) {
            if (col.size() != rows) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(), "All columns must have same size");
            }
        }

        Eigen::MatrixXd matrix(rows, cols);
        for (int col = 0; col < cols; ++col) {
            for (int row = 0; row < rows; ++row) {
                matrix(row, col) = static_cast<double>(columns[col][row]);
            }
        }
        return matrix;
    }

    /**
     * @brief Create Eigen matrix from spans
     */
    template <typename T>
    static Eigen::MatrixXd create_eigen_matrix(const std::vector<std::span<const T>>& spans)
    {
        if (spans.empty()) {
            return {};
        }

        int rows = spans[0].size();
        int cols = spans.size();

        for (const auto& span : spans) {
            if (span.size() != rows) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(), "All spans must have same size");
            }
        }

        Eigen::MatrixXd matrix(rows, cols);
        for (int col = 0; col < cols; ++col) {
            for (int row = 0; row < rows; ++row) {
                matrix(row, col) = static_cast<double>(spans[col][row]);
            }
        }
        return matrix;
    }

    /**
     * @brief Infer data structure from ComputeData type
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @param container Optional container for region-like types
     * @return Pair of (dimensions, modality)
     */
    static Eigen::MatrixXd recreate_eigen_matrix(
        const std::vector<std::vector<double>>& columns,
        const DataStructureInfo& structure_info);

    /**
     * @brief Infer data structure from ComputeData type
     * @tparam T ComputeData type
     * @param compute_data Input data
     * @param container Optional container for region-like types
     * @return Pair of (dimensions, modality)
     */
    static Eigen::MatrixXd recreate_eigen_matrix(
        const std::vector<std::span<const double>>& spans,
        const DataStructureInfo& structure_info);

    /**
     * @brief Reconstruct DataVariant from double data and structure info
     */
    static Kakshya::DataVariant reconstruct_data_variant_from_double(const std::vector<double>& double_data,
        const DataStructureInfo& structure_info);
};

} // namespace MayaFlux::Yantra
