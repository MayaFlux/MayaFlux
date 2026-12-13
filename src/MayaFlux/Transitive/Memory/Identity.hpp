#pragma once

#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"

namespace MayaFlux::internal {

/**
 * @brief One stable address for a type, the same in every image of the process.
 *
 * Two images that compile the same inline function or template each hold their own copy of anything it
 * defines, so the address of such a variable differs between a library, an executable and live code.
 * std::type_info equality is the language's rule for "the same type" across images, so the address is
 * found by that equality, and every image that asks about the same type is handed the same one.
 *
 * The first call for a type allocates. The address is never freed, and the first caller's type_info is
 * kept for later comparison, so it must stay valid for the process, as the memory of live code does.
 * Safe from any thread and lock free apart from the allocation.
 *
 * @param type The type to identify, such as typeid(Tag<Member>).
 * @return An address unique to the type and valid for the life of the process.
 */
MAYAFLUX_ARENA_API const void* canonical_identity(const std::type_info& type) noexcept;

} // namespace MayaFlux::internal
