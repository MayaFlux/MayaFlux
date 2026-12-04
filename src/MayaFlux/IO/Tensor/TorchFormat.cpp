#include "TorchFormat.hpp"

#include "Detail/TensorCodec.hpp"
#include "TensorFormat.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include "miniz.h"

#include <charconv>

namespace MayaFlux::IO {

namespace Detail {

    struct TorchArchive {
        mz_zip_archive zip {};
        bool active {};

        ~TorchArchive()
        {
            if (active) {
                mz_zip_reader_end(&zip);
            }
        }
    };

}

namespace {

    constexpr uint64_t max_pickle_bytes = 1ULL << 30;
    constexpr size_t max_depth = 256;
    constexpr size_t max_visits = 1U << 22;
    constexpr std::string_view pickle_name = "data.pkl";

    /** @brief A malformed archive or pickle; open() turns it into the reason it refuses the file. */
    struct Malformed : std::runtime_error {
        using std::runtime_error::runtime_error;
    };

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

    bool is_pickle_entry(std::string_view name)
    {
        return name == pickle_name || (name.ends_with(pickle_name) && name[name.size() - pickle_name.size() - 1] == '/');
    }

    mz_zip_archive_file_stat stat_of(mz_zip_archive& zip, mz_uint index)
    {
        mz_zip_archive_file_stat stat {};
        if (!mz_zip_reader_file_stat(&zip, index, &stat)) {
            throw Malformed("an archive entry cannot be described");
        }
        return stat;
    }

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

    /**
     * @brief Bytes begin to begin + size of an archive entry, stored or compressed.
     *
     * A stored entry, which is what torch.save writes, is read in place at its
     * offset in the file. A compressed one is inflated from its start.
     *
     * @throws Malformed When the entry cannot be opened, is encrypted, or ends before begin + size.
     */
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
    namespace opcode {
        constexpr uint8_t MARK = '(';
        constexpr uint8_t STOP = '.';
        constexpr uint8_t POP = '0';
        constexpr uint8_t POP_MARK = '1';
        constexpr uint8_t DUP = '2';
        constexpr uint8_t FLOAT = 'F';
        constexpr uint8_t INT = 'I';
        constexpr uint8_t BININT = 'J';
        constexpr uint8_t BININT1 = 'K';
        constexpr uint8_t LONG = 'L';
        constexpr uint8_t BININT2 = 'M';
        constexpr uint8_t NONE = 'N';
        constexpr uint8_t PERSID = 'P';
        constexpr uint8_t BINPERSID = 'Q';
        constexpr uint8_t REDUCE = 'R';
        constexpr uint8_t STRING = 'S';
        constexpr uint8_t BINSTRING = 'T';
        constexpr uint8_t SHORT_BINSTRING = 'U';
        constexpr uint8_t UNICODE = 'V';
        constexpr uint8_t BINUNICODE = 'X';
        constexpr uint8_t APPEND = 'a';
        constexpr uint8_t BUILD = 'b';
        constexpr uint8_t GLOBAL = 'c';
        constexpr uint8_t DICT = 'd';
        constexpr uint8_t EMPTY_DICT = '}';
        constexpr uint8_t APPENDS = 'e';
        constexpr uint8_t GET = 'g';
        constexpr uint8_t BINGET = 'h';
        constexpr uint8_t INST = 'i';
        constexpr uint8_t LONG_BINGET = 'j';
        constexpr uint8_t LIST = 'l';
        constexpr uint8_t EMPTY_LIST = ']';
        constexpr uint8_t OBJ = 'o';
        constexpr uint8_t PUT = 'p';
        constexpr uint8_t BINPUT = 'q';
        constexpr uint8_t LONG_BINPUT = 'r';
        constexpr uint8_t SETITEM = 's';
        constexpr uint8_t TUPLE = 't';
        constexpr uint8_t EMPTY_TUPLE = ')';
        constexpr uint8_t SETITEMS = 'u';
        constexpr uint8_t BINFLOAT = 'G';
        constexpr uint8_t BINBYTES = 'B';
        constexpr uint8_t SHORT_BINBYTES = 'C';
        constexpr uint8_t PROTO = 0x80;
        constexpr uint8_t NEWOBJ = 0x81;
        constexpr uint8_t TUPLE1 = 0x85;
        constexpr uint8_t TUPLE2 = 0x86;
        constexpr uint8_t TUPLE3 = 0x87;
        constexpr uint8_t NEWTRUE = 0x88;
        constexpr uint8_t NEWFALSE = 0x89;
        constexpr uint8_t LONG1 = 0x8a;
        constexpr uint8_t LONG4 = 0x8b;
        constexpr uint8_t SHORT_BINUNICODE = 0x8c;
        constexpr uint8_t BINUNICODE8 = 0x8d;
        constexpr uint8_t BINBYTES8 = 0x8e;
        constexpr uint8_t EMPTY_SET = 0x8f;
        constexpr uint8_t ADDITEMS = 0x90;
        constexpr uint8_t FROZENSET = 0x91;
        constexpr uint8_t NEWOBJ_EX = 0x92;
        constexpr uint8_t STACK_GLOBAL = 0x93;
        constexpr uint8_t MEMOIZE = 0x94;
        constexpr uint8_t FRAME = 0x95;
        constexpr uint8_t BYTEARRAY8 = 0x96;
    }

