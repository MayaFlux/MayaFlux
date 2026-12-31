#include "TorchArchive.hpp"

#include "TensorCodec.hpp"

namespace MayaFlux::IO::Detail {

TorchArchive::~TorchArchive()
{
    if (active) {
        mz_zip_reader_end(&zip);
    }
}

namespace {

    /**
     * @brief Where the bytes of a stored entry begin in the file, after its local header.
     * @throws Malformed When the local header is not where the directory says.
     */
    uint64_t stored_data_offset(mz_zip_archive& zip, const mz_zip_archive_file_stat& stat)
    {
        constexpr size_t local_header_bytes = 30;
        std::array<std::byte, local_header_bytes> header {};
        if (zip.m_pRead(zip.m_pIO_opaque, stat.m_local_header_ofs, header.data(), header.size()) != header.size()
            || little(header, 0, 4) != 0x04034b50) {
            throw Malformed("the local header of '" + std::string(stat.m_filename) + "' is damaged");
        }
        return stat.m_local_header_ofs + local_header_bytes + little(header, 26, 2) + little(header, 28, 2);
    }

}

uint64_t little(std::span<const std::byte> bytes, size_t offset, size_t width)
{
    if (offset + width > bytes.size()) {
        throw Malformed("a record is truncated");
    }
    uint64_t value = 0;
    for (size_t i = 0; i < width; ++i) {
        value |= static_cast<uint64_t>(std::to_integer<uint8_t>(bytes[offset + i])) << (8 * i);
    }
    return value;
}

mz_zip_archive_file_stat stat_of(mz_zip_archive& zip, mz_uint index)
{
    mz_zip_archive_file_stat stat {};
    if (!mz_zip_reader_file_stat(&zip, index, &stat)) {
        throw Malformed("an archive entry cannot be described");
    }
    return stat;
}

std::vector<std::byte> read_entry(mz_zip_archive& zip, mz_uint index, uint64_t begin, uint64_t size)
{
    const auto stat = stat_of(zip, index);
    if (stat.m_is_encrypted || !stat.m_is_supported) {
        throw Malformed("entry '" + std::string(stat.m_filename) + "' is encrypted or uses a zip feature this reader does not support");
    }
    if (begin + size > stat.m_uncomp_size) {
        throw Malformed("an archive entry ends before its data does");
    }

    if (stat.m_method == 0) {
        std::vector<std::byte> bytes(static_cast<size_t>(size));
        if (!bytes.empty()
            && zip.m_pRead(zip.m_pIO_opaque, stored_data_offset(zip, stat) + begin, bytes.data(), bytes.size()) != bytes.size()) {
            throw Malformed("the file ends inside entry '" + std::string(stat.m_filename) + "'");
        }
        return bytes;
    }

    auto* iterator = mz_zip_reader_extract_iter_new(&zip, index, 0);
    if (!iterator) {
        throw Malformed("an archive entry cannot be opened: " + std::string(mz_zip_get_error_string(mz_zip_get_last_error(&zip))));
    }

    std::vector<std::byte> bytes(static_cast<size_t>(size));
    bool complete = true;
    if (begin > 0) {
        std::vector<std::byte> skipped(static_cast<size_t>(std::min<uint64_t>(begin, 1U << 16)));
        for (uint64_t remaining = begin; complete && remaining > 0;) {
            const auto want = static_cast<size_t>(std::min<uint64_t>(remaining, skipped.size()));
            complete = mz_zip_reader_extract_iter_read(iterator, skipped.data(), want) == want;
            remaining -= want;
        }
    }
    if (complete && !bytes.empty()) {
        complete = mz_zip_reader_extract_iter_read(iterator, bytes.data(), bytes.size()) == bytes.size();
    }
    mz_zip_reader_extract_iter_free(iterator);

    if (!complete) {
        throw Malformed("an archive entry ends before its data does");
    }
    return bytes;
}

/** @brief The pickle opcodes torch.save and the protocols it uses can write. */

std::optional<Kakshya::TensorData> read_view(mz_zip_archive& zip, mz_uint index, const Kakshya::TensorSpec& spec,
    const std::vector<int64_t>& strides, uint64_t storage_offset, bool big_endian, std::string& why)
{
    Kakshya::TensorSpec view = spec;
    view.strides = strides;
    view.byte_offset = storage_offset * view.dtype.element_bytes();
    const auto range = view.byte_range();
    if (!range) {
        why = "has no addressable range";
        return std::nullopt;
    }
    if (range->second == range->first) {
        return Kakshya::TensorData::allocate(spec);
    }

    std::vector<std::byte> bytes;
    try {
        bytes = read_entry(zip, index, range->first, range->second - range->first);
    } catch (const Malformed& problem) {
        why = "cannot be read: " + std::string(problem.what());
        return std::nullopt;
    }
    view.byte_offset -= range->first;
    if (big_endian == host_is_little_endian()) {
        swap_components(bytes, component_bytes(view.dtype));
    }

    const bool dense = view.byte_offset == 0 && view.is_contiguous();
    auto tensor = Kakshya::TensorData::from_bytes(dense ? spec : view, bytes);
    if (!tensor) {
        why = "could not be built from its storage";
        return std::nullopt;
    }
    if (dense) {
        return tensor;
    }
    const auto access = tensor->access();
    if (!access) {
        why = "could not be gathered";
        return std::nullopt;
    }
    return Kakshya::TensorData::copy_of(*access);
}

}
