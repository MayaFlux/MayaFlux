#include "ExportedProgram.hpp"

#include "Detail/TensorCodec.hpp"
#include "TensorFormat.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <nlohmann/json.hpp>

#include "Detail/TorchArchive.hpp"

namespace MayaFlux::IO {

namespace {

    using Detail::Malformed;
    using Json = nlohmann::ordered_json;

    constexpr int64_t known_schema = 8;
    constexpr uint64_t max_text_bytes = 1ULL << 30;

    /** Element types by their number in the file. */
    std::optional<Kakshya::TensorDType> dtype_of(int64_t number)
    {
        using Kakshya::TensorDType;
        switch (number) {
        case 1:
            return TensorDType::of<uint8_t>();
        case 2:
            return TensorDType::of<int8_t>();
        case 3:
            return TensorDType::of<int16_t>();
        case 4:
            return TensorDType::of<int32_t>();
        case 5:
            return TensorDType::of<int64_t>();
        case 6:
            return TensorDType::float16();
        case 7:
            return TensorDType::of<float>();
        case 8:
            return TensorDType::of<double>();
        case 12:
            return TensorDType::of<bool>();
        case 13:
            return TensorDType::bfloat16();
        case 28:
            return TensorDType::of<uint16_t>();
        default:
            return std::nullopt;
        }
    }

    /** The one member of a union of the schema. */
    std::pair<std::string, const Json*> choice(const Json& value)
    {
        if (!value.is_object() || value.size() != 1) {
            throw Malformed("a value of the graph is not one of the schema's choices");
        }
        return { value.begin().key(), &value.begin().value() };
    }

    ExportedExtent extent_of(const Json& value)
    {
        const auto [kind, held] = choice(value);
        if (kind == "as_expr" && held->at("hint").is_null()) {
            return { .size = 0, .free = true, .by_values = held->at("expr_str").get<std::string>() };
        }
        const int64_t size = kind == "as_int" ? held->get<int64_t>() : held->at("hint").at("as_int").get<int64_t>();
        if (size < 0) {
            throw Malformed("a tensor has a negative extent");
        }
        const bool free = kind == "as_expr";
        return { .size = static_cast<uint64_t>(size), .free = free, .by_values = {}, .expression = free ? held->at("expr_str").get<std::string>() : std::string {} };
    }

    int64_t fixed_int(const Json& value)
    {
        const auto [kind, held] = choice(value);
        if (kind != "as_int") {
            throw Malformed("a stored tensor has a layout that is not fixed");
        }
        return held->get<int64_t>();
    }

    ExportedInt int_of(const Json& value)
    {
        const auto [kind, held] = choice(value);
        return kind == "as_name" ? ExportedInt { .value = 0, .name = held->get<std::string>() } : ExportedInt { .value = held->get<int64_t>(), .name = {} };
    }

    ExportedName name_of(const Json& value) { return { value.at("name").get<std::string>() }; }

    ExportedArgument argument_of(const Json& value)
    {
        const auto [kind, held] = choice(value);
        if (kind == "as_none") {
            return std::monostate {};
        }
        if (kind == "as_tensor") {
            return name_of(*held);
        }
        if (kind == "as_tensors") {
            std::vector<ExportedName> names;
            std::ranges::transform(*held, std::back_inserter(names), name_of);
            return names;
        }
        if (kind == "as_optional_tensors") {
            std::vector<ExportedName> names;
            for (const auto& item : *held) {
                const auto [which, tensor] = choice(item);
                names.push_back(which == "as_tensor" ? name_of(*tensor) : ExportedName {});
            }
            return names;
        }
        if (kind == "as_bool") {
            return held->get<bool>();
        }
        if (kind == "as_int") {
            return ExportedInt { .value = held->get<int64_t>(), .name = {} };
        }
        if (kind == "as_sym_int") {
            return int_of(*held);
        }
        if (kind == "as_ints") {
            std::vector<ExportedInt> values;
            for (const auto& item : *held) {
                values.push_back({ .value = item.get<int64_t>(), .name = {} });
            }
            return values;
        }
        if (kind == "as_sym_ints") {
            std::vector<ExportedInt> values;
            std::ranges::transform(*held, std::back_inserter(values), int_of);
            return values;
        }
        if (kind == "as_float" && held->is_number()) {
            return held->get<double>();
        }
        if (kind == "as_float" && held->is_string()) {
            const auto name = held->get<std::string>();
            constexpr double endless = std::numeric_limits<double>::infinity();
            if (name == "Infinity" || name == "-Infinity") {
                return name.front() == '-' ? -endless : endless;
            }
            if (name == "NaN") {
                return std::numeric_limits<double>::quiet_NaN();
            }
            return ExportedOther { kind };
        }
        if (kind == "as_floats") {
            return held->get<std::vector<double>>();
        }
        if (kind == "as_string") {
            return held->get<std::string>();
        }
        return ExportedOther { kind };
    }

