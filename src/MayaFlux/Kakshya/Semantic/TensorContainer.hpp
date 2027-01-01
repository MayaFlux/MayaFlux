#pragma once

#include "MayaFlux/Kakshya/NDData/TensorInsertion.hpp"
#include "MayaFlux/Kakshya/SemanticContainer.hpp"
#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Transitive/Memory/SeqLock.hpp"

namespace MayaFlux::Kakshya {

/**
 * @brief Key for a cached TensorData held by a RegionSegment.
 */
MAYAFLUX_API const Facet<TensorData>& tensor_cache();

/**
 * @class DeviceWork
 * @brief The device work that writes the elements of a held tensor.
 */
class DeviceWork {
public:
    virtual ~DeviceWork() = default;

    /** @brief Whether it is over. Starts it when nothing has, and never waits. */
    [[nodiscard]] virtual bool is_complete() = 0;

    /** @brief Start it when nothing has, and wait until it is over. False when it failed. */
    [[nodiscard]] virtual bool wait() = 0;

protected:
    DeviceWork() = default;
    DeviceWork(const DeviceWork&) = default;
    DeviceWork& operator=(const DeviceWork&) = default;
    DeviceWork(DeviceWork&&) = default;
    DeviceWork& operator=(DeviceWork&&) = default;
};

/**
 * @struct TensorDeviceMemory
 * @brief A tensor's elements in device memory: where they are, what keeps them, and how
 *        the host reads them.
 */
struct TensorDeviceMemory {
    /** Device address of element zero, or zero when there is none. */
    uint64_t address { 0 };
    /** Whatever must stay alive while the address is read. */
    std::shared_ptr<const void> keep;
    /** Copies the elements into host memory, waiting for what writes them. False when it cannot. */
    std::function<bool(std::span<std::byte>)> read;
    /** What writes the elements, or null when whoever holds them cannot say. */
    std::shared_ptr<DeviceWork> work;
};

/**
 * @class TensorContainer
 * @brief Owns one tensor and serves N-dimensional regions of it.
 *
 * A Region is an inclusive box in the tensor's index space. Trailing axes the
 * region does not name span their full extent. view() borrows the box as a
 * strided TensorAccess without copying; the get_*_data calls copy boxes into
 * independent dense tensors; set_region_data writes a tensor of the box's
 * shape back in place.
 *
 * Specializes SemanticContainer<TensorData> (NDDataContainer<TensorData> directly, not
 * SignalSourceContainer), so it carries no ProcessingState and no DataProcessor
 * lifecycle. Frames are
 * slices along the leading axis.
 *
 * Usage:
 * @code
 * auto weights = TensorData::from_values<float>(values, { 64, 3, 7, 7 }, "conv1");
 * TensorContainer container(std::move(*weights));
 * auto filter = container.view(Region({ 5 }, { 5 }));
 * auto rows = container.get_region_data(Region({ 0, 0 }, { 9, 1 }));
 * @endcode
 *
 * A container made by holding() has its elements in device memory and no host copy until
 * something asks for the values: the first such call reads them, once. Its dimensions and
 * counts are known without reading.
 *
 * @note Views borrow the container's storage. Replacing the tensor through
 * insert() or clear() invalidates them.
 */
class MAYAFLUX_API TensorContainer : public SemanticContainer<TensorData> {
public:
    ~TensorContainer() override;

    /** @brief A copy of the tensor and region groups. A held tensor is read first. */
    TensorContainer(const TensorContainer& other);

    /** @brief As the copy constructor. */
    TensorContainer& operator=(const TensorContainer& other);

    /**
     * @brief Take ownership of a tensor.
     * @throws std::invalid_argument If the tensor holds no valid spec.
     */
    explicit TensorContainer(TensorData data);

    /**
     * @brief Allocate a zero-filled tensor for a spec.
     * @throws std::invalid_argument If the spec is inconsistent or not host memory.
     */
    explicit TensorContainer(TensorSpec spec);

    /**
     * @brief A container of a tensor that stays in device memory until the host reads it.
     *
     * Nothing is copied. Whoever wrote the memory may write it again, and a read after
     * that holds the newer values: copy the tensor to keep one.
     *
     * @param spec Layout of the elements: contiguous, from element zero of the memory.
     * @param memory Where they are. Its read must be set.
     * @return Null for a spec that is not contiguous and consistent, or memory without a read.
     */
    [[nodiscard]] static std::shared_ptr<TensorContainer> holding(TensorSpec spec, TensorDeviceMemory memory);

    /** @brief Whether the elements are in device memory and the host has not replaced them. */
    [[nodiscard]] bool is_held() const noexcept { return m_device.has_value(); }

    /** @brief Device address of element zero of a held tensor, otherwise zero. */
    [[nodiscard]] uint64_t device_address() const noexcept { return m_device ? m_device->address : 0; }

    /** @brief What keeps a held tensor's memory alive, otherwise null. */
    [[nodiscard]] std::shared_ptr<const void> device_hold() const noexcept { return m_device ? m_device->keep : nullptr; }

    /** @brief What writes a held tensor, null for a host tensor and where its holder cannot say. */
    [[nodiscard]] std::shared_ptr<DeviceWork> device_work() const noexcept { return m_device ? m_device->work : nullptr; }

