#pragma once

namespace MayaFlux::IO {

/**
 * @brief Transfer encoding of the samples in an image source.
 *
 * Linear keeps the samples as stored. Srgb declares that they are sRGB encoded
 * (IEC 61966-2-1) and decodes them to linear light.
 */
enum class ColorEncoding : uint8_t {
    Linear, ///< Samples are linear light
    Srgb ///< Samples are sRGB encoded
};

/**
 * @brief Channel count and colour encoding requested from an image decoder.
 *
 * The decoder (FFmpeg, tinyexr or the Basis transcoder) is the limit on what is loaded. Precision always
 * follows the source: 8-bit sources give uint8 storage, 16-bit sources give
 * uint16, and float sources (Radiance HDR, EXR) give float.
 *
 * ## Channels
 *
 * - 0 keeps the source layout.
 * - 1 to 4 selects that many channels. Reductions to fewer colour channels
 *   are computed in linear light when the encoding is Srgb.
 * - Expansions replicate grey and add opaque alpha.
 *
 * ## Block compression
 *
 * With keep_blocks, a DDS file holding BC1 to BC7 data gives those blocks and
 * their mip levels untouched, as a KTX2 file holding them does, and a KTX2 file
 * of Basis data gives them transcoded to BC7, or BC6H for HDR data, whatever
 * channel count is asked for. A KTX2 file of BC data is read only this way.
 * The Srgb encoding names the sRGB variant of the format where it has one.
 *
 * ## Encoding
 *
 * - Linear, the default, stores the decoded samples unchanged. Photographs and
 *   most other image files are sRGB and want Srgb.
 * - Srgb decodes the colour samples to linear light. 8-bit RGBA stays
 *   sRGB-encoded in the storage (format RGBA8_SRGB) so the GPU sampler decodes it.
 *   Every other sRGB source is decoded on the CPU into float storage with
 *   the same channel count. Alpha is never transfer-decoded.
 */
struct ImageDecodeOptions {
    int desired_channels { 4 }; ///< Channels in the result, 0 keeps the source layout
    ColorEncoding encoding { ColorEncoding::Linear }; ///< Encoding of the source samples
    bool keep_blocks { false }; ///< Keep block compressed data instead of decoding it

    ImageDecodeOptions() = default;

    ImageDecodeOptions(int channels)
        : desired_channels(channels)
    {
    }
};

} // namespace MayaFlux::IO
