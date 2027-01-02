#pragma once

#include "TensorReader.hpp"

/**
 * @file ExportedProgram.hpp
 * @brief The file torch.export.save writes: a model's graph with its weights.
 */

namespace MayaFlux::IO {

namespace Detail {
    struct TorchArchive;
}

/** @brief A tensor an argument names. Empty for an optional tensor that is not given. */
struct ExportedName {
    std::string name;
};

/** @brief A whole number written in the graph, or the name of one the graph computes. */
struct ExportedInt {
    int64_t value {};
    std::string name;
};

/** @brief An argument of a kind the reader does not carry, by its name in the file. */
struct ExportedOther {
    std::string kind;
};

/** @brief The value of one argument. */
using ExportedArgument = std::variant<std::monostate, ExportedName, std::vector<ExportedName>, bool,
    ExportedInt, std::vector<ExportedInt>, double, std::vector<double>, std::string, ExportedOther>;

/** @brief A module of the model that a call was made in. */
struct ExportedModule {
    /** Where it is in the model, such as encoder.layers.3.attention. */
    std::string path;
    /** Its class, without the Python module that has it. */
    std::string kind;
    /** Which run of it this is, for one that the model runs more than once. */
    uint32_t call {};

    bool operator==(const ExportedModule&) const = default;
};

/**
 * @struct ExportedNode
 * @brief One operator call.
 */
struct ExportedNode {
    /** The operator with its overload, such as conv1d.default. Those outside ATen keep their full name. */
    std::string target;
    /** Arguments by name. One that has its default value is left out by PyTorch. */
    std::vector<std::pair<std::string, ExportedArgument>> arguments;
    /** Names of what it gives, in order. */
    std::vector<std::string> results;
    /** The line of Python the call came from, empty when the file has none. */
    std::string source;
    /** The modules it was made in, from the outermost in. The model itself is not among them. */
    std::vector<ExportedModule> modules {};
};

/** @brief One extent of a tensor: the size the example had, and whether the file leaves it free. */
struct ExportedExtent {
    uint64_t size {};
    bool free { false };
    /** What the file calls an extent that depends on the values, such as how many are not zero. Its size is then 0. */
    std::string by_values {};
    /** What the file calls a free extent. Those of one name are as long as each other for every input. */
    std::string expression {};
};

/**
 * @struct ExportedProgram
 * @brief The graph of an exported model, as the file has it.
 */
struct ExportedProgram {
    /** @brief A tensor the graph reads from the file. */
    struct Stored {
        std::string value; ///< Its name in the graph
        std::string tensor; ///< Its name among the file's tensors
    };

    std::vector<ExportedNode> nodes;
    std::vector<std::string> inputs; ///< What the caller gives, in order
    std::vector<std::string> outputs; ///< What the caller gets, in order
    std::vector<Stored> stored;
    std::unordered_map<std::string, std::vector<ExportedExtent>> shapes; ///< Shape of each tensor of the graph
    std::unordered_map<std::string, Kakshya::TensorDType> dtypes; ///< Element type of each
    /** Whether PyTorch itself refuses another length than the example's. */
    bool holds_example { false };
    /** What stored tensors hold after the run, by the tensor that is then in each. Calls that end in an underscore may write over others. */
    std::vector<Stored> written;
    std::string torch_version;
};

/**
 * @class ExportedProgramReader
 * @brief Reader for .pt2 files, as torch.export.save writes them, without Python and without running pickle code.
 *
 * The weights, buffers and constants are named tensors like those of any tensor
 * file. program() gives the graph beside them. Files of PyTorch 2.7 and older
 * have another layout and are refused with the reason, as is a file of a schema
 * version this reader does not know.
 */
class MAYAFLUX_API ExportedProgramReader : public TensorReader {
public:
    ExportedProgramReader();
    ExportedProgramReader(const ExportedProgramReader&) = delete;
    ExportedProgramReader& operator=(const ExportedProgramReader&) = delete;
    ~ExportedProgramReader() override;

    /** @brief Register the format, read only, in the TensorFormatRegistry. Chosen by the extension pt2. */
    static void register_with_registry();

    [[nodiscard]] bool can_read(const std::string& filepath) const override;
    bool open(const std::string& filepath, FileReadOptions options = FileReadOptions::ALL) override;
    void close() override;
    [[nodiscard]] bool is_open() const override { return m_open; }
    [[nodiscard]] std::vector<std::string> get_supported_extensions() const override { return { "pt2" }; }

    [[nodiscard]] std::string format_name() const override { return "pt2"; }
    [[nodiscard]] std::vector<Kakshya::TensorSpec> describe() const override;
    [[nodiscard]] std::optional<Kakshya::TensorData> read(std::string_view name) override;

    /** @brief The graph of the open file. Empty when none is open. */
    [[nodiscard]] const ExportedProgram& program() const noexcept { return m_program; }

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
    ExportedProgram m_program;
    bool m_big_endian {};
    bool m_open {};
};

}
