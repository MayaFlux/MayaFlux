#pragma once

namespace MayaFlux::Reflect::Tool {

/**
 * @brief Adds to @p names every symbol the shared library at @p path exports.
 *
 * An ELF object gives its dynamic symbols, a Mach-O object its external ones with the leading underscore of the
 * object format removed, and a COFF object its export table. A symbol is exported when it is defined and global
 * or weak. The names are as the object stores them, so they compare with names mangled for the same target.
 *
 * @return false with @p error set when the file cannot be read or is not a single object file.
 */
[[nodiscard]] bool read_exports(const std::filesystem::path& path, std::unordered_set<std::string>& names, std::string& error);

}
