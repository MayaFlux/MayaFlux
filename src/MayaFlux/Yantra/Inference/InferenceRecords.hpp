#pragma once

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Kakshya/NDData/SpatialData.hpp"
#include "MayaFlux/Kakshya/Region/RegionGroup.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyContainer.hpp"
#include "MayaFlux/Kakshya/Semantic/MeshAssemblyInsertion.hpp"
#include "MayaFlux/Kakshya/Semantic/TensorContainer.hpp"
#include "MayaFlux/Portal/Graphics/GraphicsUtils.hpp"
#include "MayaFlux/Transitive/Facet/Facets.hpp"
#include "MayaFlux/Transitive/Reflect/TypeInfo.hpp"
#include "MayaFlux/Yantra/Executors/InferenceExecutionContext.hpp"
#include "MayaFlux/Yantra/OperationSpec/OperationChain.hpp"

/**
 * @file InferenceRecords.hpp
 * @brief The results of a model as structs, and structs as what it is given.
 */

namespace MayaFlux::Yantra {

namespace detail {

    /** @brief What a row of a tensor becomes: a number, a vector of glm, or an array of either. */
    template <typename T>
    struct RecordCell {
        static constexpr size_t width = 0;
    };

    template <typename T>
        requires std::is_arithmetic_v<T>
    struct RecordCell<T> {
        static constexpr size_t width = 1;

        static T of(const float* from)
        {
            if constexpr (std::same_as<T, bool>) {
                return *from != 0.0F;
            } else if constexpr (std::integral<T>) {
                return static_cast<T>(std::llround(*from));
            } else {
                return static_cast<T>(*from);
            }
        }

        static void to(const T& value, float* out) { *out = static_cast<float>(value); }
    };

    template <GlmVectorType T>
    struct RecordCell<T> {
        using Part = RecordCell<typename T::value_type>;
        static constexpr size_t width = Part::width * static_cast<size_t>(T::length());

        static T of(const float* from)
        {
            T value {};
            for (glm::length_t i = 0; i < T::length(); ++i) {
                value[i] = Part::of(from + static_cast<size_t>(i) * Part::width);
            }
            return value;
        }

        static void to(const T& value, float* out)
        {
            for (glm::length_t i = 0; i < T::length(); ++i) {
                Part::to(value[i], out + static_cast<size_t>(i) * Part::width);
            }
        }
    };

    template <typename T, size_t Count>
    struct RecordCell<std::array<T, Count>> {
        using Part = RecordCell<T>;
        static constexpr size_t width = Part::width * Count;

        static std::array<T, Count> of(const float* from)
        {
            std::array<T, Count> value {};
            for (size_t i = 0; i < Count; ++i) {
                value[i] = Part::of(from + i * Part::width);
            }
            return value;
        }

        static void to(const std::array<T, Count>& value, float* out)
        {
            for (size_t i = 0; i < Count; ++i) {
                Part::to(value[i], out + i * Part::width);
            }
        }
    };

    /** @brief Whether a member is a list of what a RecordCell takes, and of what. */
    template <typename T>
    struct RecordList {
        static constexpr bool is = false;
    };

    template <typename T>
    struct RecordList<std::vector<T>> {
        static constexpr bool is = RecordCell<T>::width > 0 && !std::same_as<T, bool>;
        using Cell = RecordCell<T>;
    };

    template <typename... Args>
    [[noreturn]] void refuse_records(std::source_location where, std::format_string<Args...> format, Args&&... args)
    {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::ComputeMatrix, where,
            "InferenceRecords: {}", std::format(format, std::forward<Args>(args)...));
    }

    /** @brief A member as a coordinate of a region: a number is one axis, a glm vector one for each of its parts. Below 0 is 0. */
    template <typename T>
    [[nodiscard]] std::vector<uint64_t> coordinate_of(const T& value)
    {
        const auto place = [](auto part) { return static_cast<uint64_t>(std::max<int64_t>(std::llround(static_cast<double>(part)), 0)); };
        if constexpr (GlmVectorType<T>) {
            std::vector<uint64_t> out;
            for (glm::length_t i = 0; i < T::length(); ++i) {
                out.push_back(place(value[i]));
            }
            return out;
        } else {
            static_assert(std::is_arithmetic_v<T>, "A region begins and ends at numbers or glm vectors");
            return { place(value) };
        }
    }