    enum class Kind : uint8_t {
        None,
        Bool,
        Int,
        Float,
        String,
        Bytes,
        List,
        Tuple,
        Dict,
        Global,
        Storage,
        Tensor,
        Opaque,
        Unsupported
    };

    struct Storage {
        std::string key;
        Kakshya::TensorDType dtype;
        uint64_t numel {};
        std::string unsupported;
    };

    struct TensorView {
        Storage storage;
        uint64_t offset {};
        std::vector<uint64_t> shape;
        std::vector<int64_t> strides;
    };

    struct Value;
    using Ref = std::shared_ptr<Value>;

    struct Value {
        Kind kind { Kind::None };
        int64_t integer {};
        double real {};
        std::string text;
        std::vector<Ref> items;
        std::vector<std::pair<Ref, Ref>> entries;
        std::optional<Storage> storage;
        std::optional<TensorView> tensor;
    };

    Ref make(Kind kind)
    {
        auto value = std::make_shared<Value>();
        value->kind = kind;
        return value;
    }

    Ref make_text(Kind kind, std::string text)
    {
        auto value = make(kind);
        value->text = std::move(text);
        return value;
    }

    Ref make_int(int64_t integer)
    {
        auto value = make(Kind::Int);
        value->integer = integer;
        return value;
    }

    Ref make_bool(bool truth)
    {
        auto value = make(Kind::Bool);
        value->integer = truth ? 1 : 0;
        return value;
    }

    std::optional<Kakshya::TensorDType> storage_dtype(std::string_view global)
    {
        using Kakshya::TensorDType;
        static const std::array<std::pair<std::string_view, TensorDType>, 14> table { {
            { "torch DoubleStorage", TensorDType::of<double>() },
            { "torch FloatStorage", TensorDType::of<float>() },
            { "torch HalfStorage", TensorDType::float16() },
            { "torch BFloat16Storage", TensorDType::bfloat16() },
            { "torch LongStorage", TensorDType::of<int64_t>() },
            { "torch IntStorage", TensorDType::of<int32_t>() },
            { "torch ShortStorage", TensorDType::of<int16_t>() },
            { "torch CharStorage", TensorDType::of<int8_t>() },
            { "torch ByteStorage", TensorDType::of<uint8_t>() },
            { "torch BoolStorage", TensorDType::of<bool>() },
            { "torch ComplexFloatStorage", TensorDType::of<std::complex<float>>() },
            { "torch ComplexDoubleStorage", TensorDType::of<std::complex<double>>() },
            { "torch UntypedStorage", TensorDType::of<uint8_t>() },
            { "torch.storage UntypedStorage", TensorDType::of<uint8_t>() },
        } };
        for (const auto& [name, dtype] : table) {
            if (name == global) {
                return dtype;
            }
        }
        return std::nullopt;
    }

    /** @brief The element type a torch.dtype names, as _rebuild_tensor_v3 records it beside untyped storage. */
    std::optional<Kakshya::TensorDType> element_dtype(std::string_view global)
    {
        using Kakshya::TensorDType;
        using Kind = Kakshya::TensorDTypeKind;
        static const std::array<std::pair<std::string_view, TensorDType>, 22> table { {
            { "torch float64", TensorDType::of<double>() },
            { "torch float32", TensorDType::of<float>() },
            { "torch float16", TensorDType::float16() },
            { "torch bfloat16", TensorDType::bfloat16() },
            { "torch int64", TensorDType::of<int64_t>() },
            { "torch int32", TensorDType::of<int32_t>() },
            { "torch int16", TensorDType::of<int16_t>() },
            { "torch int8", TensorDType::of<int8_t>() },
            { "torch uint64", TensorDType::of<uint64_t>() },
            { "torch uint32", TensorDType::of<uint32_t>() },
            { "torch uint16", TensorDType::of<uint16_t>() },
            { "torch uint8", TensorDType::of<uint8_t>() },
            { "torch bool", TensorDType::of<bool>() },
            { "torch complex32", { .kind = Kind::COMPLEX, .bits = 32, .lanes = 1 } },
            { "torch complex64", TensorDType::of<std::complex<float>>() },
            { "torch complex128", TensorDType::of<std::complex<double>>() },
            { "torch float8_e4m3fn", { .kind = Kind::FLOAT8_E4M3FN, .bits = 8, .lanes = 1 } },
            { "torch float8_e4m3fnuz", { .kind = Kind::FLOAT8_E4M3FNUZ, .bits = 8, .lanes = 1 } },
            { "torch float8_e4m3b11fnuz", { .kind = Kind::FLOAT8_E4M3B11FNUZ, .bits = 8, .lanes = 1 } },
            { "torch float8_e5m2", { .kind = Kind::FLOAT8_E5M2, .bits = 8, .lanes = 1 } },
            { "torch float8_e5m2fnuz", { .kind = Kind::FLOAT8_E5M2FNUZ, .bits = 8, .lanes = 1 } },
            { "torch float8_e8m0fnu", { .kind = Kind::FLOAT8_E8M0FNU, .bits = 8, .lanes = 1 } },
        } };
        for (const auto& [name, dtype] : table) {
            if (name == global) {
                return dtype;
            }
        }
        return std::nullopt;
    }

