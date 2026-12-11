#pragma once

#include "DataSpec.hpp"

namespace MayaFlux::Yantra {

/**
 * @brief Infer structure from DataVariant
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_data_variant(const Kakshya::DataVariant& data);

/**
 * @brief Infer structure from vector of DataVariants
 *
 * With a container whose element count equals the variants' total, the
 * container's own structure is returned. Otherwise the shape is guessed from
 * the variants, which logs a warning once.
 *
 * @param data Variants to describe.
 * @param container Container the variants came from, if known.
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_data_variant_vector(
    const std::vector<Kakshya::DataVariant>& data,
    const std::shared_ptr<Kakshya::SignalSourceContainer>& container = nullptr);

/**
 * @brief Infer structure from SignalSourceContainer
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_container(const std::shared_ptr<Kakshya::SignalSourceContainer>& container);

/**
 * @brief Infer the element axis and modality of a CompositeArray.
 * @note Field names and types remain in the array's CompositeLayout.
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_composite_array(const Kakshya::CompositeArray& data);

/**
 * @brief Infer the element axis and modality of a CompositeContainer.
 * @note Field names and types remain in the container's CompositeLayout.
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_composite_container(const std::shared_ptr<Kakshya::CompositeContainer>& container);

/**
 * @brief Infer the axes and modality of a TensorContainer.
 * @note Axes keep the names, roles and sizes of the tensor's own spec.
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_tensor_container(const std::shared_ptr<Kakshya::TensorContainer>& container);

/** @brief Infer the placement row axis and modality of a MeshAssemblyContainer. */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_mesh_assembly(const std::shared_ptr<Kakshya::MeshAssemblyContainer>& container);

/**
 * @brief Infer structure from Region (placeholder since regions are markers)
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region(const Kakshya::Region& region, const std::shared_ptr<Kakshya::SignalSourceContainer>& container = nullptr);

/**
 * @brief Infer the axes of the box a Region selects in a tensor.
 *
 * The result keeps the tensor's own axes with the region's extents. Without
 * coordinates the whole tensor is described.
 * @throws std::invalid_argument If the region does not select a box of the tensor.
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region(const Kakshya::Region& region, const std::shared_ptr<Kakshya::TensorContainer>& container);

/**
 * @brief Infer the element axis of the records a Region selects in a composite container.
 *
 * Without coordinates the whole container is described.
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region(const Kakshya::Region& region, const std::shared_ptr<Kakshya::CompositeContainer>& container);

/**
 * @brief Infer the row axis of the placements a Region selects in a mesh assembly.
 *
 * Without coordinates the whole assembly is described.
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region(const Kakshya::Region& region, const std::shared_ptr<Kakshya::MeshAssemblyContainer>& container);

/**
 * @brief Infer structure from RegionGroup
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region_group(const Kakshya::RegionGroup& group, const std::shared_ptr<Kakshya::SignalSourceContainer>& container = nullptr);

/** @brief Infer structure from the bounds of a RegionGroup over a tensor container. */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region_group(const Kakshya::RegionGroup& group, const std::shared_ptr<Kakshya::TensorContainer>& container);

/** @brief Infer structure from the bounds of a RegionGroup over a composite container. */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region_group(const Kakshya::RegionGroup& group, const std::shared_ptr<Kakshya::CompositeContainer>& container);

/** @brief Infer structure from the bounds of a RegionGroup over a mesh assembly. */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_region_group(const Kakshya::RegionGroup& group, const std::shared_ptr<Kakshya::MeshAssemblyContainer>& container);

/**
 * @brief Infer structure from RegionSegments
 */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_segments(const std::vector<Kakshya::RegionSegment>& segments, const std::shared_ptr<Kakshya::SignalSourceContainer>& container = nullptr);

/** @brief Infer structure from RegionSegments over a tensor container. */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_segments(const std::vector<Kakshya::RegionSegment>& segments, const std::shared_ptr<Kakshya::TensorContainer>& container);

/** @brief Infer structure from RegionSegments over a composite container. */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_segments(const std::vector<Kakshya::RegionSegment>& segments, const std::shared_ptr<Kakshya::CompositeContainer>& container);

/** @brief Infer structure from RegionSegments over a mesh assembly. */
MAYAFLUX_API std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_segments(const std::vector<Kakshya::RegionSegment>& segments, const std::shared_ptr<Kakshya::MeshAssemblyContainer>& container);

/**
 * @brief Infer structure from Eigen matrix/vector
 */
template <typename EigenType>
static std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_from_eigen(const EigenType& eigen_data)
{
    std::vector<Kakshya::DataDimension> dimensions;
    Kakshya::DataModality modality {};

    using Scalar = typename EigenType::Scalar;

    if constexpr (EigenType::IsVectorAtCompileTime) {
        if constexpr (MayaFlux::ComplexData<Scalar>) {
            dimensions.emplace_back(Kakshya::DataDimension::frequency(eigen_data.size()));
            modality = Kakshya::DataModality::SPECTRAL_2D;
        } else if constexpr (MayaFlux::DecimalData<Scalar>) {
            dimensions.emplace_back(Kakshya::DataDimension::time(eigen_data.size()));
            modality = Kakshya::DataModality::AUDIO_1D;
        } else {
            dimensions.emplace_back(Kakshya::DataDimension("vector_data", eigen_data.size(), 1,
                Kakshya::DataDimension::Role::CUSTOM));
            modality = Kakshya::DataModality::TENSOR_ND;
        }
    } else {
        auto rows = eigen_data.rows();
        auto cols = eigen_data.cols();

        if constexpr (MayaFlux::ComplexData<Scalar>) {
            dimensions.emplace_back(Kakshya::DataDimension::time(rows, "time_frames"));
            dimensions.emplace_back(Kakshya::DataDimension::frequency(cols, "frequency_bins"));
            modality = Kakshya::DataModality::SPECTRAL_2D;
        } else if constexpr (MayaFlux::DecimalData<Scalar>) {
            dimensions.emplace_back(Kakshya::DataDimension::time(rows, "samples"));
            if (cols == 1) {
                modality = Kakshya::DataModality::AUDIO_1D;
            } else if (cols <= 16) {
                dimensions.emplace_back(Kakshya::DataDimension::channel(cols));
                modality = Kakshya::DataModality::AUDIO_MULTICHANNEL;
            } else {
                dimensions.emplace_back(Kakshya::DataDimension::frequency(cols, "features"));
                modality = Kakshya::DataModality::SPECTRAL_2D;
            }
        } else if constexpr (MayaFlux::IntegerData<Scalar>) {
            dimensions.emplace_back(Kakshya::DataDimension::spatial(rows, 'y'));
            dimensions.emplace_back(Kakshya::DataDimension::spatial(cols, 'x'));
            modality = Kakshya::DataModality::IMAGE_2D;
        } else {
            dimensions.emplace_back(Kakshya::DataDimension("matrix_rows", rows, 1,
                Kakshya::DataDimension::Role::CUSTOM));
            dimensions.emplace_back(Kakshya::DataDimension("matrix_cols", cols, 1,
                Kakshya::DataDimension::Role::CUSTOM));
            modality = Kakshya::DataModality::TENSOR_ND;
        }
    }

    return std::make_pair(std::move(dimensions), modality);
}

/**
 * @brief Generic structure inference for unknown types
 */
template <typename T>
static std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_generic_structure(const T& data)
{
    size_t size = 0;

    if constexpr (requires { data.size(); }) {
        size = data.size();
    } else if constexpr (requires { std::size(data); }) {
        size = std::size(data);
    } else {
        size = 1; // Single element
    }

    std::vector<Kakshya::DataDimension> dimensions;
    dimensions.emplace_back(Kakshya::DataDimension::time(size));

    return std::make_pair(std::move(dimensions), Kakshya::DataModality::TENSOR_ND);
}

/**
 * @brief Infer dimensions and modality from any ComputeData type
 * @tparam T ComputeData type
 * @param data Input data to analyze
 * @return Pair of (dimensions, modality)
 */
template <ComputeData T>
static std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_structure(const T& data, const std::shared_ptr<Kakshya::SignalSourceContainer>& container = nullptr)
{

    if constexpr (CompositeArrayData<T>) {
        return infer_from_composite_array(data);
    } else if constexpr (CompositeContainerData<T>) {
        return infer_from_composite_container(data);
    } else if constexpr (TensorContainerData<T>) {
        return infer_from_tensor_container(data);
    } else if constexpr (MeshAssemblyContainerData<T>) {
        return infer_from_mesh_assembly(data);
    } else if constexpr (std::is_same_v<T, Kakshya::DataVariant>) {
        return infer_from_data_variant(data);
    } else if constexpr (std::is_same_v<T, std::vector<Kakshya::DataVariant>>) {
        return infer_from_data_variant_vector(data, container);
    } else if constexpr (std::is_same_v<T, std::shared_ptr<Kakshya::SignalSourceContainer>>) {
        return infer_from_container(data);
    } else if constexpr (std::is_same_v<T, Kakshya::Region>) {
        return infer_from_region(data, container);
    } else if constexpr (std::is_same_v<T, Kakshya::RegionGroup>) {
        return infer_from_region_group(data, container);
    } else if constexpr (std::is_same_v<T, std::vector<Kakshya::RegionSegment>>) {
        return infer_from_segments(data, container);
    } else if constexpr (is_eigen_matrix_v<T>) {
        return infer_from_eigen(data);
    } else {
        return infer_generic_structure(data);
    }
}

/**
 * @brief Infer dimensions and modality of region-like data over a tensor, composite or
 *        mesh assembly container.
 * @tparam T ComputeData type
 * @tparam C TensorContainer, CompositeContainer or MeshAssemblyContainer
 * @param data Input data to analyze
 * @param container Container the regions select from
 * @return Pair of (dimensions, modality); data that is not region-like is inferred on its own
 */
template <ComputeData T, typename C>
    requires(std::same_as<C, Kakshya::TensorContainer> || std::same_as<C, Kakshya::CompositeContainer>
        || std::same_as<C, Kakshya::MeshAssemblyContainer>)
static std::pair<std::vector<Kakshya::DataDimension>, Kakshya::DataModality>
infer_structure(const T& data, const std::shared_ptr<C>& container)
{
    if constexpr (std::is_same_v<T, Kakshya::Region>) {
        return infer_from_region(data, container);
    } else if constexpr (std::is_same_v<T, Kakshya::RegionGroup>) {
        return infer_from_region_group(data, container);
    } else if constexpr (std::is_same_v<T, std::vector<Kakshya::RegionSegment>>) {
        return infer_from_segments(data, container);
    } else {
        return infer_structure(data);
    }
}

}