    /** The last call of a Python stack trace: the file's name, the line and its code. */
    std::string source_of(const Json& metadata)
    {
        const auto trace = metadata.find("stack_trace");
        if (trace == metadata.end() || !trace->is_string()) {
            return {};
        }
        const auto text = trace->get<std::string>();
        const size_t at = text.rfind("File \"");
        if (at == std::string::npos) {
            return {};
        }
        const size_t path = at + 6;
        const size_t closed = text.find('"', path);
        const size_t line = text.find("line ", closed);
        if (closed == std::string::npos || line == std::string::npos) {
            return {};
        }
        const size_t number_end = text.find_first_not_of("0123456789", line + 5);
        std::string code;
        if (const size_t next = text.find('\n', line); next != std::string::npos) {
            const size_t first = text.find_first_not_of(" \n", next);
            if (first != std::string::npos) {
                code = ": " + text.substr(first, text.find('\n', first) - first);
            }
        }
        return std::filesystem::path(text.substr(path, closed - path)).filename().string() + " " + text.substr(line, number_end - line) + code;
    }

    /** The modules of a stack written as key,path,class;key,path,class and so on, a key ending in @n where that is run again. A class has its Python module ahead of it, which PyTorch's mark for no module at all has not. */
    std::vector<ExportedModule> modules_of(const Json& metadata)
    {
        std::vector<ExportedModule> out;
        const auto stack = metadata.find("nn_module_stack");
        if (stack == metadata.end() || !stack->is_string()) {
            return out;
        }
        const auto text = stack->get<std::string>();
        for (const auto part : text | std::views::split(';')) {
            const std::string_view entry(part.begin(), part.end());
            const size_t first = entry.find(',');
            const size_t last = entry.rfind(',');
            if (first == std::string_view::npos || last <= first + 1) {
                continue;
            }
            const auto key = entry.substr(0, first);
            const auto kind = entry.substr(last + 1);
            if (kind.find('.') == std::string_view::npos) {
                continue;
            }
            ExportedModule module { .path = std::string(entry.substr(first + 1, last - first - 1)), .kind = std::string(kind.substr(kind.rfind('.') + 1)) };
            if (const size_t again = key.rfind('@'); again != std::string_view::npos) {
                std::from_chars(key.data() + again + 1, key.data() + key.size(), module.call);
            }
            out.push_back(std::move(module));
        }
        return out;
    }

    ExportedNode node_of(const Json& value)
    {
        constexpr std::string_view aten = "torch.ops.aten.";
        ExportedNode node;
        node.target = value.at("target").get<std::string>();
        if (node.target.starts_with(aten)) {
            node.target.erase(0, aten.size());
        }
        for (const auto& input : value.at("inputs")) {
            node.arguments.emplace_back(input.at("name").get<std::string>(), argument_of(input.at("arg")));
        }
        for (const auto& output : value.at("outputs")) {
            const auto [kind, held] = choice(output);
            if (kind == "as_tensor") {
                node.results.push_back(name_of(*held).name);
            } else if (kind == "as_tensors") {
                for (const auto& item : *held) {
                    node.results.push_back(name_of(item).name);
                }
            } else if (kind == "as_sym_int") {
                node.results.push_back(int_of(*held).name);
            } else {
                node.results.emplace_back();
            }
        }
        if (const auto metadata = value.find("metadata"); metadata != value.end()) {
            node.source = source_of(*metadata);
            node.modules = modules_of(*metadata);
        }
        return node;
    }