    Ref make_unsupported(std::string reason)
    {
        return make_text(Kind::Unsupported, std::move(reason));
    }

    /** @brief The readable form of a global recorded as "module name". */
    std::string dotted(std::string global)
    {
        std::ranges::replace(global, ' ', '.');
        return global;
    }

    int64_t as_int(const Ref& value, std::string_view what)
    {
        if (!value || (value->kind != Kind::Int && value->kind != Kind::Bool)) {
            throw Malformed(std::string(what) + " is not an integer");
        }
        return value->integer;
    }

    const std::vector<Ref>& as_sequence(const Ref& value, std::string_view what)
    {
        if (!value || (value->kind != Kind::Tuple && value->kind != Kind::List)) {
            throw Malformed(std::string(what) + " is not a tuple");
        }
        return value->items;
    }

    /**
     * @class Unpickler
     * @brief A pickle machine that only builds values.
     *
     * Globals stay names. Calling one is understood for the few that torch.save
     * uses to describe tensors and containers, and gives an opaque value for
     * anything else, so nothing named in the pickle is ever imported or run.
     */
    class Unpickler {
    public:
        explicit Unpickler(std::span<const std::byte> data)
            : m_data(data)
        {
        }

        Ref run()
        {
            while (true) {
                const auto op = static_cast<uint8_t>(byte());
                if (op == opcode::STOP) {
                    return pop();
                }
                step(op);
            }
        }

    private:
        std::span<const std::byte> m_data;
        size_t m_pos {};
        std::vector<Ref> m_stack;
        std::vector<size_t> m_marks;
        std::unordered_map<uint64_t, Ref> m_memo;

        std::byte byte()
        {
            if (m_pos >= m_data.size()) {
                throw Malformed("data.pkl ends before its STOP");
            }
            return m_data[m_pos++];
        }

        uint64_t unsigned_le(size_t width)
        {
            if (m_data.size() - m_pos < width) {
                throw Malformed("data.pkl ends inside an argument");
            }
            const uint64_t value = little(m_data, m_pos, width);
            m_pos += width;
            return value;
        }

        std::string raw(uint64_t length)
        {
            if (m_data.size() - m_pos < length) {
                throw Malformed("data.pkl ends inside a string");
            }
            std::string text(reinterpret_cast<const char*>(m_data.data() + m_pos), static_cast<size_t>(length));
            m_pos += static_cast<size_t>(length);
            return text;
        }

        std::string line()
        {
            std::string text;
            while (true) {
                const auto c = static_cast<char>(byte());
                if (c == '\n') {
                    return text;
                }
                text.push_back(c);
            }
        }

        static int64_t parse_integer(std::string text)
        {
            while (!text.empty() && (text.back() == 'L' || text.back() == '\r')) {
                text.pop_back();
            }
            int64_t value {};
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc {} || end != text.data() + text.size()) {
                throw Malformed("data.pkl holds an integer that is not a 64-bit number: " + text);
            }
            return value;
        }

        void push(Ref value) { m_stack.push_back(std::move(value)); }

        Ref pop()
        {
            if (m_stack.empty() || (!m_marks.empty() && m_stack.size() == m_marks.back())) {
                throw Malformed("data.pkl pops an empty stack");
            }
            Ref value = std::move(m_stack.back());
            m_stack.pop_back();
            return value;
        }

        Ref& top()
        {
            if (m_stack.empty()) {
                throw Malformed("data.pkl reads an empty stack");
            }
            return m_stack.back();
        }

        std::vector<Ref> pop_mark()
        {
            if (m_marks.empty() || m_marks.back() > m_stack.size()) {
                throw Malformed("data.pkl closes a mark it never opened");
            }
            const size_t mark = m_marks.back();
            m_marks.pop_back();
            std::vector<Ref> items(std::make_move_iterator(m_stack.begin() + static_cast<std::ptrdiff_t>(mark)),
                std::make_move_iterator(m_stack.end()));
            m_stack.resize(mark);
            return items;
        }

        Ref fetch(uint64_t index)
        {
            const auto found = m_memo.find(index);
            if (found == m_memo.end()) {
                throw Malformed("data.pkl reads memo slot " + std::to_string(index) + " before writing it");
            }
            return found->second;
        }

        static Ref tuple(std::vector<Ref> items)
        {
            auto value = make(Kind::Tuple);
            value->items = std::move(items);
            return value;
        }

        static void set_items(const Ref& target, std::vector<Ref> pairs)
        {
            if (pairs.size() % 2 != 0) {
                throw Malformed("data.pkl sets a key without a value");
            }
            if (target->kind != Kind::Dict && target->kind != Kind::Opaque) {
                return;
            }
            for (size_t i = 0; i < pairs.size(); i += 2) {
                target->entries.emplace_back(std::move(pairs[i]), std::move(pairs[i + 1]));
            }
        }

        static void append_items(const Ref& target, std::vector<Ref> items)
        {
            if (target->kind == Kind::List) {
                std::ranges::move(items, std::back_inserter(target->items));
            } else if (target->kind == Kind::Opaque) {
                for (auto& item : items) {
                    target->entries.emplace_back(make_int(static_cast<int64_t>(target->entries.size())), std::move(item));
                }
            }
        }

