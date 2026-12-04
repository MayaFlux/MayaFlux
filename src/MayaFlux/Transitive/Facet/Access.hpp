#pragma once

namespace MayaFlux {

/** @brief A typed read and write of one value. */
template <typename T>
struct Access {
    /** @brief The value, or nothing when there is none to read. */
    std::function<std::optional<T>()> read;

    /** @brief Take a value. Empty when read only. */
    std::function<void(const T&)> write;
};

} // namespace MayaFlux
