#include "ExportedModel.hpp"

#include "MayaFlux/IO/Tensor/ExportedProgram.hpp"

namespace MayaFlux::Yantra {

namespace {

    using namespace TensorKernels;
    using IO::ExportedArgument;
    using IO::ExportedInt;
    using IO::ExportedName;
    using IO::ExportedNode;
    using IO::ExportedOther;
    using IO::ExportedProgram;
    using Extent = IO::ExportedExtent;
    using Extents = std::vector<Extent>;
    using Order = std::vector<size_t>;
    using Value = InferenceGraph::Value;
    using Weight = InferenceGraph::Weight;

    /** An operator, or a use of one, that has no translation. */
    struct Unsupported : std::runtime_error {
        using std::runtime_error::runtime_error;
    };

    /** A step whose input already failed, which is reported once and not again. */
    struct Unavailable { };

    /** Values known when the model is read: a tensor of the file, or one computed from them. */
    struct Known {
        std::shared_ptr<const std::vector<float>> values;
        std::string tensor;
    };

    /**
     * A tensor of the PyTorch graph. order says which of its axes lies where in memory, slowest first, so that
     * moving axes about costs nothing until a kernel needs them in another order. lies is the shape value has in our
     * graph: the same elements in the same order, with axes joined or left out.
     */
    struct Held {
        Extents shape {};
        Order order {};
        Extents lies {};
        Value value {};
        std::optional<Known> known {};
        size_t storage {};
        std::string missing {};
    };

    [[nodiscard]] bool is_unit(const Extent& extent) { return extent.size == 1 && !extent.free; }

    [[nodiscard]] bool same(const Extent& a, const Extent& b) { return a.size == b.size && a.free == b.free; }

    [[nodiscard]] Extent joined(const Extents& extents, size_t first, size_t last)
    {
        Extent out { .size = 1 };
        for (size_t i = first; i < last; ++i) {
            out.size *= extents[i].size;
            out.free = out.free || extents[i].free;
        }
        return out;
    }

    [[nodiscard]] Order counted(size_t rank)
    {
        Order order(rank);
        std::iota(order.begin(), order.end(), size_t { 0 });
        return order;
    }

    [[nodiscard]] Extents in_order(const Extents& shape, const Order& order)
    {
        Extents out;
        std::ranges::transform(order, std::back_inserter(out), [&](size_t axis) { return shape[axis]; });
        return out;
    }

    [[nodiscard]] std::vector<uint64_t> sizes_of(const Extents& extents)
    {
        std::vector<uint64_t> out;
        std::ranges::transform(extents, std::back_inserter(out), &Extent::size);
        return out;
    }

    [[nodiscard]] uint32_t narrow(uint64_t value) { return static_cast<uint32_t>(value); }

    /** The arguments of one call. What a translation never asked about is refused, so that nothing is dropped unseen. */
    class Arguments {
    public:
        explicit Arguments(const ExportedNode& node)
            : m_node(node)
            , m_read(node.arguments.size(), false)
        {
        }

        [[nodiscard]] const ExportedArgument* find(std::string_view name)
        {
            for (size_t i = 0; i < m_node.arguments.size(); ++i) {
                if (m_node.arguments[i].first == name) {
                    m_read[i] = true;
                    return std::holds_alternative<std::monostate>(m_node.arguments[i].second) ? nullptr : &m_node.arguments[i].second;
                }
            }
            return nullptr;
        }

        template <typename T>
        [[nodiscard]] const T* as(std::string_view name)
        {
            const auto* found = find(name);
            if (!found) {
                return nullptr;
            }
            const auto* typed = std::get_if<T>(found);
            if (!typed) {
                throw Unsupported(std::format("its argument {} is of a kind that is not supported", name));
            }
            return typed;
        }

        [[nodiscard]] bool flag(std::string_view name, bool otherwise)
        {
            const auto* found = as<bool>(name);
            return found ? *found : otherwise;
        }

        [[nodiscard]] double number(std::string_view name, double otherwise)
        {
            const auto* found = find(name);
            if (!found) {
                return otherwise;
            }
            if (const auto* real = std::get_if<double>(found)) {
                return *real;
            }
            if (const auto* whole = std::get_if<ExportedInt>(found); whole && whole->name.empty()) {
                return static_cast<double>(whole->value);
            }
            throw Unsupported(std::format("its argument {} is not a number the file holds", name));
        }

        [[nodiscard]] int64_t whole(std::string_view name, int64_t otherwise)
        {
            const auto* found = as<ExportedInt>(name);
            return found ? fixed(*found, name) : otherwise;
        }

        /** One number for every axis, from a list with as many or with one. */
        [[nodiscard]] std::vector<int64_t> each(std::string_view name, size_t count, int64_t otherwise)
        {
            const auto* found = as<std::vector<ExportedInt>>(name);
            if (!found || found->empty()) {
                return std::vector<int64_t>(count, otherwise);
            }
            std::vector<int64_t> out;
            for (size_t i = 0; i < count; ++i) {
                out.push_back(fixed(found->size() == 1 ? found->front() : found->at(i), name));
            }
            return out;
        }

        [[nodiscard]] uint32_t one(std::string_view name, size_t count, int64_t otherwise)
        {
            const auto values = each(name, count, otherwise);
            if (std::ranges::adjacent_find(values, std::ranges::not_equal_to {}) != values.end() || values.front() < 0) {
                throw Unsupported(std::format("its {} differs from axis to axis", name));
            }
            return narrow(static_cast<uint64_t>(values.front()));
        }

        void ignore(std::initializer_list<std::string_view> names)
        {
            for (const auto name : names) {
                static_cast<void>(find(name));
            }
        }

        void finish() const
        {
            for (size_t i = 0; i < m_read.size(); ++i) {
                if (!m_read[i] && !std::holds_alternative<std::monostate>(m_node.arguments[i].second)) {
                    throw Unsupported(std::format("its argument {} is not supported", m_node.arguments[i].first));
                }
            }
        }

    private:
        static int64_t fixed(const ExportedInt& value, std::string_view name)
        {
            if (!value.name.empty()) {
                throw Unsupported(std::format("its {} depends on the length of the input", name));
            }
            return value.value;
        }

        const ExportedNode& m_node;
        std::vector<bool> m_read;
    };

    class Translator {
    public:
        Translator(const ExportedProgram& program, const StoredTensor& stored, InferenceGraph::StateUse state, bool any_length)
            : m_program(program)
            , m_stored(stored)
            , m_state(state)
            , m_any_length(any_length)
        {
        }

        /** Whether a number of the graph was applied along an axis whose length may vary. */
        [[nodiscard]] bool wrote_length() const noexcept { return m_wrote_length; }

        [[nodiscard]] std::expected<ExportedModel, std::string> run()
        {
            if (m_program.writes_stored) {
                return std::unexpected("the model changes its own weights or buffers as it runs, which is not supported");
            }
            std::vector<std::string> problems;
            for (const auto& name : m_program.inputs) {
                take_input(name, problems);
            }
            for (const auto& [name, tensor] : m_program.stored) {
                const auto shape = shape_of(name);
                Held held { .shape = shape, .order = counted(shape.size()), .lies = shape, .value = {}, .known = Known { .values = {}, .tensor = tensor }, .storage = m_storages++, .missing = {} };
                m_held.insert_or_assign(name, std::move(held));
            }
            for (const auto& node : m_program.nodes) {
                translate(node, problems);
            }
            if (problems.empty()) {
                for (const auto& name : m_program.outputs) {
                    try {
                        const Held out = live(held(name));
                        m_model.graph.output(shaped(arranged(out, counted(out.shape.size())), out.shape));
                    } catch (const Unsupported& why) {
                        problems.push_back(std::format("output {}: {}", name, why.what()));
                    } catch (const Unavailable&) {
                        problems.push_back(std::format("output {} is something this reader does not keep", name));
                    }
                }
            }
            if (!problems.empty()) {
                std::string all = std::format("{} of the model's {} steps cannot run:", problems.size(), m_program.nodes.size());
                for (const auto& problem : problems) {
                    all += "\n  " + problem;
                }
                return std::unexpected(std::move(all));
            }
            return std::move(m_model);
        }

