#include "FbxExtensions.hpp"

#include "miniz.h"

#include <glm/glm.hpp>

#include <charconv>
#include <fstream>

namespace MayaFlux::IO::Detail {

namespace {

    constexpr std::string_view k_binary_magic { "Kaydara FBX Binary  \0\x1a\0", 23 };
    constexpr uint32_t k_wide_version = 7500;
    constexpr uint32_t k_deepest = 64;
    constexpr uint64_t k_largest_array = 1ULL << 28U;

    using FbxValue = std::variant<int64_t, double, std::string, std::vector<double>>;

    /** @brief A record of either encoding: its name, its values and the records inside it. */
    struct FbxNode {
        std::string name;
        std::vector<FbxValue> values;
        std::vector<FbxNode> children;

        [[nodiscard]] const FbxNode* child(std::string_view wanted) const
        {
            const auto found = std::ranges::find(children, wanted, &FbxNode::name);
            return found == children.end() ? nullptr : &*found;
        }

        /** The string at a place among the values, empty for none. */
        [[nodiscard]] std::string text(size_t at) const
        {
            const auto* held = at < values.size() ? std::get_if<std::string>(&values[at]) : nullptr;
            return held ? *held : std::string {};
        }

        [[nodiscard]] std::optional<double> number(size_t at) const
        {
            if (at >= values.size()) {
                return std::nullopt;
            }
            if (const auto* whole = std::get_if<int64_t>(&values[at])) {
                return static_cast<double>(*whole);
            }
            const auto* held = std::get_if<double>(&values[at]);
            return held ? std::optional(*held) : std::nullopt;
        }

        /** What a connection names an object by: its number, or its name in the older text form. */
        [[nodiscard]] std::string key(size_t at) const
        {
            if (at < values.size()) {
                if (const auto* whole = std::get_if<int64_t>(&values[at])) {
                    return std::to_string(*whole);
                }
            }
            return text(at);
        }
    };

    /** @brief The numbers a record lists, as one array, under "a" or as its own values. */
    std::vector<double> numbers_of(const FbxNode& node)
    {
        if (!node.values.empty()) {
            if (const auto* held = std::get_if<std::vector<double>>(&node.values.front())) {
                return *held;
            }
        }
        const FbxNode* held = node.child("a");
        const FbxNode& listed = held ? *held : node;
        std::vector<double> numbers;
        numbers.reserve(listed.values.size());
        for (size_t i = 0; i < listed.values.size(); ++i) {
            if (const auto value = listed.number(i)) {
                numbers.push_back(*value);
            }
        }
        return numbers;
    }

    /** @brief Reads binary records, stopping at whatever the file cuts short. */
    class BinaryReader {
    public:
        BinaryReader(std::span<const uint8_t> bytes, bool wide)
            : m_bytes(bytes)
            , m_wide(wide)
        {
        }

        /** Append the records from a position up to @p end to @p into. */
        void read(size_t& at, size_t end, std::vector<FbxNode>& into, uint32_t depth)
        {
            while (at < end) {
                const uint64_t next = offset(at);
                const uint64_t count = offset(at);
                const uint64_t property_bytes = offset(at);
                const auto name_length = number<uint8_t>(at);
                if (!m_whole || next == 0 || next > m_bytes.size() || next <= at
                    || name_length > m_bytes.size() - at) {
                    return;
                }
                FbxNode node;
                node.name.assign(reinterpret_cast<const char*>(m_bytes.data() + at), name_length);
                at += name_length;
                if (property_bytes > next - std::min<uint64_t>(at, next)) {
                    return;
                }
                const size_t children = at + property_bytes;
                for (uint64_t i = 0; i < count && at < children && m_whole; ++i) {
                    if (!value(at, children, node.values)) {
                        break;
                    }
                }
                at = children;
                if (at < next && depth < k_deepest) {
                    read(at, next, node.children, depth + 1);
                }
                into.push_back(std::move(node));
                at = next;
            }
        }

    private:
        std::span<const uint8_t> m_bytes;
        bool m_wide;
        bool m_whole { true };

        template <typename T>
        T number(size_t& at)
        {
            T held {};
            if (at > m_bytes.size() || sizeof(T) > m_bytes.size() - at) {
                m_whole = false;
                return held;
            }
            std::memcpy(&held, m_bytes.data() + at, sizeof(T));
            at += sizeof(T);
            return held;
        }