    /** @brief What a point's attribute holds a member as, or void for one it cannot hold. */
    template <typename T>
    using attribute_t = std::conditional_t<std::same_as<T, glm::vec2> || std::same_as<T, glm::vec3> || std::same_as<T, glm::vec4>, T,
        std::conditional_t<std::unsigned_integral<T>, uint32_t, std::conditional_t<std::is_arithmetic_v<T>, float, void>>>;

}

/**
 * @brief Structs as regions, each with its struct as an attribute of the struct's type.
 *
 * For what works on spans of sound, frames of a film or boxes of a tensor. One that ends before it begins is left out.
 * @code
 * const auto group = regions_of<&Onset::first, &Onset::last>(std::span<const Onset>(onsets));
 * const float strength = group.regions.front().get<Onset>()->strength;
 * @endcode
 *
 * @tparam Start Member with the first coordinate, a number or a glm vector, in the order of the region's axes.
 * @tparam End Member with the last, which the region includes. Start for a region of one place.
 */
template <auto Start, auto End = Start, typename Record>
[[nodiscard]] Kakshya::RegionGroup regions_of(std::span<const Record> records)
{
    Kakshya::RegionGroup group { std::string(Reflect::short_type_name<Record>()) };
    for (const Record& record : records) {
        auto first = detail::coordinate_of(record.*Start);
        auto last = detail::coordinate_of(record.*End);
        if (!std::ranges::equal(first, last, std::ranges::less_equal {})) {
            continue;
        }
        Kakshya::Region region(std::move(first), std::move(last));
        region.set(record);
        group.add_region(region);
    }
    return group;
}

/**
 * @brief Structs as one frame of points, which point and line buffers, courses and assemblies take.
 *
 * Every other member of a described struct that is a number or a glm vector goes with the points
 * as an attribute of its name.
 *
 * @tparam Position Member with the place, a glm::vec2 or glm::vec3.
 * @tparam Id Member with a whole number that names the point from frame to frame, where there is one.
 */
template <auto Position, auto Id = nullptr, typename Record>
[[nodiscard]] std::shared_ptr<const Kakshya::SpatialData> points_of(std::span<const Record> records)
{
    auto data = std::make_shared<Kakshya::SpatialData>();
    data->topology = Portal::Graphics::PrimitiveTopology::POINT_LIST;
    data->vertices.reserve(records.size());
    for (const Record& record : records) {
        Kakshya::Vertex vertex {};
        if constexpr (std::same_as<std::remove_cvref_t<decltype(record.*Position)>, glm::vec2>) {
            vertex.position = { record.*Position, 0.0F };
        } else {
            vertex.position = record.*Position;
        }
        data->vertices.push_back(vertex);
        if constexpr (!std::same_as<decltype(Id), std::nullptr_t>) {
            data->ids.push_back(static_cast<uint64_t>(record.*Id));
        }
    }
    if constexpr (Reflect::Described<Record>) {
        const auto attach = [&]<typename Member>(const Member& member) {
            using Held = detail::attribute_t<typename Member::value_type>;
            constexpr bool is_named_already = [] {
                if constexpr (std::same_as<decltype(Member::pointer), decltype(Position)>) {
                    return Member::pointer == Position;
                } else if constexpr (std::same_as<std::remove_cv_t<decltype(Member::pointer)>, std::remove_cv_t<decltype(Id)>>) {
                    return Member::pointer == Id;
                } else {
                    return false;
                }
            }();
            if constexpr (!std::is_void_v<Held> && !is_named_already) {
                std::vector<Held> values;
                values.reserve(records.size());
                std::ranges::transform(records, std::back_inserter(values), [&](const Record& record) { return static_cast<Held>(member.get(record)); });
                data->attributes.push_back({ .name = std::string(member.name), .scope = Kakshya::SpatialScope::Varying, .values = std::move(values) });
            }
        };
        std::apply([&](const auto&... members) { (attach(members), ...); }, Reflect::Generated::Description<Record>::members());
    }
    return data;
}

