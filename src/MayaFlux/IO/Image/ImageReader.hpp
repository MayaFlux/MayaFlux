#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/IO/FileReader.hpp"
#include "MayaFlux/IO/Image/ImageDecodeOptions.hpp"
#include "MayaFlux/Kakshya/NDData/ImageData.hpp"
#include "MayaFlux/Portal/Graphics/TextureLoom.hpp"

namespace MayaFlux::Buffers {
class VKBuffer;
class TextureBuffer;
}

namespace MayaFlux::IO {

class ImageCodecContext;

/**
 * @struct ImageInfo
 * @brief Pixel dimensions and modality of a decoded image.
 *
 * Stored on FileMetadata by ImageReader.
 */
struct ImageInfo {
    uint32_t width = 0; ///< Image width in pixels
    uint32_t height = 0; ///< Image height in pixels
    Kakshya::DataModality modality = Kakshya::DataModality::IMAGE_COLOR; ///< Data modality of the image
};

MF_DESCRIBE(ImageInfo)

using ImageData = Kakshya::ImageData;

/**
 * @class ImageReader
 * @brief File reader for image formats (PNG, JPG, BMP, TGA, etc.)
 *
 * Decodes EXR with tinyexr, KTX2 holding Basis data with the Basis transcoder,
 * KTX2 holding a Vulkan format ImageFormat has as it is stored, and everything
 * else with FFmpeg. Supports:
 * - PNG, JPG, WebP, TIFF, BMP, TGA, PSD, GIF, HDR, PNM, DDS, KTX2, EXR
 * - Format detection from content
 * - Channel conversion (force RGBA, etc.)
 * - Direct GPU texture creation
 *
 * An instance keeps its decoders from one image to the next, so many images are
 * best decoded through one. Instances are independent; use one per thread.
 *
 * Implements the FileReader interface for consistency with other readers.
 */
class MAYAFLUX_API ImageReader : public FileReader {
public:
    /** @brief Configure decoding and an optional source-pixel crop for open(). */
    ImageReader(ImageDecodeOptions options = {},
        std::optional<Kakshya::Region> region = std::nullopt);
    ~ImageReader() override;

    ImageReader(const ImageReader&) = delete;
    ImageReader& operator=(const ImageReader&) = delete;

    // FileReader interface implementation
    [[nodiscard]] bool can_read(const std::string& filepath) const override;
    bool open(const std::string& filepath, FileReadOptions options = FileReadOptions::ALL) override;
    void close() override;
    [[nodiscard]] bool is_open() const override;
    [[nodiscard]] std::optional<FileMetadata> get_metadata() const override;
    [[nodiscard]] std::vector<FileRegion> get_regions() const override;
    std::vector<Kakshya::DataVariant> read_all() override;
    /** @brief Read a pixel rectangle with exclusive end coordinates and the loaded element type. */
    std::vector<Kakshya::DataVariant> read_region(const FileRegion& region) override;
    std::shared_ptr<Kakshya::SignalSourceContainer> create_container() override;
    bool load_into_container(std::shared_ptr<Kakshya::SignalSourceContainer> container) override;
    [[nodiscard]] std::vector<uint64_t> get_read_position() const override;
    bool seek(const std::vector<uint64_t>& position) override;
    [[nodiscard]] std::vector<std::string> get_supported_extensions() const override;
    [[nodiscard]] std::type_index get_data_type() const override;
    [[nodiscard]] std::type_index get_container_type() const override;
    [[nodiscard]] std::string get_last_error() const override;
    [[nodiscard]] bool supports_streaming() const override;
    [[nodiscard]] uint64_t get_preferred_chunk_size() const override;
    [[nodiscard]] size_t get_num_dimensions() const override;
    [[nodiscard]] std::vector<uint64_t> get_dimension_sizes() const override;

    /**
     * @brief Decode an image held in memory, reusing this reader's decoders
     * @param data Pointer to encoded image bytes
     * @param size Byte count
     * @param options Channels and encoding
     * @return Decoded image or nullopt on failure
     */
    std::optional<ImageData> decode(
        const void* data, size_t size, ImageDecodeOptions options = {});

    /** @brief decode() of a file, with an optional inclusive source-pixel crop. */
    std::optional<ImageData> decode_file(
        const std::filesystem::path& path, ImageDecodeOptions options = {},
        std::optional<Kakshya::Region> region = std::nullopt);

    /**
     * @brief Decode an image held in memory
     * @param data Pointer to encoded image bytes
     * @param size Byte count
     * @param options Channels, precision and encoding; defaults match load()
     * @return Decoded image or nullopt on failure
     */
    static std::optional<ImageData> load_from_memory(
        const void* data, size_t size, ImageDecodeOptions options = {});

    /**
     * @brief Load an image file
     * @param path Image file path
     * @param options Channels, precision and encoding
     * @param region Optional source-pixel rectangle with inclusive end coordinates
     * @return Image data or nullopt on failure
     */
    static std::optional<ImageData> load(
        const std::string& path, ImageDecodeOptions options = {},
        std::optional<Kakshya::Region> region = std::nullopt);

    /** @brief Filesystem path overload of load(). */
    static std::optional<ImageData> load(
        const std::filesystem::path& path, ImageDecodeOptions options = {},
        std::optional<Kakshya::Region> region = std::nullopt);

    /**
     * @brief Load an image file directly into a GPU texture
     * @param path Image file path
     * @param options Channels, precision and encoding
     * @param region Optional source-pixel rectangle with inclusive end coordinates
     * @return Initialized VKImage or nullptr on failure
     */
    static std::shared_ptr<Core::VKImage> load_texture(
        const std::string& path, ImageDecodeOptions options = {},
        std::optional<Kakshya::Region> region = std::nullopt);

    /**
     * @brief Get the loaded image data
     * @return Image data or nullopt if no file open
     */
    [[nodiscard]] std::optional<ImageData> get_image_data() const;

    /**
     * @brief Create a VKBuffer containing the loaded image pixel data
     * @return VKBuffer with pixel data ready for GPU processing
     *
     * Creates a buffer suitable for:
     * - Transfer operations (upload to VKImage)
     * - Direct compute shader processing
     * - Buffer processor chains (treat pixels as samples)
     */
    std::shared_ptr<Buffers::TextureBuffer> create_texture_buffer();

    /**
     * @brief Load image directly into an existing VKBuffer
     * @param buffer Target buffer (must be large enough)
     * @return True if load succeeded
     */
    bool load_into_buffer(const std::shared_ptr<Buffers::VKBuffer>& buffer);

private:
    ImageDecodeOptions m_decode_options;
    std::optional<Kakshya::Region> m_region;
    std::string m_filepath;
    std::optional<ImageData> m_image_data;
    std::string m_last_error;
    bool m_is_open;
    std::unique_ptr<ImageCodecContext> m_codec;
};

} // namespace MayaFlux::IO
#include "ImageReader.describe.hpp"