        uint64_t offset(size_t& at) { return m_wide ? number<uint64_t>(at) : number<uint32_t>(at); }

        template <typename T>
        bool array(size_t& at, size_t end, std::vector<FbxValue>& into)
        {
            const auto count = number<uint32_t>(at);
            const auto encoding = number<uint32_t>(at);
            const auto length = number<uint32_t>(at);
            const uint64_t unpacked = static_cast<uint64_t>(count) * sizeof(T);
            if (!m_whole || at > end || length > end - at || unpacked > k_largest_array) {
                return false;
            }

            std::vector<T> held(count);
            if (encoding == 0 && length == unpacked) {
                std::memcpy(held.data(), m_bytes.data() + at, length);
            } else if (encoding == 1 && count > 0) {
                auto written = static_cast<mz_ulong>(unpacked);
                if (mz_uncompress(reinterpret_cast<unsigned char*>(held.data()), &written,
                        m_bytes.data() + at, static_cast<mz_ulong>(length))
                        != MZ_OK
                    || written != unpacked) {
                    return false;
                }
            } else if (count > 0) {
                return false;
            }
            at += length;
            into.emplace_back(std::vector<double>(held.begin(), held.end()));
            return true;
        }

        bool value(size_t& at, size_t end, std::vector<FbxValue>& into)
        {
            const auto whole = [&](auto held) {
                into.emplace_back(static_cast<int64_t>(held));
                return m_whole;
            };
            switch (number<char>(at)) {
            case 'Y':
                return whole(number<int16_t>(at));
            case 'C':
            case 'B':
                return whole(number<uint8_t>(at));
            case 'I':
                return whole(number<int32_t>(at));
            case 'L':
                return whole(number<int64_t>(at));
            case 'F':
                into.emplace_back(static_cast<double>(number<float>(at)));
                return m_whole;
            case 'D':
                into.emplace_back(number<double>(at));
                return m_whole;
            case 'f':
                return array<float>(at, end, into);
            case 'd':
                return array<double>(at, end, into);
            case 'i':
                return array<int32_t>(at, end, into);
            case 'l':
                return array<int64_t>(at, end, into);
            case 'b':
            case 'c':
                return array<uint8_t>(at, end, into);
            case 'S':
            case 'R': {
                const auto length = number<uint32_t>(at);
                if (!m_whole || at > end || length > end - at) {
                    return false;
                }
                into.emplace_back(std::string(reinterpret_cast<const char*>(m_bytes.data() + at), length));
                at += length;
                return true;
            }
            default:
                return false;
            }
        }
    };

    /** @brief Reads the records of the text form. */
    class TextReader {
    public:
        explicit TextReader(std::string_view text)
            : m_text(text)
        {
        }

        /** Append records to @p into until the text or the block they are in ends. */
        void read(std::vector<FbxNode>& into, uint32_t depth)
        {
            while (skip(), m_at < m_text.size()) {
                if (m_text[m_at] == '}') {
                    ++m_at;
                    if (depth > 0) {
                        return;
                    }
                    continue;
                }
                const std::string_view name = word();
                if (name.empty() || m_at >= m_text.size() || m_text[m_at] != ':') {
                    m_at += name.empty() ? 1 : 0;
                    continue;
                }
                ++m_at;

                FbxNode node { .name = std::string(name), .values = {}, .children = {} };
                while (skip_in_line(), m_at < m_text.size() && value(node.values)) {
                    skip();
                    if (m_at >= m_text.size() || m_text[m_at] != ',') {
                        break;
                    }
                    ++m_at;
                    skip();
                }
                skip();
                if (m_at < m_text.size() && m_text[m_at] == '{') {
                    ++m_at;
                    if (depth >= k_deepest) {
                        return;
                    }
                    read(node.children, depth + 1);
                }
                into.push_back(std::move(node));
            }
        }

    private:
        std::string_view m_text;
        size_t m_at {};

        void skip()
        {
            while (m_at < m_text.size()) {
                if (m_text[m_at] == ';') {
                    m_at = std::min(m_text.find('\n', m_at), m_text.size());
                } else if (std::isspace(static_cast<unsigned char>(m_text[m_at])) != 0) {
                    ++m_at;
                } else {
                    return;
                }
            }
        }

        void skip_in_line()
        {
            while (m_at < m_text.size() && (m_text[m_at] == ' ' || m_text[m_at] == '\t')) {
                ++m_at;
            }
        }

