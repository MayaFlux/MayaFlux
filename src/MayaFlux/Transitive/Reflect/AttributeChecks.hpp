#pragma once

#include "RecordBinding.hpp"
#include "TextCodec.hpp"

namespace MayaFlux::Reflect {

/**
 * @brief A diagnostic message prefixed with the location of the element it concerns.
 * @param location Position reported by RecordAccess::location, such as an XML row.
 */
[[nodiscard]] inline std::string located_message(uint64_t location, std::string_view message)
{
    return "row " + std::to_string(location) + ": " + std::string(message);
}

/**
 * @brief Report a failure of an element, named and located.
 * @return Always false.
 */
template <typename Source, typename Access = RecordAccess<Source>>
bool fail_element(const Source& at, std::string_view message, std::string& error)
{
    error = located_message(Access::location(at), "<" + std::string(Access::name(at)) + "> " + std::string(message));
    return false;
}

/**
 * @brief Decode an attribute an element must have.
 * @param error Receives a located message when false is returned: it is missing or TextCodec refuses it.
 */
template <typename Source, typename Access = RecordAccess<Source>, typename T>
bool decode_attribute(const Source& node, std::string_view name, T& value, std::string& error)
{
    const auto text = Access::attribute(node, name);
    if (!text) {
        return fail_element<Source, Access>(node, "needs a " + std::string(name) + " attribute", error);
    }
    TextError reason = TextError::Invalid;
    if (!TextCodec<T>::decode(*text, value, reason)) {
        return fail_element<Source, Access>(node, "has an invalid " + std::string(name) + " of " + std::string(*text), error);
    }
    return true;
}

/**
 * @brief Refuse any attribute an element is not allowed to have.
 * @param error Receives a located message when false is returned.
 */
template <typename Source, typename Access = RecordAccess<Source>>
bool only_attributes(const Source& node, std::initializer_list<std::string_view> allowed, std::string& error)
{
    return Access::for_each_attribute(node, [&](std::string_view name, std::string_view) {
        if (std::ranges::find(allowed, name) != allowed.end()) {
            return true;
        }
        return fail_element<Source, Access>(node, "has an unsupported attribute " + std::string(name), error);
    });
}

/**
 * @class AttributeIndex
 * @brief The values of one attribute across a tree, each claimed by one element.
 *
 * Claiming a value records the element that holds it, and a second claim of the
 * same value is refused with the location of the first. It serves any source
 * with a RecordAccess, so the same check holds for an XML document, a script
 * or any other element tree.
 *
 * Usage:
 * @code
 * AttributeIndex<Element> ids("id");
 * std::string error;
 * for (const Element& element : elements) {
 *     if (!ids.claim(element, error))
 *         return false;
 * }
 * @endcode
 *
 * @tparam Source Element type with a RecordAccess specialization.
 */
template <typename Source, typename Access = RecordAccess<Source>>
class AttributeIndex {
public:
    /** @param attribute Name of the attribute whose values are claimed. */
    explicit AttributeIndex(std::string attribute)
        : m_attribute(std::move(attribute))
    {
    }

    /**
     * @brief Claim the attribute's value for an element.
     * @param error Receives a located message when false is returned: the
     * attribute is missing or empty, or another element already holds the value.
     */
    bool claim(const Source& source, std::string& error)
    {
        const auto value = Access::attribute(source, m_attribute);
        if (!value || value->empty()) {
            error = located_message(Access::location(source),
                "<" + std::string(Access::name(source)) + "> needs a non-empty " + m_attribute);
            return false;
        }
        const auto [slot, inserted] = m_claimed.emplace(std::string(*value), Access::location(source));
        if (!inserted) {
            error = located_message(Access::location(source),
                m_attribute + " " + std::string(*value) + " is already used at row "
                    + std::to_string(slot->second));
            return false;
        }
        return true;
    }

    [[nodiscard]] bool contains(std::string_view value) const
    {
        return m_claimed.find(value) != m_claimed.end();
    }

    /** @brief The location of the element that holds a value, or nullopt. */
    [[nodiscard]] std::optional<uint64_t> location_of(std::string_view value) const
    {
        const auto found = m_claimed.find(value);
        if (found == m_claimed.end())
            return std::nullopt;
        return found->second;
    }

    [[nodiscard]] const std::string& attribute() const noexcept { return m_attribute; }

private:
    std::string m_attribute;
    std::map<std::string, uint64_t, std::less<>> m_claimed;
};

/**
 * @brief Check that an element's attribute names a value that exists.
 *
 * @param attribute Name of the referring attribute, which also names what it refers to.
 * @param exists Callable taking the value and returning whether it is known,
 * for instance AttributeIndex::contains or a lookup in any container.
 * @param error Receives a located message when nullopt is returned: the attribute
 * is missing, or its value is unknown.
 * @return The value of the attribute.
 */
template <typename Source, typename Access = RecordAccess<Source>, typename Exists>
[[nodiscard]] std::optional<std::string_view> check_reference(const Source& source,
    std::string_view attribute, Exists&& exists, std::string& error)
{
    const auto value = Access::attribute(source, attribute);
    if (!value) {
        error = located_message(Access::location(source),
            "<" + std::string(Access::name(source)) + "> needs a " + std::string(attribute) + " attribute");
        return std::nullopt;
    }
    if (!std::invoke(std::forward<Exists>(exists), *value)) {
        error = located_message(Access::location(source),
            "<" + std::string(Access::name(source)) + "> refers to unknown " + std::string(attribute)
                + " " + std::string(*value));
        return std::nullopt;
    }
    return value;
}

}