    std::string tensor_argument(const Json& value, std::string_view what)
    {
        const auto [kind, held] = choice(value);
        if (kind != "as_tensor") {
            throw Malformed("the model has an " + std::string(what) + " that is not a tensor");
        }
        return name_of(*held).name;
    }

    /** Calls @p rename on the name of every tensor and number a call is given. */
    template <typename Rename>
    void rename_arguments(ExportedNode& node, const Rename& rename)
    {
        const auto each = [&](auto& argument) {
            using Held = std::remove_cvref_t<decltype(argument)>;
            if constexpr (std::same_as<Held, ExportedName> || std::same_as<Held, ExportedInt>) {
                rename(argument.name);
            } else if constexpr (std::same_as<Held, std::vector<ExportedName>> || std::same_as<Held, std::vector<ExportedInt>>) {
                std::ranges::for_each(argument, [&](auto& one) { rename(one.name); });
            }
        };
        for (auto& [name, argument] : node.arguments) {
            std::visit(each, argument);
        }
    }

    void add_tensors(const Json& graph, const std::string& prefix, ExportedProgram& program)
    {
        for (const auto& [name, meta] : graph.at("tensor_values").items()) {
            std::vector<ExportedExtent> shape;
            std::ranges::transform(meta.at("sizes"), std::back_inserter(shape), extent_of);
            program.shapes.emplace(prefix + name, std::move(shape));
            if (const auto dtype = dtype_of(meta.at("dtype").get<int64_t>())) {
                program.dtypes.emplace(prefix + name, *dtype);
            }
        }
    }

    /**
     * Adds the calls of a graph. One that runs a graph of its own with gradients on or off gives the calls of that one:
     * what it is given and gives keeps the name it has outside, and every other name is put behind that of the inner graph.
     */
    void add_calls(const Json& graph, const std::string& prefix, const std::unordered_map<std::string, std::string>& known, ExportedProgram& program)
    {
        const auto outside = [&](std::string& name) {
            if (name.empty()) {
                return;
            }
            const auto found = known.find(name);
            name = found != known.end() ? found->second : prefix + name;
        };
        for (const auto& value : graph.at("nodes")) {
            if (value.at("target") != "torch.ops.higher_order.wrap_with_set_grad_enabled") {
                auto node = node_of(value);
                rename_arguments(node, outside);
                std::ranges::for_each(node.results, outside);
                program.nodes.push_back(std::move(node));
                continue;
            }
            const auto& given = value.at("inputs");
            const auto& called = given.at(1).at("arg").at("as_graph");
            const auto& inner = called.at("graph");
            const std::string inside = prefix + called.at("name").get<std::string>() + ".";
            auto names = node_of(value).results;
            std::ranges::for_each(names, outside);

            std::unordered_map<std::string, std::string> through;
            for (size_t i = 0; i < inner.at("inputs").size(); ++i) {
                std::string name = tensor_argument(given.at(i + 2).at("arg"), "argument");
                outside(name);
                through.emplace(tensor_argument(inner.at("inputs").at(i), "argument"), std::move(name));
            }
            std::vector<ExportedNode> again;
            for (size_t i = 0; i < inner.at("outputs").size(); ++i) {
                const std::string name = tensor_argument(inner.at("outputs").at(i), "result");
                if (const auto [at, added] = through.emplace(name, names.at(i)); !added) {
                    again.push_back({ .target = "alias.default", .arguments = { { "self", ExportedName { at->second } } }, .results = { names.at(i) }, .source = {} });
                }
            }
            add_tensors(inner, inside, program);
            add_calls(inner, inside, through, program);
            std::ranges::move(again, std::back_inserter(program.nodes));
        }
    }