    private:
        using Handler = void (Translator::*)(const ExportedNode&, Arguments&);

        void take_input(const std::string& name, std::vector<std::string>& problems)
        {
            const auto dtype = m_program.dtypes.find(name);
            if (dtype == m_program.dtypes.end() || dtype->second != Kakshya::TensorDType::of<float>()) {
                problems.push_back(std::format("input {} does not hold float32", name));
                m_held[name].missing = "failed";
                return;
            }
            Extents shape = shape_of(name);
            if (!m_any_length) {
                std::ranges::for_each(shape, [](Extent& extent) { extent.free = false; });
            }
            auto spec = Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), open_shape(shape));
            const Value value = m_model.graph.input(std::move(spec));
            m_held.insert_or_assign(name, Held { .shape = shape, .order = counted(shape.size()), .lies = shape, .value = value, .known = std::nullopt, .storage = m_storages++, .missing = {} });
        }

        void translate(const ExportedNode& node, std::vector<std::string>& problems)
        {
            const auto fail = [&](std::string_view why) {
                std::string line = std::format("{}: {}", node.target, why);
                if (!node.source.empty()) {
                    line += " (" + node.source + ")";
                }
                problems.push_back(std::move(line));
                for (const auto& name : node.results) {
                    m_held[name] = Held { .missing = "failed" };
                }
            };
            const auto found = handlers().find(node.target);
            if (found == handlers().end()) {
                fail("this operator is not supported");
                return;
            }
            try {
                Arguments arguments(node);
                (this->*found->second)(node, arguments);
                arguments.finish();
            } catch (const Unsupported& why) {
                fail(why.what());
            } catch (const Unavailable&) {
                for (const auto& name : node.results) {
                    m_held[name] = Held { .missing = "failed" };
                }
            }
        }

        // ------------------------------------------------------------------
        // Tensors
        // ------------------------------------------------------------------

        [[nodiscard]] Extents shape_of(const std::string& name) const
        {
            const auto found = m_program.shapes.find(name);
            if (found == m_program.shapes.end()) {
                throw Unsupported(std::format("the file gives no shape for {}", name));
            }
            return found->second;
        }

        [[nodiscard]] const Held& held(const std::string& name) const
        {
            const auto found = m_held.find(name);
            if (found == m_held.end()) {
                throw Unsupported(std::format("{} is used before it is made", name));
            }
            if (!found->second.missing.empty()) {
                if (found->second.missing != "failed") {
                    throw Unsupported(found->second.missing);
                }
                throw Unavailable {};
            }
            return found->second;
        }

        [[nodiscard]] Held input(Arguments& arguments, std::string_view name) const
        {
            const auto* found = arguments.as<ExportedName>(name);
            if (!found) {
                throw Unsupported(std::format("it has no {}", name));
            }
            return held(found->name);
        }

        [[nodiscard]] std::optional<Held> optional(Arguments& arguments, std::string_view name) const
        {
            const auto* found = arguments.as<ExportedName>(name);
            return found && !found->name.empty() ? std::optional(held(found->name)) : std::nullopt;
        }

        void give(const ExportedNode& node, Held out, size_t result = 0)
        {
            m_held.insert_or_assign(node.results.at(result), std::move(out));
        }

        /** A tensor made by a step: the memory order of the one it follows, with memory of its own. */
        [[nodiscard]] Held made(const Held& like, Value value, Extents lies)
        {
            Held out = like;
            out.value = value;
            out.lies = std::move(lies);
            out.known.reset();
            out.storage = m_storages++;
            return out;
        }

        [[nodiscard]] static size_t axis_of(int64_t axis, size_t rank)
        {
            const int64_t at = axis < 0 ? axis + static_cast<int64_t>(rank) : axis;
            if (at < 0 || at >= static_cast<int64_t>(rank)) {
                throw Unsupported(std::format("axis {} of a tensor of {} axes", axis, rank));
            }
            return static_cast<size_t>(at);
        }

        [[nodiscard]] static size_t place_of(const Held& of, size_t axis)
        {
            return static_cast<size_t>(std::ranges::find(of.order, axis) - of.order.begin());
        }

        /** A shape for the graph, 0 for the one extent that may vary. */
        [[nodiscard]] static std::vector<uint64_t> open_shape(const Extents& extents)
        {
            std::vector<uint64_t> out;
            for (const auto& extent : extents) {
                out.push_back(extent.free ? 0 : extent.size);
            }
            return out;
        }

        /** The value of a tensor under another shape of the same elements in the same order. */
        [[nodiscard]] Value shaped(const Held& of, const Extents& shape)
        {
            if (std::ranges::equal(of.lies, shape, same)) {
                return of.value;
            }
            if (std::ranges::count_if(shape, &Extent::free) > 1) {
                throw Unsupported("two of its lengths may vary at once");
            }
            return m_model.graph.add(Reshape { open_shape(shape) }, { of.value });
        }

        [[nodiscard]] static Order without_units(const Held& of, const Order& order)
        {
            Order out;
            std::ranges::copy_if(order, std::back_inserter(out), [&](size_t axis) { return !is_unit(of.shape[axis]); });
            return out;
        }

        /** The values of a known tensor with its axes in this order. */
        [[nodiscard]] std::vector<float> known_values(const Held& of, const Order& order)
        {
            const auto& source = *load(of);
            const Extents from = in_order(of.shape, of.order);
            const Extents to = in_order(of.shape, order);
            std::vector<uint64_t> strides(of.shape.size(), 1);
            uint64_t stride = 1;
            for (size_t i = of.order.size(); i-- > 0;) {
                strides[of.order[i]] = stride;
                stride *= from[i].size;
            }
            if (stride != source.size()) {
                throw Unsupported("a weight does not hold as many values as its shape");
            }
            std::vector<float> out(source.size());
            for (size_t at = 0; at < out.size(); ++at) {
                size_t rest = at;
                size_t index = 0;
                for (size_t i = order.size(); i-- > 0;) {
                    index += (rest % to[i].size) * strides[order[i]];
                    rest /= to[i].size;
                }
                out[at] = source[index];
            }
            return out;
        }

        [[nodiscard]] std::shared_ptr<const std::vector<float>> load(const Held& of)
        {
            if (of.known->values) {
                return of.known->values;
            }
            auto& kept = m_loaded[of.known->tensor];
            if (!kept) {
                const auto values = float32_values(stored_tensor(of.known->tensor));
                if (!values) {
                    throw Unsupported(std::format("the tensor {} {}", of.known->tensor, values.error()));
                }
                kept = std::make_shared<const std::vector<float>>(*values);
            }
            return kept;
        }

        [[nodiscard]] Kakshya::TensorData stored_tensor(const std::string& name) const
        {
            auto tensor = m_stored(name);
            if (!tensor) {
                throw Unsupported(std::format("the tensor {} is not in the file", name));
            }
            return std::move(*tensor);
        }

