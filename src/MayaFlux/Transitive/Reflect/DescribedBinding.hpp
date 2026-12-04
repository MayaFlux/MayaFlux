#pragma once

#include "Describe.hpp"

namespace MayaFlux::Reflect {

/**
 * @brief The name a description gives a member, found by its pointer.
 *
 * Does not compile for a member S does not describe.
 *
 * @tparam Member Pointer to a data member of S or of a base of S.
 * @tparam S A described struct.
 */
template <auto Member, Described S>
[[nodiscard]] consteval std::string_view member_name()
{
    std::string_view name;
    std::apply([&](const auto&... members) {
        (
            [&](const auto& member) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(member)>, Generated::Member<Member>>)
                    name = member.name;
            }(members),
            ...);
    }, Generated::Description<S>::members());

    if (name.empty())
        throw "member_name: the member is not described by this struct";
    return name;
}

/** @brief Visit a generated member by its authored name. */
template <Described T, typename Visitor>
bool visit_described_member(std::string_view name, Visitor&& visitor)
{
    return std::apply([&](const auto&... members) {
        return ((members.name == name && (visitor(members), true)) || ...);
    }, Generated::Description<T>::members());
}

/**
 * @brief Apply present named fields to a described value.
 * @note A failed overlay may have changed earlier members of the target.
 */
template <Described T, typename Fields, typename Decode, typename Unknown>
bool overlay_described_fields(T& target, Fields&& fields, Decode&& decode,
    Unknown&& unknown)
{
    return fields([&](std::string_view name, const auto& field) {
        bool decoded = false;
        const bool found = visit_described_member<T>(name, [&](const auto& member) {
            decoded = decode(name, field, member.get(target));
        });
        return found ? decoded : unknown(name);
    });
}

}