        static Ref persistent(const Ref& id)
        {
            const auto& fields = as_sequence(id, "a persistent id");
            if (fields.size() < 5 || !fields[0] || fields[0]->kind != Kind::String || fields[0]->text != "storage") {
                throw Malformed("data.pkl names a persistent object that is not a tensor storage");
            }
            if (!fields[1] || fields[1]->kind != Kind::Global || !fields[2] || fields[2]->kind != Kind::String) {
                throw Malformed("a storage record lacks its type or key");
            }
            const auto dtype = storage_dtype(fields[1]->text);
            const int64_t numel = as_int(fields[4], "a storage size");
            if (numel < 0) {
                throw Malformed("a storage has a negative size");
            }
            auto value = make(Kind::Storage);
            value->storage = Storage {
                .key = fields[2]->text,
                .dtype = dtype.value_or(Kakshya::TensorDType::of<uint8_t>()),
                .numel = static_cast<uint64_t>(numel),
                .unsupported = dtype ? std::string {} : "storage type " + dotted(fields[1]->text) + " is not supported",
            };
            return value;
        }

        static Ref rebuild_tensor(const std::vector<Ref>& args)
        {
            if (args.size() < 4 || !args[0] || args[0]->kind != Kind::Storage) {
                throw Malformed("a tensor record lacks its storage, offset, size or stride");
            }
            if (!args[0]->storage->unsupported.empty()) {
                return make_unsupported(args[0]->storage->unsupported);
            }
            TensorView view { .storage = *args[0]->storage };
            const int64_t offset = as_int(args[1], "a storage offset");
            if (offset < 0) {
                throw Malformed("a tensor has a negative storage offset");
            }
            view.offset = static_cast<uint64_t>(offset);
            for (const auto& extent : as_sequence(args[2], "a tensor size")) {
                const int64_t size = as_int(extent, "a tensor extent");
                if (size < 0) {
                    throw Malformed("a tensor has a negative extent");
                }
                view.shape.push_back(static_cast<uint64_t>(size));
            }
            for (const auto& stride : as_sequence(args[3], "a tensor stride")) {
                view.strides.push_back(as_int(stride, "a tensor stride"));
            }
            if (view.strides.size() != view.shape.size()) {
                throw Malformed("a tensor's size and stride differ in rank");
            }
            auto value = make(Kind::Tensor);
            value->tensor = std::move(view);
            return value;
        }

        /**
         * @brief Why the metadata of a tensor record means its stored bytes are not its values.
         * @return Empty when they are.
         */
        static std::string pending_bits(const std::vector<Ref>& args, size_t index)
        {
            if (index >= args.size() || !args[index] || args[index]->kind != Kind::Dict) {
                return {};
            }
            for (const auto& [key, flag] : args[index]->entries) {
                if (!key || !flag || flag->integer == 0) {
                    continue;
                }
                if (key->text == "conj") {
                    return "it has the conjugate bit set; save it after resolve_conj()";
                }
                if (key->text == "neg") {
                    return "it has the negative bit set; save it after resolve_neg()";
                }
            }
            return {};
        }

        static Ref rebuild_typed(const std::vector<Ref>& args)
        {
            if (args.size() < 7 || !args[0] || args[0]->kind != Kind::Storage || !args[6] || args[6]->kind != Kind::Global) {
                throw Malformed("a tensor record lacks its storage or element type");
            }
            const auto dtype = element_dtype(args[6]->text);
            if (!dtype) {
                return make_unsupported("element type " + dotted(args[6]->text) + " is not supported");
            }
            if (auto reason = pending_bits(args, 7); !reason.empty()) {
                return make_unsupported(std::move(reason));
            }
            Ref value = rebuild_tensor(args);
            if (value->kind == Kind::Tensor) {
                value->tensor->storage.dtype = *dtype;
            }
            return value;
        }

        static Ref call(const Ref& callable, const Ref& arguments)
        {
            if (!callable || callable->kind != Kind::Global) {
                return make(Kind::Opaque);
            }
            std::string name = callable->text;
            if (constexpr std::string_view python2 = "__builtin__ "; name.starts_with(python2)) {
                name.replace(0, python2.size(), "builtins ");
            }
            static const std::vector<Ref> no_arguments;
            const auto& args = arguments && (arguments->kind == Kind::Tuple || arguments->kind == Kind::List)
                ? arguments->items
                : no_arguments;

            if (name == "collections OrderedDict" || name == "builtins dict") {
                auto dict = make(Kind::Dict);
                if (!args.empty() && args[0] && (args[0]->kind == Kind::List || args[0]->kind == Kind::Tuple)) {
                    for (const auto& pair : args[0]->items) {
                        if (pair && pair->kind == Kind::Tuple && pair->items.size() == 2) {
                            dict->entries.emplace_back(pair->items[0], pair->items[1]);
                        }
                    }
                }
                return dict;
            }
            if (name == "torch._utils _rebuild_tensor_v2" || name == "torch._utils _rebuild_tensor") {
                if (auto reason = pending_bits(args, 6); !reason.empty()) {
                    return make_unsupported(std::move(reason));
                }
                return rebuild_tensor(args);
            }
            if (name == "torch._utils _rebuild_tensor_v3") {
                return rebuild_typed(args);
            }
            if (name == "torch._utils _rebuild_parameter" || name == "torch._utils _rebuild_parameter_with_state") {
                return args.empty() ? make(Kind::Opaque) : args[0];
            }
            if (name == "torch._tensor _rebuild_from_type_v2" && args.size() >= 3) {
                return call(args[0], args[2]);
            }
            if (name == "torch Size" || name == "builtins tuple" || name == "builtins list"
                || name == "builtins set" || name == "builtins frozenset") {
                auto sequence = make(name == "builtins list" ? Kind::List : Kind::Tuple);
                if (!args.empty() && args[0]) {
                    sequence->items = args[0]->items;
                }
                return sequence;
            }
            const bool rebuilds = name.starts_with("torch._utils _rebuild") || name.starts_with("torch._tensor _rebuild");
            const bool given_tensor = std::ranges::any_of(args, [](const Ref& argument) {
                return argument && (argument->kind == Kind::Tensor || argument->kind == Kind::Unsupported);
            });
            if (rebuilds || given_tensor) {
                return make_unsupported(dotted(name) + " is not supported");
            }
            return make(Kind::Opaque);
        }