        [[nodiscard]] Held known(Extents shape, std::vector<float> values)
        {
            const size_t rank = shape.size();
            return { .shape = shape, .order = counted(rank), .lies = std::move(shape), .value = {},
                .known = Known { .values = std::make_shared<const std::vector<float>>(std::move(values)), .tensor = {} }, .storage = m_storages++, .missing = {} };
        }

        [[nodiscard]] std::vector<float> known_values(const Held& of) { return known_values(of, counted(of.shape.size())); }

        [[nodiscard]] static Kakshya::TensorData tensor_of(const std::vector<float>& values, std::vector<uint64_t> shape)
        {
            return *Kakshya::TensorData::from_values<float>(values, std::move(shape));
        }

        /** A known tensor as a weight of this shape. One the file holds as it is keeps its name and is not copied. */
        [[nodiscard]] Weight weight(const Held& of, const std::vector<uint64_t>& shape)
        {
            if (!of.known) {
                throw Unsupported("a weight of it is computed while the model runs");
            }
            if (joined(of.shape, 0, of.shape.size()).size != Extent { TensorKernels::detail::element_count(shape) }.size) {
                throw Unsupported(std::format("a weight of it has the shape {} where {} is needed",
                    TensorKernels::detail::shape_text(sizes_of(of.shape)), TensorKernels::detail::shape_text(shape)));
            }
            const bool untouched = !of.known->tensor.empty() && of.order == counted(of.shape.size()) && sizes_of(of.shape) == shape;
            if (!untouched) {
                return m_model.graph.weight(tensor_of(known_values(of), shape));
            }
            const auto [at, added] = m_weights.try_emplace(of.known->tensor);
            if (added) {
                auto tensor = stored_tensor(of.known->tensor);
                if (tensor.spec().shape != shape) {
                    throw Unsupported(std::format("the tensor {} has another shape than the graph says", of.known->tensor));
                }
                m_model.weights.tensors.push_back(std::move(tensor));
                at->second = m_model.graph.weight(TensorRequirement { of.known->tensor, shape });
            }
            return at->second;
        }

        /** A tensor the graph can read. One known beforehand becomes a value, its axes in the order asked for. */
        [[nodiscard]] Held live(const Held& of, std::optional<Order> order = std::nullopt)
        {
            if (!of.known) {
                return of;
            }
            const Order laid = order.value_or(of.order);
            const Extents lies = in_order(of.shape, laid);
            Held out = of;
            out.order = laid;
            out.lies = lies;
            out.known.reset();
            out.value = m_model.graph.add(Constant {}, {}, { m_model.graph.weight(tensor_of(known_values(of, laid), sizes_of(lies))) });
            return out;
        }

        /** The tensor with its axes in this order in memory, moved only if they are not. */
        [[nodiscard]] Held arranged(const Held& of, const Order& wanted)
        {
            if (of.known) {
                return live(of, wanted);
            }
            const Order now = without_units(of, of.order);
            const Order next = without_units(of, wanted);
            Held out = of;
            out.order = wanted;
            if (now == next) {
                return out;
            }

            std::vector<std::pair<size_t, size_t>> runs;
            for (const size_t axis : next) {
                const auto at = static_cast<size_t>(std::ranges::find(now, axis) - now.begin());
                if (!runs.empty() && runs.back().first + runs.back().second == at) {
                    ++runs.back().second;
                } else {
                    runs.emplace_back(at, 1);
                }
            }
            if (runs.size() > permute_max_axes) {
                throw Unsupported("its axes are reordered in more pieces than can be moved at once");
            }
            auto sorted = runs;
            std::ranges::sort(sorted);
            const Extents extents = in_order(of.shape, now);
            Extents shape;
            for (const auto& [first, count] : sorted) {
                shape.push_back(joined(extents, first, first + count));
            }
            Permute layer;
            Extents lies;
            for (const auto& run : runs) {
                const auto from = static_cast<size_t>(std::ranges::find(sorted, run) - sorted.begin());
                layer.order.push_back(narrow(from));
                lies.push_back(shape[from]);
            }
            out.value = m_model.graph.add(std::move(layer), { shaped(of, shape) });
            out.lies = std::move(lies);
            return out;
        }

        /** The tensor as [before, axis, after], by where the axis lies in memory. */
        struct Around {
            Value value;
            Extents lies;
        };

        [[nodiscard]] Around around(const Held& of, size_t axis)
        {
            const Extents laid = in_order(of.shape, of.order);
            const size_t at = place_of(of, axis);
            Extents lies { joined(laid, 0, at), laid[at], joined(laid, at + 1, laid.size()) };
            const Value value = shaped(of, lies);
            return { .value = value, .lies = std::move(lies) };
        }

        /** A layer that keeps the shape and works along one axis. */
        [[nodiscard]] Held along(const Held& of, size_t axis, InferenceGraph::Layer layer, std::vector<Weight> weights = {})
        {
            const auto [value, lies] = around(of, axis);
            return made(of, m_model.graph.add(std::move(layer), { value }, std::move(weights)), lies);
        }

        void length_is_written() { m_wrote_length = true; }

        // ------------------------------------------------------------------
        // Shape
        // ------------------------------------------------------------------

        /** How the size of one axis of a view was given. */
        enum class Said : uint8_t {
            Written, ///< As a number
            Follows ///< As what is left, or from the shape of a tensor
        };

        /**
         * The tensor under another logical shape. An axis may be split where it lies, and axes joined where they
         * lie side by side, so nothing moves unless joined axes are apart.
         */
        [[nodiscard]] Held viewed(Held of, Extents shape, const std::vector<Said>& said)
        {
            const Order old_axes = without_units(of, counted(of.shape.size()));
            Order new_axes;
            for (size_t axis = 0; axis < shape.size(); ++axis) {
                shape[axis].free = false;
                if (shape[axis].size != 1) {
                    new_axes.push_back(axis);
                }
            }

            struct Group {
                Order from;
                Order to;
            };
            std::vector<Group> groups;
            size_t i = 0;
            size_t j = 0;
            while (i < old_axes.size() || j < new_axes.size()) {
                if (i == old_axes.size() || j == new_axes.size()) {
                    throw Unsupported("its shapes do not hold as many elements");
                }
                Group group { .from = { old_axes[i] }, .to = { new_axes[j] } };
                uint64_t a = of.shape[old_axes[i++]].size;
                uint64_t b = shape[new_axes[j++]].size;
                while (a != b) {
                    if (a < b && i < old_axes.size()) {
                        group.from.push_back(old_axes[i]);
                        a *= of.shape[old_axes[i++]].size;
                    } else if (b < a && j < new_axes.size()) {
                        group.to.push_back(new_axes[j]);
                        b *= shape[new_axes[j++]].size;
                    } else {
                        throw Unsupported("its shapes do not hold as many elements");
                    }
                }
                groups.push_back(std::move(group));
            }

            for (const auto& group : groups) {
                const auto varying = std::ranges::count_if(group.from, [&](size_t axis) { return of.shape[axis].free; });
                if (varying == 0) {
                    continue;
                }
                Order follows;
                std::ranges::copy_if(group.to, std::back_inserter(follows), [&](size_t axis) { return said[axis] == Said::Follows; });
                if (follows.size() == 1) {
                    shape[follows.front()].free = true;
                } else if (follows.empty()) {
                    length_is_written();
                    if (group.to.size() == 1) {
                        shape[group.to.front()].free = true;
                    }
                } else {
                    throw Unsupported("it splits an axis whose length may vary in more than one way");
                }
            }

            const auto lie_together = [&](const Order& order) {
                return std::ranges::all_of(groups, [&](const Group& group) {
                    const auto at = std::ranges::search(order, group.from);
                    return !at.empty();
                });
            };
            Order now = without_units(of, of.order);
            if (!lie_together(now)) {
                of = of.known ? known(of.shape, known_values(of)) : arranged(of, counted(of.shape.size()));
                now = without_units(of, of.order);
            }

            Order order;
            for (size_t axis = 0; axis < shape.size(); ++axis) {
                if (shape[axis].size == 1 && !shape[axis].free) {
                    order.push_back(axis);
                }
            }
            for (size_t at = 0; at < now.size();) {
                const auto group = std::ranges::find_if(groups, [&](const Group& g) { return g.from.front() == now[at]; });
                order.insert(order.end(), group->to.begin(), group->to.end());
                at += group->from.size();
            }
            of.shape = std::move(shape);
            of.order = std::move(order);
            if (of.known && !of.known->tensor.empty() && of.order != counted(of.shape.size())) {
                of.known->values = load(of);
            }
            return of;
        }

