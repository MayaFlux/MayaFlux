#pragma once

#include "ImageWriter.hpp"

namespace MayaFlux::IO {

/**
 * @class FFmpegImageWriter
 * @brief ImageWriter implementation backed by FFmpeg's image encoders.
 *
 * Handles PNG, JPG, BMP, TGA, TIFF, WebP and HDR. Accepts:
 *   - uint8 ImageData of 1 to 4 channels for PNG/BMP/TGA/TIFF/WebP
 *   - uint8 ImageData of 1 or 3 channels for JPG, which is always colour
 *   - float ImageData of 3 or 4 channels for HDR, which keeps no alpha
 *
 * BMP and TGA store two channels as four. EXR is not handled here; use
 * EXRWriter for float-precision outputs.
 *
 * Options honored:
 *   - ImageWriteOptions::compression : PNG deflate level [0..9]
 *   - ImageWriteOptions::quality     : JPG and WebP quality [1..100], WebP lossless at 100
 *   - ImageWriteOptions::flip_vertically : vertical flip before encode
 *
 * Separate writer instances can encode concurrently.
 */
class MAYAFLUX_API FFmpegImageWriter : public ImageWriter {
public:
    FFmpegImageWriter() = default;
    ~FFmpegImageWriter() override = default;

    [[nodiscard]] bool can_write(const std::string& filepath) const override;

    bool write(
        const std::string& filepath,
        const ImageData& data,
        const ImageWriteOptions& options = {}) override;

    /** @brief The extensions this FFmpeg build has an encoder for. */
    [[nodiscard]] std::vector<std::string> get_supported_extensions() const override;
    [[nodiscard]] std::string get_last_error() const override { return m_last_error; }

    /**
     * @brief Register this writer with the ImageWriterRegistry.
     *
     * Called from engine/subsystem init. Idempotent.
     */
    static void register_with_registry();

    /**
     * @brief Encode 8-bit image data as a PNG in memory.
     * @param data    Image whose pixels are uint8.
     * @param options compression and flip_vertically are honoured.
     * @return The PNG's bytes, empty when the data is not uint8 or cannot be encoded.
     */
    [[nodiscard]] static std::vector<uint8_t> encode_png(
        const ImageData& data, const ImageWriteOptions& options = {});

private:
    std::string m_last_error;
};

} // namespace MayaFlux::IO