/** @brief The points of points_of as an assembly of one row, for what draws, moves or orchestrates assemblies. */
template <auto Position, auto Id = nullptr, typename Record>
[[nodiscard]] std::shared_ptr<Kakshya::MeshAssemblyContainer> assembly_of(std::span<const Record> records)
{
    auto assembly = std::make_shared<Kakshya::MeshAssemblyContainer>();
    const std::string name(Reflect::short_type_name<Record>());
    Kakshya::MeshAssemblyInsertion put(*assembly);
    const size_t source = put.add_points(*points_of<Position, Id>(records), name);
    static_cast<void>(put.add_instance(name, source));
    return assembly;
}

/**
 * @class InferenceRecords
 * @brief Which value of a graph is which member of a struct.
 *
 * A model gives a tensor for each thing it says and a program wants a struct for each
 * point, person or event. Name them once, by member:
 * @code
 * const auto& outputs = model.graph.outputs();
 * InferenceRecords<TrackResult> tracks;
 * tracks.fill<&TrackResult::position>(outputs[0]).fill<&TrackResult::error>(outputs[1]);
 *
 * context.record();
 * for (const TrackResult& track : tracks.rows(context)) { ... }
 * @endcode
 *
 * rows() gives a struct for each row, a row being as many floats as the member has: one for a
 * number, three for a glm::vec3, and for a std::vector all there are. one() gives a single
 * struct for the run, whose std::vector members have every row and whose tensor members stay
 * on the device. What a member needs done to it first, such as a sigmoid or a threshold, is
 * a step of the graph. A bool is true where the number is not 0.
 *
 * feed() goes the other way and gives an input the values of a member, a row for each struct.
 *
 * Members that nothing fills keep what the struct gives them.
 *
 * The rows go on as what the rest of the library works with: array() for a chain or a file, regions() for
 * containers and samplers, points() for anything that draws or plays frames of points, and assembly() for
 * scenes. ModelOperation makes an operation of any of them. regions_of, points_of and assembly_of do the
 * same for structs that come from elsewhere.
 */
template <typename Record>
class InferenceRecords {
public:
    using Value = InferenceGraph::Value;

    /** @brief Let an output or a kept value fill a member. */
    template <auto Member>
    InferenceRecords& fill(Value value)
    {
        using Held = typename MayaFlux::detail::MemberOf<Member>::value_type;
        using Cell = detail::RecordCell<Held>;
        using List = detail::RecordList<Held>;
        Filled filled { .value = value };
        if constexpr (std::same_as<Held, std::shared_ptr<Kakshya::TensorContainer>>) {
            filled.hold = [](Record& record, std::shared_ptr<Kakshya::TensorContainer> tensor) { record.*Member = std::move(tensor); };
        } else if constexpr (List::is) {
            filled.cell = List::Cell::width;
            filled.list = true;
            filled.put = [](Record& record, std::span<const float> row) {
                auto& list = record.*Member;
                list.clear();
                list.reserve(row.size() / List::Cell::width);
                for (size_t at = 0; at + List::Cell::width <= row.size(); at += List::Cell::width) {
                    list.push_back(List::Cell::of(row.data() + at));
                }
            };
        } else {
            static_assert(Cell::width > 0, "A member is filled with numbers, glm vectors, arrays or lists of those, or a tensor container");
            filled.cell = Cell::width;
            filled.put = [](Record& record, std::span<const float> row) { record.*Member = Cell::of(row.data()); };
        }
        m_filled.push_back(std::move(filled));
        return *this;
    }