        void step(uint8_t op)
        {
            switch (op) {
            case opcode::PROTO:
                static_cast<void>(byte());
                break;
            case opcode::FRAME:
                static_cast<void>(unsigned_le(8));
                break;
            case opcode::MARK:
                m_marks.push_back(m_stack.size());
                break;
            case opcode::POP:
                static_cast<void>(pop());
                break;
            case opcode::POP_MARK:
                static_cast<void>(pop_mark());
                break;
            case opcode::DUP:
                push(top());
                break;
            case opcode::NONE:
                push(make(Kind::None));
                break;
            case opcode::NEWTRUE:
            case opcode::NEWFALSE:
                push(make_bool(op == opcode::NEWTRUE));
                break;
            case opcode::BININT:
                push(make_int(static_cast<int32_t>(unsigned_le(4))));
                break;
            case opcode::BININT1:
                push(make_int(static_cast<int64_t>(unsigned_le(1))));
                break;
            case opcode::BININT2:
                push(make_int(static_cast<int64_t>(unsigned_le(2))));
                break;
            case opcode::LONG1:
            case opcode::LONG4: {
                const uint64_t length = unsigned_le(op == opcode::LONG1 ? 1 : 4);
                if (length > 8) {
                    static_cast<void>(raw(length));
                    push(make(Kind::Opaque));
                    break;
                }
                uint64_t bits = length == 0 ? 0 : unsigned_le(static_cast<size_t>(length));
                if (length > 0 && length < 8 && (bits >> (8 * length - 1)) & 1U) {
                    bits |= ~0ULL << (8 * length);
                }
                push(make_int(static_cast<int64_t>(bits)));
                break;
            }
            case opcode::INT: {
                const std::string text = line();
                if (text == "01" || text == "00") {
                    push(make_bool(text == "01"));
                } else {
                    push(make_int(parse_integer(text)));
                }
                break;
            }
            case opcode::LONG:
                push(make_int(parse_integer(line())));
                break;
            case opcode::BINFLOAT: {
                uint64_t bits = 0;
                for (int i = 0; i < 8; ++i) {
                    bits = (bits << 8) | std::to_integer<uint8_t>(byte());
                }
                auto value = make(Kind::Float);
                value->real = std::bit_cast<double>(bits);
                push(value);
                break;
            }
            case opcode::FLOAT: {
                auto value = make(Kind::Float);
                const std::string text = line();
                std::from_chars(text.data(), text.data() + text.size(), value->real);
                push(value);
                break;
            }
            case opcode::BINUNICODE:
            case opcode::BINSTRING:
                push(make_text(Kind::String, raw(unsigned_le(4))));
                break;
            case opcode::SHORT_BINUNICODE:
            case opcode::SHORT_BINSTRING:
                push(make_text(Kind::String, raw(unsigned_le(1))));
                break;
            case opcode::BINUNICODE8:
                push(make_text(Kind::String, raw(unsigned_le(8))));
                break;
            case opcode::UNICODE:
                push(make_text(Kind::String, line()));
                break;
            case opcode::STRING: {
                std::string text = line();
                if (text.size() >= 2 && (text.front() == '\'' || text.front() == '"')) {
                    text = text.substr(1, text.size() - 2);
                }
                push(make_text(Kind::String, std::move(text)));
                break;
            }
            case opcode::BINBYTES:
                push(make_text(Kind::Bytes, raw(unsigned_le(4))));
                break;
            case opcode::SHORT_BINBYTES:
                push(make_text(Kind::Bytes, raw(unsigned_le(1))));
                break;
            case opcode::BINBYTES8:
            case opcode::BYTEARRAY8:
                push(make_text(Kind::Bytes, raw(unsigned_le(8))));
                break;
            case opcode::EMPTY_TUPLE:
                push(tuple({}));
                break;
            case opcode::TUPLE:
                push(tuple(pop_mark()));
                break;
            case opcode::TUPLE1:
            case opcode::TUPLE2:
            case opcode::TUPLE3: {
                std::vector<Ref> items(static_cast<size_t>(op - opcode::TUPLE1 + 1));
                for (auto it = items.rbegin(); it != items.rend(); ++it) {
                    *it = pop();
                }
                push(tuple(std::move(items)));
                break;
            }
            case opcode::EMPTY_LIST:
            case opcode::EMPTY_SET:
                push(make(Kind::List));
                break;
            case opcode::LIST:
            case opcode::FROZENSET: {
                auto list = make(Kind::List);
                list->items = pop_mark();
                push(list);
                break;
            }
            case opcode::APPEND: {
                Ref item = pop();
                append_items(top(), { std::move(item) });
                break;
            }
            case opcode::APPENDS:
            case opcode::ADDITEMS: {
                auto items = pop_mark();
                append_items(top(), std::move(items));
                break;
            }
            case opcode::EMPTY_DICT:
                push(make(Kind::Dict));
                break;
            case opcode::DICT: {
                auto dict = make(Kind::Dict);
                set_items(dict, pop_mark());
                push(dict);
                break;
            }
            case opcode::SETITEM: {
                Ref value = pop();
                Ref key = pop();
                set_items(top(), { std::move(key), std::move(value) });
                break;
            }
            case opcode::SETITEMS: {
                auto pairs = pop_mark();
                set_items(top(), std::move(pairs));
                break;
            }
            case opcode::GLOBAL: {
                std::string module = line();
                push(make_text(Kind::Global, module + " " + line()));
                break;
            }
            case opcode::STACK_GLOBAL: {
                const Ref name = pop();
                const Ref module = pop();
                if (!name || !module || name->kind != Kind::String || module->kind != Kind::String) {
                    throw Malformed("STACK_GLOBAL is not given two strings");
                }
                push(make_text(Kind::Global, module->text + " " + name->text));
                break;
            }
            case opcode::REDUCE:
            case opcode::NEWOBJ: {
                const Ref arguments = pop();
                const Ref callable = pop();
                push(call(callable, arguments));
                break;
            }
            case opcode::NEWOBJ_EX: {
                static_cast<void>(pop());
                const Ref arguments = pop();
                const Ref callable = pop();
                push(call(callable, arguments));
                break;
            }
            case opcode::BUILD: {
                Ref state = pop();
                if (top()->kind == Kind::Opaque) {
                    top()->items.push_back(std::move(state));
                }
                break;
            }
            case opcode::INST:
                static_cast<void>(line());
                static_cast<void>(line());
                static_cast<void>(pop_mark());
                push(make(Kind::Opaque));
                break;
            case opcode::OBJ:
                static_cast<void>(pop_mark());
                push(make(Kind::Opaque));
                break;
            case opcode::BINPERSID:
                push(persistent(pop()));
                break;
            case opcode::PERSID:
                throw Malformed("data.pkl uses a text persistent id, which torch.save does not write");
            case opcode::PUT:
                m_memo[static_cast<uint64_t>(parse_integer(line()))] = top();
                break;
            case opcode::BINPUT:
                m_memo[unsigned_le(1)] = top();
                break;
            case opcode::LONG_BINPUT:
                m_memo[unsigned_le(4)] = top();
                break;
            case opcode::MEMOIZE:
                m_memo[m_memo.size()] = top();
                break;
            case opcode::GET:
                push(fetch(static_cast<uint64_t>(parse_integer(line()))));
                break;
            case opcode::BINGET:
                push(fetch(unsigned_le(1)));
                break;
            case opcode::LONG_BINGET:
                push(fetch(unsigned_le(4)));
                break;
            default:
                throw Malformed(std::format("data.pkl uses pickle opcode 0x{:02x}, which this reader does not interpret", op));
            }
        }
    };