        std::string_view word()
        {
            const size_t start = m_at;
            while (m_at < m_text.size() && std::string_view(" \t\r\n,{}:;\"").find(m_text[m_at]) == std::string_view::npos) {
                ++m_at;
            }
            return m_text.substr(start, m_at - start);
        }

        bool value(std::vector<FbxValue>& into)
        {
            if (m_text[m_at] == '"') {
                const size_t close = m_text.find('"', m_at + 1);
                if (close == std::string_view::npos) {
                    m_at = m_text.size();
                    return false;
                }
                into.emplace_back(std::string(m_text.substr(m_at + 1, close - m_at - 1)));
                m_at = close + 1;
                return true;
            }
            const size_t start = m_at;
            const std::string_view held = word();
            if (held.empty()) {
                return false;
            }
            if (m_at < m_text.size() && m_text[m_at] == ':') {
                m_at = start;
                return false;
            }
            const char* first = held.data();
            const char* last = first + held.size();
            int64_t whole {};
            if (const auto [end, error] = std::from_chars(first, last, whole); error == std::errc {} && end == last) {
                into.emplace_back(whole);
                return true;
            }
            const std::string copied(held);
            char* stop {};
            const double real = std::strtod(copied.c_str(), &stop);
            if (stop == copied.c_str() + copied.size()) {
                into.emplace_back(real);
            } else {
                into.emplace_back(std::string(held));
            }
            return true;
        }
    };

    /** @brief The top records of an FBX file, empty for one that cannot be opened. */
    FbxNode read_fbx(const std::string& path)
    {
        FbxNode root;
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            return root;
        }
        const std::string bytes { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };

        if (!bytes.starts_with(k_binary_magic)) {
            TextReader(bytes).read(root.children, 0);
            return root;
        }
        uint32_t version {};
        if (bytes.size() < k_binary_magic.size() + sizeof(version)) {
            return root;
        }
        std::memcpy(&version, bytes.data() + k_binary_magic.size(), sizeof(version));
        size_t at = k_binary_magic.size() + sizeof(version);
        const std::span held(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        BinaryReader(held, version >= k_wide_version).read(at, bytes.size(), root.children, 0);
        return root;
    }

    /** @brief Every object of one record name. */
    template <typename Visit>
    void each_object(const FbxNode& root, std::string_view name, Visit visit)
    {
        if (const FbxNode* objects = root.child("Objects")) {
            for (const auto& object : objects->children) {
                if (object.name == name) {
                    visit(object);
                }
            }
        }
    }

    /** @brief The object connections of a file as pairs of what is connected and what to. */
    std::vector<std::pair<std::string, std::string>> connections_of(const FbxNode& root)
    {
        std::vector<std::pair<std::string, std::string>> out;
        if (const FbxNode* connections = root.child("Connections")) {
            for (const auto& held : connections->children) {
                if (held.name == "C" || held.name == "Connect") {
                    out.emplace_back(held.key(1), held.key(2));
                }
            }
        }
        return out;
    }

    bool is_skin(const FbxNode& deformer)
    {
        return !deformer.values.empty() && deformer.text(deformer.values.size() - 1) == "Skin";
    }

    std::string skinning_type(const FbxNode& skin)
    {
        if (const FbxNode* held = skin.child("SkinningType")) {
            for (const auto& value : held->values) {
                if (const auto* text = std::get_if<std::string>(&value)) {
                    return *text;
                }
            }
        }
        return {};
    }

    /** @brief An object's own name, from "Class::name" in text or "name\0\1Class" in binary. */
    std::string object_name(const std::string& stated)
    {
        if (const size_t end = stated.find('\0'); end != std::string::npos) {
            return stated.substr(0, end);
        }
        const size_t split = stated.find("::");
        return split == std::string::npos ? stated : stated.substr(split + 2);
    }