    /**
     * @brief Whether the values can be read without waiting for the device.
     *
     * Starts the work that writes a held tensor when nothing has started it, so asking
     * again and again comes to an end. Never waits. True for a host tensor, and for one
     * without device_work().
     */
    [[nodiscard]] bool is_ready() const { return !m_device || !m_device->work || m_device->work->is_complete(); }

    /**
     * @brief Wait until the values of a held tensor are written, and leave them on the device.
     *
     * One without device_work() is read, which waits for it.
     * @return False when they could not be written or read.
     */
    [[nodiscard]] bool wait() const;

    /** @brief The layout of the tensor, known without reading a held one. */
    [[nodiscard]] const TensorSpec& spec() const noexcept { return m_device ? m_device_spec : m_data.spec(); }

    /** @brief Borrow the tensor. A held tensor is read into host memory first. */
    [[nodiscard]] const TensorData& get_data() const noexcept
    {
        ensure_host();
        return m_data;
    }

    /** @brief Create an insertion adapter for the tensor. A held tensor becomes a host one. */
    [[nodiscard]] TensorInsertion insert() noexcept
    {
        claim_host();
        return TensorInsertion(m_data);
    }

    /**
     * @brief Borrow the whole tensor.
     * @return Access view, or std::nullopt when the container holds nothing valid.
     */
    [[nodiscard]] std::optional<TensorAccess> view() const { return get_data().access(); }

    /**
     * @brief Borrow the box a Region selects, without copying.
     * @param region Inclusive bounds; trailing axes not named span fully.
     * @return Strided view, or std::nullopt when the region is empty, has more
     * axes than the tensor, leaves the shape, or cannot be addressed.
     */
    [[nodiscard]] std::optional<TensorAccess> view(const Region& region) const;

    /** @brief Describe the tensor's axes with their sizes and stride magnitudes. */
    [[nodiscard]] std::vector<DataDimension> get_dimensions() const override;

    /** @brief Number of elements in the tensor. */
    [[nodiscard]] uint64_t get_total_elements() const override;

    /** @brief Column-major when the strides are exactly Fortran order, otherwise row-major. */
    [[nodiscard]] MemoryLayout get_memory_layout() const override;

    /** @brief The layout is described by the tensor's strides and is not changed here. */
    void set_memory_layout(MemoryLayout) override { }

    /** @brief Elements in one slice along the leading axis. */
    [[nodiscard]] uint64_t get_frame_size() const override;

    /** @brief Extent of the leading axis. */
    [[nodiscard]] uint64_t get_num_frames() const override;

    /**
     * @brief Copy the box a Region selects into an owning dense tensor.
     * @return One tensor, or empty when the region is invalid.
     */
    [[nodiscard]] std::vector<TensorData> get_region_data(const Region& region) const override;

    /**
     * @brief Copy segments into separate tensors.
     *
     * A segment is the box that starts at offset_in_region inside its source
     * region and spans segment_size per axis. A cached segment returns its
     * cached tensor, stored under tensor_cache().
     * @return One tensor per valid segment; malformed or out-of-bounds segments are skipped.
     */
    [[nodiscard]] std::vector<TensorData> get_segments_data(const std::vector<RegionSegment>& segments) const override;

    /**
     * @brief Overwrite the box a Region selects.
     * @param region Destination box.
     * @param data Exactly one tensor with the box's shape and the container's dtype.
     * @note Anything else leaves the tensor unchanged.
     */
    void set_region_data(const Region& region, const std::vector<TensorData>& data) override;

    /** @brief Whether the region selects a valid box. */
    [[nodiscard]] bool is_region_loaded(const Region& region) const override;

    /** @brief The tensor is resident. */
    void load_region(const Region&) override { }

    /** @brief The tensor stays resident until clear() is called. */
    void unload_region(const Region&) override { }

    /**
     * @brief Row-major logical index of a coordinate, independent of strides.
     * @return The index, or 0 when the coordinate has the wrong rank or leaves the shape.
     */
    [[nodiscard]] uint64_t coordinates_to_linear_index(const std::vector<uint64_t>& coordinates) const override;

    /**
     * @brief Coordinate of a row-major logical index.
     * @return The coordinate, or empty when the index is past the last element.
     */
    [[nodiscard]] std::vector<uint64_t> linear_index_to_coordinates(uint64_t linear_index) const override;

    /** @brief Become an empty tensor of the same dtype and name, and drop all region groups. */
    void clear() override;

    /** @brief Borrow element zero, or nullptr when empty. */
    [[nodiscard]] const void* get_raw_data() const override;

    /** @brief Whether the tensor contains any elements. */
    [[nodiscard]] bool has_data() const override { return get_total_elements() > 0; }

private:
    /** @brief Read a held tensor into m_data, once. */
    void ensure_host() const noexcept;

    /** @brief Read a held tensor and let go of the device memory, before the host writes. */
    void claim_host() noexcept;

    mutable TensorData m_data;
    std::optional<TensorDeviceMemory> m_device;
    TensorSpec m_device_spec;
    mutable std::atomic<bool> m_host_stale { false };
    mutable Memory::Seqlock m_read_lock;
};

}
