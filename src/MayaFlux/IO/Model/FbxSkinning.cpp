#include "FbxSkinning.hpp"

#include <fstream>

namespace MayaFlux::IO::Detail {

namespace {

    constexpr std::string_view k_binary_magic { "Kaydara FBX Binary  \0\x1a\0", 23 };
    constexpr uint32_t k_wide_version = 7500;
    constexpr std::string_view k_dual { "DualQuaternion" };

    struct SkinCount {
        size_t skins {};
        size_t dual {};
    };

    class BinaryFile {
    public:
        BinaryFile(std::ifstream& file, uint64_t size, bool wide)
            : m_file(file)
            , m_size(size)
            , m_wide(wide)
        {
        }

        /**
         * Walk the records from the position up to end, descending into the objects
         * and their skin deformers.
         * @param within The name of the record holding these, empty at the top.
         */
        void walk(uint64_t end, std::string_view within, SkinCount& count)
        {
            while (m_file && position() < end) {
                const uint64_t next = offset();
                const uint64_t properties = offset();
                const uint64_t property_bytes = offset();
                const auto name_length = number<uint8_t>();
                if (next == 0 || next > m_size || next <= position()) {
                    return;
                }
                const std::string name = text(name_length);
                const uint64_t children = position() + property_bytes;

                if (within.empty() && name == "Objects") {
                    seek(children);
                    walk(next, name, count);
                } else if (within == "Objects" && name == "Deformer") {
                    const auto held = strings(properties, children);
                    if (!held.empty() && held.back() == "Skin") {
                        ++count.skins;
                        seek(children);
                        walk(next, "Skin", count);
                    }
                } else if (within == "Skin" && name == "SkinningType") {
                    const auto held = strings(properties, children);
                    if (!held.empty() && held.front() == k_dual) {
                        ++count.dual;
                    }
                }
                seek(next);
            }
        }

    private:
        std::ifstream& m_file;
        uint64_t m_size;
        bool m_wide;

        uint64_t position() { return static_cast<uint64_t>(m_file.tellg()); }
        void seek(uint64_t at) { m_file.seekg(static_cast<std::streamoff>(at)); }

        template <typename T>
        T number()
        {
            T value {};
            m_file.read(reinterpret_cast<char*>(&value), sizeof(value));
            return value;
        }

        uint64_t offset() { return m_wide ? number<uint64_t>() : number<uint32_t>(); }

        std::string text(uint64_t length)
        {
            if (length > m_size) {
                m_file.setstate(std::ios::failbit);
                return {};
            }
            std::string held(static_cast<size_t>(length), '\0');
            m_file.read(held.data(), static_cast<std::streamsize>(length));
            return held;
        }

        /** The string properties among the next ones, stopping at a kind that ends the search. */
        std::vector<std::string> strings(uint64_t properties, uint64_t end)
        {
            std::vector<std::string> held;
            for (uint64_t i = 0; i < properties && m_file && position() < end; ++i) {
                const auto kind = number<char>();
                if (kind == 'S') {
                    held.push_back(text(number<uint32_t>()));
                } else if (kind == 'L' || kind == 'D') {
                    seek(position() + 8);
                } else if (kind == 'I' || kind == 'F') {
                    seek(position() + 4);
                } else if (kind == 'Y') {
                    seek(position() + 2);
                } else if (kind == 'C' || kind == 'B') {
                    seek(position() + 1);
                } else {
                    break;
                }
            }
            return held;
        }
    };

    SkinCount count_text(std::ifstream& file)
    {
        SkinCount count;
        std::string line;
        while (std::getline(file, line)) {
            const auto first = line.find_first_not_of(" \t");
            if (first == std::string::npos) {
                continue;
            }
            const std::string_view held = std::string_view(line).substr(first);
            if (held.starts_with("Deformer:") && held.find(", \"Skin\"") != std::string_view::npos) {
                ++count.skins;
            } else if (held.starts_with("SkinningType:") && held.find(k_dual) != std::string_view::npos) {
                ++count.dual;
            }
        }
        return count;
    }

}

bool fbx_skins_are_dual_quaternion(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }

    file.seekg(0, std::ios::end);
    const auto size = static_cast<uint64_t>(file.tellg());
    file.seekg(0);

    std::array<char, k_binary_magic.size()> magic {};
    file.read(magic.data(), magic.size());

    SkinCount count;
    if (file && std::string_view(magic.data(), magic.size()) == k_binary_magic) {
        uint32_t version {};
        file.read(reinterpret_cast<char*>(&version), sizeof(version));
        BinaryFile(file, size, version >= k_wide_version).walk(size, {}, count);
    } else {
        file.clear();
        file.seekg(0);
        count = count_text(file);
    }
    return count.skins > 0 && count.dual == count.skins;
}

} // namespace MayaFlux::IO::Detail