    /** @brief Tensors and leaves found by walking the saved object. */
    struct Walk {
        std::vector<std::pair<std::string, TensorView>> tensors;
        std::map<std::string, std::string> metadata;
        std::vector<std::pair<std::string, std::string>> skipped;
        std::vector<const Value*> active;
        size_t visits {};
    };

    std::string joined(const std::string& path, const std::string& part)
    {
        return path.empty() ? part : path + "." + part;
    }

    void collect(const Ref& value, const std::string& path, Walk& walk);

    /**
     * @brief Collect the values of a dictionary. A tensor under a key that cannot name it is reported as skipped.
     */
    void collect_entries(const Value& value, const std::string& path, Walk& walk)
    {
        for (const auto& [key, item] : value.entries) {
            if (key && key->kind == Kind::String) {
                collect(item, joined(path, key->text), walk);
            } else if (key && key->kind == Kind::Int) {
                collect(item, joined(path, std::to_string(key->integer)), walk);
            } else {
                Walk unnamed { .active = walk.active, .visits = walk.visits };
                collect(item, path, unnamed);
                walk.visits = unnamed.visits;
                const size_t lost = unnamed.tensors.size() + unnamed.skipped.size();
                for (size_t i = 0; i < lost; ++i) {
                    walk.skipped.emplace_back(path, "its key is neither a string nor an integer");
                }
            }
        }
    }

