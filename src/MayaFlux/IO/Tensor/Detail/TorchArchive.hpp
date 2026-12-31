#pragma once

#include "MayaFlux/Kakshya/NDData/Tensor.hpp"

#include "miniz.h"

/**
 * @file TorchArchive.hpp
 * @brief The zip archives PyTorch writes, for the readers of its file formats.
 */

namespace MayaFlux::IO::Detail {

/** @brief An open archive, closed with the object. */
struct TorchArchive {
    mz_zip_archive zip {};
    bool active {};

    TorchArchive() = default;
    TorchArchive(const TorchArchive&) = delete;
    TorchArchive& operator=(const TorchArchive&) = delete;
    ~TorchArchive();
};

/** @brief A malformed archive or record. A reader's open() turns it into the reason it refuses the file. */
struct Malformed : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/** @brief An unsigned little endian number of width bytes. Throws Malformed past the end. */
[[nodiscard]] uint64_t little(std::span<const std::byte> bytes, size_t offset, size_t width);

/** @brief The directory record of an entry. Throws Malformed when there is none. */
[[nodiscard]] mz_zip_archive_file_stat stat_of(mz_zip_archive& zip, mz_uint index);

/**
 * @brief Bytes begin to begin + size of an archive entry, stored or compressed.
 *
 * A stored entry, which is what PyTorch writes, is read in place at its offset
 * in the file. A compressed one is inflated from its start.
 *
 * @throws Malformed When the entry cannot be opened, is encrypted, or ends before begin + size.
 */
[[nodiscard]] std::vector<std::byte> read_entry(mz_zip_archive& zip, mz_uint index, uint64_t begin, uint64_t size);

/**
 * @brief A tensor that is a view of an entry, gathered into C order in the host's byte order.
 * @param spec Contiguous spec of the result.
 * @param strides Element strides of the view in the entry.
 * @param storage_offset Elements before the view.
 * @param why Receives the reason, worded to follow the tensor's name, when nothing is returned.
 */
[[nodiscard]] std::optional<Kakshya::TensorData> read_view(mz_zip_archive& zip, mz_uint index, const Kakshya::TensorSpec& spec,
    const std::vector<int64_t>& strides, uint64_t storage_offset, bool big_endian, std::string& why);

}
