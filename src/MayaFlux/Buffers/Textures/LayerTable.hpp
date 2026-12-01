#pragma once

#include "MayaFlux/Kakshya/NDData/ImageData.hpp"
#include "MayaFlux/Buffers/VKBuffer.hpp"
#include "MayaFlux/Kakshya/NDData/VertexFormats.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"
#include "MayaFlux/Portal/Graphics/PassMontage.hpp"

namespace MayaFlux::Kakshya {
struct MeshAssemblyVertexSets;
}

namespace MayaFlux::Core {
class VKImage;
}

namespace MayaFlux::Buffers {

class RenderProcessor;
struct ShaderConfig;

/**
 * @class LayerTable
 * @brief Entries of images and numbers that a shader reads by index.
 *
 * Images are copied into array images, one per source format and size, with mip
 * levels, so the number of entries and images does not change how many
 * descriptors a draw uses. An entry
 * is a list of images and a list of values. What each position and value means
 * is decided by whoever fills the table and by the shader that reads it.
 *
 * Images and counts are fixed at creation. Values may be written at any time.
 * An image is copied, so later changes to a source are not seen.
 *
 * include/layer_table.glsl is the shader side. It reads the records by the device
 * address in its specialization constants and arrays() at set 0 from binding
 * k_first_array_binding on.
 */
class MAYAFLUX_API LayerTable {
public:
    /** @brief The images and values of one entry. An image may be null. */
    using Entry = std::pair<std::vector<std::shared_ptr<Core::VKImage>>, std::vector<glm::vec4>>;

    /** @brief The most arrays a table holds. */
    static constexpr uint32_t k_arrays = 8;

    /** @brief The specialization constant of the records address, low word; the high word follows it. */
    static constexpr uint32_t k_records_constant = 13;

    /** @brief The set 0 binding of the UV sets past the first, which layered vertex shaders read. */
    static constexpr uint32_t k_uv_stream_binding = 23;

    /** @brief A mesh's vertices in draw order and its further UV sets, or null for none. */
    using UvPart = std::pair<std::span<const Kakshya::MeshVertex>, const Kakshya::MeshAssemblyVertexSets*>;

    /**
     * @brief Every UV set past the first of what a buffer draws, as its shaders read them.
     *
     * Four words, the number of sets and of vertices and two unused, then two floats
     * for each set of each vertex. A set a part lacks repeats its vertex's first.
     */
    [[nodiscard]] static std::vector<uint32_t> pack_extra_uvs(std::span<const UvPart> parts);

    /**
     * @brief Hold a packed stream for a buffer and bind it to the buffer's draws.
     * @param owner Keeps it in a back_buffers slot of its own, which it retires when it ends.
     * @param stream As pack_extra_uvs gives it.
     * @return false, binding nothing, where it cannot be held.
     */
    static bool upload_extra_uvs(const std::shared_ptr<VKBuffer>& owner, std::span<const uint32_t> stream);

    /** @brief The set 0 binding of the entry a buffer shows, one uint per slot or instance. */
    static constexpr uint32_t k_entries_binding = 14;

    /**
     * @brief The set 0 binding of what lit layered shaders see through a surface that
     *        passes light, a stand-in until a draw supplies the linear colour behind it.
     */
    static constexpr uint32_t k_backdrop_binding = Portal::Graphics::PassMontage::k_backdrop_binding;

    /** @brief The set 0 binding of the first array; the others follow it. */
    static constexpr uint32_t k_first_array_binding = 15;

    /**
     * @brief Build a table, copying every image into its array.
     * @param entries One per index. All have the same number of images and of values.
     *        A source is a single layer 2D color image.
     * @param max_extent Largest width or height of an array. Zero keeps the sources' own.
     * @param samplers How each image is sampled, by entry and position. Empty, or an
     *        entry left empty, samples with default_sampler().
     *
     * Images sampled differently take arrays of their own, until the arrays run
     * out, when they share and are sampled with default_sampler().
     * Sources of one format are stretched to their largest size only where one
     * array per size would take more than k_arrays. Block compressed sources are
     * copied as they are, with the levels they hold, and are decompressed where
     * they exceed @p max_extent or the arrays run out.
     * @return nullptr, with the reason logged, for unusable entries or more than k_arrays formats.
     */
    [[nodiscard]] static std::shared_ptr<LayerTable> create(
        const std::vector<Entry>& entries, uint32_t max_extent = 0,
        const std::vector<std::vector<Portal::Graphics::SamplerConfig>>& samplers = {});

    /** @brief Linear with mip levels, 16x anisotropy and a level bias of -1. */
    [[nodiscard]] static Portal::Graphics::SamplerConfig default_sampler();

    /** @brief How an entry's image is sampled, or nullopt where it has none. */
    [[nodiscard]] std::optional<Portal::Graphics::SamplerConfig> sampler_of(uint32_t entry, uint32_t position) const;

    ~LayerTable();

    LayerTable(const LayerTable&) = delete;
    LayerTable& operator=(const LayerTable&) = delete;
    LayerTable(LayerTable&&) = delete;
    LayerTable& operator=(LayerTable&&) = delete;