    /**
     * @brief Collect every tensor and leaf reachable from @p value, named by its path.
     *
     * A value reached again inside itself is not followed. A value shared by
     * several containers is found once along each path, up to max_visits in
     * all, so a pickle cannot make the walk exponential by nesting references.
     */
    void collect(const Ref& value, const std::string& path, Walk& walk)
    {
        if (!value || std::ranges::find(walk.active, value.get()) != walk.active.end()) {
            return;
        }
        if (walk.active.size() > max_depth) {
            walk.skipped.emplace_back(path, "it is nested deeper than this reader follows");
            return;
        }
        if (++walk.visits > max_visits) {
            throw Malformed("data.pkl reaches its values along more paths than this reader follows");
        }
        walk.active.push_back(value.get());
        switch (value->kind) {
        case Kind::Tensor:
            walk.tensors.emplace_back(path, *value->tensor);
            break;
        case Kind::Unsupported:
            walk.skipped.emplace_back(path, value->text);
            break;
        case Kind::Dict:
            collect_entries(*value, path, walk);
            break;
        case Kind::List:
        case Kind::Tuple:
            for (size_t i = 0; i < value->items.size(); ++i) {
                collect(value->items[i], joined(path, std::to_string(i)), walk);
            }
            break;
        case Kind::Opaque:
            collect_entries(*value, path, walk);
            for (const auto& state : value->items) {
                collect(state, path, walk);
            }
            break;
        case Kind::Bool:
            if (!path.empty()) {
                walk.metadata[path] = value->integer != 0 ? "true" : "false";
            }
            break;
        case Kind::Int:
            if (!path.empty()) {
                walk.metadata[path] = std::to_string(value->integer);
            }
            break;
        case Kind::Float:
            if (!path.empty()) {
                walk.metadata[path] = std::format("{}", value->real);
            }
            break;
        case Kind::String:
            if (!path.empty()) {
                walk.metadata[path] = value->text;
            }
            break;
        default:
            break;
        }
        walk.active.pop_back();
    }

}

TorchCheckpointReader::TorchCheckpointReader() = default;

TorchCheckpointReader::~TorchCheckpointReader()
{
    close();
}

void TorchCheckpointReader::register_with_registry()
{
    TensorFormatRegistry::instance().register_format(TensorFormat {
        .name = "torch",
        .extensions = { "pt", "pth", "ckpt" },
        .probe = &TorchCheckpointReader::probe,
        .make_reader = []() -> std::unique_ptr<TensorReader> { return std::make_unique<TorchCheckpointReader>(); },
        .make_writer = {} });

    MF_INFO(Journal::Component::IO, Journal::Context::Init,
        "TorchCheckpointReader registered for: pt, pth, ckpt, and any file whose content is a torch.save archive");
}

bool TorchCheckpointReader::probe(std::span<const std::byte> head, uint64_t file_size)
{
    constexpr size_t local_header_bytes = 30;
    if (head.size() < local_header_bytes || file_size < local_header_bytes || little(head, 0, 4) != 0x04034b50) {
        return false;
    }
    const auto name_length = static_cast<size_t>(little(head, 26, 2));
    if (local_header_bytes + name_length > head.size()) {
        return false;
    }
    return is_pickle_entry({ reinterpret_cast<const char*>(head.data() + local_header_bytes), name_length });
}

bool TorchCheckpointReader::can_read(const std::string& filepath) const
{
    const auto path = resolve_path(filepath);
    if (const auto head = Detail::read_file_head(path, 4096); head && probe(head->bytes, head->file_size)) {
        return true;
    }
    const auto ext = Detail::lower_extension(path);
    return ext == "pt" || ext == "pth" || ext == "ckpt";
}

bool TorchCheckpointReader::reject(std::string reason)
{
    close();
    return fail(std::move(reason));
}

void TorchCheckpointReader::close()
{
    m_archive.reset();
    m_entries.clear();
    m_metadata.clear();
    m_big_endian = false;
    m_open = false;
}

