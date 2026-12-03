#pragma once

#include "TensorReader.hpp"

namespace MayaFlux::IO {

namespace Detail {
    struct TorchArchive;
}

/**
 * @class TorchCheckpointReader
 * @brief Reader for PyTorch checkpoints as torch.save writes them, without Python and without running pickle code.
 *
 * torch.save writes a zip archive: a pickle, data.pkl, that describes the saved
 * object, and one entry per tensor storage. open() reads the archive directory
 * and interprets the pickle with a small machine that only builds values:
 * numbers, strings, lists, tuples, dictionaries and tensor descriptions. It
 * never imports or calls anything the pickle names, so opening a checkpoint
 * cannot run code. Objects it does not know become opaque, and the tensors
 * held in their items and state are still found.
 *
 * Sparse, quantized, nested and meta tensors, tensors with the conjugate or
 * negative bit set, and tensors handed to an unknown constructor are not
 * listed. Each is reported in a warning with its name and the reason, and the
 * rest of the file stays readable.
 *
 * Every tensor reachable from the saved object is listed, named by its path of
 * dictionary keys and list indices joined with dots: a state_dict gives its own
 * keys, a checkpoint holding {"model": state_dict} gives "model.<key>", and a
 * tensor saved on its own is named after the file stem. Number, boolean and
 * string leaves become tensor_metadata() under the same names. read() loads
 * one tensor at its stored element type, with byte order converted to the
 * host's. A tensor saved as a view of a larger storage, transposed or offset,
 * is gathered into C order, so tensors that share a storage each read as
 * themselves.
 *
 * The format torch.save wrote before PyTorch 1.6, a bare pickle stream, is
 * refused with the reason.
 *
 * Usage:
 * @code
 * TorchCheckpointReader reader;
 * reader.open("pytorch_model.bin");
 * auto weight = reader.read("encoder.layers.0.weight");
 * @endcode
 */
class MAYAFLUX_API TorchCheckpointReader : public TensorReader {
public:
    TorchCheckpointReader();
    TorchCheckpointReader(const TorchCheckpointReader&) = delete;
    TorchCheckpointReader& operator=(const TorchCheckpointReader&) = delete;
    ~TorchCheckpointReader() override;

    /**
     * @brief Register the format, read only, in the TensorFormatRegistry.
     *
     * Files ending in pt, pth or ckpt are chosen by extension. Any other file,
     * such as a pytorch_model.bin, is chosen by its content.
     */
    static void register_with_registry();

    /** @brief Whether leading bytes are a zip archive whose first entry is a checkpoint's data.pkl. */
    [[nodiscard]] static bool probe(std::span<const std::byte> head, uint64_t file_size);

    [[nodiscard]] bool can_read(const std::string& filepath) const override;
    bool open(const std::string& filepath, FileReadOptions options = FileReadOptions::ALL) override;
    void close() override;
    [[nodiscard]] bool is_open() const override { return m_open; }
    [[nodiscard]] std::vector<std::string> get_supported_extensions() const override { return { "pt", "pth", "ckpt" }; }

    [[nodiscard]] std::string format_name() const override { return "torch"; }
    [[nodiscard]] std::vector<Kakshya::TensorSpec> describe() const override;
    [[nodiscard]] std::map<std::string, std::string> tensor_metadata() const override { return m_metadata; }
    [[nodiscard]] std::optional<Kakshya::TensorData> read(std::string_view name) override;

private:
    struct Entry {
        Kakshya::TensorSpec spec;
        std::vector<int64_t> strides;
        uint64_t storage_offset {};
        uint32_t index {};
    };

    bool reject(std::string reason);

    std::unique_ptr<Detail::TorchArchive> m_archive;
    std::vector<Entry> m_entries;
    std::map<std::string, std::string> m_metadata;
    bool m_big_endian {};
    bool m_open {};
};

}
