#include "CompositeAccess.hpp"

#include "MayaFlux/Transitive/Facet/Accessor.hpp"

#include <charconv>

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Kakshya {

namespace {

    /** Call @p fn with the value of a fixed field of one of these types, when it is present. */
    template <typename... T, typename Fn>
    void read_fixed(const Composite& element, const CompositeField& field, Fn&& fn)
    {
        const auto one = [&]<typename U>() {
            if (field.type != typeid(U)) {
                return false;
            }
            if (const auto value = element.get<U>(field.name)) {
                fn(*value);
            }
            return true;
        };
        static_cast<void>((one.template operator()<T>() || ...));
    }

    /** Call @p fn with the number or bool a field holds, fixed or dynamic. */
    template <typename Fn>
    void read_number(const Composite& element, const CompositeField& field, Fn&& fn)
    {
        if (field.type == typeid(detail::CompositeDynamic)) {
            if (const auto value = element.value(field.name)) {
                if (const auto* integer = std::get_if<int64_t>(&*value)) {
                    fn(*integer);
                } else if (const auto* real = std::get_if<double>(&*value)) {
                    fn(*real);
                }
            }
            return;
        }
        read_fixed<bool, char, signed char, unsigned char, short, unsigned short, int, unsigned int,
            long, unsigned long, long long, unsigned long long, float, double, long double>(element, field, fn);
    }

} // namespace

std::optional<std::string> field_text(const Composite& element, const CompositeField& field)
{
    if (field.type == typeid(std::string) || field.type == typeid(detail::CompositeDynamic)) {
        if (const auto text = element.text(field.name)) {
            return std::string(*text);
        }
    }

    std::optional<std::string> out;
    read_number(element, field, [&out]<typename T>(T value) {
        if constexpr (std::same_as<T, bool>) {
            out = value ? "true" : "false";
        } else {
            std::array<char, 128> buffer {};
            std::to_chars_result end {};
            if constexpr (std::integral<T>) {
                using Formatted = std::conditional_t<std::is_signed_v<T>, long long, unsigned long long>;
                end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), static_cast<Formatted>(value));
            } else {
                if (!std::isfinite(value)) {
                    return;
                }
                end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
            }
            if (end.ec == std::errc {}) {
                out = std::string(buffer.data(), end.ptr);
            }
        }
    });
    return out;
}

std::optional<double> field_number(const Composite& element, const CompositeField& field)
{
    std::optional<double> out;
    read_number(element, field, [&out](auto value) { out = static_cast<double>(value); });
    return out;
}

std::optional<CompositeAccess> CompositeArray::access() const
{
    return CompositeAccess(m_rows, m_text, m_blob, m_nested, m_layout);
}

std::optional<CompositeSlice> CompositeArray::slice(size_t start, size_t count) const
{
    const auto view = access();
    return view ? view->slice(start, count) : std::nullopt;
}

std::optional<CompositeSlice> CompositeArray::slice(const Region& region) const
{
    const auto view = access();
    return view ? view->slice(region) : std::nullopt;
}

std::optional<CompositeAccess> as_composite_access(
    const DataVariant& elements, const DataVariant& text, const DataVariant& blob,
    const CompositeLayout& layout)
{
    for (const auto& field : layout.fields()) {
        if (field.nested_layout)
            return std::nullopt;
    }

    static const std::vector<std::shared_ptr<CompositeArray>> empty;
    return as_composite_access(elements, text, blob, empty, layout);
}