    std::string file_name_in_lower(std::string path)
    {
        std::ranges::replace(path, '\\', '/');
        if (const size_t slash = path.rfind('/'); slash != std::string::npos) {
            path.erase(0, slash + 1);
        }
        std::ranges::transform(path, path.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return path;
    }

}

bool fbx_skins_are_dual_quaternion(const std::string& path)
{
    size_t skins = 0;
    size_t dual = 0;
    each_object(read_fbx(path), "Deformer", [&](const FbxNode& deformer) {
        if (is_skin(deformer)) {
            ++skins;
            dual += skinning_type(deformer) == "DualQuaternion" ? 1 : 0;
        }
    });
    return skins > 0 && dual == skins;
}

FbxBlendShares fbx_blend_shares(const std::string& path)
{
    const FbxNode root = read_fbx(path);

    std::unordered_map<std::string, std::vector<double>> points;
    each_object(root, "Geometry", [&points](const FbxNode& geometry) {
        if (const FbxNode* vertices = geometry.child("Vertices")) {
            points.emplace(geometry.key(0), numbers_of(*vertices));
        }
    });
    const auto connections = connections_of(root);

    FbxBlendShares out;
    each_object(root, "Deformer", [&](const FbxNode& deformer) {
        const FbxNode* indexes = deformer.child("Indexes");
        const FbxNode* weights = deformer.child("BlendWeights");
        if (!is_skin(deformer) || skinning_type(deformer) != "Blend" || !indexes || !weights) {
            return;
        }
        const auto at = numbers_of(*indexes);
        const auto held = numbers_of(*weights);
        for (const auto& [skin, geometry] : connections) {
            const auto found = skin == deformer.key(0) ? points.find(geometry) : points.end();
            if (found == points.end()) {
                continue;
            }
            const auto& stored = found->second;
            std::vector<glm::vec3> positions(stored.size() / 3);
            for (size_t i = 0; i < positions.size(); ++i) {
                positions[i] = { static_cast<float>(stored[i * 3]), static_cast<float>(stored[i * 3 + 1]),
                    static_cast<float>(stored[i * 3 + 2]) };
            }
            std::vector<float> shares(positions.size(), 0.0F);
            for (size_t i = 0; i < std::min(at.size(), held.size()); ++i) {
                if (at[i] >= 0.0 && at[i] < static_cast<double>(shares.size())) {
                    shares[static_cast<size_t>(at[i])] = std::clamp(static_cast<float>(held[i]), 0.0F, 1.0F);
                }
            }
            out.emplace_back(std::move(positions), std::move(shares));
        }
    });
    return out;
}

FbxTexturePlacements fbx_texture_placements(const std::string& path)
{
    const FbxNode root = read_fbx(path);

    std::unordered_map<std::string, std::string> materials;
    each_object(root, "Material", [&materials](const FbxNode& material) {
        const bool numbered = !material.values.empty() && std::holds_alternative<int64_t>(material.values.front());
        materials.emplace(material.key(0), object_name(material.text(numbered ? 1 : 0)));
    });

    std::unordered_map<std::string, std::pair<std::string, std::tuple<glm::vec2, glm::vec2, bool>>> textures;
    each_object(root, "Texture", [&textures](const FbxNode& texture) {
        const FbxNode* named = texture.child("RelativeFilename");
        if (!named) {
            named = texture.child("FileName");
        }
        const FbxNode* properties = texture.child("Properties70");
        const size_t first = properties ? 4 : 3;
        if (!properties) {
            properties = texture.child("Properties60");
        }
        if (!named || !properties) {
            return;
        }

        glm::vec2 turned_about(0.0F);
        glm::vec2 scaled_about(0.0F);
        bool exchanged = false;
        for (const auto& property : properties->children) {
            const std::string name = property.text(0);
            const auto pair = [&property, first] {
                return glm::vec2(static_cast<float>(property.number(first).value_or(0.0)),
                    static_cast<float>(property.number(first + 1).value_or(0.0)));
            };
            if (name == "TextureRotationPivot") {
                turned_about = pair();
            } else if (name == "TextureScalingPivot") {
                scaled_about = pair();
            } else if (name == "UVSwap") {
                exchanged = property.number(first).value_or(0.0) != 0.0;
            }
        }
        if (turned_about != glm::vec2(0.0F) || scaled_about != glm::vec2(0.0F) || exchanged) {
            textures.emplace(texture.key(0),
                std::pair { file_name_in_lower(named->text(0)), std::tuple { turned_about, scaled_about, exchanged } });
        }
    });

    FbxTexturePlacements out;
    for (const auto& [from, to] : connections_of(root)) {
        const auto texture = textures.find(from);
        const auto material = materials.find(to);
        if (texture != textures.end() && material != materials.end()) {
            out.emplace(std::pair { material->second, texture->second.first }, texture->second.second);
        }
    }
    return out;
}

} // namespace MayaFlux::IO::Detail