    ExportedProgram program_of(const Json& file)
    {
        ExportedProgram program;
        program.torch_version = file.value("torch_version", std::string {});
        const auto major = file.at("schema_version").at("major").get<int64_t>();
        if (major != known_schema) {
            throw Malformed("schema version " + std::to_string(major) + " of PyTorch " + program.torch_version
                + " is not the " + std::to_string(known_schema) + " this reader knows");
        }
        if (const auto guards = file.find("guards_code"); guards != file.end()) {
            program.holds_example = std::ranges::any_of(*guards,
                [](const Json& guard) { return guard.get<std::string>().find("==") != std::string::npos; });
        }

        const auto& module = file.at("graph_module");
        const auto& graph = module.at("graph");
        add_tensors(graph, {}, program);
        add_calls(graph, {}, {}, program);

        const auto& signature = module.at("signature");
        for (const auto& input : signature.at("input_specs")) {
            const auto [kind, held] = choice(input);
            if (kind == "user_input") {
                program.inputs.push_back(tensor_argument(held->at("arg"), "input"));
            } else if (kind == "parameter") {
                program.stored.push_back({ name_of(held->at("arg")).name, held->at("parameter_name").get<std::string>() });
            } else if (kind == "buffer") {
                program.stored.push_back({ name_of(held->at("arg")).name, held->at("buffer_name").get<std::string>() });
            } else if (kind == "tensor_constant") {
                program.stored.push_back({ name_of(held->at("arg")).name, held->at("tensor_constant_name").get<std::string>() });
            } else {
                throw Malformed("the model takes a " + kind + ", which this reader does not carry");
            }
        }
        for (const auto& output : signature.at("output_specs")) {
            const auto [kind, held] = choice(output);
            if (kind == "user_output") {
                program.outputs.push_back(tensor_argument(held->at("arg"), "output"));
            } else if (kind == "buffer_mutation") {
                program.written.push_back({ name_of(held->at("arg")).name, held->at("buffer_name").get<std::string>() });
            } else {
                throw Malformed("the model gives a " + kind + ", which this reader does not carry");
            }
        }
        return program;
    }

}

ExportedProgramReader::ExportedProgramReader() = default;

ExportedProgramReader::~ExportedProgramReader()
{
    close();
}

void ExportedProgramReader::register_with_registry()
{
    TensorFormatRegistry::instance().register_format(TensorFormat {
        .name = "pt2",
        .extensions = { "pt2" },
        .probe = {},
        .make_reader = []() -> std::unique_ptr<TensorReader> { return std::make_unique<ExportedProgramReader>(); },
        .make_writer = {} });

    MF_INFO(Journal::Component::IO, Journal::Context::Init, "ExportedProgramReader registered for: pt2");
}

bool ExportedProgramReader::can_read(const std::string& filepath) const
{
    return Detail::lower_extension(resolve_path(filepath)) == "pt2";
}

bool ExportedProgramReader::reject(std::string reason)
{
    close();
    return fail("'" + m_path + "': " + std::move(reason));
}

void ExportedProgramReader::close()
{
    m_archive.reset();
    m_entries.clear();
    m_program = {};
    m_big_endian = false;
    m_open = false;
}

bool ExportedProgramReader::open(const std::string& filepath, FileReadOptions)
{
    close();
    m_path = resolve_path(filepath);
    if (!Detail::read_file_head(m_path, 2)) {
        return reject("cannot be opened");
    }
    m_archive = std::make_unique<Detail::TorchArchive>();
    auto& zip = m_archive->zip;
    if (!mz_zip_reader_init_file(&zip, m_path.c_str(), 0)) {
        return reject("is not a zip archive: " + std::string(mz_zip_get_error_string(mz_zip_get_last_error(&zip))));
    }
    m_archive->active = true;

    try {
        std::unordered_map<std::string, mz_uint> named;
        std::vector<std::string> models;
        bool older = false;
        const mz_uint count = mz_zip_reader_get_num_files(&zip);
        for (mz_uint i = 0; i < count; ++i) {
            const auto stat = Detail::stat_of(zip, i);
            const std::string_view path = stat.m_filename;
            older = older || path.ends_with("serialized_exported_program.json");
            const size_t root = path.find('/');
            if (root == std::string_view::npos) {
                continue;
            }
            const std::string inner(path.substr(root + 1));
            named.emplace(inner, i);
            if (inner.starts_with("models/") && inner.ends_with(".json")) {
                models.push_back(inner);
            }
        }
        if (models.size() != 1) {
            return reject(older ? "was saved by PyTorch 2.7 or older; load it and save it again with a current PyTorch"
                    : models.empty() ? "holds no exported model"
                                     : "holds " + std::to_string(models.size()) + " models, and this reader takes one");
        }

        const auto text = [&](const std::string& path) {
            const auto found = named.find(path);
            if (found == named.end()) {
                throw Malformed("'" + path + "' is missing from the archive");
            }
            const uint64_t size = Detail::stat_of(zip, found->second).m_uncomp_size;
            if (size > max_text_bytes) {
                throw Malformed("'" + path + "' is larger than this reader accepts");
            }
            const auto bytes = Detail::read_entry(zip, found->second, 0, size);
            return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        };

        if (named.contains("byteorder")) {
            m_big_endian = text("byteorder").starts_with("big");
        }
        m_program = program_of(Json::parse(text(models.front())));

        const std::string model = std::filesystem::path(models.front()).stem().string();
        for (const std::string folder : { "weights", "constants" }) {
            const std::string base = "data/" + folder + "/";
            const auto listed = Json::parse(text(base + model + "_" + folder + "_config.json"));
            for (const auto& [name, payload] : listed.at("config").items()) {
                const auto& meta = payload.at("tensor_meta");
                const auto dtype = meta.is_object() ? dtype_of(meta.at("dtype").get<int64_t>()) : std::nullopt;
                if (payload.at("use_pickle").get<bool>() || !dtype) {
                    MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                        "ExportedProgramReader: skipping '{}' in '{}', which is not stored as plain numbers", name, m_path);
                    continue;
                }
                std::vector<uint64_t> shape;
                std::vector<int64_t> strides;
                for (const auto& size : meta.at("sizes")) {
                    shape.push_back(extent_of(size).size);
                }
                std::ranges::transform(meta.at("strides"), std::back_inserter(strides), fixed_int);
                const auto file = named.find(base + payload.at("path_name").get<std::string>());
                if (file == named.end()) {
                    throw Malformed("the values of tensor '" + name + "' are missing from the archive");
                }

                Entry entry { .spec = Kakshya::TensorSpec::contiguous(*dtype, std::move(shape), name), .strides = std::move(strides),
                    .storage_offset = static_cast<uint64_t>(fixed_int(meta.at("storage_offset"))), .index = file->second };
                auto addressed = entry.spec;
                addressed.strides = entry.strides;
                addressed.byte_offset = entry.storage_offset * dtype->element_bytes();
                if (const auto why = addressed.diagnose(); !why.empty()) {
                    throw Malformed(why);
                }
                const auto range = addressed.byte_range();
                if (!range || range->second > Detail::stat_of(zip, file->second).m_uncomp_size) {
                    throw Malformed("tensor '" + name + "' reaches past the end of its storage");
                }
                m_entries.push_back(std::move(entry));
            }
        }
    } catch (const Malformed& problem) {
        return reject(problem.what());
    } catch (const nlohmann::json::exception& problem) {
        return reject("its graph is not what PyTorch writes: " + std::string(problem.what()));
    }

    m_open = true;
    m_last_error.clear();
    return true;
}

std::vector<Kakshya::TensorSpec> ExportedProgramReader::describe() const
{
    std::vector<Kakshya::TensorSpec> specs;
    specs.reserve(m_entries.size());
    std::ranges::transform(m_entries, std::back_inserter(specs), &Entry::spec);
    return specs;
}

std::optional<Kakshya::TensorData> ExportedProgramReader::read(std::string_view name)
{
    if (!m_open) {
        fail("no file is open");
        return std::nullopt;
    }
    const auto entry = std::ranges::find_if(m_entries, [name](const Entry& e) { return e.spec.name == name; });
    if (entry == m_entries.end()) {
        fail("no tensor named '" + std::string(name) + "'");
        return std::nullopt;
    }
    std::string why;
    auto tensor = Detail::read_view(m_archive->zip, entry->index, entry->spec, entry->strides, entry->storage_offset, m_big_endian, why);
    if (!tensor) {
        fail("tensor '" + std::string(name) + "' " + why);
    }
    return tensor;
}

}