bool TorchCheckpointReader::open(const std::string& filepath, FileReadOptions)
{
    close();
    m_path = resolve_path(filepath);

    const auto head = Detail::read_file_head(m_path, 2);
    if (!head) {
        return reject("cannot open '" + m_path + "'");
    }
    if (!head->bytes.empty() && std::to_integer<uint8_t>(head->bytes[0]) == opcode::PROTO) {
        return reject("'" + m_path + "' is a bare pickle, the format torch.save wrote before PyTorch 1.6; load and save it again with a current PyTorch");
    }

    m_archive = std::make_unique<Detail::TorchArchive>();
    if (!mz_zip_reader_init_file(&m_archive->zip, m_path.c_str(), 0)) {
        const std::string reason = mz_zip_get_error_string(mz_zip_get_last_error(&m_archive->zip));
        return reject("'" + m_path + "' is not a zip archive: " + reason);
    }
    m_archive->active = true;
    auto& zip = m_archive->zip;

    try {
        std::optional<mz_uint> pickle;
        std::unordered_map<std::string, mz_uint> named;
        const mz_uint count = mz_zip_reader_get_num_files(&zip);
        for (mz_uint i = 0; i < count; ++i) {
            const auto stat = stat_of(zip, i);
            if (stat.m_is_directory) {
                continue;
            }
            named.emplace(stat.m_filename, i);
            if (!pickle && is_pickle_entry(stat.m_filename)) {
                pickle = i;
            }
        }
        const auto locate = [&named](const std::string& name) -> std::optional<mz_uint> {
            const auto found = named.find(name);
            return found == named.end() ? std::nullopt : std::optional<mz_uint> { found->second };
        };
        if (!pickle) {
            return reject("'" + m_path + "' is a zip archive without a data.pkl, so not a PyTorch checkpoint");
        }

        const auto pickle_stat = stat_of(zip, *pickle);
        if (pickle_stat.m_uncomp_size > max_pickle_bytes) {
            return reject("'" + m_path + "': data.pkl is larger than this reader accepts");
        }
        const std::string_view pickle_path = pickle_stat.m_filename;
        const std::string prefix(pickle_path.substr(0, pickle_path.size() - pickle_name.size()));
        const auto pickle_bytes = read_entry(zip, *pickle, 0, pickle_stat.m_uncomp_size);

        if (const auto order = locate(prefix + "byteorder")) {
            const auto size = std::min<uint64_t>(stat_of(zip, *order).m_uncomp_size, 16);
            const auto bytes = read_entry(zip, *order, 0, size);
            m_big_endian = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()).starts_with("big");
        }

        Unpickler machine(pickle_bytes);
        const Ref root = machine.run();

        Walk walk;
        collect(root, {}, walk);
        m_metadata = std::move(walk.metadata);
        for (const auto& [path, reason] : walk.skipped) {
            MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                "TorchCheckpointReader: skipping '{}' in '{}' because {}", path, m_path, reason);
        }

        std::unordered_map<std::string, std::pair<mz_uint, uint64_t>> storages;
        for (auto& [path, view] : walk.tensors) {
            const std::string name = path.empty() ? std::filesystem::path(m_path).stem().string() : path;
            if (name.empty() || std::ranges::any_of(m_entries, [&](const Entry& e) { return e.spec.name == name; })) {
                MF_WARN(Journal::Component::IO, Journal::Context::FileIO,
                    "TorchCheckpointReader: skipping a tensor without a unique name in '{}'", m_path);
                continue;
            }

            auto known = storages.find(view.storage.key);
            if (known == storages.end()) {
                const auto index = locate(prefix + "data/" + view.storage.key);
                if (!index) {
                    return reject("'" + m_path + "': storage '" + view.storage.key + "' of tensor '" + name + "' is missing from the archive");
                }
                known = storages.emplace(view.storage.key, std::pair { *index, stat_of(zip, *index).m_uncomp_size }).first;
            }

            Entry entry;
            entry.spec = Kakshya::TensorSpec::contiguous(view.storage.dtype, view.shape, name);
            entry.strides = view.strides;
            entry.storage_offset = view.offset;
            entry.index = known->second.first;

            Kakshya::TensorSpec addressed = entry.spec;
            addressed.strides = view.strides;
            addressed.byte_offset = view.offset * view.storage.dtype.element_bytes();
            if (const auto why = addressed.diagnose(); !why.empty()) {
                return reject("'" + m_path + "': tensor '" + name + "': " + why);
            }
            const auto range = addressed.byte_range();
            if (!range || range->second > known->second.second) {
                return reject("'" + m_path + "': tensor '" + name + "' reaches past the end of its storage");
            }
            m_entries.push_back(std::move(entry));
        }
    } catch (const Malformed& problem) {
        return reject("'" + m_path + "': " + problem.what());
    }

    m_open = true;
    m_last_error.clear();
    return true;
}

std::vector<Kakshya::TensorSpec> TorchCheckpointReader::describe() const
{
    std::vector<Kakshya::TensorSpec> specs;
    specs.reserve(m_entries.size());
    for (const auto& entry : m_entries) {
        specs.push_back(entry.spec);
    }
    return specs;
}

std::optional<Kakshya::TensorData> TorchCheckpointReader::read(std::string_view name)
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

    Kakshya::TensorSpec view = entry->spec;
    view.strides = entry->strides;
    view.byte_offset = entry->storage_offset * view.dtype.element_bytes();
    const auto range = view.byte_range();
    if (!range) {
        fail("tensor '" + std::string(name) + "' has no addressable range");
        return std::nullopt;
    }
    if (range->second == range->first) {
        return Kakshya::TensorData::allocate(entry->spec);
    }

    std::vector<std::byte> bytes;
    try {
        bytes = read_entry(m_archive->zip, entry->index, range->first, range->second - range->first);
    } catch (const Malformed& problem) {
        fail("tensor '" + std::string(name) + "': " + problem.what());
        return std::nullopt;
    }
    view.byte_offset -= range->first;
    if (m_big_endian == Detail::host_is_little_endian()) {
        Detail::swap_components(bytes, Detail::component_bytes(view.dtype));
    }

    const bool dense = view.byte_offset == 0 && view.is_contiguous();
    auto tensor = Kakshya::TensorData::from_bytes(dense ? entry->spec : view, bytes);
    if (!tensor) {
        fail("tensor '" + std::string(name) + "' could not be built from its storage");
        return std::nullopt;
    }
    if (dense) {
        return tensor;
    }
    const auto access = tensor->access();
    if (!access) {
        fail("tensor '" + std::string(name) + "' could not be gathered");
        return std::nullopt;
    }
    return Kakshya::TensorData::copy_of(*access);
}

}