    /** @brief Give an input the values of a member, which is a number, a glm vector or an array of either. */
    template <auto Member>
    InferenceRecords& feed(Value input)
    {
        using Held = typename MayaFlux::detail::MemberOf<Member>::value_type;
        using Cell = detail::RecordCell<Held>;
        static_assert(Cell::width > 0, "An input is fed from numbers, glm vectors, or arrays of those");
        m_fed.push_back({ .input = input, .cell = Cell::width, .take = [](const Record& record, float* out) { Cell::to(record.*Member, out); } });
        return *this;
    }

    /**
     * @brief Read only as many rows as this value says, such as the count that comes with what a mask picks.
     * @param count An output or a kept value of one number.
     */
    InferenceRecords& counted(Value count)
    {
        m_count = count;
        return *this;
    }

    /**
     * @brief A struct for each row of the latest run. Waits for it.
     * @throws std::invalid_argument When a value was not run or is not an output or kept, its rows do not hold what the
     *         member has, two have another number of rows, or a tensor is filled, which has none.
     */
    [[nodiscard]] std::vector<Record> rows(InferenceExecutionContext& context) const
    {
        std::vector<Record> out;
        std::optional<size_t> count;
        for (const auto& filled : m_filled) {
            if (filled.hold) {
                detail::refuse_records(std::source_location::current(), "value {} fills a tensor, which one() gives and a row does not", filled.value.index);
            }
            const auto [values, number, width] = read(context, filled);
            if (count && *count != number) {
                detail::refuse_records(std::source_location::current(), "value {} has {} rows where the ones before it have {}", filled.value.index, number, *count);
            }
            count = number;
            out.resize(first_of(context, number));
            for (size_t row = 0; row < out.size(); ++row) {
                filled.put(out[row], std::span(values).subspan(row * width, width));
            }
        }
        return out;
    }

    /** @brief The rows as records, a field for each member of the described struct. Waits and throws as rows(). */
    [[nodiscard]] Kakshya::CompositeArray array(InferenceExecutionContext& context) const
        requires Reflect::Described<Record>
    {
        return detail::member_records<Record>(rows(context));
    }

    /** @brief The rows as regions. See regions_of. Waits and throws as rows(). */
    template <auto Start, auto End = Start>
    [[nodiscard]] Kakshya::RegionGroup regions(InferenceExecutionContext& context) const
    {
        return regions_of<Start, End>(std::span<const Record>(rows(context)));
    }

    /** @brief The rows as one frame of points. See points_of. Waits and throws as rows(). */
    template <auto Position, auto Id = nullptr>
    [[nodiscard]] std::shared_ptr<const Kakshya::SpatialData> points(InferenceExecutionContext& context) const
    {
        return points_of<Position, Id>(std::span<const Record>(rows(context)));
    }

    /** @brief The rows as an assembly. See assembly_of. Waits and throws as rows(). */
    template <auto Position, auto Id = nullptr>
    [[nodiscard]] std::shared_ptr<Kakshya::MeshAssemblyContainer> assembly(InferenceExecutionContext& context) const
    {
        return assembly_of<Position, Id>(std::span<const Record>(rows(context)));
    }

    /**
     * @brief One struct of the latest run. Waits for what is not a tensor.
     *
     * A std::vector has every row, a tensor is as InferenceExecutionContext::tensor gives it, and any
     * other member has the first row.
     *
     * @throws std::invalid_argument As rows(), or when a member is to have a row and there is none.
     */
    [[nodiscard]] Record one(InferenceExecutionContext& context) const
    {
        Record out {};
        for (const auto& filled : m_filled) {
            if (filled.hold) {
                filled.hold(out, context.tensor(filled.value));
                continue;
            }
            const auto [values, number, width] = read(context, filled);
            const size_t rows = first_of(context, number);
            if (!filled.list && rows == 0) {
                detail::refuse_records(std::source_location::current(), "value {} has no row to fill a member with", filled.value.index);
            }
            filled.put(out, std::span(values).first(filled.list ? rows * width : width));
        }
        return out;
    }

