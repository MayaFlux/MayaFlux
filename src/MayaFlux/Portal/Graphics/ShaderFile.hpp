#pragma once

namespace MayaFlux::Portal::Graphics {

/**
 * @struct ShaderFile
 * @brief The name of a shader file, and the function of it to start at.
 *
 * It is the name, so it reads, compares and prints as one, and a name alone starts at main:
 * @code
 * config.fragment_shader = "glow.frag";
 * config.fragment_shader = { "ribbons.spv", "shade_wet" };
 * @endcode
 *
 * It equals a plain name only when it starts at main as well. Giving it another name starts
 * it at main again.
 */
struct ShaderFile : std::string {
    /** Function to start at. See ShaderFoundry::load_shader for the files that hold several. */
    std::string entry_point { "main" };

    ShaderFile() = default;
    ShaderFile(const char* file) // NOLINT(google-explicit-constructor)
        : std::string(file)
    {
    }
    ShaderFile(std::string file) // NOLINT(google-explicit-constructor)
        : std::string(std::move(file))
    {
    }
    ShaderFile(std::string_view file) // NOLINT(google-explicit-constructor)
        : std::string(file)
    {
    }
    ShaderFile(std::string file, std::string function)
        : std::string(std::move(file))
        , entry_point(std::move(function))
    {
    }

    /** @brief Name no file. */
    void clear() { *this = ShaderFile {}; }

    /** @brief The name without the function. */
    [[nodiscard]] const std::string& name() const noexcept { return *this; }

    friend bool operator==(const ShaderFile& a, const ShaderFile& b) { return a.name() == b.name() && a.entry_point == b.entry_point; }
    friend bool operator==(const ShaderFile& a, const std::string& b) { return a.entry_point == "main" && a.name() == b; }
    friend bool operator==(const ShaderFile& a, std::string_view b) { return a.entry_point == "main" && a.name() == b; }
    friend bool operator==(const ShaderFile& a, const char* b) { return a.entry_point == "main" && a.name() == b; }
};

}

/** @brief Prints the name, and the function behind it when that is not main. */
template <>
struct std::formatter<MayaFlux::Portal::Graphics::ShaderFile> : std::formatter<std::string_view> {
    template <typename Context>
    auto format(const MayaFlux::Portal::Graphics::ShaderFile& file, Context& context) const
    {
        return std::formatter<std::string_view>::format(
            file.entry_point == "main" ? file.name() : file.name() + "#" + file.entry_point, context);
    }
};