        [[nodiscard]] Held viewed(Held of, const Extents& shape) { return viewed(std::move(of), shape, std::vector<Said>(shape.size(), Said::Follows)); }

        [[nodiscard]] static Held moved(Held of, const Order& axes)
        {
            Extents shape = in_order(of.shape, axes);
            for (auto& axis : of.order) {
                axis = static_cast<size_t>(std::ranges::find(axes, axis) - axes.begin());
            }
            of.shape = std::move(shape);
            return of;
        }

        /** count of an axis from first on, 0 for all that is left. */
        [[nodiscard]] Held cut(const Held& of, size_t axis, uint64_t first, uint64_t count)
        {
            Extent extent = of.shape[axis];
            const bool rest = count == 0;
            const uint64_t taken = rest ? extent.size - first : count;
            if (first == 0 && rest) {
                return of;
            }
            if (of.known) {
                const auto values = known_values(of);
                const uint64_t outer = joined(of.shape, 0, axis).size;
                const uint64_t inner = joined(of.shape, axis + 1, of.shape.size()).size;
                std::vector<float> out;
                for (uint64_t i = 0; i < outer; ++i) {
                    const auto from = values.begin() + static_cast<std::ptrdiff_t>((i * extent.size + first) * inner);
                    out.insert(out.end(), from, from + static_cast<std::ptrdiff_t>(taken * inner));
                }
                Extents shape = of.shape;
                shape[axis] = { .size = taken };
                return known(std::move(shape), std::move(out));
            }
            auto [value, lies] = around(of, axis);
            const Value part = m_model.graph.add(Slice { .axis = 1, .first = narrow(first), .count = narrow(count) }, { value });
            extent = { .size = taken, .free = extent.free && rest };
            lies[1] = extent;
            Held out = made(of, part, lies);
            out.shape[axis] = extent;
            return out;
        }

        [[nodiscard]] static Held without(Held of, size_t axis)
        {
            of.shape.erase(of.shape.begin() + static_cast<std::ptrdiff_t>(axis));
            std::erase(of.order, axis);
            for (auto& other : of.order) {
                other -= other > axis ? 1 : 0;
            }
            return of;
        }