    /**
     * @brief Set every input named by feed() for the next run.
     * @throws std::invalid_argument When there are no structs, or they do not fit the shape of an input.
     */
    void set(InferenceExecutionContext& context, std::span<const Record> records) const
    {
        for (const auto& fed : m_fed) {
            const auto& inputs = context.graph().inputs();
            const auto at = std::ranges::find(inputs, fed.input.index, &Value::index);
            if (at == inputs.end()) {
                detail::refuse_records(std::source_location::current(), "value {} is not an input", fed.input.index);
            }
            std::vector<float> values(records.size() * fed.cell);
            for (size_t row = 0; row < records.size(); ++row) {
                fed.take(records[row], values.data() + row * fed.cell);
            }
            auto shape = context.graph().input_specs()[static_cast<size_t>(at - inputs.begin())].shape;
            uint64_t fixed = 1;
            std::ranges::for_each(shape, [&](uint64_t extent) { fixed *= extent == 0 ? 1 : extent; });
            const bool open = std::ranges::count(shape, 0U) == 1;
            if (values.empty() || values.size() % fixed != 0 || (!open && values.size() != fixed) || std::ranges::count(shape, 0U) > 1) {
                detail::refuse_records(std::source_location::current(), "{} structs of {} numbers do not fit input {} of {}", records.size(), fed.cell,
                    fed.input.index, TensorKernels::detail::shape_text(shape));
            }
            std::ranges::replace(shape, uint64_t { 0 }, values.size() / fixed);
            context.set(fed.input, std::move(shape), values);
        }
    }

private:
    struct Filled {
        Value value;
        /** Floats one cell has. 0 for a tensor. */
        size_t cell {};
        /** The member takes any number of cells. */
        bool list { false };
        std::function<void(Record&, std::span<const float>)> put {};
        std::function<void(Record&, std::shared_ptr<Kakshya::TensorContainer>)> hold {};
    };

    struct Fed {
        Value input;
        size_t cell {};
        std::function<void(const Record&, float*)> take;
    };

    struct Read {
        std::vector<float> values;
        size_t rows {};
        size_t width {};
    };

    /** The rows of a value: along its first axis that is not 1, or as many as cells of the member fit its last axes. */
    [[nodiscard]] static Read read(InferenceExecutionContext& context, const Filled& filled)
    {
        const auto spec = context.spec(filled.value);
        Read out { .values = context.read(filled.value) };
        if (!spec || out.values.empty()) {
            detail::refuse_records(std::source_location::current(), "value {} was not run, or is neither an output nor kept", filled.value.index);
        }
        if (filled.list) {
            const auto first = std::ranges::find_if(spec->shape, [](uint64_t extent) { return extent != 1; });
            out.rows = first == spec->shape.end() ? 1 : static_cast<size_t>(*first);
            out.width = out.values.size() / out.rows;
        } else {
            size_t last = 1;
            for (size_t axis = spec->shape.size(); last < filled.cell && axis-- > 0;) {
                last *= static_cast<size_t>(spec->shape[axis]);
            }
            out.width = last == filled.cell ? filled.cell : 0;
            out.rows = out.width == 0 ? 0 : out.values.size() / out.width;
        }
        if (out.width == 0 || out.width % filled.cell != 0) {
            detail::refuse_records(std::source_location::current(), "value {} is {}, whose rows do not hold the {} numbers of its member",
                filled.value.index, TensorKernels::detail::shape_text(spec->shape), filled.cell);
        }
        return out;
    }

    [[nodiscard]] size_t first_of(InferenceExecutionContext& context, size_t rows) const
    {
        if (!m_count) {
            return rows;
        }
        const auto count = context.read(*m_count);
        if (count.size() != 1) {
            detail::refuse_records(std::source_location::current(), "the count, value {}, is not one number", m_count->index);
        }
        return std::min(rows, static_cast<size_t>(std::max(count.front(), 0.0F)));
    }

    std::vector<Filled> m_filled;
    std::vector<Fed> m_fed;
    std::optional<Value> m_count;
};

} // namespace MayaFlux::Yantra