std::optional<CompositeAccess> as_composite_access(
    const DataVariant& elements, const DataVariant& text, const DataVariant& blob,
    const std::vector<std::shared_ptr<CompositeArray>>& nested,
    const CompositeLayout& layout)
{
    const auto* element_bytes = std::get_if<std::vector<uint8_t>>(&elements);
    const auto* text_bytes = std::get_if<std::vector<uint8_t>>(&text);
    const auto* blob_bytes = std::get_if<std::vector<uint8_t>>(&blob);
    const size_t stride = layout.stride_bytes();
    if (!element_bytes || !text_bytes || !blob_bytes || stride == 0
        || element_bytes->size() % stride != 0) {
        MF_WARN(Journal::Component::Kakshya, Journal::Context::Runtime,
            "as_composite_access: invalid storage or element stride");
        return std::nullopt;
    }

    for (const auto& field : layout.fields()) {
        if (field.offset_bytes > stride || field.size_bytes > stride - field.offset_bytes
            || ((field.type == typeid(std::string)
                    || field.type == typeid(std::vector<uint8_t>))
                && field.size_bytes != 2 * sizeof(uint64_t))
            || (field.type == typeid(detail::CompositeDynamic)
                && field.size_bytes != 3 * sizeof(uint64_t))
            || ((field.type == typeid(detail::CompositeCompound)
                    || field.type == typeid(detail::CompositeList))
                && (field.size_bytes != sizeof(uint64_t) || !field.nested_layout))) {
            MF_WARN(Journal::Component::Kakshya, Journal::Context::Runtime,
                "as_composite_access: invalid layout for field '{}'", field.name);
            return std::nullopt;
        }
    }

    const size_t count = element_bytes->size() / stride;
    for (size_t row = 0; row < count; ++row) {
        for (size_t field_index = 0; field_index < layout.fields().size(); ++field_index) {
            const auto& field = layout.fields()[field_index];
            if (!field.nested_layout)
                continue;

            const auto presence = (*element_bytes)[row * stride + field_index / 8];
            if ((presence & static_cast<uint8_t>(1U << (field_index % 8))) == 0)
                continue;

            uint64_t payload_index {};
            std::memcpy(&payload_index,
                element_bytes->data() + row * stride + field.offset_bytes,
                sizeof(payload_index));
            if (payload_index >= nested.size() || !nested[payload_index]
                || !nested[payload_index]->layout().same_structure(*field.nested_layout)
                || (field.type == typeid(detail::CompositeCompound)
                    && nested[payload_index]->size() != 1))
                return std::nullopt;
        }
    }

    return CompositeAccess(elements, text, blob, nested, layout);
}

std::optional<Composite> CompositeAccess::at(size_t index) const noexcept
{
    if (index >= size())
        return std::nullopt;
    return Composite(*m_layout, *m_elements, *m_text, *m_blob, m_nested, index);
}

std::span<const uint8_t> CompositeAccess::element_bytes() const noexcept
{
    const auto& elements = std::get<std::vector<uint8_t>>(*m_elements);
    return { elements.data(), elements.size() };
}

std::vector<DataDimension> CompositeAccess::byte_dimensions() const
{
    return {
        DataDimension("elements", size(), m_layout->stride_bytes(), DataDimension::Role::CUSTOM),
        DataDimension("bytes", m_layout->stride_bytes(), 1, DataDimension::Role::CUSTOM)
    };
}

std::optional<CompositeSlice> CompositeAccess::slice(size_t start, size_t count) const noexcept
{
    if (start > size() || count > size() - start)
        return std::nullopt;
    return CompositeSlice(*this, start, count);
}

std::optional<CompositeSlice> CompositeAccess::slice(const Region& region) const
{
    if (region.start_coordinates.size() != 1 || region.end_coordinates.size() != 1)
        return std::nullopt;

    const auto start = region.start_coordinates[0];
    const auto end = region.end_coordinates[0];

    if (start > end || end >= size())
        return std::nullopt;

    return CompositeSlice(*this, static_cast<size_t>(start),
        static_cast<size_t>(end - start + 1), region);
}

std::optional<CompositeSlice> CompositeSlice::slice(size_t start, size_t count) const noexcept
{
    if (start > m_count || count > m_count - start)
        return std::nullopt;
    return CompositeSlice(m_access, m_start + start, count);
}

std::optional<Composite> CompositeSlice::at(size_t index) const noexcept
{
    if (index >= m_count)
        return std::nullopt;
    return m_access.at(m_start + index);
}

std::span<const uint8_t> CompositeSlice::element_bytes() const noexcept
{
    const auto bytes = m_access.element_bytes();
    return bytes.subspan(m_start * layout().stride_bytes(), m_count * layout().stride_bytes());
}

}

namespace MayaFlux {

AccessorTree members(const Kakshya::CompositeArray& records)
{
    AccessorTree tree { .name = "records" };
    const auto held = std::make_shared<const Kakshya::CompositeArray>(records);
    const auto& fields = held->layout().fields();

    for (const auto& field : fields) {
        auto column = std::make_shared<std::vector<double>>();
        for (size_t i = 0; i < held->size(); ++i) {
            if (const auto number = Kakshya::field_number(*held->at(i), field)) {
                column->push_back(*number);
            }
        }
        if (!column->empty() && column->size() == held->size()) {
            tree.add(accessor<std::vector<double>>(
                [column]() -> std::optional<std::vector<double>> { return *column; }, {}, field.name));
        }
    }

    for (size_t i = 0; i < held->size(); ++i) {
        AccessorTree record { .name = std::to_string(i) };
        for (size_t f = 0; f < fields.size(); ++f) {
            record.add(accessor<std::string>(
                [held, i, f]() -> std::optional<std::string> {
                    return Kakshya::field_text(*held->at(i), held->layout().fields()[f]).value_or("");
                },
                {}, fields[f].name));
        }
        tree.trees.push_back(std::move(record));
    }
    return tree;
}

} // namespace MayaFlux