        void pass(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "p", "memory_format", "implicit" });
            if (arguments.flag("train", false)) {
                throw Unsupported("the model was exported while training; call eval() before exporting it");
            }
            const bool named_input = std::ranges::any_of(node.arguments, [](const auto& argument) { return argument.first == "input"; });
            give(node, input(arguments, named_input ? "input" : "self"));
        }

        void size(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            m_sizes.insert_or_assign(node.results.at(0), of.shape[axis_of(arguments.whole("dim", 0), of.shape.size())]);
        }

        void transpose(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            Order axes = counted(of.shape.size());
            std::swap(axes[axis_of(arguments.whole("dim0", 0), axes.size())], axes[axis_of(arguments.whole("dim1", 0), axes.size())]);
            give(node, moved(of, axes));
        }

        void permute(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            Order axes;
            for (const int64_t axis : arguments.each("dims", of.shape.size(), 0)) {
                axes.push_back(axis_of(axis, of.shape.size()));
            }
            give(node, moved(of, axes));
        }

        void view(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const auto* sizes = arguments.as<std::vector<ExportedInt>>("size");
            if (!sizes) {
                sizes = arguments.as<std::vector<ExportedInt>>("shape");
            }
            std::vector<Said> said;
            for (const auto& size : *sizes) {
                said.push_back(size.value == -1 || !size.name.empty() ? Said::Follows : Said::Written);
            }
            give(node, viewed(of, shape_of(node.results.at(0)), said));
        }

        /** Every operator that joins, splits, adds or drops axes, its result's shape being in the file. */
        void reshape(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            arguments.ignore({ "start_dim", "end_dim", "dim" });
            Extents shape = shape_of(node.results.at(0));
            std::vector<Said> said(shape.size(), Said::Follows);
            if (const auto* sizes = arguments.as<std::vector<ExportedInt>>("sizes")) {
                const size_t axis = axis_of(arguments.whole("dim", 0), of.shape.size());
                for (size_t i = 0; i < sizes->size(); ++i) {
                    said[axis + i] = (*sizes)[i].value == -1 || !(*sizes)[i].name.empty() ? Said::Follows : Said::Written;
                }
            }
            give(node, viewed(of, std::move(shape), said));
        }

        void expand(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            arguments.ignore({ "size", "implicit" });
            const Extents shape = shape_of(node.results.at(0));
            if (sizes_of(shape) == sizes_of(of.shape)) {
                give(node, of);
                return;
            }
            if (!of.known) {
                throw Unsupported("it repeats a tensor along an axis");
            }
            give(node, known(shape, repeated(of, shape)));
        }

        /** The values of a known tensor repeated to a shape with as many axes or more. */
        [[nodiscard]] std::vector<float> repeated(const Held& of, const Extents& shape)
        {
            const auto values = known_values(of);
            const size_t added = shape.size() - of.shape.size();
            std::vector<float> out(joined(shape, 0, shape.size()).size);
            for (size_t at = 0; at < out.size(); ++at) {
                size_t rest = at;
                size_t index = 0;
                size_t stride = 1;
                for (size_t axis = shape.size(); axis-- > added;) {
                    const uint64_t extent = of.shape[axis - added].size;
                    index += extent == 1 ? 0 : (rest % shape[axis].size) * stride;
                    stride *= extent;
                    rest /= shape[axis].size;
                }
                out[at] = values[index];
            }
            return out;
        }

        void select(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const size_t axis = axis_of(arguments.whole("dim", 0), of.shape.size());
            int64_t index = arguments.whole("index", 0);
            const Extent extent = of.shape[axis];
            if (extent.free) {
                if (index < 0) {
                    throw Unsupported("it counts from the end of an axis whose length may vary");
                }
                if (index > 0) {
                    length_is_written();
                }
            }
            index += index < 0 ? static_cast<int64_t>(extent.size) : 0;
            give(node, without(cut(of, axis, static_cast<uint64_t>(index), 1), axis));
        }

        void slice(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const size_t axis = axis_of(arguments.whole("dim", 0), of.shape.size());
            const Extent extent = of.shape[axis];
            const auto size = static_cast<int64_t>(extent.size);
            if (arguments.whole("step", 1) != 1) {
                throw Unsupported("it takes only some of the elements it passes");
            }
            int64_t first = arguments.whole("start", 0);
            int64_t end = std::numeric_limits<int64_t>::max();
            if (const auto* given = arguments.as<ExportedInt>("end")) {
                if (given->name.empty()) {
                    end = given->value;
                } else {
                    const auto named = m_sizes.find(given->name);
                    if (named == m_sizes.end() || !extent.free || !same(named->second, extent)) {
                        throw Unsupported("where it ends depends on the length of the input");
                    }
                }
            }
            if (extent.free && (first < 0 || end < 0)) {
                throw Unsupported("it counts from the end of an axis whose length may vary");
            }
            if (extent.free && end != std::numeric_limits<int64_t>::max()) {
                length_is_written();
            }
            first = std::clamp<int64_t>(first < 0 ? first + size : first, 0, size);
            const bool rest = end >= size && (!extent.free || end == std::numeric_limits<int64_t>::max());
            end = std::clamp<int64_t>(end < 0 ? end + size : end, 0, size);
            if (end <= first) {
                throw Unsupported("it takes nothing");
            }
            give(node, cut(of, axis, static_cast<uint64_t>(first), rest ? 0 : static_cast<uint64_t>(end - first)));
        }

        /** chunk and split: the results lie one after another along an axis, with the sizes the file gives. */
        void split(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            arguments.ignore({ "chunks", "split_size", "split_sizes" });
            const size_t axis = axis_of(arguments.whole("dim", 0), of.shape.size());
            if (of.shape[axis].free) {
                throw Unsupported("it splits an axis whose length may vary");
            }
            uint64_t first = 0;
            for (size_t i = 0; i < node.results.size(); ++i) {
                const uint64_t count = shape_of(node.results[i])[axis].size;
                give(node, cut(of, axis, first, first == 0 && count == of.shape[axis].size ? 0 : count), i);
                first += count;
            }
        }

        void join(const ExportedNode& node, Arguments& arguments)
        {
            const auto* names = arguments.as<std::vector<ExportedName>>("tensors");
            std::vector<Held> parts;
            std::ranges::transform(*names, std::back_inserter(parts), [&](const ExportedName& name) { return held(name.name); });
            const size_t axis = axis_of(arguments.whole("dim", 0), parts.at(0).shape.size());
            const auto lead = std::ranges::find_if(parts, [](const Held& part) { return !part.known; });
            const Order order = lead != parts.end() ? lead->order : counted(parts.front().shape.size());
            std::vector<Value> values;
            Extent total { .size = 0 };
            for (const auto& part : parts) {
                const Held laid = arranged(part, order);
                values.push_back(shaped(laid, in_order(laid.shape, order)));
                total.size += part.shape[axis].size;
                total.free = total.free || part.shape[axis].free;
            }
            Held out = lead != parts.end() ? *lead : parts.front();
            out.order = order;
            out.shape[axis] = total;
            const Value value = m_model.graph.add(Concat { .axis = narrow(place_of(out, axis)) }, std::move(values));
            give(node, made(out, value, in_order(out.shape, order)));
        }

        // ------------------------------------------------------------------
        // Element by element
        // ------------------------------------------------------------------

        [[nodiscard]] Held mapped(const Held& of, const Map& layer)
        {
            const Held from = live(of);
            return made(from, m_model.graph.add(layer, { from.value }), from.lies);
        }

        template <Activation Function>
        void activate(const ExportedNode& node, Arguments& arguments)
        {
            if constexpr (Function == Activation::Gelu) {
                if (const auto* kind = arguments.as<std::string>("approximate"); kind && *kind != "none") {
                    throw Unsupported("its approximation by tanh is not supported");
                }
            }
            give(node, mapped(input(arguments, "self"), Map { .function = Function }));
        }

        template <Activation Function>
        void activate_in_place(const ExportedNode& node, Arguments& arguments)
        {
            const std::string name = arguments.as<ExportedName>("self")->name;
            const Held before = held(name);
            activate<Function>(node, arguments);
            const Held after = held(node.results.at(0));
            for (auto& [other, tensor] : m_held) {
                if (tensor.storage != before.storage || !tensor.missing.empty()) {
                    continue;
                }
                if (tensor.order != before.order || !std::ranges::equal(tensor.shape, before.shape, same) || tensor.known) {
                    throw Unsupported("it writes over a tensor that others are views of");
                }
                tensor = after;
            }
        }

        /** scale * x + shift, with one number for each index of an axis. */
        [[nodiscard]] Held per_index(const Held& of, size_t axis, const std::vector<float>& scale, const std::vector<float>& shift)
        {
            const Held from = live(of);
            if (from.shape[axis].free) {
                throw Unsupported("it scales along an axis whose length may vary");
            }
            const auto count = from.shape[axis].size;
            std::vector<Weight> weights { m_model.graph.weight(tensor_of(scale, { count, 1, 1 })) };
            if (!shift.empty()) {
                weights.push_back(m_model.graph.weight(tensor_of(shift, { count })));
            }
            return along(from, axis, GroupedConv1d { .c_in = narrow(count), .c_out = narrow(count), .kernel = 1, .groups = narrow(count) }, std::move(weights));
        }

        /** x * scale + y * other_scale, for the four ways PyTorch writes a sum or a difference. */
        template <int Sign>
        void add(const ExportedNode& node, Arguments& arguments)
        {
            const Held a = input(arguments, "self");
            const double alpha = arguments.number("alpha", 1.0) * Sign;
            const auto* other = arguments.find("other");
            if (other && !std::holds_alternative<ExportedName>(*other)) {
                give(node, mapped(a, Map { .shift = static_cast<float>(alpha * arguments.number("other", 0.0)) }));
                return;
            }
            const Held b = input(arguments, "other");
            if (a.known && !b.known) {
                give(node, with_known(b, a, static_cast<float>(alpha), true));
            } else if (b.known) {
                give(node, with_known(a, scaled(b, alpha), 1.0F, true));
            } else {
                give(node, sum(a, alpha == 1.0 ? b : mapped(b, Map { .scale = static_cast<float>(alpha) })));
            }
        }

        void multiply(const ExportedNode& node, Arguments& arguments)
        {
            const Held a = input(arguments, "self");
            const auto* other = arguments.find("other");
            if (other && !std::holds_alternative<ExportedName>(*other)) {
                give(node, mapped(a, Map { .scale = static_cast<float>(arguments.number("other", 1.0)) }));
                return;
            }
            const Held b = input(arguments, "other");
            if (!a.known && !b.known) {
                throw Unsupported("it multiplies two tensors the model computes");
            }
            give(node, b.known ? with_known(a, b, 1.0F, false) : with_known(b, a, 1.0F, false));
        }

        void divide(const ExportedNode& node, Arguments& arguments)
        {
            const auto* other = arguments.find("other");
            if (other && !std::holds_alternative<ExportedName>(*other)) {
                give(node, mapped(input(arguments, "self"), Map { .scale = static_cast<float>(1.0 / arguments.number("other", 1.0)) }));
                return;
            }
            throw Unsupported("it divides by a tensor");
        }

        [[nodiscard]] Held scaled(const Held& of, double factor)
        {
            if (factor == 1.0) {
                return of;
            }
            auto values = known_values(of);
            std::ranges::for_each(values, [&](float& value) { value = static_cast<float>(value * factor); });
            return known(of.shape, std::move(values));
        }

        /** The later of the two decides the order of the axes, so that a sum kept through a deep model settles into the one its layers use. */
        [[nodiscard]] Held sum(const Held& a, const Held& b)
        {
            if (sizes_of(a.shape) != sizes_of(b.shape)) {
                throw Unsupported("it repeats one of its tensors to fit the other");
            }
            const Order order = !b.known && b.value.index > a.value.index ? b.order : a.order;
            const Held left = arranged(a, order);
            const Held right = arranged(b, order);
            const Extents laid = in_order(left.shape, order);
            return made(left, m_model.graph.add(Add {}, { shaped(left, laid), shaped(right, laid) }), laid);
        }

        /** of * factor + other, or of * other when sum is false, other being known. */
        [[nodiscard]] Held with_known(const Held& of, const Held& other, float factor, bool is_sum)
        {
            const Held from = live(of);
            Order wide;
            const size_t rank = from.shape.size();
            if (other.shape.size() > rank) {
                throw Unsupported("it repeats one of its tensors to fit the other");
            }
            const size_t added = rank - other.shape.size();
            for (size_t axis = 0; axis < other.shape.size(); ++axis) {
                if (other.shape[axis].size != 1) {
                    if (other.shape[axis].size != from.shape[axis + added].size) {
                        throw Unsupported("it repeats one of its tensors to fit the other");
                    }
                    wide.push_back(axis + added);
                }
            }
            const auto values = known_values(other);
            if (wide.empty()) {
                return mapped(from, is_sum ? Map { .scale = factor, .shift = values.front() } : Map { .scale = values.front() });
            }
            if (wide.size() == 1 && !from.shape[wide.front()].free) {
                const std::vector<float> ones(values.size(), factor);
                return is_sum ? per_index(from, wide.front(), ones, values) : per_index(from, wide.front(), values, {});
            }
            if (!is_sum) {
                throw Unsupported("it multiplies by a tensor along more than one axis");
            }
            Extents shape = from.shape;
            std::ranges::for_each(shape, [&](Extent& extent) { extent.free = false; });
            if (joined(shape, 0, rank).size != values.size()) {
                throw Unsupported("it repeats one of its tensors to fit the other");
            }
            return sum(factor == 1.0F ? from : mapped(from, Map { .scale = factor }), known(shape, values));
        }

        // ------------------------------------------------------------------
        // Layers
        // ------------------------------------------------------------------

        [[nodiscard]] std::vector<Weight> weights_of(Arguments& arguments, const std::vector<uint64_t>& shape)
        {
            std::vector<Weight> weights { weight(input(arguments, "weight"), shape) };
            if (const auto bias = optional(arguments, "bias")) {
                weights.push_back(weight(*bias, { shape.front() }));
            }
            return weights;
        }

        void linear(const ExportedNode& node, Arguments& arguments)
        {
            Held of = live(input(arguments, "input"));
            const auto matrix = sizes_of(input(arguments, "weight").shape);
            const size_t axis = of.shape.size() - 1;
            const Extents laid = in_order(of.shape, of.order);
            const size_t at = place_of(of, axis);
            const Extent before = joined(laid, 0, at);
            const Extent after = joined(laid, at + 1, laid.size());
            constexpr uint64_t most_repeats = 4;
            if (before.free || before.size > most_repeats || (is_unit(after) && !is_unit(before))) {
                Order order { axis };
                std::ranges::copy_if(of.order, std::back_inserter(order), [&](size_t other) { return other != axis; });
                of = arranged(of, order);
            }
            auto [value, lies] = around(of, axis);
            auto weights = weights_of(arguments, matrix);
            const Value out = m_model.graph.add(Linear { .in = narrow(matrix[1]), .out = narrow(matrix[0]) }, { value }, std::move(weights));
            lies[1] = { .size = matrix[0] };
            Held result = made(of, out, lies);
            result.shape[axis] = lies[1];
            give(node, std::move(result));
        }

        void conv1d(const ExportedNode& node, Arguments& arguments)
        {
            const auto shape = sizes_of(input(arguments, "weight").shape);
            const uint32_t groups = narrow(static_cast<uint64_t>(arguments.whole("groups", 1)));
            const uint32_t stride = arguments.one("stride", 1, 1);
            const uint32_t pad = arguments.one("padding", 1, 0);
            const uint32_t dilation = arguments.one("dilation", 1, 1);
            const auto in = narrow(shape[1]) * groups;
            const auto out = narrow(shape[0]);
            const auto kernel = narrow(shape[2]);
            if (groups > 1) {
                if (dilation != 1) {
                    throw Unsupported("it has groups and a dilation at once");
                }
                convolve(node, arguments, shape, GroupedConv1d { .c_in = in, .c_out = out, .kernel = kernel, .groups = groups, .stride = stride, .pad = pad });
            } else {
                convolve(node, arguments, shape, Conv1d { .c_in = in, .c_out = out, .kernel = kernel, .stride = stride, .pad = pad, .dilation = dilation });
            }
        }

        void conv2d(const ExportedNode& node, Arguments& arguments)
        {
            const auto shape = sizes_of(input(arguments, "weight").shape);
            const uint32_t groups = narrow(static_cast<uint64_t>(arguments.whole("groups", 1)));
            convolve(node, arguments, shape,
                Conv2d { .c_in = narrow(shape[1]) * groups, .c_out = narrow(shape[0]), .kernel_h = narrow(shape[2]), .kernel_w = narrow(shape[3]),
                    .groups = groups, .stride = arguments.one("stride", 2, 1), .pad = arguments.one("padding", 2, 0), .dilation = arguments.one("dilation", 2, 1) });
        }

        void convolve(const ExportedNode& node, Arguments& arguments, const std::vector<uint64_t>& shape, InferenceGraph::Layer layer)
        {
            const Held of = whole_batch(live(input(arguments, "input")), shape.size());
            const Value value = m_model.graph.add(std::move(layer), { shaped(of, of.shape) }, weights_of(arguments, shape));
            give(node, spatial(node, of, value));
        }

        /** Laid out as [batch, channels, ...], which is what the kernels over planes and sequences take. */
        [[nodiscard]] Held whole_batch(const Held& of, size_t rank)
        {
            if (of.shape.size() != rank) {
                throw Unsupported("its input has no batch axis");
            }
            return arranged(of, counted(rank));
        }

        /** The result of a kernel over a sequence or a plane: the sizes are in the file, and what may vary is what may in its input. */
        [[nodiscard]] Held spatial(const ExportedNode& node, const Held& of, Value value)
        {
            Extents shape = shape_of(node.results.at(0));
            for (size_t axis = 0; axis < shape.size(); ++axis) {
                shape[axis].free = of.shape[axis].free;
            }
            Held out = made(of, value, shape);
            out.shape = std::move(shape);
            return out;
        }

        void max_pool(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = whole_batch(live(input(arguments, "self")), 4);
            const uint32_t kernel = arguments.one("kernel_size", 2, 0);
            const MaxPool layer { .kernel = kernel, .stride = arguments.one("stride", 2, kernel), .pad = arguments.one("padding", 2, 0) };
            if (arguments.one("dilation", 2, 1) != 1 || arguments.flag("ceil_mode", false)) {
                throw Unsupported("its dilation or rounding up is not supported");
            }
            give(node, spatial(node, of, m_model.graph.add(layer, { shaped(of, of.shape) })));
        }

        template <bool Nearest>
        void resize(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = whole_batch(live(input(arguments, "input")), 4);
            arguments.ignore({ "output_size", "scale_factors" });
            if (arguments.flag("align_corners", false)) {
                throw Unsupported("aligning corners is not supported");
            }
            const Extents shape = shape_of(node.results.at(0));
            for (const size_t axis : { size_t { 2 }, size_t { 3 } }) {
                if (of.shape[axis].free || (shape[axis].size % of.shape[axis].size != 0 && of.shape[axis].size % shape[axis].size != 0)) {
                    throw Unsupported("it resizes by a factor that is not whole, or an axis whose length may vary");
                }
            }
            give(node, spatial(node, of, m_model.graph.add(Resize { .height = narrow(shape[2].size), .width = narrow(shape[3].size), .nearest = Nearest }, { shaped(of, of.shape) })));
        }

        [[nodiscard]] Held averaged(Held of, size_t axis)
        {
            const auto [value, lies] = around(of, axis);
            const Value out = m_model.graph.add(Reduce { .axis = 1, .mean = true }, { value });
            of = made(of, out, { lies[0], lies[2] });
            of.shape[axis] = { .size = 1 };
            return of;
        }

        void mean(const ExportedNode& node, Arguments& arguments)
        {
            Held of = live(input(arguments, "self"));
            arguments.ignore({ "dtype" });
            const auto* dims = arguments.as<std::vector<ExportedInt>>("dim");
            Order axes;
            if (!dims || dims->empty()) {
                axes = counted(of.shape.size());
            } else {
                for (const auto& dim : *dims) {
                    axes.push_back(axis_of(dim.value, of.shape.size()));
                }
            }
            std::ranges::sort(axes, std::ranges::greater {});
            for (const size_t axis : axes) {
                of = averaged(std::move(of), axis);
            }
            if (!arguments.flag("keepdim", false)) {
                for (const size_t axis : axes) {
                    of = without(std::move(of), axis);
                }
            }
            give(node, std::move(of));
        }

        template <size_t Axes>
        void average_all(const ExportedNode& node, Arguments& arguments)
        {
            Held of = live(input(arguments, "self"));
            if (arguments.one("output_size", Axes, 1) != 1) {
                throw Unsupported("it averages to a size other than 1");
            }
            for (size_t i = 1; i <= Axes; ++i) {
                of = averaged(std::move(of), of.shape.size() - i);
            }
            give(node, std::move(of));
        }

        void softmax(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            arguments.ignore({ "dtype" });
            give(node, along(of, axis_of(arguments.whole("dim", -1), of.shape.size()), Softmax { .axis = 1 }));
        }

        [[nodiscard]] std::vector<float> numbers_or(Arguments& arguments, std::string_view name, size_t count, float otherwise)
        {
            const auto found = optional(arguments, name);
            if (found && !found->known) {
                throw Unsupported("a weight of it is computed while the model runs");
            }
            auto values = found ? known_values(*found) : std::vector<float>(count, otherwise);
            if (values.size() != count) {
                throw Unsupported(std::format("its {} has {} values where {} are needed", name, values.size(), count));
            }
            return values;
        }

        void layer_norm(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "input"));
            arguments.ignore({ "cudnn_enable" });
            const auto* over = arguments.as<std::vector<ExportedInt>>("normalized_shape");
            if (!over || over->size() != 1) {
                throw Unsupported("it normalises over more than one axis");
            }
            const size_t axis = of.shape.size() - 1;
            const uint64_t width = of.shape[axis].size;
            Normalize layer { .axis = 1, .epsilon = static_cast<float>(arguments.number("eps", 1.0e-5)), .affine = NormAffine::None };
            std::vector<Weight> weights;
            if (const auto scale = optional(arguments, "weight")) {
                layer.affine = NormAffine::Along;
                weights.push_back(weight(*scale, { width }));
                const auto shift = optional(arguments, "bias");
                weights.push_back(shift ? weight(*shift, { width }) : m_model.graph.weight(tensor_of(std::vector<float>(width, 0.0F), { width })));
            }
            give(node, along(of, axis, layer, std::move(weights)));
        }

        void group_norm(const ExportedNode& node, Arguments& arguments)
        {
            Held of = live(input(arguments, "input"));
            arguments.ignore({ "cudnn_enabled" });
            const auto groups = static_cast<uint64_t>(arguments.whole("num_groups", 1));
            const uint64_t channels = of.shape.at(1).size;
            of = arranged(of, counted(of.shape.size()));
            const Extent rest = joined(of.shape, 2, of.shape.size());
            const Extents lies { { .size = of.shape[0].size * groups, .free = of.shape[0].free }, { .size = channels / groups * rest.size, .free = rest.free } };
            const Normalize layer { .axis = 1, .epsilon = static_cast<float>(arguments.number("eps", 1.0e-5)), .affine = NormAffine::None };
            const Held normal = made(of, m_model.graph.add(layer, { shaped(of, lies) }), lies);
            if (!optional(arguments, "weight")) {
                give(node, normal);
                return;
            }
            give(node, per_index(normal, 1, numbers_or(arguments, "weight", channels, 1.0F), numbers_or(arguments, "bias", channels, 0.0F)));
        }

        void batch_norm(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "input"));
            arguments.ignore({ "momentum", "cudnn_enabled" });
            if (arguments.flag("training", false)) {
                throw Unsupported("the model was exported while training; call eval() before exporting it");
            }
            const uint64_t channels = of.shape.at(1).size;
            const double epsilon = arguments.number("eps", 1.0e-5);
            if (!optional(arguments, "running_mean") || !optional(arguments, "running_var")) {
                throw Unsupported("it keeps no running mean and variance");
            }
            auto scale = numbers_or(arguments, "weight", channels, 1.0F);
            auto shift = numbers_or(arguments, "bias", channels, 0.0F);
            const auto average = numbers_or(arguments, "running_mean", channels, 0.0F);
            const auto variance = numbers_or(arguments, "running_var", channels, 1.0F);
            for (size_t c = 0; c < channels; ++c) {
                const double factor = scale[c] / std::sqrt(static_cast<double>(variance[c]) + epsilon);
                scale[c] = static_cast<float>(factor);
                shift[c] = static_cast<float>(shift[c] - average[c] * factor);
            }
            give(node, per_index(of, 1, scale, shift));
        }

        void attention(const ExportedNode& node, Arguments& arguments)
        {
            const Held q = live(input(arguments, "query"));
            const Held k = live(input(arguments, "key"));
            const Held v = live(input(arguments, "value"));
            if (optional(arguments, "attn_mask") || arguments.flag("is_causal", false)) {
                throw Unsupported("a mask is not supported");
            }
            if (arguments.number("dropout_p", 0.0) != 0.0) {
                throw Unsupported("the model was exported while training; call eval() before exporting it");
            }
            const double scale = arguments.number("scale", 0.0);
            const size_t rank = q.shape.size();
            if (rank < 2 || k.shape.size() != rank || v.shape.size() != rank) {
                throw Unsupported("its tensors do not have as many axes");
            }
            Order order = counted(rank);
            std::swap(order[rank - 1], order[rank - 2]);
            const Extent heads = rank > 2 ? q.shape[rank - 3] : Extent { 1 };
            const auto flat = [&](const Held& of) {
                const Held laid = arranged(of, order);
                const Extent batch = joined(of.shape, 0, rank > 2 ? rank - 3 : 0);
                return shaped(laid, { batch, { .size = heads.size * of.shape[rank - 1].size }, of.shape[rank - 2] });
            };
            if (heads.free || q.shape[rank - 1].free) {
                throw Unsupported("its heads or their width may vary");
            }
            const Value scores = m_model.graph.add(AttentionScores { .heads = narrow(heads.size), .scale = static_cast<float>(scale) }, { flat(q), flat(k) });
            const Value weights = m_model.graph.add(Softmax { .axis = 3 }, { scores });
            const Value out = m_model.graph.add(AttentionMix {}, { weights, flat(v) });
            Held result = made(q, out, { joined(q.shape, 0, rank > 2 ? rank - 3 : 0), { .size = heads.size * v.shape[rank - 1].size }, q.shape[rank - 2] });
            result.order = order;
            result.shape[rank - 1] = v.shape[rank - 1];
            give(node, std::move(result));
        }

        void zeros(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "size", "dtype", "layout", "device", "pin_memory" });
            const Extents shape = shape_of(node.results.at(0));
            if (std::ranges::any_of(shape, &Extent::free)) {
                throw Unsupported("its size depends on the length of the input");
            }
            give(node, known(shape, std::vector<float>(joined(shape, 0, shape.size()).size, 0.0F)));
        }

        void lstm(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "input"));
            const auto* start = arguments.as<std::vector<ExportedName>>("hx");
            const auto* params = arguments.as<std::vector<ExportedName>>("params");
            arguments.ignore({ "dropout" });
            if (arguments.flag("train", false)) {
                throw Unsupported("the model was exported while training; call eval() before exporting it");
            }
            if (arguments.whole("num_layers", 1) != 1 || arguments.flag("bidirectional", false) || !arguments.flag("has_biases", true)
                || !params || params->size() != 4) {
                throw Unsupported("only one layer, in one direction, with biases and no projection is supported");
            }
            for (const auto& name : *start) {
                const Held zero = held(name.name);
                if (!zero.known || std::ranges::any_of(known_values(zero), [](float value) { return value != 0.0F; })) {
                    throw Unsupported("it starts from a state other than zero");
                }
            }
            const size_t time = arguments.flag("batch_first", false) ? 1 : 0;
            const size_t batch = 1 - time;
            if (of.shape.size() != 3 || !is_unit(of.shape[batch])) {
                throw Unsupported("it runs more than one sequence at once");
            }
            const uint64_t hidden = held(params->at(2).name).shape.at(0).size / 4;
            if (of.shape[2].size != hidden || hidden > lstm_max_hidden) {
                throw Unsupported(std::format("its input has to be as wide as its state, up to {}, and they are {} and {}", lstm_max_hidden, of.shape[2].size, hidden));
            }
            const Order order { batch, time, 2 };
            const Held laid = arranged(of, order);
            const std::vector<Weight> weights { weight(held(params->at(0).name), { 4 * hidden, hidden }), weight(held(params->at(1).name), { 4 * hidden, hidden }),
                weight(held(params->at(2).name), { 4 * hidden }), weight(held(params->at(3).name), { 4 * hidden }) };
            const Extents lies { of.shape[time], of.shape[2] };
            const Value out = m_model.graph.add(Lstm { .hidden = narrow(hidden) }, { shaped(laid, lies) }, weights, { m_model.graph.state({ 2, hidden }, m_state) });
            give(node, made(laid, out, lies));
            for (size_t i = 1; i < node.results.size(); ++i) {
                m_held[node.results[i]] = Held { .missing = "it reads the last state of an LSTM, which is not supported" };
            }
        }

        /** Weight normalisation, whose result depends on weights alone. */
        void weight_norm(const ExportedNode& node, Arguments& arguments)
        {
            const Held v = input(arguments, "v");
            const Held g = input(arguments, "g");
            if (!v.known || !g.known) {
                throw Unsupported("a weight of it is computed while the model runs");
            }
            const size_t axis = axis_of(arguments.whole("dim", 0), v.shape.size());
            auto values = known_values(v);
            const auto gains = known_values(g);
            const uint64_t extent = v.shape[axis].size;
            const uint64_t inner = joined(v.shape, axis + 1, v.shape.size()).size;
            std::vector<double> norms(extent, 0.0);
            for (size_t i = 0; i < values.size(); ++i) {
                norms[i / inner % extent] += static_cast<double>(values[i]) * values[i];
            }
            for (size_t i = 0; i < values.size(); ++i) {
                const size_t at = i / inner % extent;
                values[i] = static_cast<float>(values[i] * (gains.at(at) / std::sqrt(norms[at])));
            }
            give(node, known(v.shape, std::move(values)));
        }

        static const std::unordered_map<std::string_view, Handler>& handlers()
        {
            using T = Translator;
            static const std::unordered_map<std::string_view, Handler> all {
                { "dropout.default", &T::pass },
                { "contiguous.default", &T::pass },
                { "clone.default", &T::pass },
                { "alias.default", &T::pass },
                { "sym_size.int", &T::size },
                { "transpose.int", &T::transpose },
                { "permute.default", &T::permute },
                { "view.default", &T::view },
                { "reshape.default", &T::view },
                { "flatten.using_ints", &T::reshape },
                { "unflatten.int", &T::reshape },
                { "unsqueeze.default", &T::reshape },
                { "squeeze.default", &T::reshape },
                { "squeeze.dim", &T::reshape },
                { "squeeze.dims", &T::reshape },
                { "expand.default", &T::expand },
                { "select.int", &T::select },
                { "slice.Tensor", &T::slice },
                { "chunk.default", &T::split },
                { "split.Tensor", &T::split },
                { "split_with_sizes.default", &T::split },
                { "cat.default", &T::join },
                { "relu.default", &T::activate<Activation::Relu> },
                { "relu_.default", &T::activate_in_place<Activation::Relu> },
                { "sigmoid.default", &T::activate<Activation::Sigmoid> },
                { "gelu.default", &T::activate<Activation::Gelu> },
                { "log.default", &T::activate<Activation::Log> },
                { "exp.default", &T::activate<Activation::Exp> },
                { "add.Tensor", &T::add<1> },
                { "sub.Tensor", &T::add<-1> },
                { "mul.Tensor", &T::multiply },
                { "div.Tensor", &T::divide },
                { "linear.default", &T::linear },
                { "conv1d.default", &T::conv1d },
                { "conv2d.default", &T::conv2d },
                { "max_pool2d.default", &T::max_pool },
                { "upsample_bilinear2d.vec", &T::resize<false> },
                { "upsample_nearest2d.vec", &T::resize<true> },
                { "mean.dim", &T::mean },
                { "mean.default", &T::mean },
                { "adaptive_avg_pool1d.default", &T::average_all<1> },
                { "adaptive_avg_pool2d.default", &T::average_all<2> },
                { "softmax.int", &T::softmax },
                { "layer_norm.default", &T::layer_norm },
                { "group_norm.default", &T::group_norm },
                { "batch_norm.default", &T::batch_norm },
                { "scaled_dot_product_attention.default", &T::attention },
                { "zeros.default", &T::zeros },
                { "lstm.input", &T::lstm },
                { "_weight_norm.default", &T::weight_norm },
            };
            return all;
        }

        const ExportedProgram& m_program;
        const StoredTensor& m_stored;
        InferenceGraph::StateUse m_state;
        bool m_any_length;
        bool m_wrote_length { false };
        size_t m_storages { 0 };
        ExportedModel m_model;
        std::unordered_map<std::string, Held> m_held;
        std::unordered_map<std::string, Extent> m_sizes;
        std::unordered_map<std::string, Weight> m_weights;
        std::unordered_map<std::string, std::shared_ptr<const std::vector<float>>> m_loaded;
    };

}

std::expected<ExportedModel, std::string> translate_exported(
    const IO::ExportedProgram& program, const StoredTensor& stored, InferenceGraph::StateUse state)
{
    Translator first(program, stored, state, true);
    auto model = first.run();
    if (program.holds_example && first.wrote_length()) {
        return Translator(program, stored, state, false).run();
    }
    return model;
}

std::expected<ExportedModel, std::string> read_exported_model(const std::string& path, InferenceGraph::StateUse state)
{
    IO::ExportedProgramReader reader;
    if (!reader.open(path)) {
        return std::unexpected(reader.get_last_error());
    }
    auto model = translate_exported(reader.program(), [&](std::string_view name) { return reader.read(name); }, state);
    if (!model) {
        return std::unexpected(std::format("'{}': {}", path, model.error()));
    }
    return model;
}

} // namespace MayaFlux::Yantra