    [[nodiscard]] uint32_t entry_count() const noexcept { return m_entry_count; }

    [[nodiscard]] uint32_t images_per_entry() const noexcept { return m_images_per_entry; }

    [[nodiscard]] uint32_t values_per_entry() const noexcept { return m_values_per_entry; }

    /**
     * @brief Overwrite the leading values of an entry. Safe from any thread.
     * @return false, writing nothing, for an entry past the end or more values than it holds.
     */
    bool set_values(uint32_t entry, std::span<const glm::vec4> values);

    /** @brief The values of an entry, empty for one past the end. */
    [[nodiscard]] std::vector<glm::vec4> get_values(uint32_t entry) const;

    /**
     * @brief Whether an entry, or with none given any entry, holds a surface that blends.
     *
     * False for a table of a caller's own shape.
     */
    [[nodiscard]] bool blends(std::optional<uint32_t> entry = std::nullopt) const;

    /**
     * @brief Whether an entry, or with none given any entry, holds a surface that passes
     *        light through. False for a table of a caller's own shape.
     */
    [[nodiscard]] bool transmits(std::optional<uint32_t> entry = std::nullopt) const;

    /** @brief The specialization constant saying which surface layers shaders evaluate. */
    static constexpr uint32_t k_features_constant = 16;

    /**
     * @brief The bits of include/radiometry_layers.glsl for the layers any entry holds now,
     *        zero for a table of a caller's own shape.
     */
    [[nodiscard]] uint32_t surface_features() const;

    /** @brief The array and layer holding an entry's image, or nullopt where it has none. */
    [[nodiscard]] std::optional<std::pair<uint32_t, uint32_t>> location(uint32_t entry, uint32_t position) const;

    /**
     * @brief Read an entry's image back, at its array's size and format. Blocking.
     *
     * A block compressed array reads back decompressed, or with keep_blocks as its
     * blocks over every mip level.
     * @return nullopt where the entry has none or it cannot be read.
     */
    [[nodiscard]] std::optional<Kakshya::ImageData> download_image(
        uint32_t entry, uint32_t position, bool keep_blocks = false) const;

    /**
     * @brief A 2D image holding a copy of an entry's image, with its mip levels, read as stored.
     *
     * An sRGB image is given in its linear format, as an image loaded from a file is.
     * The copy is held for the caller, who releases it with TextureLoom::release_image.
     * @return nullptr where the entry has none or it cannot be copied.
     */
    [[nodiscard]] std::shared_ptr<Core::VKImage> copy_image(uint32_t entry, uint32_t position) const;

    /** @brief The array images. Those past the formats in use hold an unread placeholder. */
    [[nodiscard]] const std::array<std::shared_ptr<Core::VKImage>, k_arrays>& arrays() const noexcept { return m_arrays; }

    /** @brief The slot holding the entries, host visible. */
    [[nodiscard]] const VKBufferResources::GenerationSlot& records() const noexcept { return m_records; }

    /** @brief The device address a shader reads the entries from. */
    [[nodiscard]] uint64_t records_address() const noexcept { return m_records_address; }

    /**
     * @brief Declare the arrays in a shader config, point its shaders at the records and
     *        switch on the layers the entries hold. A layer set_values() adds later is not drawn.
     */
    void declare_bindings(ShaderConfig& config) const;

    /**
     * @brief Bind the arrays to a renderer whose config declared them.
     * @param sampler How every array is sampled. Unset samples each as the table
     *        was created to.
     */
    void bind_arrays(const std::shared_ptr<RenderProcessor>& renderer,
        const std::optional<Portal::Graphics::SamplerConfig>& sampler = std::nullopt) const;

private:
    LayerTable() = default;

    [[nodiscard]] bool build_arrays(const std::vector<Entry>& entries, uint32_t max_extent,
        const std::vector<std::vector<Portal::Graphics::SamplerConfig>>& samplers);
    [[nodiscard]] bool build_records(const std::vector<Entry>& entries);
    [[nodiscard]] uint32_t reference_words() const noexcept { return (m_images_per_entry + 3) / 4; }
    [[nodiscard]] uint32_t stride_words() const noexcept { return reference_words() + m_values_per_entry; }
    [[nodiscard]] uint8_t* values_of(uint32_t entry) const;

    uint32_t m_entry_count {};
    uint32_t m_images_per_entry {};
    uint32_t m_values_per_entry {};
    uint32_t m_used_arrays {};
    std::vector<uint32_t> m_references;
    std::array<std::shared_ptr<Core::VKImage>, k_arrays> m_arrays;
    std::array<Kakshya::ImageFormat, k_arrays> m_formats {};
    std::array<Portal::Graphics::SamplerConfig, k_arrays> m_samplers {};
    std::shared_ptr<Core::VKImage> m_placeholder;
    std::shared_ptr<Core::VKImage> m_backdrop;
    VKBufferResources::GenerationSlot m_records;
    uint64_t m_records_address {};
};

} // namespace MayaFlux::Buffers
