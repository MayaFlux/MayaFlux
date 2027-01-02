#include "ExportedModel.hpp"

#include "MayaFlux/IO/Tensor/ExportedProgram.hpp"
#include "MayaFlux/Kinesis/Discrete/Taper.hpp"

namespace MayaFlux::Yantra {

namespace {

    using namespace TensorKernels;
    using IO::ExportedArgument;
    using IO::ExportedInt;
    using IO::ExportedName;
    using IO::ExportedModule;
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

    /**
     * Values known when the model is read: a view of a tensor of the file, or of one computed from them. Moving,
     * cutting and repeating axes only change the view. data is read from the file when values are first asked for.
     */
    struct Known {
        Kakshya::TensorSpec view;
        std::shared_ptr<const Kakshya::TensorData> data;
        std::string tensor;
    };

    /**
     * A tensor of the PyTorch graph. order says which of its axes lies where in memory, slowest first, so that
     * moving axes about costs nothing until a kernel needs them in another order. lies is the shape value has in our
     * graph: the same elements in the same order, with axes joined or left out. A known tensor has its axes in order
     * and says by its view where they lie. A tensor of complex numbers has one more axis, the last, for the real and
     * the imaginary part, as view_as_real gives it.
     */
    struct Held {
        Extents shape {};
        Order order {};
        Extents lies {};
        Value value {};
        std::optional<Known> known {};
        std::string missing {};
        bool complex { false };
        /**
         * How many of the first axis there are, [1], where that depends on the values. The axis then has the most there can be,
         * and what lies past the count means nothing until only_first() makes it one number.
         */
        std::shared_ptr<const Held> count {};
        /** A step made the value and only the next reader of this tensor reads it, so that reader may take the place of the step. */
        bool alone { false };
    };

    /** A length the graph asks a tensor for, times a number. */
    struct Length {
        Held of {};
        size_t axis {};
        uint64_t times { 1 };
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

    /** Float32 of this shape in C order, its strides written out. */
    [[nodiscard]] Kakshya::TensorSpec dense_view(std::vector<uint64_t> shape)
    {
        auto view = Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), std::move(shape));
        view.strides = view.resolved_strides();
        return view;
    }

    [[nodiscard]] uint32_t narrow(uint64_t value) { return static_cast<uint32_t>(value); }

    /** What a Map makes of one element, for values known when the model is read. */
    [[nodiscard]] float value_of(const Map& layer, float element)
    {
        const double x = element * layer.scale + layer.shift;
        const double first = layer.first;
        const auto made = [&]() -> double {
            switch (layer.function) {
            case Activation::None:
                return x;
            case Activation::Relu:
                return std::max<double>(x, 0.0);
            case Activation::Sigmoid:
                return 1.0 / (1.0 + std::exp(-x));
            case Activation::Gelu:
                return x * 0.5 * std::erfc(-x / std::numbers::sqrt2);
            case Activation::Log:
                return std::log(x);
            case Activation::Exp:
                return std::exp(x);
            case Activation::Tanh:
                return std::tanh(x);
            case Activation::Silu:
                return x / (1.0 + std::exp(-x));
            case Activation::Hardswish:
                return x * std::clamp<double>(x + 3.0, 0.0, 6.0) / 6.0;
            case Activation::Elu:
                return x > 0.0 ? x : first * std::expm1(x);
            case Activation::LeakyRelu:
                return x > 0.0 ? x : first * x;
            case Activation::Softplus:
                return (std::max<double>(first * x, 0.0) + std::log1p(std::exp(-std::abs(first * x)))) / first;
            case Activation::GeluTanh:
                return 0.5 * x * (1.0 + std::tanh(std::sqrt(2.0 / std::numbers::pi) * (x + 0.044715 * x * x * x)));
            case Activation::Abs:
                return std::abs(x);
            case Activation::Sqrt:
                return std::sqrt(x);
            case Activation::Power:
                return std::pow(x, first);
            case Activation::Clamp:
                return std::isnan(x) ? x : std::min<double>(std::max<double>(x, first), layer.second);
            case Activation::Sin:
                return std::sin(x);
            case Activation::Cos:
                return std::cos(x);
            case Activation::Erf:
                return std::erf(x);
            case Activation::Floor:
                return std::floor(x);
            case Activation::Ceil:
                return std::ceil(x);
            case Activation::Round:
                return std::nearbyint(x);
            case Activation::Truncate:
                return std::trunc(x);
            case Activation::Sign:
                return x > 0.0 ? 1.0 : (x < 0.0 ? -1.0 : x);
            case Activation::Tan:
                return std::tan(x);
            case Activation::Asin:
                return std::asin(x);
            case Activation::Acos:
                return std::acos(x);
            case Activation::Atan:
                return std::atan(x);
            case Activation::Sinh:
                return std::sinh(x);
            case Activation::Cosh:
                return std::cosh(x);
            case Activation::Expm1:
                return std::expm1(x);
            case Activation::IsNan:
                return std::isnan(x) ? 1.0 : 0.0;
            case Activation::IsInfinite:
                return std::isinf(x) ? 1.0 : 0.0;
            }
            throw Unsupported("it applies a function that is not known here");
        };
        return static_cast<float>(made());
    }

    /** What a Combine makes of two elements, for values known when the model is read. */
    [[nodiscard]] float value_of(const Combine& layer, float a, float b)
    {
        const auto whole_times = [&] { return std::floor(static_cast<double>(a) / b); };
        switch (layer.op) {
        case Arithmetic::Add:
            return a + b;
        case Arithmetic::Subtract:
            return a - b;
        case Arithmetic::Multiply:
            return a * b;
        case Arithmetic::Divide:
            return a / b;
        case Arithmetic::Larger:
            return std::max<float>(a, b);
        case Arithmetic::Smaller:
            return std::min<float>(a, b);
        case Arithmetic::Equal:
            return a == b ? 1.0F : 0.0F;
        case Arithmetic::Greater:
            return a > b ? 1.0F : 0.0F;
        case Arithmetic::AtLeast:
            return a >= b ? 1.0F : 0.0F;
        case Arithmetic::Fill:
            return b != 0.0F ? layer.value : a;
        case Arithmetic::Angle:
            return static_cast<float>(std::atan2(static_cast<double>(a), static_cast<double>(b)));
        case Arithmetic::FloorDivide:
            return static_cast<float>(whole_times());
        case Arithmetic::Remainder:
            return static_cast<float>(a - whole_times() * b);
        }
        throw Unsupported("it joins two values in a way that is not known here");
    }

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
            if (const auto* truth = std::get_if<bool>(found)) {
                return *truth ? 1.0 : 0.0;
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

        /** Every number of a list, none of which may depend on the input. */
        [[nodiscard]] std::vector<int64_t> all(std::string_view name)
        {
            std::vector<int64_t> out;
            if (const auto* found = as<std::vector<ExportedInt>>(name)) {
                std::ranges::transform(*found, std::back_inserter(out), [&](const ExportedInt& value) { return fixed(value, name); });
            }
            return out;
        }

        /** As above, for an argument that is either one number or a list. */
        [[nodiscard]] std::vector<int64_t> several(std::string_view name)
        {
            const auto* found = find(name);
            return found && std::holds_alternative<ExportedInt>(*found) ? std::vector { whole(name, 0) } : all(name);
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

    /** Every tensor a call is given. */
    [[nodiscard]] std::vector<std::string> tensors_of(const ExportedNode& node)
    {
        std::vector<std::string> out;
        for (const auto& [name, argument] : node.arguments) {
            if (const auto* one = std::get_if<ExportedName>(&argument)) {
                out.push_back(one->name);
            } else if (const auto* many = std::get_if<std::vector<ExportedName>>(&argument)) {
                std::ranges::transform(*many, std::back_inserter(out), &ExportedName::name);
            }
        }
        return out;
    }

    /** One run of a module: the last call made in it, and the tensors it gives, which are those something outside of it reads. */
    struct ModuleRun {
        ExportedModule module;
        size_t depth {};
        size_t last {};
        std::vector<std::string> gives;
    };

    /** Every run of every module, in the order they begin. */
    [[nodiscard]] std::vector<ModuleRun> module_runs(const ExportedProgram& program)
    {
        std::vector<ModuleRun> runs;
        std::map<std::pair<std::string, uint32_t>, size_t> at;
        /** The call that made each tensor, and which of its results it is. */
        std::unordered_map<std::string, std::pair<size_t, size_t>> maker;
        const auto run_of = [&](const ExportedModule& module) { return at.at({ module.path, module.call }); };
        for (size_t i = 0; i < program.nodes.size(); ++i) {
            const auto& node = program.nodes[i];
            for (size_t depth = 0; depth < node.modules.size(); ++depth) {
                const auto& module = node.modules[depth];
                const auto [found, added] = at.try_emplace({ module.path, module.call }, runs.size());
                if (added) {
                    runs.push_back({ .module = module, .depth = depth, .last = i, .gives = {} });
                }
                runs[found->second].last = i;
            }
            for (size_t result = 0; result < node.results.size(); ++result) {
                maker.emplace(node.results[result], std::pair { i, result });
            }
        }

        /** The tensor that calls which change nothing of it were given first, as PyTorch gives back the same one. */
        const auto passed_on = [&](std::string name) {
            static const std::unordered_set<std::string_view> same { "to.dtype", "to.device", "to.dtype_layout", "type_as.default", "alias.default", "detach.default", "contiguous.default" };
            for (auto made = maker.find(name); made != maker.end(); made = maker.find(name)) {
                const auto& node = program.nodes[made->second.first];
                const auto from = tensors_of(node);
                const auto type = program.dtypes.find(name);
                const auto before = from.empty() ? program.dtypes.end() : program.dtypes.find(from.front());
                if (!same.contains(node.target) || type == program.dtypes.end() || before == program.dtypes.end() || type->second != before->second) {
                    break;
                }
                name = from.front();
            }
            return name;
        };
        const auto read_from = [&](const std::string& name, const std::vector<ExportedModule>& reader) {
            const auto made = maker.find(name);
            if (made == maker.end() || !program.shapes.contains(name)) {
                return;
            }
            const auto origin = maker.find(passed_on(name));
            for (const auto& module : program.nodes[made->second.first].modules) {
                auto& gives = runs[run_of(module)].gives;
                const bool its_own = origin != maker.end() && std::ranges::contains(program.nodes[origin->second.first].modules, module);
                if (its_own && !std::ranges::contains(reader, module) && !std::ranges::contains(gives, name)) {
                    gives.push_back(name);
                }
            }
        };
        for (const auto& node : program.nodes) {
            if (node.target != "_assert_tensor_metadata.default") {
                std::ranges::for_each(tensors_of(node), [&](const std::string& name) { read_from(name, node.modules); });
            }
        }
        std::ranges::for_each(program.outputs, [&](const std::string& name) { read_from(name, {}); });
        for (size_t i = program.nodes.size(); i-- > 0;) {
            const auto& node = program.nodes[i];
            const auto result = std::ranges::find_if(node.results, [&](const std::string& name) { return program.shapes.contains(name); });
            for (const auto& module : node.modules) {
                if (auto& gives = runs[run_of(module)].gives; gives.empty() && result != node.results.end()) {
                    gives.push_back(*result);
                }
            }
        }
        for (auto& run : runs) {
            std::ranges::sort(run.gives, {}, [&](const std::string& name) { return maker.at(name); });
        }
        return runs;
    }

    class Translator {
    public:
        Translator(const ExportedProgram& program, const StoredTensor& stored, InferenceGraph::StateUse state, bool any_length, const std::vector<std::string>& inside)
            : m_program(program)
            , m_stored(stored)
            , m_state(state)
            , m_any_length(any_length)
        {
            const auto count = [this](const ExportedName& used) { ++m_uses[used.name]; };
            for (const auto& node : program.nodes) {
                if (node.target == "_assert_tensor_metadata.default") {
                    continue;
                }
                for (const auto& [name, argument] : node.arguments) {
                    if (const auto* one = std::get_if<ExportedName>(&argument)) {
                        count(*one);
                    } else if (const auto* many = std::get_if<std::vector<ExportedName>>(&argument)) {
                        std::ranges::for_each(*many, count);
                    }
                }
            }
            std::ranges::for_each(program.outputs, [&](const std::string& name) { ++m_uses[name]; });
            for (size_t at = 0; at < program.nodes.size(); ++at) {
                std::ranges::for_each(tensors_of(program.nodes[at]), [&](const std::string& name) { m_last_read[name] = at; });
            }
            std::ranges::for_each(program.outputs, [&](const std::string& name) { m_last_read[name] = program.nodes.size(); });
            for (const auto& [value, tensor] : program.written) {
                ++m_uses[value];
                m_last_read[value] = program.nodes.size();
            }
            find_written();
            if (!inside.empty()) {
                find_inside(inside);
            }
            find_needed();
        }

        /** Whether a number of the graph was applied along an axis whose length may vary. */
        [[nodiscard]] bool wrote_length() const noexcept { return m_wrote_length; }

        [[nodiscard]] std::expected<ExportedModel, std::string> run()
        {
            if (!m_not_inside.empty()) {
                return std::unexpected(m_not_inside);
            }
            std::vector<std::string> problems;
            for (const auto& name : m_program.inputs) {
                take_input(name, problems);
            }
            for (const auto& [name, tensor] : m_program.stored) {
                const auto shape = shape_of(name);
                Held held { .shape = shape, .order = counted(shape.size()), .lies = shape, .value = {}, .known = Known { .view = dense_view(sizes_of(shape)), .data = {}, .tensor = tensor } };
                if (const auto kept = m_written.find(name); kept != m_written.end()) {
                    try {
                        held = recalled(held, kept->second);
                    } catch (const Unsupported& why) {
                        problems.push_back(std::format("buffer {}: {}", tensor, why.what()));
                    }
                }
                if (std::ranges::contains(shape, 0U, &Extent::size)) {
                    held.missing = std::string(k_nothing);
                }
                m_held.insert_or_assign(name, std::move(held));
            }
            for (const auto& node : m_program.nodes) {
                translate(node, problems);
                keep_inside(problems);
            }
            if (problems.empty()) {
                retain_written(problems);
            }
            if (problems.empty()) {
                std::vector<std::shared_ptr<const Held>> counts;
                for (const auto& name : m_program.outputs) {
                    try {
                        Held out;
                        if (const auto some = counted_tensor(name)) {
                            out = only_first(*some, 0.0F);
                            counts.push_back(some->count);
                        } else {
                            out = live(held(name));
                        }
                        const Extents shape = out.shape.empty() ? Extents { { .size = 1 } } : out.shape;
                        m_model.graph.output(shaped(arranged(out, counted(out.shape.size())), shape));
                    } catch (const Unsupported& why) {
                        problems.push_back(std::format("output {}: {}", name, why.what()));
                    } catch (const Unavailable&) {
                        problems.push_back(std::format("output {} is something this reader does not keep", name));
                    }
                }
                for (const auto& count : counts) {
                    m_model.graph.output(shaped(*count, { { .size = 1 } }));
                }
            }
            if (!problems.empty()) {
                std::string all = std::format("{} of the model's {} steps cannot run:", problems.size(), m_program.nodes.size());
                for (const auto& problem : problems) {
                    all += "\n  " + problem;
                }
                return std::unexpected(std::move(all));
            }
            tidy();
            return std::move(m_model);
        }

    private:
        using Handler = void (Translator::*)(const ExportedNode&, Arguments&);

        /** Whether a call may change what it is given: one of ATen whose name ends in an underscore, or one that is not of ATen. */
        [[nodiscard]] static bool may_write(const std::string& target)
        {
            const std::string_view name = std::string_view(target).substr(0, target.find('.'));
            return target.starts_with("torch.") || (name.ends_with('_') && !name.starts_with("__"));
        }

        /** Finds what the model writes over. The stored tensors among it are kept from run to run, as PyTorch keeps them. */
        void find_written()
        {
            for (const auto& node : m_program.nodes) {
                std::ranges::for_each(node.results, [&](const std::string& name) { m_makers.emplace(name, &node); });
                const auto from = tensors_of(node);
                if (from.empty()) {
                    continue;
                }
                const std::string root = memory_of(from.front());
                const bool writes = may_write(node.target) && !node.target.starts_with("torch.") && !node.target.starts_with("detach_");
                if (writes) {
                    m_overwritten.insert(root);
                    if (std::ranges::contains(m_program.stored, root, &ExportedProgram::Stored::value)) {
                        m_written.try_emplace(root);
                        m_last_read[root] = m_program.nodes.size();
                    }
                }
                if (writes || may_share(node.target)) {
                    std::ranges::for_each(node.results, [&](const std::string& name) { m_lies_in.insert_or_assign(name, root); });
                }
            }
            for (const auto& [value, tensor] : m_program.written) {
                const auto of = std::ranges::find(m_program.stored, tensor, &ExportedProgram::Stored::tensor);
                if (of != m_program.stored.end()) {
                    m_written.try_emplace(of->value);
                }
            }
        }

        /** The tensor whose memory another is a view of, or may be, or itself. */
        [[nodiscard]] const std::string& memory_of(const std::string& name) const
        {
            const auto found = m_lies_in.find(name);
            return found == m_lies_in.end() ? name : found->second;
        }

        /** The name of a tensor ahead of the calls that only pass it on. */
        [[nodiscard]] const std::string& seen_through(const std::string& name) const
        {
            const auto made = m_makers.find(name);
            if (made == m_makers.end()) {
                return name;
            }
            const ExportedNode& node = *made->second;
            const bool same_type = k_shares_unless_changed.contains(node.target) && dtype_of(tensors_of(node).at(0)) == dtype_of(name);
            return same_type || node.target == "alias.default" || node.target == "detach.default" ? seen_through(std::get<ExportedName>(node.arguments.front().second).name) : name;
        }

        /** The call that made a tensor when it is this one and nothing writes over what it gave. Null otherwise. */
        [[nodiscard]] const ExportedNode* made_by(const ExportedArgument* argument, std::string_view target) const
        {
            if (!names_tensor(argument)) {
                return nullptr;
            }
            const std::string& name = seen_through(std::get<ExportedName>(*argument).name);
            const auto made = m_makers.find(name);
            return made != m_makers.end() && made->second->target == target && !m_overwritten.contains(memory_of(name)) ? made->second : nullptr;
        }

        /** Whether two arguments are one tensor that nothing writes over. */
        [[nodiscard]] bool are_one(const ExportedArgument* a, const ExportedArgument* b) const
        {
            if (!names_tensor(a) || !names_tensor(b)) {
                return false;
            }
            const std::string& name = seen_through(std::get<ExportedName>(*a).name);
            return name == seen_through(std::get<ExportedName>(*b).name) && !m_overwritten.contains(memory_of(name));
        }

        /** Finds what the layers that are asked for give, so that it is made as a tensor of its own. */
        void find_inside(const std::vector<std::string>& inside)
        {
            const auto runs = module_runs(m_program);
            for (const auto& name : inside) {
                bool found = false;
                for (const auto& run : runs) {
                    if (run.module.path != name) {
                        continue;
                    }
                    found = true;
                    for (const auto& given : run.gives) {
                        m_inside[run.last].emplace_back(name, given);
                        ++m_uses[given];
                        m_needed.insert(given);
                        m_last_read[given] = std::max(m_last_read[given], run.last + 1);
                    }
                }
                if (found) {
                    continue;
                }
                std::vector<std::string> near;
                const std::string_view last = std::string_view(name).substr(name.rfind('.') + 1);
                for (const auto& run : runs) {
                    const bool alike = run.module.path.ends_with(last) || name.ends_with(run.module.path);
                    if (near.size() < 5 && alike && !std::ranges::contains(near, run.module.path)) {
                        near.push_back(run.module.path);
                    }
                }
                m_not_inside = runs.empty() ? std::string("the file does not say which layers the model has")
                                            : std::format("the model has no layer '{}'; read_exported_layers lists the {} it has", name, runs.size());
                for (size_t i = 0; i < near.size(); ++i) {
                    m_not_inside += std::format("{}'{}'", i == 0 ? ", such as " : ", ", near[i]);
                }
                return;
            }
        }

        /** Keeps what a layer gives once its last call is made, whatever later ones write over it. */
        void keep_inside(std::vector<std::string>& problems)
        {
            const auto ending = m_inside.find(m_at);
            if (ending == m_inside.end()) {
                return;
            }
            for (const auto& [layer, name] : ending->second) {
                try {
                    const Held out = live(held(name));
                    const Extents shape = out.shape.empty() ? Extents { { .size = 1 } } : out.shape;
                    m_model.graph.name(shaped(arranged(out, counted(out.shape.size())), shape), layer);
                } catch (const Unsupported& why) {
                    problems.push_back(std::format("layer {}: {}", layer, why.what()));
                } catch (const Unavailable&) {
                    problems.push_back(std::format("layer {} gives something this reader does not keep", layer));
                }
            }
        }

        /** What a buffer the model writes over holds when a run begins. */
        [[nodiscard]] Held recalled(const Held& stored, InferenceGraph::State& state)
        {
            const auto values = known_values(stored);
            if (values.empty()) {
                throw Unsupported("it is written over and holds nothing");
            }
            const Extents lies = stored.shape.empty() ? Extents { { .size = 1 } } : stored.shape;
            const bool even = std::ranges::all_of(values, [&](float value) { return value == values.front(); });
            state = even ? m_model.graph.state(sizes_of(lies), InferenceGraph::StateUse::Carried, values.front())
                         : m_model.graph.state_from(m_model.graph.weight(tensor_of(values, sizes_of(lies))));
            return { .shape = stored.shape, .order = counted(stored.shape.size()), .lies = lies, .value = m_model.graph.add(Recall {}, {}, {}, { state }) };
        }

        /** Leaves what the buffers hold after the last call for the next run. */
        void retain_written(std::vector<std::string>& problems)
        {
            for (const auto& [name, tensor] : m_program.stored) {
                const auto kept = m_written.find(name);
                if (kept == m_written.end()) {
                    continue;
                }
                const auto last = std::ranges::find(m_program.written, tensor, &ExportedProgram::Stored::tensor);
                try {
                    const Held next = live(held(last != m_program.written.end() ? last->value : name));
                    const Extents lies = next.shape.empty() ? Extents { { .size = 1 } } : next.shape;
                    std::ignore = m_model.graph.add(Retain {}, { shaped(arranged(next, counted(next.shape.size())), lies) }, {}, { kept->second });
                } catch (const Unsupported& why) {
                    problems.push_back(std::format("buffer {}: {}", tensor, why.what()));
                } catch (const Unavailable&) {
                    problems.push_back(std::format("buffer {} is left as something this reader does not keep", tensor));
                }
            }
        }

        /** Finds the calls that the results of the model depend on, from the last back. */
        void find_needed()
        {
            m_needed.insert(m_program.outputs.begin(), m_program.outputs.end());
            std::ranges::for_each(m_program.written, [this](const auto& written) { m_needed.insert(written.value); });
            const auto need = [this](const std::string& name) { m_needed.insert(name); };
            for (const auto& node : m_program.nodes | std::views::reverse) {
                if (!is_needed(node)) {
                    continue;
                }
                for (const auto& [name, argument] : node.arguments) {
                    if (const auto* one = std::get_if<ExportedName>(&argument)) {
                        need(one->name);
                    } else if (const auto* many = std::get_if<std::vector<ExportedName>>(&argument)) {
                        std::ranges::for_each(*many, need, &ExportedName::name);
                    } else if (const auto* number = std::get_if<ExportedInt>(&argument)) {
                        need(number->name);
                    } else if (const auto* numbers = std::get_if<std::vector<ExportedInt>>(&argument)) {
                        std::ranges::for_each(*numbers, need, &ExportedInt::name);
                    }
                }
            }
        }

        [[nodiscard]] bool is_needed(const ExportedNode& node) const
        {
            return may_write(node.target) || std::ranges::any_of(node.results, [&](const std::string& name) { return m_needed.contains(name); });
        }

        /** Leaves out what later steps took the place of, and the tensors of the file that are then not read. */
        void tidy()
        {
            m_model.graph.drop_unread();
            std::erase_if(m_model.weights.tensors, [&](const Kakshya::TensorData& tensor) {
                return std::ranges::none_of(m_model.graph.weights(), [&](const InferenceGraph::WeightSource& weight) {
                    const auto* needed = std::get_if<TensorRequirement>(&weight.from);
                    return needed && needed->name == tensor.spec().name;
                });
            });
        }

        void take_input(const std::string& name, std::vector<std::string>& problems)
        {
            const auto dtype = m_program.dtypes.find(name);
            const auto whole = [](Kakshya::TensorDTypeKind kind) {
                using enum Kakshya::TensorDTypeKind;
                return kind == INT || kind == UINT || kind == BOOL;
            };
            if (dtype == m_program.dtypes.end() || (dtype->second != Kakshya::TensorDType::of<float>() && !whole(dtype->second.kind))) {
                problems.push_back(std::format("input {} holds neither float32 nor whole numbers", name));
                m_held[name].missing = "failed";
                return;
            }
            Extents shape = shape_of(name);
            if (!m_any_length) {
                std::ranges::for_each(shape, [](Extent& extent) { extent.free = false; });
            }
            const Extents lies = shape.empty() ? Extents { { .size = 1 } } : shape;
            auto spec = Kakshya::TensorSpec::contiguous(Kakshya::TensorDType::of<float>(), open_shape(lies));
            const Value value = m_model.graph.input(std::move(spec));
            m_held.insert_or_assign(name, Held { .shape = shape, .order = counted(shape.size()), .lies = lies, .value = value, .known = std::nullopt });
        }

        void translate(const ExportedNode& node, std::vector<std::string>& problems)
        {
            const auto fail = [&](std::string_view why) {
                if (is_needed(node)) {
                    std::string line = std::format("{}: {}", node.target, why);
                    if (!node.source.empty()) {
                        line += " (" + node.source + ")";
                    }
                    problems.push_back(std::move(line));
                }
                for (const auto& name : node.results) {
                    m_held[name] = Held { .missing = "failed" };
                }
            };
            m_at = static_cast<size_t>(&node - m_program.nodes.data());
            const auto found = handlers().find(node.target);
            if (found == handlers().end()) {
                fail("this operator is not supported");
                return;
            }
            try {
                Arguments arguments(node);
                if (gives_nothing(node)) {
                    return;
                }
                if (row_by_row().contains(node.target) && reads_counted(node)) {
                    for_first(node, arguments, found->second);
                } else {
                    (this->*found->second)(node, arguments);
                }
                arguments.finish();
                remember_views(node);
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
            Extents shape = found->second;
            for (auto& extent : shape) {
                if (!extent.by_values.empty()) {
                    const auto most = m_most.find(extent.by_values);
                    if (most == m_most.end()) {
                        throw Unsupported("a size of it depends on the values");
                    }
                    extent = most->second;
                }
            }
            return shape;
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
            if (found->second.count) {
                throw Unsupported("how many elements it is given depends on the values, which is not supported here");
            }
            if (found->second.complex) {
                throw Unsupported("it is not supported on complex numbers; take their abs, angle, real or imag, or use view_as_real");
            }
            return found->second;
        }

        /** The two parts of a tensor of complex numbers, as a tensor with one more axis. Nothing when it is not one. */
        [[nodiscard]] std::optional<Held> parts_of(const std::string& name) const
        {
            const auto found = m_held.find(name);
            if (found == m_held.end() || !found->second.complex) {
                return std::nullopt;
            }
            Held parts = found->second;
            parts.complex = false;
            return parts;
        }

        [[nodiscard]] std::optional<Held> parts(Arguments& arguments, std::string_view name) const
        {
            const auto* found = names_tensor(arguments.find(name)) ? arguments.as<ExportedName>(name) : nullptr;
            return found ? parts_of(found->name) : std::nullopt;
        }

        /** A tensor that may be complex, then with its parts as one more axis, and how many axes it has apart from that. */
        struct Either {
            Held of {};
            bool complex { false };

            [[nodiscard]] size_t rank() const { return of.shape.size() - (complex ? 1 : 0); }
        };

        [[nodiscard]] Either either(Arguments& arguments) const
        {
            auto both = parts(arguments, "self");
            const bool complex = both.has_value();
            return { .of = complex ? std::move(*both) : input(arguments, "self"), .complex = complex };
        }

        void give_as(const Either& like, const ExportedNode& node, Held out)
        {
            out.complex = like.complex;
            give(node, std::move(out));
        }

        void give_complex(const ExportedNode& node, Held parts)
        {
            parts.complex = true;
            give(node, std::move(parts));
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
            const auto uses = m_uses.find(node.results.at(result));
            out.alone = out.alone && uses != m_uses.end() && uses->second == 1;
            m_held.insert_or_assign(node.results.at(result), std::move(out));
        }

        /** What is said of a tensor with an extent of 0. Joined to others it adds nothing, and nothing else takes it. */
        static constexpr std::string_view k_nothing = "it is given a tensor with nothing in it";

        /** Whether every tensor a call gives has nothing in it, whatever the input is. They are then known by that alone. */
        bool gives_nothing(const ExportedNode& node)
        {
            const auto is_empty = [&](const std::string& name) {
                const auto shape = m_program.shapes.find(name);
                return shape != m_program.shapes.end()
                    && std::ranges::any_of(shape->second, [](const Extent& extent) { return extent.size == 0 && !extent.free && extent.by_values.empty(); });
            };
            if (node.results.empty() || !std::ranges::all_of(node.results, is_empty)) {
                return false;
            }
            for (size_t i = 0; i < node.results.size(); ++i) {
                give_nothing(node, shape_of(node.results[i]), i);
            }
            return true;
        }

        void give_nothing(const ExportedNode& node, Extents shape, size_t result = 0)
        {
            m_held.insert_or_assign(node.results.at(result), Held { .shape = std::move(shape), .missing = std::string(k_nothing) });
        }

        [[nodiscard]] bool is_nothing(const ExportedName& of) const
        {
            const auto found = m_held.find(of.name);
            return found != m_held.end() && found->second.missing == k_nothing;
        }

        /** A tensor made by a step: the memory order of the one it follows, with memory of its own. */
        [[nodiscard]] Held made(const Held& like, Value value, Extents lies)
        {
            Held out = like;
            out.value = value;
            out.lies = std::move(lies);
            out.known.reset();
            out.alone = true;
            return out;
        }

        /** The step that gives a value, or null for an input. */
        [[nodiscard]] const InferenceGraph::Step* maker(Value value) const
        {
            const auto& steps = m_model.graph.steps();
            const auto at = std::ranges::lower_bound(steps, value.index, {}, [](const InferenceGraph::Step& step) { return step.result.index; });
            return at != steps.end() && at->result.index == value.index ? &*at : nullptr;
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
            std::vector<uint64_t> asked = open_shape(shape);
            if (std::ranges::count_if(shape, &Extent::free) > 1) {
                size_t from = 0;
                for (size_t axis = 0; axis < shape.size(); ++axis) {
                    if (is_unit(shape[axis])) {
                        continue;
                    }
                    while (from < of.lies.size() && is_unit(of.lies[from])) {
                        ++from;
                    }
                    if (from == of.lies.size() || !same(of.lies[from], shape[axis])) {
                        throw Unsupported("two of its lengths may vary at once");
                    }
                    asked[axis] = Reshape::as_axis(narrow(from++));
                }
            }
            return m_model.graph.add(Reshape { std::move(asked) }, { of.value });
        }

        [[nodiscard]] static Order without_units(const Held& of, const Order& order)
        {
            Order out;
            std::ranges::copy_if(order, std::back_inserter(out), [&](size_t axis) { return !is_unit(of.shape[axis]); });
            return out;
        }

        /** The values of a known tensor with its axes in this order. */
        [[nodiscard]] Kakshya::TensorData known_tensor(const Held& of, const Order& order)
        {
            const Known& known = *of.known;
            const auto data = known.data ? known.data : load(known.tensor);
            const auto view = Kakshya::as_tensor_access(data->storage(), *known.view.permuted(order));
            auto dense = view ? Kakshya::TensorData::copy_of(*view) : std::nullopt;
            if (!dense) {
                throw Unsupported("a weight does not hold as many values as its shape");
            }
            return std::move(*dense);
        }

        [[nodiscard]] std::vector<float> known_values(const Held& of)
        {
            return known_tensor(of, counted(of.shape.size())).to_vector<float>().value_or(std::vector<float> {});
        }

        [[nodiscard]] std::shared_ptr<const Kakshya::TensorData> load(const std::string& tensor)
        {
            auto& kept = m_loaded[tensor];
            if (!kept) {
                const auto stored = stored_tensor(tensor);
                const auto view = stored.access();
                const auto values = view ? float32_values(*view) : std::unexpected(std::string("holds nothing"));
                if (!values) {
                    throw Unsupported(std::format("the tensor {} {}", tensor, values.error()));
                }
                kept = std::make_shared<const Kakshya::TensorData>(tensor_of(*values, stored.spec().shape));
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

        [[nodiscard]] Held known(const Extents& shape, const std::vector<float>& values)
        {
            const auto sizes = sizes_of(shape);
            return known(shape, Known { .view = dense_view(sizes), .data = std::make_shared<const Kakshya::TensorData>(tensor_of(values, sizes)), .tensor = {} });
        }

        /** A known tensor seen another way. Its shape is that of the view. */
        [[nodiscard]] Held known(const Extents& shape, Known seen)
        {
            return { .shape = shape, .order = counted(shape.size()), .lies = shape, .value = {}, .known = std::move(seen) };
        }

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
            const bool whole = !of.known->tensor.empty() && of.known->view.is_contiguous() && of.known->view.byte_offset == 0
                && sizes_of(of.shape) == shape && sizes_of(shape_of_stored(of.known->tensor)) == shape;
            if (!whole) {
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

        /** The shape the graph gives a tensor of the file. */
        [[nodiscard]] Extents shape_of_stored(const std::string& tensor) const
        {
            const auto found = std::ranges::find(m_program.stored, tensor, &ExportedProgram::Stored::tensor);
            return found == m_program.stored.end() ? Extents {} : shape_of(found->value);
        }

        /** A tensor the graph can read. One known beforehand becomes a value, its axes in the order asked for. One without axes lies as one element. */
        [[nodiscard]] Held live(const Held& of, std::optional<Order> order = std::nullopt)
        {
            if (!of.known) {
                return of;
            }
            const Order laid = order.value_or(of.order);
            Held out = of;
            out.order = laid;
            out.lies = of.shape.empty() ? Extents { { .size = 1 } } : in_order(of.shape, laid);
            out.known.reset();
            auto values = of.shape.empty() ? tensor_of(known_values(of), { 1 }) : known_tensor(of, laid);
            out.value = m_model.graph.add(Constant {}, {}, { m_model.graph.weight(std::move(values)) });
            return out;
        }

        /** The stretches of one order that lie together in another: where each begins there, and how long it is. */
        [[nodiscard]] static std::vector<std::pair<size_t, size_t>> runs_of(const Order& now, const Order& next)
        {
            std::vector<std::pair<size_t, size_t>> runs;
            for (const size_t axis : next) {
                const auto at = static_cast<size_t>(std::ranges::find(now, axis) - now.begin());
                if (!runs.empty() && runs.back().first + runs.back().second == at) {
                    ++runs.back().second;
                } else {
                    runs.emplace_back(at, 1);
                }
            }
            return runs;
        }

        /** The order one Permute reaches from now that leaves the fewest runs to next. */
        [[nodiscard]] static Order nearer(const Order& now, const Order& next)
        {
            const size_t rank = now.size();
            Order best;
            size_t left = rank + 1;
            for (size_t a = 0; a <= rank; ++a) {
                for (size_t b = a; b <= rank; ++b) {
                    for (size_t c = b; c <= rank; ++c) {
                        const std::array<size_t, permute_max_axes + 1> cuts { 0, a, b, c, rank };
                        std::array<size_t, permute_max_axes> pieces { 0, 1, 2, 3 };
                        do {
                            Order order;
                            for (const size_t piece : pieces) {
                                order.insert(order.end(), now.begin() + static_cast<std::ptrdiff_t>(cuts[piece]), now.begin() + static_cast<std::ptrdiff_t>(cuts[piece + 1]));
                            }
                            if (const size_t runs = runs_of(order, next).size(); runs < left) {
                                left = runs;
                                best = std::move(order);
                            }
                        } while (std::ranges::next_permutation(pieces).found);
                    }
                }
            }
            return best;
        }

        /** The tensor with its axes in this order in memory, moved only if they are not, and in several steps where one cannot. */
        [[nodiscard]] Held arranged(const Held& of, const Order& wanted)
        {
            if (of.known) {
                return live(of, wanted);
            }
            const Order next = without_units(of, wanted);
            Held out = of;
            Order now = without_units(of, of.order);
            while (now != next) {
                const Order reached = runs_of(now, next).size() > permute_max_axes ? nearer(now, next) : next;
                const auto runs = runs_of(now, reached);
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
                out.value = m_model.graph.add(std::move(layer), { shaped(out, shape) });
                out.lies = std::move(lies);
                now = reached;
            }
            out.order = wanted;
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

        /** Which axis of the value this one is, when the value has every axis of the tensor but for those of 1 ahead. */
        [[nodiscard]] static std::optional<size_t> own_axis(const Held& of, size_t axis)
        {
            const Extents own = in_order(of.shape, of.order);
            const size_t behind = own.size() - 1 - place_of(of, axis);
            if (behind >= of.lies.size() || !std::ranges::equal(from_first(of.lies), from_first(own), same)) {
                return std::nullopt;
            }
            return of.lies.size() - 1 - behind;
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
            if (of.known) {
                std::ranges::for_each(shape, [](Extent& extent) { extent.free = false; });
                if (joined(shape, 0, shape.size()).size != joined(of.shape, 0, of.shape.size()).size) {
                    throw Unsupported("its shapes do not hold as many elements");
                }
                if (!of.known->view.is_contiguous()) {
                    return known(shape, known_values(of));
                }
                Known seen = *of.known;
                seen.view = dense_view(sizes_of(shape));
                seen.view.byte_offset = of.known->view.byte_offset;
                return known(shape, std::move(seen));
            }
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
                of = arranged(of, counted(of.shape.size()));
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
            return of;
        }

        /** As above for a shape made here, which says itself what may vary, or leaves it to follow. */
        [[nodiscard]] Held viewed(Held of, const Extents& shape)
        {
            const bool says = std::ranges::any_of(shape, &Extent::free);
            std::vector<Said> said;
            std::ranges::transform(shape, std::back_inserter(said), [&](const Extent& extent) { return says && !extent.free ? Said::Written : Said::Follows; });
            return viewed(std::move(of), shape, said);
        }

        [[nodiscard]] static Held moved(Held of, const Order& axes)
        {
            Extents shape = in_order(of.shape, axes);
            if (of.known) {
                of.known->view = *of.known->view.permuted(axes);
                of.shape = std::move(shape);
                return of;
            }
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
                std::vector<uint64_t> origin(of.shape.size(), 0);
                origin[axis] = first;
                Extents shape = of.shape;
                shape[axis] = { .size = taken };
                const auto window = of.known->view.window(origin, sizes_of(shape));
                if (!window) {
                    throw Unsupported("it takes more than there is");
                }
                Known seen = *of.known;
                seen.view = *window;
                seen.view.strides = window->resolved_strides();
                return known(shape, std::move(seen));
            }
            extent = { .size = taken, .free = extent.free && rest };
            return run_of(of, axis, Slice { .first = narrow(first), .count = narrow(count) }, extent);
        }

        /** The axis where it lies as an axis of its own, or as the middle one of three. */
        [[nodiscard]] Held run_of(const Held& of, size_t axis, Slice layer, Extent extent, std::optional<Value> as_long_as = std::nullopt)
        {
            const auto own = own_axis(of, axis);
            const auto [value, laid] = own ? Around { .value = of.value, .lies = of.lies } : around(of, axis);
            Extents lies = laid;
            layer.axis = narrow(own.value_or(1));
            lies[layer.axis] = extent;
            std::vector<Value> from { value };
            if (as_long_as) {
                from.push_back(*as_long_as);
            }
            const Value part = m_model.graph.add(layer, std::move(from));
            Held out = made(of, part, std::move(lies));
            out.shape[axis] = extent;
            return out;
        }

        /** The first elements of an axis, as many as another tensor has along one of its own. */
        [[nodiscard]] Held cut_like(const Held& of, size_t axis, const Length& length)
        {
            const Held other = live(length.of);
            const Extent extent = other.shape[length.axis];
            const auto [value, at] = measured(other, length.axis);
            return run_of(live(of), axis, Slice { .like = at }, extent, value);
        }

        /** A value with an axis as long as this one, and which it is. */
        [[nodiscard]] std::pair<Value, uint32_t> measured(const Held& of, size_t axis)
        {
            if (const auto own = own_axis(of, axis)) {
                return { of.value, narrow(*own) };
            }
            return { around(of, axis).value, 1U };
        }

        /** 0, 1, 2 and on along an axis of a tensor, as a tensor of one axis. */
        [[nodiscard]] Held positions(const Held& of, size_t axis)
        {
            const Extent extent = of.shape[axis];
            if (!extent.free) {
                std::vector<float> values(extent.size);
                std::iota(values.begin(), values.end(), 0.0F);
                return known({ extent }, std::move(values));
            }
            const Held from = live(of);
            const auto [value, at] = measured(from, axis);
            const Extents shape { extent };
            return made({ .shape = shape, .order = { 0 } }, m_model.graph.add(Positions { .like = at }, { value }), shape);
        }

        /** The tensor with an axis of 1 put in ahead of one of its axes, or behind the last. */
        [[nodiscard]] static Held with_unit(Held of, size_t axis)
        {
            const auto at = static_cast<std::ptrdiff_t>(axis);
            of.shape.insert(of.shape.begin() + at, Extent { .size = 1 });
            if (of.known) {
                of.known->view.shape.insert(of.known->view.shape.begin() + at, 1);
                of.known->view.strides.insert(of.known->view.strides.begin() + at, 0);
                of.order = counted(of.shape.size());
                return of;
            }
            std::ranges::for_each(of.order, [&](size_t& other) { other += other >= axis ? 1 : 0; });
            of.order.insert(of.order.begin(), axis);
            return of;
        }

        /** The tensor with an axis of 1 behind its own. */
        [[nodiscard]] static Held with_unit_behind(Held of)
        {
            const size_t rank = of.shape.size();
            return with_unit(std::move(of), rank);
        }

        /** The tensor with axes of 1 ahead of its own, up to this many. */
        [[nodiscard]] static Held widened(Held of, size_t rank)
        {
            while (of.shape.size() < rank) {
                of = with_unit(std::move(of), 0);
            }
            return of;
        }

        /** The tensor repeated along its axes of 1 to this shape, which has as many axes. */
        [[nodiscard]] Held spread(const Held& of, const Extents& shape)
        {
            Extents ones(shape.size(), Extent { .size = 1 });
            for (size_t axis = 0; axis < shape.size(); ++axis) {
                if (is_unit(of.shape[axis]) && !is_unit(shape[axis])) {
                    if (shape[axis].free) {
                        throw Unsupported("it repeats a tensor along an axis whose length may vary");
                    }
                    ones[axis] = shape[axis];
                }
            }
            if (std::ranges::all_of(ones, is_unit)) {
                return of;
            }
            return combined(live(of), known(ones, std::vector<float>(joined(ones, 0, ones.size()).size, 1.0F)), Arithmetic::Multiply);
        }

        [[nodiscard]] static Held without(Held of, size_t axis)
        {
            const auto at = static_cast<std::ptrdiff_t>(axis);
            of.shape.erase(of.shape.begin() + at);
            if (of.known) {
                of.known->view.shape.erase(of.known->view.shape.begin() + at);
                of.known->view.strides.erase(of.known->view.strides.begin() + at);
            }
            std::erase(of.order, axis);
            for (auto& other : of.order) {
                other -= other > axis ? 1 : 0;
            }
            return of;
        }

        /** Axes moved to other places, the rest staying in turn. */
        void move_axes(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            const auto sources = arguments.several("source");
            const auto targets = arguments.several("destination");
            Order axes(from.rank(), from.rank());
            Order taken;
            for (size_t i = 0; i < sources.size(); ++i) {
                taken.push_back(axis_of(sources[i], from.rank()));
                axes[axis_of(targets.at(i), from.rank())] = taken.back();
            }
            size_t next = 0;
            for (auto& axis : axes) {
                while (axis == from.rank() && std::ranges::contains(taken, next)) {
                    ++next;
                }
                axis = axis == from.rank() ? next++ : axis;
            }
            if (from.complex) {
                axes.push_back(from.rank());
            }
            give_as(from, node, moved(from.of, axes));
        }

        /** Every axis in the opposite order. */
        void turn_around(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            Order axes = counted(from.rank());
            std::ranges::reverse(axes);
            if (from.complex) {
                axes.push_back(from.rank());
            }
            give_as(from, node, moved(from.of, axes));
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
            if (const auto* name = arguments.as<ExportedName>("self"); name && counted_tensor(name->name)) {
                arguments.ignore({ "dim" });
                return;
            }
            const Held of = input(arguments, "self");
            m_sizes.insert_or_assign(node.results.at(0), Length { .of = of, .axis = axis_of(arguments.whole("dim", 0), of.shape.size()) });
        }

        void transpose(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            Order axes = counted(from.of.shape.size());
            std::swap(axes[axis_of(arguments.whole("dim0", 0), from.rank())], axes[axis_of(arguments.whole("dim1", 0), from.rank())]);
            give_as(from, node, moved(from.of, axes));
        }

        /** A matrix with its two axes swapped. A tensor of one axis or none stays as it is. */
        void swap_two(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            give(node, of.shape.size() < 2 ? of : moved(of, { 1, 0 }));
        }

        void permute(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            Order axes;
            for (const int64_t axis : arguments.each("dims", from.rank(), 0)) {
                axes.push_back(axis_of(axis, from.rank()));
            }
            if (from.complex) {
                axes.push_back(from.rank());
            }
            give_as(from, node, moved(from.of, axes));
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
            const Either from = either(arguments);
            const Held& of = from.of;
            arguments.ignore({ "start_dim", "end_dim", "dim" });
            Extents shape = shape_of(node.results.at(0));
            if (from.complex) {
                shape.push_back({ .size = 2 });
            }
            std::vector<Said> said(shape.size(), Said::Follows);
            if (const auto* sizes = arguments.as<std::vector<ExportedInt>>("sizes")) {
                const size_t axis = axis_of(arguments.whole("dim", 0), from.rank());
                for (size_t i = 0; i < sizes->size(); ++i) {
                    said[axis + i] = (*sizes)[i].value == -1 || !(*sizes)[i].name.empty() ? Said::Follows : Said::Written;
                }
            }
            give_as(from, node, viewed(of, std::move(shape), said));
        }

        void expand(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "size", "implicit", "other" });
            give(node, expanded(input(arguments, "self"), shape_of(node.results.at(0))));
        }

        /** The tensor repeated along its axes of 1 to a shape of the file, whose lengths may be those of other tensors. */
        [[nodiscard]] Held expanded(const Held& of, Extents shape)
        {
            Held wide = widened(of, shape.size());
            for (size_t axis = 0; axis < shape.size(); ++axis) {
                if (!shape[axis].free) {
                    continue;
                }
                if (!is_unit(wide.shape[axis])) {
                    shape[axis] = wide.shape[axis];
                    continue;
                }
                const Length length = as_long_as(shape[axis]);
                shape[axis] = length.of.shape[length.axis];
                if (shape[axis].free) {
                    Held ones = mapped(positions(length.of, length.axis), Map { .scale = 0.0F, .shift = 1.0F });
                    while (ones.shape.size() < shape.size() - axis) {
                        ones = with_unit_behind(std::move(ones));
                    }
                    wide = combined(live(wide), ones, Arithmetic::Multiply);
                }
            }
            return wide.known ? repeated(wide, shape) : spread(wide, shape);
        }

        /** An axis of a tensor made so far that the file says is as long as this for every input. */
        [[nodiscard]] Length as_long_as(const Extent& wanted) const
        {
            const auto look = [&](const std::string& name) -> std::optional<Length> {
                const auto made = m_held.find(name);
                const auto shape = m_program.shapes.find(name);
                if (wanted.expression.empty() || made == m_held.end() || shape == m_program.shapes.end()) {
                    return std::nullopt;
                }
                const Held& of = made->second;
                const auto axis = static_cast<size_t>(std::ranges::find(shape->second, wanted.expression, &Extent::expression) - shape->second.begin());
                const bool usable = of.missing.empty() && !of.known && !of.count && !of.complex && axis < of.shape.size() && (of.shape[axis].free || !m_any_length);
                return usable ? std::optional(Length { .of = of, .axis = axis }) : std::nullopt;
            };
            for (const auto& name : m_program.inputs) {
                if (auto found = look(name)) {
                    return std::move(*found);
                }
            }
            for (const auto& node : m_program.nodes) {
                for (const auto& name : node.results) {
                    if (auto found = look(name)) {
                        return std::move(*found);
                    }
                }
            }
            throw Unsupported("a length of it is computed from that of the input, and no tensor made before has it");
        }

        /** A known tensor repeated along its axes of 1 to this shape, which has as many axes. */
        [[nodiscard]] Held repeated(const Held& of, const Extents& shape)
        {
            Known seen = *of.known;
            for (size_t axis = 0; axis < shape.size(); ++axis) {
                if (seen.view.shape[axis] != shape[axis].size) {
                    seen.view.shape[axis] = shape[axis].size;
                    seen.view.strides[axis] = 0;
                }
            }
            return known(shape, std::move(seen));
        }

        void select(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            const Held& of = from.of;
            const size_t axis = axis_of(arguments.whole("dim", 0), from.rank());
            int64_t index = arguments.whole("index", 0);
            const Extent extent = of.shape[axis];
            if (extent.free) {
                if (index < 0) {
                    give_as(from, node, without(run_of(live(of), axis, Slice { .first = narrow(static_cast<uint64_t>(-index)), .count = 1, .from_end = true }, { .size = 1 }), axis));
                    return;
                }
                if (index > 0) {
                    length_is_written();
                }
            }
            index += index < 0 ? static_cast<int64_t>(extent.size) : 0;
            give_as(from, node, without(cut(of, axis, static_cast<uint64_t>(index), 1), axis));
        }

        void slice(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            const Held& of = from.of;
            const size_t axis = axis_of(arguments.whole("dim", 0), from.rank());
            const Extent extent = of.shape[axis];
            const auto size = static_cast<int64_t>(extent.size);
            const int64_t step = arguments.whole("step", 1);
            int64_t first = arguments.whole("start", 0);
            int64_t end = std::numeric_limits<int64_t>::max();
            if (const auto* given = arguments.as<ExportedInt>("end")) {
                if (given->name.empty()) {
                    end = given->value;
                } else {
                    const Length named = whole_length(given->name, shape_of(node.results.at(0))[axis]);
                    const Extent length = named.of.shape[named.axis];
                    if (!length.free) {
                        end = static_cast<int64_t>(length.size);
                    } else if (first != 0) {
                        throw Unsupported("where it ends depends on the length of the input, and it does not begin at 0");
                    } else {
                        give_as(from, node, cut_like(of, axis, named));
                        return;
                    }
                }
            }
            if (step != 1) {
                if (extent.free) {
                    throw Unsupported("it takes only some of the elements along an axis whose length may vary");
                }
                first = std::clamp<int64_t>(first < 0 ? first + size : first, 0, size);
                end = std::clamp<int64_t>(end < 0 ? end + size : end, 0, size);
                if (end <= first) {
                    give_nothing(node, shape_of(node.results.at(0)));
                    return;
                }
                std::vector<float> places;
                for (int64_t at = first; at < end; at += step) {
                    places.push_back(static_cast<float>(at));
                }
                give_as(from, node, picked(of, axis, line_of(places)));
                return;
            }
            if (extent.free && (first < 0 || end < 0)) {
                give_as(from, node, cut_from_end(of, axis, first, end));
                return;
            }
            if (extent.free && end != std::numeric_limits<int64_t>::max()) {
                length_is_written();
            }
            first = std::clamp<int64_t>(first < 0 ? first + size : first, 0, size);
            const bool rest = end >= size && (!extent.free || end == std::numeric_limits<int64_t>::max());
            end = std::clamp<int64_t>(end < 0 ? end + size : end, 0, size);
            if (end <= first) {
                if (extent.free) {
                    throw Unsupported("it takes nothing of its example, and may of another length");
                }
                give_nothing(node, shape_of(node.results.at(0)));
                return;
            }
            give_as(from, node, cut(of, axis, static_cast<uint64_t>(first), rest ? 0 : static_cast<uint64_t>(end - first)));
        }

        /** A run of an axis whose length may vary, where its start or its end, or both, are counted from the end. */
        [[nodiscard]] Held cut_from_end(const Held& of, size_t axis, int64_t first, int64_t end)
        {
            const Extent extent = of.shape[axis];
            const auto size = static_cast<int64_t>(extent.size);
            Slice layer { .first = narrow(static_cast<uint64_t>(std::abs(first))), .from_end = first < 0 };
            Extent taken {};
            if (first >= 0) {
                layer.leave = narrow(static_cast<uint64_t>(-end));
                taken = { .size = static_cast<uint64_t>(std::max<int64_t>(size + end - first, 0)), .free = true };
            } else if (end == std::numeric_limits<int64_t>::max()) {
                taken = { .size = static_cast<uint64_t>(-first) };
            } else if (end < 0) {
                layer.count = narrow(static_cast<uint64_t>(std::max<int64_t>(end - first, 0)));
                taken = { .size = layer.count };
            } else {
                throw Unsupported("it begins from the end of an axis whose length may vary and ends from its start");
            }
            if (taken.size == 0 || -first > size) {
                throw Unsupported("it takes nothing, or more than its example has");
            }
            return run_of(live(of), axis, layer, taken);
        }

        /** One result for each index of an axis. */
        void unbind(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const size_t axis = axis_of(arguments.whole("dim", 0), of.shape.size());
            for (size_t i = 0; i < node.results.size(); ++i) {
                give(node, without(cut(of, axis, i, of.shape[axis].size == 1 ? 0 : 1), axis), i);
            }
        }

        void broadcast(const ExportedNode& node, Arguments& arguments)
        {
            const auto* names = arguments.as<std::vector<ExportedName>>("tensors");
            for (size_t i = 0; i < names->size(); ++i) {
                give(node, expanded(held((*names)[i].name), shape_of(node.results.at(i))), i);
            }
        }

        /** What each element of an axis adds to the one before it, so many times over. */
        void difference(const ExportedNode& node, Arguments& arguments)
        {
            Held of = input(arguments, "self");
            if (is_truth(arguments.as<ExportedName>("self")->name)) {
                throw Unsupported("it takes differences of true and false");
            }
            const size_t axis = axis_of(arguments.whole("dim", -1), of.shape.size());
            std::vector<Held> parts;
            for (const std::string_view side : { "prepend", "self", "append" }) {
                if (const auto part = optional(arguments, side)) {
                    parts.push_back(*part);
                }
            }
            of = parts.size() == 1 ? of : joined_along(parts, axis);
            for (int64_t times = arguments.whole("n", 1); times > 0; --times) {
                const uint64_t size = of.shape[axis].size;
                if (size < 2) {
                    give_nothing(node, shape_of(node.results.at(0)));
                    return;
                }
                const Held front = of.shape[axis].free ? cut_behind(of, axis, 1) : cut(of, axis, 0, size - 1);
                of = combined(cut(of, axis, 1, 0), front, Arithmetic::Subtract);
            }
            give(node, std::move(of));
        }

        /** Windows of an axis, side by side where it was, with their elements along an axis behind the others. */
        void windowed(const ExportedNode& node, Arguments& arguments)
        {
            Held of = input(arguments, "self");
            const size_t rank = of.shape.size();
            const size_t axis = axis_of(arguments.whole("dimension", 0), rank);
            const auto size = static_cast<uint64_t>(arguments.whole("size", 1));
            const auto step = static_cast<uint64_t>(arguments.whole("step", 1));
            if (of.shape[axis].free) {
                throw Unsupported("it takes windows of an axis whose length may vary");
            }
            const uint64_t count = (of.shape[axis].size - size) / step + 1;
            if (size == step) {
                of = cut(of, axis, 0, count * size == of.shape[axis].size ? 0 : count * size);
            } else {
                std::vector<float> places;
                for (uint64_t i = 0; i < count * size; ++i) {
                    places.push_back(static_cast<float>(i / size * step + i % size));
                }
                of = picked(of, axis, line_of(places));
            }
            Extents shape = of.shape;
            shape[axis] = { .size = count };
            shape.insert(shape.begin() + static_cast<std::ptrdiff_t>(axis) + 1, Extent { .size = size });
            Order axes = counted(rank + 1);
            axes.erase(axes.begin() + static_cast<std::ptrdiff_t>(axis) + 1);
            axes.push_back(axis + 1);
            give(node, moved(viewed(std::move(of), shape), axes));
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
                if (count == 0) {
                    give_nothing(node, shape_of(node.results[i]), i);
                    continue;
                }
                give(node, cut(of, axis, first, first == 0 && count == of.shape[axis].size ? 0 : count), i);
                first += count;
            }
        }

        void join(const ExportedNode& node, Arguments& arguments)
        {
            const auto* names = arguments.as<std::vector<ExportedName>>("tensors");
            std::vector<Held> parts;
            for (const auto& name : *names) {
                if (!is_nothing(name)) {
                    parts.push_back(held(name.name));
                }
            }
            if (parts.empty()) {
                arguments.ignore({ "dim" });
                give_nothing(node, shape_of(node.results.at(0)));
                return;
            }
            const size_t axis = axis_of(arguments.whole("dim", 0), parts.at(0).shape.size());
            give(node, joined_along(parts, axis));
        }

        /** stack: the parts side by side along an axis of their own. */
        void stack(const ExportedNode& node, Arguments& arguments)
        {
            const auto* names = arguments.as<std::vector<ExportedName>>("tensors");
            const size_t rank = held(names->at(0).name).shape.size() + 1;
            const size_t axis = axis_of(arguments.whole("dim", 0), rank);
            std::vector<Held> parts;
            std::ranges::transform(*names, std::back_inserter(parts), [&](const ExportedName& name) { return with_unit(held(name.name), axis); });
            give(node, joined_along(parts, axis));
        }

        /** The coordinates of every point of a grid, one result for each axis of it. */
        void meshgrid(const ExportedNode& node, Arguments& arguments)
        {
            const auto* names = arguments.as<std::vector<ExportedName>>("tensors");
            const auto* indexing = arguments.as<std::string>("indexing");
            const size_t rank = names->size();
            Extents shape;
            for (const auto& name : *names) {
                const Held line = held(name.name);
                if (line.shape.size() != 1) {
                    throw Unsupported("it makes a grid of something other than lines");
                }
                shape.push_back(line.shape.front());
            }
            for (size_t axis = 0; axis < rank; ++axis) {
                Held line = held((*names)[axis].name);
                while (line.shape.size() < rank - axis) {
                    line = with_unit_behind(std::move(line));
                }
                line = widened(std::move(line), rank);
                Held out = line.known ? repeated(line, shape) : spread(line, shape);
                if (indexing && *indexing == "xy" && rank > 1) {
                    Order axes = counted(rank);
                    std::swap(axes[0], axes[1]);
                    out = moved(std::move(out), axes);
                }
                give(node, std::move(out), axis);
            }
        }

        [[nodiscard]] Held joined_along(const std::vector<Held>& parts, size_t axis)
        {
            if (std::ranges::all_of(parts, [](const Held& part) { return part.known.has_value(); })) {
                return joined_now(parts, axis);
            }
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
            return made(out, value, in_order(out.shape, order));
        }

        /** Known tensors joined now, and not on every run. */
        [[nodiscard]] Held joined_now(const std::vector<Held>& parts, size_t axis)
        {
            Extents shape = parts.front().shape;
            shape[axis].size = 0;
            std::vector<std::vector<float>> values;
            for (const auto& part : parts) {
                shape[axis].size += part.shape[axis].size;
                values.push_back(known_values(part));
            }
            std::vector<float> out;
            const uint64_t outer = joined(shape, 0, axis).size;
            for (uint64_t i = 0; i < outer; ++i) {
                for (const auto& part : values) {
                    const size_t run = part.size() / outer;
                    out.insert(out.end(), part.begin() + static_cast<std::ptrdiff_t>(i * run), part.begin() + static_cast<std::ptrdiff_t>((i + 1) * run));
                }
            }
            return known(shape, out);
        }

        // ------------------------------------------------------------------
        // Element by element
        // ------------------------------------------------------------------

        [[nodiscard]] Held mapped(const Held& of, const Map& layer)
        {
            if (of.known) {
                auto values = known_values(of);
                std::ranges::for_each(values, [&](float& value) { value = value_of(layer, value); });
                return known(of.shape, values);
            }
            const Held from = live(of);
            if (layer.function == Activation::None && layer.scale == 1.0F && layer.shift == 0.0F) {
                return from;
            }
            if (const auto* before = maker(from.value)) {
                const auto* inner = std::get_if<Map>(&before->layer);
                if (inner && inner->function == Activation::None) {
                    Map both = layer;
                    both.scale = layer.scale * inner->scale;
                    both.shift = layer.scale * inner->shift + layer.shift;
                    return made(from, m_model.graph.add(both, std::vector { before->from.front() }), from.lies);
                }
                if (from.alone && layer.scale == 1.0F && layer.shift == 0.0F) {
                    if (const auto out = activated(*before, layer.function)) {
                        return made(from, *out, from.lies);
                    }
                }
            }
            return made(from, m_model.graph.add(layer, { from.value }), from.lies);
        }

        /** A dense layer or a convolution again with a function its kernel applies itself. */
        [[nodiscard]] std::optional<Value> activated(InferenceGraph::Step step, Activation function)
        {
            if (function != Activation::Relu && function != Activation::Sigmoid && function != Activation::Gelu) {
                return std::nullopt;
            }
            const bool takes = std::visit([&]<typename Layer>(Layer& layer) {
                if constexpr (std::same_as<Layer, Linear> || std::same_as<Layer, Conv1d> || std::same_as<Layer, GroupedConv1d> || std::same_as<Layer, Conv2d>) {
                    const bool free = layer.activation == Activation::None;
                    layer.activation = free ? function : layer.activation;
                    return free;
                }
                return false;
            },
                step.layer);
            return takes ? std::optional(m_model.graph.add(std::move(step.layer), std::move(step.from), std::move(step.weights))) : std::nullopt;
        }

        template <Activation Function>
        void activate(const ExportedNode& node, Arguments& arguments)
        {
            Activation function = Function;
            if constexpr (Function == Activation::Gelu) {
                if (const auto* kind = arguments.as<std::string>("approximate"); kind && *kind == "tanh") {
                    function = Activation::GeluTanh;
                }
            }
            give(node, mapped(input(arguments, "self"), Map { .function = function }));
        }

        /** A function and the number it reads, under the name PyTorch has for it. */
        void leaky_relu(const ExportedNode& node, Arguments& arguments)
        {
            give(node, mapped(input(arguments, "self"), Map { .function = Activation::LeakyRelu, .first = static_cast<float>(arguments.number("negative_slope", 0.01)) }));
        }

        void elu(const ExportedNode& node, Arguments& arguments)
        {
            give(node, mapped(input(arguments, "self"), Map { .function = Activation::Elu, .first = static_cast<float>(arguments.number("alpha", 1.0)) }));
        }

        void selu(const ExportedNode& node, Arguments& arguments)
        {
            const Held bent = mapped(input(arguments, "self"), Map { .function = Activation::Elu, .first = 1.6732632423543772F });
            give(node, mapped(bent, Map { .scale = 1.0507009873554805F }));
        }

        void mish(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            give(node, combined(of, mapped(mapped(of, Map { .function = Activation::Softplus }), Map { .function = Activation::Tanh }), Arithmetic::Multiply));
        }

        void log_sigmoid(const ExportedNode& node, Arguments& arguments)
        {
            const Held below = mapped(input(arguments, "self"), Map { .function = Activation::Softplus, .scale = -1.0F });
            give(node, mapped(below, Map { .scale = -1.0F }));
        }

        void softplus(const ExportedNode& node, Arguments& arguments)
        {
            const auto beta = static_cast<float>(arguments.number("beta", 1.0));
            if (beta <= 0.0F) {
                throw Unsupported("its beta is not above 0");
            }
            give(node, mapped(input(arguments, "self"), Map { .function = Activation::Softplus, .first = beta }));
        }

        void hardsigmoid(const ExportedNode& node, Arguments& arguments)
        {
            give(node, mapped(input(arguments, "self"), Map { .function = Activation::Clamp, .scale = 1.0F / 6.0F, .shift = 0.5F, .first = 0.0F, .second = 1.0F }));
        }

        void relu6(const ExportedNode& node, Arguments& arguments)
        {
            give(node, mapped(input(arguments, "self"), Map { .function = Activation::Clamp, .first = 0.0F, .second = 6.0F }));
        }

        void hardtanh(const ExportedNode& node, Arguments& arguments)
        {
            hold_between(node, arguments, arguments.number("min_val", -1.0), arguments.number("max_val", 1.0));
        }

        void clamp(const ExportedNode& node, Arguments& arguments)
        {
            constexpr double endless = std::numeric_limits<double>::infinity();
            hold_between(node, arguments, arguments.number("min", -endless), arguments.number("max", endless));
        }

        void hold_between(const ExportedNode& node, Arguments& arguments, double least, double most)
        {
            give(node, mapped(input(arguments, "self"), Map { .function = Activation::Clamp, .first = static_cast<float>(least), .second = static_cast<float>(most) }));
        }

        void power(const ExportedNode& node, Arguments& arguments)
        {
            const double exponent = arguments.number("exponent", 1.0);
            give(node, mapped(input(arguments, "self"), exponent == 0.5 ? Map { .function = Activation::Sqrt } : Map { .function = Activation::Power, .first = static_cast<float>(exponent) }));
        }

        template <int Exponent>
        void whole_power(const ExportedNode& node, Arguments& arguments)
        {
            give(node, mapped(input(arguments, "self"), Map { .function = Activation::Power, .first = Exponent }));
        }

        void inverse_root(const ExportedNode& node, Arguments& arguments)
        {
            const Held root = mapped(input(arguments, "self"), Map { .function = Activation::Sqrt });
            give(node, mapped(root, Map { .function = Activation::Power, .first = -1.0F }));
        }

        /** A number above 0 raised to each element. */
        void power_of(const ExportedNode& node, Arguments& arguments)
        {
            const double base = arguments.number("self", 1.0);
            if (!(base > 0.0)) {
                throw Unsupported("it raises a number that is not above 0");
            }
            give(node, mapped(input(arguments, "exponent"), Map { .function = Activation::Exp, .scale = static_cast<float>(std::log(base)) }));
        }

        /** What is left of a division, with the sign of what is divided. */
        void rest_of(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const auto size = [&](const Held& x) { return mapped(x, Map { .function = Activation::Abs }); };
            const Held rest = combined(size(of), size(operand(arguments, "other")), Arithmetic::Remainder);
            give(node, combined(rest, mapped(of, Map { .function = Activation::Sign }), Arithmetic::Multiply));
        }

        /** A logarithm to another base than e, of the input with a number added to it. */
        void logarithm(const ExportedNode& node, Arguments& arguments, float shift, double base)
        {
            const Held natural = mapped(input(arguments, "self"), Map { .function = Activation::Log, .shift = shift });
            give(node, base == std::numbers::e ? natural : mapped(natural, Map { .scale = static_cast<float>(1.0 / std::log(base)) }));
        }

        void log_ten(const ExportedNode& node, Arguments& arguments) { logarithm(node, arguments, 0.0F, 10.0); }
        void log_two(const ExportedNode& node, Arguments& arguments) { logarithm(node, arguments, 0.0F, 2.0); }
        void log_next(const ExportedNode& node, Arguments& arguments) { logarithm(node, arguments, 1.0F, std::numbers::e); }

        void negate(const ExportedNode& node, Arguments& arguments)
        {
            give(node, mapped(input(arguments, "self"), Map { .scale = -1.0F }));
        }

        /** Half of an axis, each element scaled by the sigmoid of its fellow in the other half. */
        void glu(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            const size_t axis = axis_of(arguments.whole("dim", -1), of.shape.size());
            if (of.shape[axis].free) {
                throw Unsupported("it splits an axis whose length may vary");
            }
            const uint64_t half = of.shape[axis].size / 2;
            give(node, combined(cut(of, axis, 0, half), mapped(cut(of, axis, half, half), Map { .function = Activation::Sigmoid }), Arithmetic::Multiply));
        }

        void prelu(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            const Held slopes = input(arguments, "weight");
            if (!slopes.known) {
                throw Unsupported("a weight of it is computed while the model runs");
            }
            auto values = known_values(slopes);
            if (values.size() == 1) {
                give(node, mapped(of, Map { .function = Activation::LeakyRelu, .first = values.front() }));
                return;
            }
            if (of.shape.size() < 2 || of.shape[1].size != values.size()) {
                throw Unsupported("it has a slope for each channel and not as many channels");
            }
            std::ranges::for_each(values, [](float& value) { value = -value; });
            const Held below = mapped(of, Map { .function = Activation::Relu, .scale = -1.0F });
            give(node, combined(mapped(of, Map { .function = Activation::Relu }), per_index(below, 1, values, {}), Arithmetic::Add));
        }

        void pad(const ExportedNode& node, Arguments& arguments)
        {
            Held of = live(input(arguments, "self"));
            const auto sides = arguments.all("pad");
            const auto* mode = arguments.as<std::string>("mode");
            const auto value = static_cast<float>(arguments.number("value", 0.0));
            Pad layer { .axis = 1, .value = value };
            if (mode && *mode != "constant") {
                if (*mode != "reflect" && *mode != "replicate" && *mode != "circular") {
                    throw Unsupported(std::format("padding of the kind {} is not supported", *mode));
                }
                layer.edge = *mode == "reflect" ? PadEdge::Mirror : (*mode == "replicate" ? PadEdge::Hold : PadEdge::Wrap);
            }
            if (sides.size() % 2 != 0 || sides.size() / 2 > of.shape.size() || std::ranges::any_of(sides, [](int64_t side) { return side < 0; })) {
                throw Unsupported("it pads by less than nothing, or more axes than there are");
            }
            for (size_t i = 0; i < sides.size() / 2; ++i) {
                layer.before = narrow(static_cast<uint64_t>(sides[2 * i]));
                layer.after = narrow(static_cast<uint64_t>(sides[2 * i + 1]));
                if (layer.before == 0 && layer.after == 0) {
                    continue;
                }
                of = padded_by(of, of.shape.size() - 1 - i, layer);
            }
            give(node, std::move(of));
        }

        /** One axis made longer at its ends. */
        [[nodiscard]] Held padded_by(const Held& of, size_t axis, const Pad& layer)
        {
            auto [value, lies] = around(of, axis);
            lies[1].size += static_cast<uint64_t>(layer.before) + layer.after;
            const Extent extent = lies[1];
            Held out = made(of, m_model.graph.add(layer, { value }), std::move(lies));
            out.shape[axis] = extent;
            return out;
        }

        /** An operator that writes over its input, which every tensor that shares its memory then sees. */
        template <Handler Same>
        void in_place(const ExportedNode& node, Arguments& arguments)
        {
            const std::string name = arguments.as<ExportedName>("self")->name;
            std::ignore = held(name);
            (this->*Same)(node, arguments);
            write_over(name, held(node.results.at(0)));
            m_held.insert_or_assign(node.results.at(0), held(name));
            m_views.insert_or_assign(node.results.at(0), View { .parent = name });
            m_viewed.push_back(node.results.at(0));
        }

        /** A tensor that lies in the memory of another. */
        struct View {
            std::string parent;
            /** The call that gave it, and which of its results it is. None for the same tensor under another name. */
            const ExportedNode* node { nullptr };
            size_t result { 0 };
            /** Whether PyTorch always shares the memory. It copies instead for some layouts, which the file does not tell. */
            bool sure { true };
        };

        /** The calls that give a view of a tensor, those that may copy it for some layouts, and those that copy to change its type. */
        static inline const std::unordered_set<std::string_view> k_always_shares {
            "detach.default", "detach_.default", "alias.default", "dropout.default", "transpose.int", "t.default", "numpy_T.default", "permute.default", "movedim.int", "movedim.intlist",
            "view.default", "unflatten.int", "unsqueeze.default", "squeeze.default", "squeeze.dim", "squeeze.dims", "expand.default", "expand_as.default", "select.int", "slice.Tensor",
            "chunk.default", "split.Tensor", "split_with_sizes.default", "unbind.int", "unfold.default", "broadcast_tensors.default", "meshgrid.default", "meshgrid.indexing",
            "real.default", "imag.default", "view_as_real.default", "view_as_complex.default", "_conj.default"
        };
        static inline const std::unordered_set<std::string_view> k_may_share { "reshape.default", "flatten.using_ints", "contiguous.default" };
        static inline const std::unordered_set<std::string_view> k_shares_unless_changed { "to.dtype", "to.device", "to.dtype_layout", "type_as.default" };

        [[nodiscard]] static bool may_share(const std::string& target)
        {
            return k_always_shares.contains(target) || k_may_share.contains(target) || k_shares_unless_changed.contains(target);
        }

        /** Remembers which results of a call share the memory of what it was given. */
        void remember_views(const ExportedNode& node)
        {
            const auto from = tensors_of(node);
            const bool is_sure = k_always_shares.contains(node.target) || (k_shares_unless_changed.contains(node.target) && dtype_of(from.at(0)) == dtype_of(node.results.at(0)));
            if (!is_sure && !k_may_share.contains(node.target)) {
                return;
            }
            const bool each_its_own = node.target.starts_with("broadcast_tensors") || node.target.starts_with("meshgrid");
            for (size_t i = 0; i < node.results.size(); ++i) {
                m_views.insert_or_assign(node.results[i], View { .parent = from.at(each_its_own ? i : 0), .node = &node, .result = i, .sure = is_sure });
                m_viewed.push_back(node.results[i]);
            }
        }

        /** A tensor and what it is a view of, one after another up to the one that is a view of none. */
        [[nodiscard]] std::vector<std::string> line_of_views(std::string name) const
        {
            std::vector<std::string> line { std::move(name) };
            for (auto at = m_views.find(line.back()); at != m_views.end(); at = m_views.find(line.back())) {
                line.push_back(at->second.parent);
            }
            return line;
        }

        /** Puts new values in place of a tensor's, in what it is a view of, and in every other view that is read from here on. */
        void write_over(const std::string& name, Held value)
        {
            const auto line = line_of_views(name);
            if (std::ranges::contains(m_program.stored, line.back(), &ExportedProgram::Stored::value) && !m_written.contains(line.back())) {
                throw Unsupported("it writes over a tensor of the file");
            }
            const auto is_unsure = [&](const std::string& view) { return m_views.contains(view) && !m_views.at(view).sure; };
            std::vector<std::vector<std::string>> read;
            for (const auto& other : std::array { std::vector { line.back() }, m_viewed } | std::views::join) {
                if (other == name || !is_read_later(other)) {
                    continue;
                }
                auto chain = line_of_views(other);
                if (chain.back() != line.back()) {
                    continue;
                }
                const auto apart = [&](const std::vector<std::string>& of, const std::vector<std::string>& from) {
                    return std::ranges::any_of(of, [&](const std::string& view) { return is_unsure(view) && !std::ranges::contains(from, view); });
                };
                if (apart(chain, line) || apart(line, chain)) {
                    throw Unsupported("it writes over a tensor that may share its memory with one that is read later; PyTorch copies for some layouts, so use view() or clone() in place of reshape(), flatten() or contiguous()");
                }
                read.push_back(std::move(chain));
            }

            std::unordered_map<std::string, Held> written;
            size_t top = 0;
            written.insert_or_assign(name, std::move(value));
            while (std::ranges::any_of(read, [&](const auto& chain) { return !std::ranges::contains(chain, line[top]); })) {
                Held whole = put_back(m_views.at(line[top]), written.at(line[top]));
                written.insert_or_assign(line[++top], std::move(whole));
            }
            const auto settle = [&] {
                for (const auto& [other, held] : written) {
                    m_held.insert_or_assign(other, held);
                }
            };
            settle();
            for (const auto& other : m_viewed) {
                const bool leads_on = std::ranges::any_of(read, [&](const auto& chain) {
                    const auto at = std::ranges::find(chain, other);
                    return at != chain.end() && std::ranges::find(at + 1, chain.end(), line[top]) != chain.end();
                });
                if (!leads_on || written.contains(other)) {
                    continue;
                }
                const View& view = m_views.at(other);
                if (view.node) {
                    Arguments again(*view.node);
                    (this->*handlers().at(view.node->target))(*view.node, again);
                    settle();
                } else {
                    m_held.insert_or_assign(other, held(view.parent));
                }
            }
        }

        /** What a view was taken from, with these values where the view lies. */
        [[nodiscard]] Held put_back(const View& view, const Held& value)
        {
            if (!view.node) {
                return value;
            }
            static const std::unordered_set<std::string_view> turned { "transpose.int", "t.default", "numpy_T.default", "permute.default", "movedim.int", "movedim.intlist" };
            static const std::unordered_set<std::string_view> reshaped { "view.default", "reshape.default", "flatten.using_ints", "unflatten.int", "unsqueeze.default", "squeeze.default", "squeeze.dim", "squeeze.dims" };
            static const std::unordered_set<std::string_view> same_tensor { "detach.default", "detach_.default", "alias.default", "dropout.default", "contiguous.default", "to.dtype", "to.device", "to.dtype_layout", "type_as.default" };
            static const std::unordered_set<std::string_view> pieces { "chunk.default", "split.Tensor", "split_with_sizes.default" };

            const ExportedNode& node = *view.node;
            Arguments arguments(node);
            const Held onto = held(view.parent);
            if (same_tensor.contains(node.target)) {
                return value;
            }
            if (reshaped.contains(node.target)) {
                return viewed(value, onto.shape);
            }
            if (turned.contains(node.target)) {
                m_held.insert_or_assign(view.parent, Held { .shape = onto.shape, .order = counted(onto.shape.size()), .lies = onto.shape });
                (this->*handlers().at(node.target))(node, arguments);
                const Order back = m_held.at(node.results.at(0)).order;
                m_held.insert_or_assign(view.parent, onto);
                return moved(value, back);
            }
            if (node.target == "select.int" || node.target == "unbind.int") {
                const size_t axis = axis_of(arguments.whole("dim", 0), onto.shape.size());
                int64_t index = node.target == "unbind.int" ? static_cast<int64_t>(view.result) : arguments.whole("index", 0);
                if (index < 0 && onto.shape[axis].free) {
                    throw Unsupported("it writes at a place counted from the end of an axis whose length may vary");
                }
                index += index < 0 ? static_cast<int64_t>(onto.shape[axis].size) : 0;
                return placed(onto, axis, static_cast<uint64_t>(index), with_unit(value, axis));
            }
            if (pieces.contains(node.target)) {
                const size_t axis = axis_of(arguments.whole("dim", 0), onto.shape.size());
                uint64_t first = 0;
                for (size_t i = 0; i < view.result; ++i) {
                    first += shape_of(node.results[i])[axis].size;
                }
                return placed(onto, axis, first, value);
            }
            if (node.target == "slice.Tensor") {
                return over_slice(arguments, onto, value);
            }
            throw Unsupported("it writes over a view of a kind that is not followed back to the tensor it is of");
        }

        /** A tensor with values where a slice of these arguments lies. */
        [[nodiscard]] Held over_slice(Arguments& arguments, const Held& onto, const Held& value)
        {
            const size_t axis = axis_of(arguments.whole("dim", 0), onto.shape.size());
            const Extent extent = onto.shape[axis];
            const auto size = static_cast<int64_t>(extent.size);
            const int64_t first = arguments.whole("start", 0);
            const auto* end = arguments.as<ExportedInt>("end");
            const bool to_the_end = !end || (end->name.empty() && end->value == std::numeric_limits<int64_t>::max());
            if (extent.free && (first < 0 || (value.shape[axis].free && !to_the_end))) {
                throw Unsupported("it writes up to or from a place that is counted from the end of an axis whose length may vary");
            }
            const auto begin = static_cast<uint64_t>(std::clamp<int64_t>(first < 0 ? first + size : first, 0, size));
            const auto step = static_cast<uint64_t>(arguments.whole("step", 1));
            if (step == 1) {
                return placed(onto, axis, begin, value);
            }
            std::vector<float> places;
            for (uint64_t i = 0; i < value.shape[axis].size; ++i) {
                places.push_back(static_cast<float>(begin + i * step));
            }
            Extents column(onto.shape.size(), Extent { .size = 1 });
            column[axis] = { .size = places.size() };
            return scattered(live(onto), axis, live(known(column, places)), live(value), std::nullopt);
        }

        void slice_scatter(const ExportedNode& node, Arguments& arguments)
        {
            give(node, over_slice(arguments, input(arguments, "self"), input(arguments, "src")));
        }

        /** A tensor with a stretch of an axis, from first on, made another. */
        [[nodiscard]] Held placed(const Held& onto, size_t axis, uint64_t first, const Held& value)
        {
            const Extent extent = onto.shape[axis];
            const Extent taken = value.shape[axis];
            std::vector<Held> parts;
            if (first > 0) {
                parts.push_back(cut(onto, axis, 0, first));
            }
            parts.push_back(value);
            if (const uint64_t end = first + taken.size; !taken.free && end < extent.size) {
                parts.push_back(cut(onto, axis, end, 0));
            } else if (!taken.free && extent.free) {
                throw Unsupported("it writes up to the end of its example, and may not of another length");
            }
            return parts.size() == 1 ? value : joined_along(parts, axis);
        }

        /** Whether a later call, or the caller, reads a tensor. */
        [[nodiscard]] bool is_read_later(const std::string& name) const
        {
            const auto last = m_last_read.find(name);
            return last != m_last_read.end() && last->second > m_at;
        }

        /** The values of another tensor written over one, repeated where it has an axis of 1. */
        void copy_over(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "self", "non_blocking" });
            const std::string& source = arguments.as<ExportedName>("src")->name;
            give(node, expanded(converted(input(arguments, "src"), dtype_of(source), dtype_of(node.results.at(0))), shape_of(node.results.at(0))));
        }

        /** One value written over a whole tensor, 0 when none is given. */
        void fill_over(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const Held value = operand(arguments, "value");
            if (std::ranges::any_of(of.shape, &Extent::free)) {
                give(node, combined(filled(of, 0.0F), value, Arithmetic::Add));
            } else {
                give(node, value.known ? repeated(widened(value, of.shape.size()), of.shape) : spread(widened(value, of.shape.size()), of.shape));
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
            if (from.alone) {
                if (const auto out = rescaled(from, axis, scale, shift)) {
                    return *out;
                }
            }
            std::vector<Weight> weights { m_model.graph.weight(tensor_of(scale, { count, 1, 1 })) };
            if (!shift.empty()) {
                weights.push_back(m_model.graph.weight(tensor_of(shift, { count })));
            }
            return along(from, axis, GroupedConv1d { .c_in = narrow(count), .c_out = narrow(count), .kernel = 1, .groups = narrow(count) }, std::move(weights));
        }

        /** The values of a weight of our graph, which the file has or this reader made. */
        [[nodiscard]] std::vector<float> weighed(Weight of)
        {
            const auto& from = m_model.graph.weights().at(of.index).from;
            if (const auto* needed = std::get_if<TensorRequirement>(&from)) {
                return load(needed->name)->to_vector<float>().value_or(std::vector<float> {});
            }
            const auto* values = std::get_if<std::shared_ptr<const Kakshya::TensorData>>(&from);
            return values ? (*values)->to_vector<float>().value_or(std::vector<float> {}) : std::vector<float> {};
        }

        /**
         * A dense layer or a convolution again with its rows scaled and its bias scaled and shifted, in place of a step
         * that does so to its channels: layer scale and batch normalisation. Nothing when what made the tensor is neither.
         */
        [[nodiscard]] std::optional<Held> rescaled(const Held& of, size_t axis, const std::vector<float>& scale, const std::vector<float>& shift)
        {
            const auto* before = maker(of.value);
            if (!before) {
                return std::nullopt;
            }
            const auto channels = std::visit([&]<typename Layer>(const Layer& layer) -> std::optional<size_t> {
                if constexpr (std::same_as<Layer, Linear>) {
                    return layer.activation == Activation::None && of.lies.size() >= 2 ? std::optional(of.lies.size() - 2) : std::nullopt;
                } else if constexpr (std::same_as<Layer, Conv1d> || std::same_as<Layer, GroupedConv1d> || std::same_as<Layer, Conv2d>) {
                    return layer.activation == Activation::None ? std::optional(size_t { 1 }) : std::nullopt;
                } else if constexpr (std::same_as<Layer, Normalize>) {
                    return layer.affine == NormAffine::None && layer.activation == Activation::None ? std::optional(size_t { layer.axis }) : std::nullopt;
                } else {
                    return std::nullopt;
                }
            },
                before->layer);
            const Extents laid = in_order(of.shape, of.order);
            const size_t at = place_of(of, axis);
            if (!channels || *channels >= of.lies.size() || of.lies[*channels].size != scale.size()
                || !same(joined(laid, 0, at), joined(of.lies, 0, *channels)) || !same(joined(laid, at + 1, laid.size()), joined(of.lies, *channels + 1, of.lies.size()))) {
                return std::nullopt;
            }

            InferenceGraph::Step step = *before;
            if (auto* normal = std::get_if<Normalize>(&step.layer)) {
                normal->affine = NormAffine::Along;
                const std::vector<uint64_t> width { scale.size() };
                const std::vector<float> none(scale.size(), 0.0F);
                std::vector<Weight> weights { m_model.graph.weight(tensor_of(scale, width)), m_model.graph.weight(tensor_of(shift.empty() ? none : shift, width)) };
                return made(of, m_model.graph.add(std::move(step.layer), std::move(step.from), std::move(weights)), of.lies);
            }
            auto rows = weighed(step.weights.front());
            auto bias = step.weights.size() > 1 ? weighed(step.weights[1]) : std::vector<float>(shift.empty() ? 0 : scale.size(), 0.0F);
            if (rows.empty() || rows.size() % scale.size() != 0 || (!bias.empty() && bias.size() != scale.size())) {
                return std::nullopt;
            }
            const size_t each = rows.size() / scale.size();
            for (size_t i = 0; i < rows.size(); ++i) {
                rows[i] *= scale[i / each];
            }
            for (size_t i = 0; i < bias.size(); ++i) {
                bias[i] = bias[i] * scale[i] + (shift.empty() ? 0.0F : shift[i]);
            }
            std::vector<Weight> weights { m_model.graph.weight(tensor_of(rows, m_model.graph.weights().at(step.weights.front().index).shape)) };
            if (!bias.empty()) {
                weights.push_back(m_model.graph.weight(tensor_of(bias, { bias.size() })));
            }
            return made(of, m_model.graph.add(std::move(step.layer), std::move(step.from), std::move(weights)), of.lies);
        }

        [[nodiscard]] static bool names_tensor(const ExportedArgument* argument) { return argument && std::holds_alternative<ExportedName>(*argument); }

        /** x * rsqrt(mean(x * x) + epsilon) over the last axis, written out, as one step. */
        [[nodiscard]] std::optional<Held> by_root_mean_square(Arguments& arguments)
        {
            for (const auto& [of, scale] : { std::pair { "self", "other" }, std::pair { "other", "self" } }) {
                const auto* root = made_by(arguments.find(scale), "rsqrt.default");
                const auto* sum = root ? made_by(Arguments(*root).find("self"), "add.Tensor") : nullptr;
                const auto* mean = sum ? made_by(Arguments(*sum).find("self"), "mean.dim") : nullptr;
                const auto* square = mean ? made_by(Arguments(*mean).find("self"), "pow.Tensor_Scalar") : nullptr;
                if (!square || !are_one(Arguments(*square).find("self"), arguments.find(of))) {
                    continue;
                }
                Arguments added(*sum);
                Arguments averaged(*mean);
                Arguments squared(*square);
                if (names_tensor(added.find("other")) || names_number(added.find("other")) || added.number("alpha", 1.0) != 1.0 || squared.number("exponent", 0.0) != 2.0) {
                    continue;
                }
                const Held from = input(arguments, of);
                const size_t axis = from.shape.size() - 1;
                const auto over = averaged.several("dim");
                if (from.known || from.shape.empty() || from.shape[axis].free || over.size() != 1 || axis_of(over.front(), from.shape.size()) != axis || !averaged.flag("keepdim", false)) {
                    continue;
                }
                return along(from, axis, Normalize { .axis = 1, .epsilon = static_cast<float>(added.number("other", 0.0)), .affine = NormAffine::None, .centred = false });
            }
            return std::nullopt;
        }

        /** Whether a call takes a half of the last axis of a tensor, the first or the second. */
        [[nodiscard]] bool takes_half(const ExportedNode& slice, size_t rank, uint64_t size, bool second) const
        {
            Arguments arguments(slice);
            const auto* start = arguments.as<ExportedInt>("start");
            const auto* end = arguments.as<ExportedInt>("end");
            const auto half = static_cast<int64_t>(size / 2);
            const auto is = [](const ExportedInt* given, int64_t value) { return given && given->name.empty() && given->value == value; };
            const bool whole_steps = arguments.whole("step", 1) == 1 && axis_of(arguments.whole("dim", 0), rank) == rank - 1;
            const bool to_the_end = !end || is(end, std::numeric_limits<int64_t>::max()) || is(end, static_cast<int64_t>(size));
            return whole_steps && (second ? is(start, half) && to_the_end : (!start || is(start, 0)) && is(end, half));
        }

        /** x * cos + cat(-x2, x1) * sin, x1 and x2 being the halves of x, as rotary positions are written out, as one step. */
        [[nodiscard]] std::optional<Held> turned(Arguments& arguments)
        {
            for (const auto& [kept, crossed] : { std::pair { "self", "other" }, std::pair { "other", "self" } }) {
                const auto* plain = made_by(arguments.find(kept), "mul.Tensor");
                const auto* other = made_by(arguments.find(crossed), "mul.Tensor");
                if (!plain || !other) {
                    continue;
                }
                for (const auto& [halves, sines] : { std::pair { "self", "other" }, std::pair { "other", "self" } }) {
                    Arguments across(*other);
                    const auto* swapped = made_by(across.find(halves), "cat.default");
                    const auto* names = swapped ? std::get_if<std::vector<ExportedName>>(Arguments(*swapped).find("tensors")) : nullptr;
                    if (!names || names->size() != 2) {
                        continue;
                    }
                    const ExportedArgument front = names->at(0);
                    const ExportedArgument back = names->at(1);
                    const auto* negated = made_by(&front, "neg.default");
                    const auto* second = negated ? made_by(Arguments(*negated).find("self"), "slice.Tensor") : nullptr;
                    const auto* first = made_by(&back, "slice.Tensor");
                    if (!first || !second) {
                        continue;
                    }
                    Arguments with(*plain);
                    const bool leads = are_one(Arguments(*first).find("self"), with.find("self"));
                    const auto* of = with.find(leads ? "self" : "other");
                    if (!are_one(Arguments(*first).find("self"), of) || !are_one(Arguments(*second).find("self"), of)) {
                        continue;
                    }
                    const Held x = input(with, leads ? "self" : "other");
                    const Held cosines = input(with, leads ? "other" : "self");
                    const Held sined = input(across, sines);
                    const size_t rank = x.shape.size();
                    const auto fits = [&](const Held& angles) {
                        return angles.shape.size() == rank && same(angles.shape[rank - 1], x.shape[rank - 1]) && same(angles.shape[rank - 2], x.shape[rank - 2])
                            && std::all_of(angles.shape.begin(), angles.shape.end() - 2, is_unit);
                    };
                    if (rank < 2 || x.known || x.shape[rank - 1].free || x.shape[rank - 1].size % 2 != 0 || !fits(cosines) || !fits(sined)
                        || axis_of(Arguments(*swapped).whole("dim", 0), rank) != rank - 1 || !takes_half(*first, rank, x.shape[rank - 1].size, false)
                        || !takes_half(*second, rank, x.shape[rank - 1].size, true)) {
                        continue;
                    }
                    Order order = counted(rank);
                    std::swap(order[rank - 1], order[rank - 2]);
                    const auto laid = [&](const Held& one) { return shaped(arranged(live(one), order), in_order(one.shape, order)); };
                    const Extents lies = in_order(x.shape, order);
                    Held out { .shape = x.shape, .order = order };
                    return made(out, m_model.graph.add(Rotate { .axis = narrow(rank - 2) }, { laid(x), laid(cosines), laid(sined) }), lies);
                }
            }
            return std::nullopt;
        }

        /** self + alpha * other, or self less that. */
        template <int Sign>
        void add(const ExportedNode& node, Arguments& arguments)
        {
            if (Sign == 1 && arguments.number("alpha", 1.0) == 1.0) {
                if (auto one = turned(arguments)) {
                    give(node, std::move(*one));
                    return;
                }
            }
            const Held a = input(arguments, "self");
            const double alpha = arguments.number("alpha", 1.0) * Sign;
            if (!names_tensor(arguments.find("other")) && !names_number(arguments.find("other"))) {
                give(node, mapped(a, Map { .shift = static_cast<float>(alpha * arguments.number("other", 0.0)) }));
                return;
            }
            const Held b = operand(arguments, "other");
            if (a.known && b.known) {
                give(node, combined(a, scaled(b, alpha), Arithmetic::Add));
            } else if (b.known) {
                give(node, with_known(a, scaled(b, alpha), 1.0F, true));
            } else if (a.known) {
                give(node, with_known(b, a, static_cast<float>(alpha), true));
            } else if (alpha == -1.0) {
                give(node, combined(a, b, Arithmetic::Subtract));
            } else {
                give(node, combined(a, alpha == 1.0 ? b : mapped(b, Map { .scale = static_cast<float>(alpha) }), Arithmetic::Add));
            }
        }

        /** other - alpha * self, other being a number. */
        void subtract_from(const ExportedNode& node, Arguments& arguments)
        {
            const double alpha = arguments.number("alpha", 1.0);
            give(node, mapped(input(arguments, "self"), Map { .scale = static_cast<float>(-alpha), .shift = static_cast<float>(arguments.number("other", 0.0)) }));
        }

        void multiply(const ExportedNode& node, Arguments& arguments)
        {
            const auto left = parts(arguments, "self");
            const auto right = parts(arguments, "other");
            if (left || right) {
                give_complex(node, left && right ? complex_product(*left, *right) : scaled_parts(left ? *left : *right, arguments, left ? "other" : "self"));
                return;
            }
            if (auto one = by_root_mean_square(arguments)) {
                give(node, std::move(*one));
                return;
            }
            const Held a = input(arguments, "self");
            if (!names_tensor(arguments.find("other")) && !names_number(arguments.find("other"))) {
                give(node, mapped(a, Map { .scale = static_cast<float>(arguments.number("other", 1.0)) }));
                return;
            }
            const Held b = operand(arguments, "other");
            if (b.known.has_value() != a.known.has_value()) {
                give(node, b.known ? with_known(a, b, 1.0F, false) : with_known(b, a, 1.0F, false));
            } else {
                give(node, combined(a, b, Arithmetic::Multiply));
            }
        }

        /** Both parts by a number or by a tensor of real ones. */
        [[nodiscard]] Held scaled_parts(const Held& of, Arguments& arguments, std::string_view by)
        {
            if (!names_tensor(arguments.find(by))) {
                return mapped(of, Map { .scale = static_cast<float>(arguments.number(by, 1.0)) });
            }
            const Held factor = input(arguments, by);
            return combined(of, with_unit(factor, factor.shape.size()), Arithmetic::Multiply);
        }

        [[nodiscard]] Held complex_product(const Held& a, const Held& b)
        {
            const Held ar = part(a, 0);
            const Held ai = part(a, 1);
            const Held br = part(b, 0);
            const Held bi = part(b, 1);
            const auto product = [&](const Held& x, const Held& y) { return combined(x, y, Arithmetic::Multiply); };
            const Held real = combined(product(ar, br), product(ai, bi), Arithmetic::Subtract);
            const Held imaginary = combined(product(ar, bi), product(ai, br), Arithmetic::Add);
            return joined_along({ with_unit(real, real.shape.size()), with_unit(imaginary, imaginary.shape.size()) }, real.shape.size());
        }

        /** The real part or the imaginary one, without the axis of the parts. */
        [[nodiscard]] Held part(const Held& of, uint64_t which)
        {
            const size_t axis = of.shape.size() - 1;
            return without(cut(of, axis, which, 1), axis);
        }

        template <uint64_t Which>
        void one_part(const ExportedNode& node, Arguments& arguments)
        {
            const auto of = parts(arguments, "self");
            if (!of && Which == 1) {
                throw Unsupported("its input is not complex");
            }
            give(node, of ? part(*of, Which) : input(arguments, "self"));
        }

        void as_real(const ExportedNode& node, Arguments& arguments)
        {
            const auto of = parts(arguments, "self");
            if (!of) {
                throw Unsupported("its input is not complex");
            }
            give(node, *of);
        }

        void as_complex(const ExportedNode& node, Arguments& arguments) { give_complex(node, live(input(arguments, "self"))); }

        void conjugate(const ExportedNode& node, Arguments& arguments)
        {
            const auto of = parts(arguments, "self");
            if (!of) {
                give(node, input(arguments, "self"));
                return;
            }
            give_complex(node, combined(*of, known({ { .size = 2 } }, { 1.0F, -1.0F }), Arithmetic::Multiply));
        }

        void angle(const ExportedNode& node, Arguments& arguments)
        {
            const auto of = parts(arguments, "self");
            if (!of) {
                throw Unsupported("its input is not complex");
            }
            give(node, combined(part(*of, 1), part(*of, 0), Arithmetic::Angle));
        }

        void absolute(const ExportedNode& node, Arguments& arguments)
        {
            const auto of = parts(arguments, "self");
            if (!of) {
                give(node, mapped(input(arguments, "self"), Map { .function = Activation::Abs }));
                return;
            }
            const size_t axis = of->shape.size() - 1;
            if (axis == 3 && of->order == Order { 0, 3, 1, 2 }) {
                const Value halves = shaped(*of, { of->shape[0], { .size = 2 * of->shape[1].size, .free = of->shape[1].free }, of->shape[2] });
                Held out = made(*of, m_model.graph.add(Magnitude {}, { halves }), { of->shape[0], of->shape[1], of->shape[2] });
                out.shape.pop_back();
                out.order = counted(3);
                give(node, std::move(out));
                return;
            }
            const Held squares = reduced(mapped(*of, Map { .function = Activation::Power, .first = 2.0F }), axis, Reduce {});
            give(node, mapped(without(squares, axis), Map { .function = Activation::Sqrt }));
        }

        void divide(const ExportedNode& node, Arguments& arguments)
        {
            const Held a = input(arguments, "self");
            if (!names_tensor(arguments.find("other"))) {
                if (a.known) {
                    give(node, combined(a, operand(arguments, "other"), Arithmetic::Divide));
                    return;
                }
                give(node, mapped(a, Map { .scale = static_cast<float>(1.0 / arguments.number("other", 1.0)) }));
                return;
            }
            give(node, combined(a, input(arguments, "other"), Arithmetic::Divide));
        }

        template <Arithmetic Op>
        void choose(const ExportedNode& node, Arguments& arguments)
        {
            give(node, combined(input(arguments, "self"), input(arguments, "other"), Op));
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

        /**
         * Two tensors combined element by element. The one that repeats less decides the order of the axes, and the
         * later of two alike, so that a sum kept through a deep model settles into the order its layers use.
         */
        [[nodiscard]] Held combined(Held a, Held b, Arithmetic op, float value = 0.0F)
        {
            const size_t rank = std::max({ a.shape.size(), b.shape.size(), size_t { 1 } });
            if (a.known && b.known) {
                return folded(widened(std::move(a), rank), widened(std::move(b), rank), Combine { .op = op, .value = value });
            }
            a = widened(std::move(a), rank);
            b = widened(std::move(b), rank);
            Extents shape;
            for (size_t axis = 0; axis < rank; ++axis) {
                const Extent& x = a.shape[axis];
                const Extent& y = b.shape[axis];
                if (!is_unit(x) && !is_unit(y) && x.size != y.size) {
                    throw Unsupported("its two shapes do not fit each other");
                }
                shape.push_back(is_unit(x) ? y : Extent { .size = x.size, .free = x.free || (!is_unit(y) && y.free) });
            }

            const auto spans = [](const Held& of) { return std::ranges::count_if(of.shape, [](const Extent& extent) { return !is_unit(extent); }); };
            const bool alike = std::ranges::equal(sizes_of(a.shape), sizes_of(b.shape));
            const bool second = a.known || (!b.known && (spans(b) > spans(a) || (spans(b) == spans(a) && b.value.index > a.value.index)));
            const Order order = second ? b.order : a.order;
            const Held left = arranged(a, order);
            const Held right = arranged(b, order);
            const Value x = shaped(left, in_order(left.shape, order));
            const Value y = shaped(right, in_order(right.shape, order));
            if (!pair_shapes(sizes_of(in_order(a.shape, order)), sizes_of(in_order(b.shape, order)))) {
                throw Unsupported("its two tensors repeat along too many axes in turn");
            }
            const Extents laid = in_order(shape, order);
            Held out = made(left, alike && op == Arithmetic::Add ? m_model.graph.add(Add {}, { x, y }) : m_model.graph.add(Combine { .op = op, .value = value }, { x, y }), laid);
            out.shape = std::move(shape);
            return out;
        }

        /** Two known tensors of as many axes combined now, and not on every run. */
        [[nodiscard]] Held folded(const Held& a, const Held& b, const Combine& layer)
        {
            Extents shape;
            for (size_t axis = 0; axis < a.shape.size(); ++axis) {
                const uint64_t x = a.shape[axis].size;
                const uint64_t y = b.shape[axis].size;
                if (x != y && x != 1 && y != 1) {
                    throw Unsupported("its two shapes do not fit each other");
                }
                shape.push_back({ .size = x == 1 ? y : x });
            }
            auto values = known_values(repeated(a, shape));
            const auto others = known_values(repeated(b, shape));
            for (size_t i = 0; i < values.size(); ++i) {
                values[i] = value_of(layer, values[i], others[i]);
            }
            return known(shape, values);
        }

        /** Extents without the axes of 1 ahead of the rest. */
        [[nodiscard]] static std::span<const Extent> from_first(const Extents& extents)
        {
            const auto first = std::ranges::find_if(extents, [](const Extent& extent) { return !is_unit(extent); });
            return { first, extents.end() };
        }

        /** of * factor + other, or of * other when sum is false, other being known. */
        [[nodiscard]] Held with_known(const Held& of, const Held& other, float factor, bool is_sum)
        {
            const Held from = live(of);
            const size_t rank = from.shape.size();
            const auto values = known_values(other);
            if (values.size() == 1 && other.shape.size() <= rank) {
                return mapped(from, is_sum ? Map { .scale = factor, .shift = values.front() } : Map { .scale = values.front() });
            }
            const Held lined = widened(other, std::max(rank, other.shape.size()));
            Order wide;
            for (size_t axis = 0; axis < lined.shape.size(); ++axis) {
                if (lined.shape[axis].size != 1) {
                    wide.push_back(axis);
                }
            }
            if (lined.shape.size() == rank && wide.size() == 1 && !from.shape[wide.front()].free && from.shape[wide.front()].size == values.size()) {
                const std::vector<float> ones(values.size(), factor);
                return is_sum ? per_index(from, wide.front(), ones, values) : per_index(from, wide.front(), values, {});
            }
            return combined(factor == 1.0F ? from : mapped(from, Map { .scale = factor }), other, is_sum ? Arithmetic::Add : Arithmetic::Multiply);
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
            const Held of = live(input(arguments, "input"));
            const auto matrix = sizes_of(input(arguments, "weight").shape);
            give(node, dense(of, of.shape.size() - 1, matrix, weights_of(arguments, matrix)));
        }

        /** An axis of a tensor turned by a matrix [out, in], with a bias when there are two weights. */
        [[nodiscard]] Held dense(Held of, size_t axis, const std::vector<uint64_t>& matrix, std::vector<Weight> weights)
        {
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
            const Value out = m_model.graph.add(Linear { .in = narrow(matrix[1]), .out = narrow(matrix[0]) }, { value }, std::move(weights));
            lies[1] = { .size = matrix[0] };
            Held result = made(of, out, lies);
            result.shape[axis] = lies[1];
            return result;
        }

        void matmul(const ExportedNode& node, Arguments& arguments)
        {
            Held a = input(arguments, "self");
            const bool named_other = std::ranges::any_of(node.arguments, [](const auto& argument) { return argument.first == "other"; });
            Held b = input(arguments, named_other ? "other" : "mat2");
            const bool row = a.shape.size() == 1;
            const bool column = b.shape.size() == 1;
            a = row ? widened(std::move(a), 2) : std::move(a);
            b = column ? with_unit(std::move(b), 1) : std::move(b);
            if (a.shape.size() < 2 || b.shape.size() < 2) {
                throw Unsupported("it multiplies by a tensor of no axes");
            }
            Held out = product(std::move(a), std::move(b));
            out = column ? without(std::move(out), out.shape.size() - 1) : std::move(out);
            give(node, row ? without(std::move(out), out.shape.size() - (column ? 1 : 2)) : std::move(out));
        }

        /**
         * A sum of products named by letters, over one tensor or two. Letters in both and in the result are batches,
         * those in both alone are summed over as a product of matrices, and those in one alone are summed first.
         * More than two are taken two at a time from the left.
         */
        void einsum(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "path" });
            const auto* equation = arguments.as<std::string>("equation");
            const auto* names = arguments.as<std::vector<ExportedName>>("tensors");
            std::string text;
            std::ranges::copy_if(*equation, std::back_inserter(text), [](char c) { return c != ' '; });
            const size_t arrow = text.find("->");
            if (arrow == std::string::npos || names->empty()) {
                throw Unsupported("it does not name its result");
            }

            std::vector<Lettered> parts;
            size_t most = 0;
            size_t begin = 0;
            for (const auto& name : *names) {
                const size_t end = std::min(text.find(',', begin), arrow);
                Lettered part { .of = held(name.name), .letters = text.substr(begin, end - begin) };
                begin = end + 1;
                const size_t dots = part.letters.find("...");
                const size_t rank = part.of.shape.size();
                const size_t unnamed = dots == std::string::npos ? 0 : rank + 3 - part.letters.size();
                if (dots != std::string::npos) {
                    part.letters.replace(dots, 3, unnamed_axes(unnamed));
                }
                if (part.letters.size() != rank) {
                    throw Unsupported("it names another number of axes than a tensor has");
                }
                most = std::max(most, unnamed);
                parts.push_back(std::move(part));
            }
            std::string result = text.substr(arrow + 2);
            if (const size_t dots = result.find("..."); dots != std::string::npos) {
                result.replace(dots, 3, unnamed_axes(most));
            }
            for (size_t i = 0; i < parts.size(); ++i) {
                drop_repeats(parts, i);
            }

            while (parts.size() > 1) {
                std::string left = result;
                for (const auto& later : parts | std::views::drop(2)) {
                    left += later.letters;
                }
                parts[0] = contracted(std::move(parts[0]), std::move(parts[1]), left);
                parts.erase(parts.begin() + 1);
            }
            auto& [of, letters] = parts.front();
            of = summed(std::move(of), letters, result);
            give(node, relettered(std::move(of), letters, result));
        }

        /** beta * self + alpha * (mat1 @ mat2). */
        void add_product(const ExportedNode& node, Arguments& arguments)
        {
            const double alpha = arguments.number("alpha", 1.0);
            const double beta = arguments.number("beta", 1.0);
            const Held added = input(arguments, "self");
            Held out = product(input(arguments, "mat1"), input(arguments, "mat2"));
            out = alpha == 1.0 ? std::move(out) : mapped(out, Map { .scale = static_cast<float>(alpha) });
            if (beta == 0.0) {
                give(node, expanded(out, shape_of(node.results.at(0))));
                return;
            }
            give(node, added.known ? with_known(out, scaled(added, beta), 1.0F, true)
                                   : combined(out, mapped(added, Map { .scale = static_cast<float>(beta) }), Arithmetic::Add));
        }

        void outer(const ExportedNode& node, Arguments& arguments)
        {
            const Held column = with_unit_behind(input(arguments, "self"));
            give(node, combined(column, input(arguments, "vec2"), Arithmetic::Multiply));
        }

        /** The squares of what two tensors differ by, as they are, averaged or summed. */
        void squared_error(const ExportedNode& node, Arguments& arguments)
        {
            const Held apart = combined(input(arguments, "self"), input(arguments, "target"), Arithmetic::Subtract);
            const Held squares = mapped(apart, Map { .function = Activation::Power, .first = 2.0F });
            const auto how = arguments.whole("reduction", 1);
            if (how == 0) {
                give(node, squares);
                return;
            }
            Order axes = counted(squares.shape.size());
            std::ranges::reverse(axes);
            give(node, dropped(over(live(squares), axes, Reduce { .mean = how == 1 }), axes, arguments));
        }

        /**
         * How far each row of one tensor lies from each of another. PyTorch takes the lengths and a product of matrices
         * where either has more than 25 rows, and the differences themselves where not, and so does this.
         */
        void distances(const ExportedNode& node, Arguments& arguments)
        {
            Held a = live(input(arguments, "x1"));
            Held b = live(input(arguments, "x2"));
            const double order = arguments.number("p", 2.0);
            const auto mode = arguments.whole("compute_mode", 0);
            constexpr uint64_t few = 25;
            if (a.shape.size() < 2 || b.shape.size() < 2 || order < 1.0) {
                throw Unsupported("it measures between tensors without rows, or by an order below 1");
            }
            const size_t rank = std::max(a.shape.size(), b.shape.size());
            a = widened(std::move(a), rank);
            b = widened(std::move(b), rank);
            const size_t row = rank - 2;
            const bool many = (!a.shape[row].free && a.shape[row].size > few) || (!b.shape[row].free && b.shape[row].size > few);
            const auto raised = [&](const Held& of, double to) { return mapped(of, Map { .function = Activation::Power, .first = static_cast<float>(to) }); };
            const auto total = [&](const Held& of, const Reduce& layer) { return reduced(of, of.shape.size() - 1, layer); };
            const auto root = [&](const Held& of) { return mapped(of, Map { .function = Activation::Sqrt }); };
            if (order == 2.0 && mode != 2 && (many || mode == 1)) {
                Order turned = counted(rank);
                std::swap(turned[row], turned[rank - 1]);
                const Held lengths = combined(total(raised(a, 2.0), Reduce {}), moved(total(raised(b, 2.0), Reduce {}), turned), Arithmetic::Add);
                const Held squares = combined(lengths, mapped(product(a, moved(b, turned)), Map { .scale = 2.0F }), Arithmetic::Subtract);
                give(node, root(mapped(squares, Map { .function = Activation::Clamp, .first = 1.0e-30F, .second = std::numeric_limits<float>::infinity() })));
                return;
            }
            const Held apart = combined(with_unit(a, rank - 1), with_unit(b, row), Arithmetic::Subtract);
            const auto behind = [&](const Held& of) { return without(of, of.shape.size() - 1); };
            if (order == 2.0) {
                give(node, root(behind(total(raised(apart, 2.0), Reduce {}))));
                return;
            }
            const Held sizes = mapped(apart, Map { .function = Activation::Abs });
            if (std::isinf(order)) {
                give(node, behind(total(sizes, Reduce { .op = Portal::Graphics::KernelOp::Max })));
            } else if (order == 1.0) {
                give(node, behind(total(sizes, Reduce {})));
            } else {
                give(node, raised(behind(total(raised(sizes, order), Reduce {})), 1.0 / order));
            }
        }

        /** A tensor and a letter for each of its axes. */
        struct Lettered {
            Held of;
            std::string letters;
        };

        /** Letters for the axes an ellipsis stands for, the last of them always the same. */
        [[nodiscard]] static std::string unnamed_axes(size_t count)
        {
            constexpr std::string_view digits = "0123456789";
            if (count > digits.size()) {
                throw Unsupported("its ellipsis stands for more axes than are supported");
            }
            return std::string(digits.substr(digits.size() - count));
        }

        /** Leaves out an axis of 1 that another tensor has longer, which it is then repeated along. */
        static void drop_repeats(std::vector<Lettered>& parts, size_t which)
        {
            auto& [of, letters] = parts[which];
            for (size_t axis = letters.size(); axis-- > 0;) {
                const bool longer = is_unit(of.shape[axis]) && std::ranges::any_of(parts, [&](const Lettered& other) {
                    const size_t at = other.letters.find(letters[axis]);
                    return at != std::string::npos && !is_unit(other.of.shape[at]);
                });
                if (longer) {
                    of = without(std::move(of), axis);
                    letters.erase(axis, 1);
                }
            }
        }

        /** Two tensors multiplied and summed over every axis whose letter is not among those wanted later. */
        [[nodiscard]] Lettered contracted(Lettered first, Lettered second, const std::string& wanted)
        {
            auto& [a, left] = first;
            auto& [b, right] = second;
            a = summed(std::move(a), left, right + wanted);
            b = summed(std::move(b), right, left + wanted);

            std::string batch;
            std::string inner;
            std::string rows;
            std::string columns;
            for (const char c : left) {
                (right.contains(c) ? (wanted.contains(c) ? batch : inner) : rows) += c;
            }
            std::ranges::copy_if(right, std::back_inserter(columns), [&](char c) { return !left.contains(c); });
            const auto extents = [](const Held& of, const std::string& letters, const std::string& wanted) {
                Extents out;
                std::ranges::transform(wanted, std::back_inserter(out), [&](char c) { return of.shape[letters.find(c)]; });
                return out;
            };
            const Extents batches = extents(a, left, batch);
            const Extents down = extents(a, left, rows);
            const Extents across = extents(b, right, columns);
            const auto matrix = [&](const Held& of, const std::string& letters, const std::string& first, const std::string& second) {
                Extents shape = batches;
                shape.push_back(joined(extents(of, letters, first), 0, first.size()));
                shape.push_back(joined(extents(of, letters, second), 0, second.size()));
                return viewed(relettered(of, letters, batch + first + second), shape);
            };
            Held out = product(matrix(a, left, rows, inner), matrix(b, right, inner, columns));
            Extents shape = batches;
            shape.insert(shape.end(), down.begin(), down.end());
            shape.insert(shape.end(), across.begin(), across.end());
            return { .of = viewed(std::move(out), shape), .letters = batch + rows + columns };
        }

        /** The tensor summed over the axes whose letters are not among the others, which leave its letters too. */
        [[nodiscard]] Held summed(Held of, std::string& letters, const std::string& others)
        {
            for (size_t axis = letters.size(); axis-- > 0;) {
                if (letters.find(letters[axis]) != axis) {
                    throw Unsupported("it names one axis of a tensor twice");
                }
                if (!others.contains(letters[axis])) {
                    of = without(reduced(live(of), axis, Reduce {}), axis);
                    letters.erase(axis, 1);
                }
            }
            return of;
        }

        [[nodiscard]] static Held relettered(Held of, const std::string& letters, const std::string& wanted)
        {
            Order axes;
            for (const char c : wanted) {
                axes.push_back(letters.find(c));
            }
            if (axes.size() != letters.size() || std::ranges::contains(axes, std::string::npos)) {
                throw Unsupported("its result names axes its tensors do not have");
            }
            return moved(std::move(of), axes);
        }

        /**
         * Rows of a with columns of b. A matrix known beforehand is a dense layer. Two computed ones are the product
         * of queries and keys, or the mixing of values, by which of the two finds the axes in the order they lie in.
         */
        [[nodiscard]] Held product(Held a, Held b)
        {
            const Extent inner = a.shape.back();
            if (inner.size != b.shape[b.shape.size() - 2].size) {
                throw Unsupported("its two shapes do not fit each other");
            }
            if (b.known && b.shape.size() == 2 && !inner.free) {
                const std::vector<uint64_t> matrix { b.shape[1].size, inner.size };
                const Held from = live(a);
                return dense(from, from.shape.size() - 1, matrix, { weight(moved(b, { 1, 0 }), matrix) });
            }
            if (a.known && a.shape.size() == 2 && !b.shape[b.shape.size() - 2].free) {
                const auto matrix = sizes_of(a.shape);
                return dense(b, b.shape.size() - 2, matrix, { weight(a, matrix) });
            }

            const size_t rank = std::max(a.shape.size(), b.shape.size());
            a = widened(std::move(a), rank);
            b = widened(std::move(b), rank);
            Extents wide_a = a.shape;
            Extents wide_b = b.shape;
            for (size_t axis = 0; axis + 2 < rank; ++axis) {
                wide_a[axis] = is_unit(a.shape[axis]) ? b.shape[axis] : a.shape[axis];
                wide_b[axis] = wide_a[axis];
                if (!is_unit(b.shape[axis]) && b.shape[axis].size != wide_a[axis].size) {
                    throw Unsupported("its two shapes do not fit each other");
                }
            }
            a = live(spread(a, wide_a));
            b = live(spread(b, wide_b));

            const Extent heads = rank > 2 ? wide_a[rank - 3] : Extent { .size = 1 };
            const Extent batch = joined(wide_a, 0, rank > 2 ? rank - 3 : 0);
            if (heads.free) {
                throw Unsupported("how many products it makes may vary");
            }
            const Extent rows = a.shape[rank - 2];
            const Extent columns = b.shape[rank - 1];
            const Order natural = counted(rank);
            Order turned = natural;
            std::swap(turned[rank - 1], turned[rank - 2]);
            const auto moves = [](const Held& of, const Order& order) { return without_units(of, of.order) == without_units(of, order) ? 0 : 1; };
            const auto times = [&](const Extent& extent) { return Extent { .size = heads.size * extent.size, .free = extent.free }; };

            const bool mixes = (rows.free && a.shape[rank - 1].free) || moves(a, natural) + moves(b, turned) < moves(a, turned) + moves(b, natural);
            if (!mixes) {
                const Value q = shaped(arranged(a, turned), { batch, times(inner), rows });
                const Value k = shaped(arranged(b, natural), { batch, times(b.shape[rank - 2]), columns });
                Held out = made(a, m_model.graph.add(AttentionScores { .heads = narrow(heads.size), .scale = 1.0F }, { q, k }), { batch, heads, rows, columns });
                out.order = natural;
                out.shape[rank - 1] = columns;
                return out;
            }

            const Value scores = shaped(arranged(a, natural), { batch, heads, rows, a.shape[rank - 1] });
            const Value v = shaped(arranged(b, turned), { batch, times(columns), b.shape[rank - 2] });
            Held out = made(a, m_model.graph.add(AttentionMix {}, { scores, v }), { batch, times(columns), rows });
            out.order = turned;
            out.shape[rank - 1] = columns;
            return out;
        }

        // ------------------------------------------------------------------
        // True and false, which are 1 and 0
        // ------------------------------------------------------------------

        [[nodiscard]] Kakshya::TensorDType dtype_of(const std::string& name) const
        {
            const auto found = m_program.dtypes.find(name);
            if (found == m_program.dtypes.end()) {
                throw Unsupported(std::format("the file gives no element type for {}", name));
            }
            return found->second;
        }

        [[nodiscard]] bool is_truth(const std::string& name) const { return dtype_of(name) == Kakshya::TensorDType::of<bool>(); }

        [[nodiscard]] Held truth(Arguments& arguments, std::string_view name) const
        {
            const Held of = input(arguments, name);
            if (!is_truth(arguments.as<ExportedName>(name)->name)) {
                throw Unsupported(std::format("its {} is not of true and false", name));
            }
            return of;
        }

        [[nodiscard]] Held opposite(const Held& of) { return mapped(of, Map { .scale = -1.0F, .shift = 1.0F }); }

        /** Whether an argument is a whole number that the graph computes. */
        [[nodiscard]] static bool names_number(const ExportedArgument* argument)
        {
            const auto* number = argument ? std::get_if<ExportedInt>(argument) : nullptr;
            return number && !number->name.empty();
        }

        /** A whole number of the graph, which may be a length or come from lengths, as a tensor of no axes. */
        [[nodiscard]] Held number_of(const ExportedInt& number, std::string_view name)
        {
            if (number.name.empty()) {
                return known({}, { static_cast<float>(number.value) });
            }
            if (const auto made = m_numbers.find(number.name); made != m_numbers.end()) {
                return made->second;
            }
            if (const auto length = m_sizes.find(number.name); length != m_sizes.end()) {
                const Held along = without(length_along(length->second.of, length->second.axis), 0);
                return m_numbers.emplace(number.name, mapped(along, Map { .scale = static_cast<float>(length->second.times) })).first->second;
            }
            static const std::unordered_map<std::string_view, Arithmetic> ways {
                { "_operator.add", Arithmetic::Add }, { "_operator.sub", Arithmetic::Subtract }, { "_operator.mul", Arithmetic::Multiply }, { "_operator.floordiv", Arithmetic::FloorDivide }
            };
            const auto made = std::ranges::find_if(m_program.nodes, [&](const ExportedNode& node) { return std::ranges::contains(node.results, number.name); });
            const auto way = made == m_program.nodes.end() ? ways.end() : ways.find(made->target);
            if (way == ways.end()) {
                throw Unsupported(std::format("its argument {} is not a number the file holds", name));
            }
            Arguments parts(*made);
            return combined(number_of(*parts.as<ExportedInt>("a"), name), number_of(*parts.as<ExportedInt>("b"), name), way->second);
        }

        /** A tensor argument, or a number as a tensor. */
        [[nodiscard]] Held operand(Arguments& arguments, std::string_view name)
        {
            if (const auto* found = arguments.find(name); names_number(found)) {
                return number_of(std::get<ExportedInt>(*found), name);
            }
            return names_tensor(arguments.find(name)) ? input(arguments, name) : known({}, { static_cast<float>(arguments.number(name, 0.0)) });
        }

        /** Whether self stands to other as Op says, or other to self when Turned, or the opposite of that. */
        template <Arithmetic Op, bool Turned = false, bool Opposite = false>
        void compare(const ExportedNode& node, Arguments& arguments)
        {
            const Held a = input(arguments, "self");
            const Held b = operand(arguments, "other");
            const Held out = Turned ? combined(b, a, Op) : combined(a, b, Op);
            give(node, Opposite ? opposite(out) : out);
        }

        template <Arithmetic Op>
        void join_truths(const ExportedNode& node, Arguments& arguments)
        {
            const Held a = truth(arguments, "self");
            give(node, combined(a, truth(arguments, "other"), Op));
        }

        /** A tensor as true and false: whether each element is not 0. */
        [[nodiscard]] Held as_truth(Arguments& arguments, std::string_view name)
        {
            const Held of = input(arguments, name);
            return is_truth(arguments.as<ExportedName>(name)->name) ? of : opposite(combined(of, known({}, { 0.0F }), Arithmetic::Equal));
        }

        void differ(const ExportedNode& node, Arguments& arguments)
        {
            const Held a = as_truth(arguments, "self");
            give(node, opposite(combined(a, as_truth(arguments, "other"), Arithmetic::Equal)));
        }

        /** Whether all the elements over axes are true, or any is. */
        template <Portal::Graphics::KernelOp Op>
        void judge(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(as_truth(arguments, "self"));
            const Order axes = axes_of(arguments, of);
            give(node, dropped(over(of, axes, Reduce { .op = Op }), axes, arguments));
        }

        void not_truth(const ExportedNode& node, Arguments& arguments) { give(node, opposite(truth(arguments, "self"))); }

        void is_zero(const ExportedNode& node, Arguments& arguments) { give(node, combined(input(arguments, "self"), known({}, { 0.0F }), Arithmetic::Equal)); }

        void masked_fill(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const Held mask = truth(arguments, "mask");
            give(node, chosen(mask, operand(arguments, "value"), of));
        }

        void where(const ExportedNode& node, Arguments& arguments)
        {
            const Held mask = truth(arguments, "condition");
            const Held yes = operand(arguments, "self");
            give(node, chosen(mask, yes, operand(arguments, "other")));
        }

        /** yes where the mask is true and no where it is not. */
        [[nodiscard]] Held chosen(const Held& mask, const Held& yes, const Held& no)
        {
            const auto one_number = [](const Held& of) { return of.known && joined(of.shape, 0, of.shape.size()).size == 1 && of.shape.size() <= 1; };
            if (one_number(yes)) {
                return combined(no, mask, Arithmetic::Fill, known_values(yes).front());
            }
            if (one_number(no)) {
                return combined(yes, opposite(mask), Arithmetic::Fill, known_values(no).front());
            }
            return combined(combined(yes, opposite(mask), Arithmetic::Fill), combined(no, mask, Arithmetic::Fill), Arithmetic::Add);
        }

        /** A change of element type: to true and false, to whole numbers toward zero, or to one whose values are held in float32 all the same. */
        void convert(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            arguments.ignore({ "dtype", "layout", "device", "pin_memory", "non_blocking", "copy", "memory_format", "other" });
            give(node, converted(of, dtype_of(arguments.as<ExportedName>("self")->name), dtype_of(node.results.at(0))));
        }

        [[nodiscard]] Held converted(const Held& of, const Kakshya::TensorDType& from, const Kakshya::TensorDType& to)
        {
            using Kind = Kakshya::TensorDTypeKind;
            if (to.kind == Kind::BOOL && from.kind != Kind::BOOL) {
                return opposite(combined(of, known({}, { 0.0F }), Arithmetic::Equal));
            }
            const bool whole = to.kind != Kind::FLOAT && to.kind != Kind::BOOL;
            return whole && from.kind == Kind::FLOAT ? mapped(of, Map { .function = Activation::Truncate }) : of;
        }

        /** Arithmetic on lengths. What follows from it is known by shape, and a step that needs the number itself says so. */
        void sized(const ExportedNode& /*node*/, Arguments& arguments) { arguments.ignore({ "a", "b" }); }

        /** One length after another, which a tensor made from it then follows. */
        void sized_together(const ExportedNode& node, Arguments& arguments)
        {
            std::vector<Length> both;
            for (const auto* name : { "a", "b" }) {
                const auto* number = std::get_if<ExportedInt>(arguments.find(name));
                const auto length = number ? m_sizes.find(number->name) : m_sizes.end();
                if (length != m_sizes.end() && length->second.times == 1) {
                    both.push_back(length->second);
                }
            }
            if (both.size() == 2) {
                m_sums.insert_or_assign(node.results.at(0), std::move(both));
            }
        }

        /** A length times a number, which a tensor made from it then follows. */
        void sized_times(const ExportedNode& node, Arguments& arguments)
        {
            const auto* a = std::get_if<ExportedInt>(arguments.find("a"));
            const auto* b = std::get_if<ExportedInt>(arguments.find("b"));
            if (!a || !b || a->name.empty() == b->name.empty()) {
                return;
            }
            const auto& [named, number] = a->name.empty() ? std::pair { b, a } : std::pair { a, b };
            const auto found = m_sizes.find(named->name);
            if (found == m_sizes.end() || number->value < 1) {
                return;
            }
            Length length = found->second;
            length.times *= static_cast<uint64_t>(number->value);
            m_sizes.insert_or_assign(node.results.at(0), std::move(length));
        }

        void check_only(const ExportedNode& /*node*/, Arguments& arguments)
        {
            arguments.ignore({ "a", "b", "tensor", "self", "assert_msg", "size", "stride", "dtype", "device", "layout" });
        }

        // ------------------------------------------------------------------
        // Tensors made from a shape
        // ------------------------------------------------------------------

        /** One number under the shape an argument gives, whose lengths may be those of the input. */
        void fill(const ExportedNode& node, Arguments& arguments, float value)
        {
            arguments.ignore({ "self", "dtype", "layout", "device", "pin_memory", "memory_format" });
            const auto* sizes = arguments.as<std::vector<ExportedInt>>("size");
            if (!sizes) {
                throw Unsupported("it has no size");
            }
            value = held_as(value, node.results.at(0));
            const Extents made = shape_of(node.results.at(0));
            if (std::ranges::contains(made, 0U, &Extent::size)) {
                give_nothing(node, made);
                return;
            }
            Extents shape;
            std::optional<Held> out;
            for (size_t axis = 0; axis < sizes->size(); ++axis) {
                const ExportedInt& size = (*sizes)[axis];
                if (size.name.empty()) {
                    shape.push_back({ .size = static_cast<uint64_t>(size.value) });
                    continue;
                }
                const Length length = length_of(size.name, made.at(axis));
                Extent extent = length.of.shape[length.axis];
                extent.size *= length.times;
                shape.push_back(extent);
                if (shape.back().free) {
                    Held along_it = mapped(positions(length.of, length.axis), Map { .scale = 0.0F, .shift = out ? 0.0F : value });
                    if (length.times > 1) {
                        const Extents each { length.of.shape[length.axis], { .size = length.times } };
                        along_it = viewed(spread(with_unit(std::move(along_it), 1), each), { extent });
                    }
                    while (along_it.shape.size() < sizes->size() - axis) {
                        along_it = with_unit_behind(std::move(along_it));
                    }
                    out = out ? combined(*out, along_it, Arithmetic::Add) : along_it;
                }
            }
            if (!out) {
                give(node, known(shape, std::vector<float>(joined(shape, 0, shape.size()).size, value)));
                return;
            }
            give(node, spread(widened(*out, shape.size()), shape));
        }

        /** A number as a tensor of the file holds it: a whole one, or 1 or 0, where its elements are. */
        [[nodiscard]] float held_as(float value, const std::string& name) const
        {
            using Kind = Kakshya::TensorDTypeKind;
            const auto kind = dtype_of(name).kind;
            if (kind == Kind::BOOL) {
                return value != 0.0F ? 1.0F : 0.0F;
            }
            return kind == Kind::FLOAT ? value : std::trunc(value);
        }

        template <int Value>
        void full_of(const ExportedNode& node, Arguments& arguments) { fill(node, arguments, static_cast<float>(Value)); }

        void full(const ExportedNode& node, Arguments& arguments) { fill(node, arguments, static_cast<float>(arguments.number("fill_value", 0.0))); }

        /** A length the graph names, which an extent of the file is. */
        [[nodiscard]] Length length_of(const std::string& name, const Extent& extent)
        {
            if (const auto sum = m_sums.find(name); sum != m_sums.end() && !m_sizes.contains(name)) {
                std::vector<Held> lines;
                std::ranges::transform(sum->second, std::back_inserter(lines), [&](const Length& length) { return live(positions(length.of, length.axis)); });
                m_sizes.insert_or_assign(name, Length { .of = joined_along(lines, 0), .axis = 0 });
            }
            const auto found = m_sizes.find(name);
            return found == m_sizes.end() ? as_long_as(extent) : found->second;
        }

        /** As above, as the length of a tensor as it is. */
        [[nodiscard]] Length whole_length(const std::string& name, const Extent& extent)
        {
            Length length = length_of(name, extent);
            return length.times == 1 ? length : as_long_as(extent);
        }

        void arange(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "dtype", "layout", "device", "pin_memory" });
            const auto* given = arguments.find("end");
            const auto* end = given ? std::get_if<ExportedInt>(given) : nullptr;
            if (!end || end->name.empty()) {
                count(node, arguments.number("start", 0.0), arguments.number("end", 0.0), arguments.number("step", 1.0));
                return;
            }
            const double first = arguments.number("start", 0.0);
            const double step = arguments.number("step", 1.0);
            const Extent counted_to = shape_of(node.results.at(0)).at(0);
            const Length length = first == 0.0 && step == 1.0 ? whole_length(end->name, counted_to) : as_long_as(counted_to);
            give(node, mapped(positions(length.of, length.axis), Map { .scale = static_cast<float>(step), .shift = static_cast<float>(first) }));
        }

        /** start and on by steps, short of end. */
        void count(const ExportedNode& node, double start, double end, double step)
        {
            if (step == 0.0 || !((end - start) / step > 0.0)) {
                throw Unsupported("it counts nothing");
            }
            std::vector<float> values(static_cast<size_t>(std::ceil((end - start) / step)));
            for (size_t i = 0; i < values.size(); ++i) {
                values[i] = static_cast<float>(start + static_cast<double>(i) * step);
            }
            give(node, known({ { .size = values.size() } }, values));
        }

        /** Numbers evenly apart from the first to the last, both taken. */
        void linspace(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "dtype", "layout", "device", "pin_memory" });
            const double first = arguments.number("start", 0.0);
            const double last = arguments.number("end", 1.0);
            const auto steps = arguments.whole("steps", 0);
            if (steps < 1) {
                throw Unsupported("it counts nothing");
            }
            std::vector<float> values(static_cast<size_t>(steps));
            for (size_t i = 0; i < values.size(); ++i) {
                values[i] = static_cast<float>(steps == 1 ? first : first + (last - first) * static_cast<double>(i) / static_cast<double>(steps - 1));
            }
            give(node, known({ { .size = values.size() } }, values));
        }

        /** The part of the last two axes on and above a diagonal, or on and below it, and 0 elsewhere. */
        template <bool Upper>
        void triangle(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const auto diagonal = arguments.whole("diagonal", 0);
            const size_t rank = of.shape.size();
            if (rank < 2) {
                throw Unsupported("it has no rows and columns");
            }
            const Extent rows = of.shape[rank - 2];
            const Extent columns = of.shape[rank - 1];
            if (of.known) {
                auto values = known_values(of);
                for (size_t i = 0; i < values.size(); ++i) {
                    const auto column = static_cast<int64_t>(i % columns.size);
                    const auto row = static_cast<int64_t>(i / columns.size % rows.size);
                    if (Upper ? column - row < diagonal : column - row > diagonal) {
                        values[i] = 0.0F;
                    }
                }
                give(node, known(of.shape, std::move(values)));
                return;
            }
            const Held row = mapped(with_unit(positions(of, rank - 2), 1), Map { .shift = static_cast<float>(diagonal) });
            const Held column = positions(of, rank - 1);
            give(node, combined(of, Upper ? combined(row, column, Arithmetic::Greater) : combined(column, row, Arithmetic::Greater), Arithmetic::Fill));
        }

        /** Padding a convolution is asked for by name, and its input with what the far side takes more than the near one. */
        struct Padded {
            Held of;
            std::vector<uint32_t> sides;
        };

        /** The input of a convolution over Axes axes, and how far it is padded along each. */
        template <size_t Axes>
        [[nodiscard]] Padded padded(Arguments& arguments, const std::vector<uint64_t>& shape)
        {
            Padded out { .of = live(input(arguments, "input")), .sides = std::vector<uint32_t>(Axes, 0) };
            const auto* given = arguments.find("padding");
            if (!given || !std::holds_alternative<std::string>(*given)) {
                std::ranges::transform(arguments.each("padding", Axes, 0), out.sides.begin(), [](int64_t side) { return narrow(static_cast<uint64_t>(side)); });
                return out;
            }
            const auto& how = std::get<std::string>(*given);
            if (how == "valid") {
                return out;
            }
            if (how != "same" || out.of.shape.size() != Axes + 2) {
                throw Unsupported(std::format("padding of the kind {} is not supported", how));
            }
            const auto dilations = arguments.each("dilation", Axes, 1);
            for (size_t i = 0; i < Axes; ++i) {
                const uint64_t both = static_cast<uint64_t>(dilations[i]) * (shape.at(2 + i) - 1);
                out.sides[i] = narrow(both / 2);
                if (both % 2 != 0) {
                    out.of = padded_by(out.of, 2 + i, Pad { .axis = 1, .after = 1 });
                }
            }
            return out;
        }

        void conv1d(const ExportedNode& node, Arguments& arguments)
        {
            const auto shape = sizes_of(input(arguments, "weight").shape);
            const auto [of, sides] = padded<1>(arguments, shape);
            const uint32_t groups = narrow(static_cast<uint64_t>(arguments.whole("groups", 1)));
            const uint32_t stride = arguments.one("stride", 1, 1);
            const uint32_t pad = sides[0];
            const uint32_t dilation = arguments.one("dilation", 1, 1);
            const auto in = narrow(shape[1]) * groups;
            const auto out = narrow(shape[0]);
            const auto kernel = narrow(shape[2]);
            if (groups > 1) {
                if (dilation != 1) {
                    grouped_apart(node, arguments, of, Conv2d { .c_in = in, .c_out = out, .kernel_h = 1, .kernel_w = kernel, .groups = groups,
                                                       .across = Conv2d::Axis { .stride = stride, .pad = pad, .dilation = dilation } });
                    return;
                }
                convolve(node, arguments, of, shape, GroupedConv1d { .c_in = in, .c_out = out, .kernel = kernel, .groups = groups, .stride = stride, .pad = pad });
            } else {
                convolve(node, arguments, of, shape, Conv1d { .c_in = in, .c_out = out, .kernel = kernel, .stride = stride, .pad = pad, .dilation = dilation });
            }
        }

        /** A sequence as a plane of one row, whose kernel takes groups and a dilation at once. */
        void grouped_apart(const ExportedNode& node, Arguments& arguments, const Held& taken, const Conv2d& layer)
        {
            const Held of = whole_batch(taken, 3);
            std::vector<Weight> weights { weight(input(arguments, "weight"), { layer.c_out, layer.c_in / layer.groups, 1, layer.kernel_w }) };
            if (const auto bias = optional(arguments, "bias")) {
                weights.push_back(weight(*bias, { layer.c_out }));
            }
            const Value value = m_model.graph.add(layer, { shaped(of, { of.shape[0], of.shape[1], { .size = 1 }, of.shape[2] }) }, std::move(weights));
            const Held out = spatial(node, of, value);
            give(node, made(out, value, { out.shape[0], out.shape[1], { .size = 1 }, out.shape[2] }));
        }

        void conv2d(const ExportedNode& node, Arguments& arguments)
        {
            const auto shape = sizes_of(input(arguments, "weight").shape);
            const uint32_t groups = narrow(static_cast<uint64_t>(arguments.whole("groups", 1)));
            const auto strides = arguments.each("stride", 2, 1);
            const auto [of, sides] = padded<2>(arguments, shape);
            const auto dilations = arguments.each("dilation", 2, 1);
            const auto number = [](const std::vector<int64_t>& of, size_t axis) { return narrow(static_cast<uint64_t>(of[axis])); };
            convolve(node, arguments, of, shape,
                Conv2d { .c_in = narrow(shape[1]) * groups, .c_out = narrow(shape[0]), .kernel_h = narrow(shape[2]), .kernel_w = narrow(shape[3]),
                    .groups = groups, .stride = number(strides, 0), .pad = sides[0], .dilation = number(dilations, 0),
                    .across = Conv2d::Axis { .stride = number(strides, 1), .pad = sides[1], .dilation = number(dilations, 1) } });
        }

        template <size_t Axes>
        void conv_transpose(const ExportedNode& node, Arguments& arguments)
        {
            const auto shape = sizes_of(input(arguments, "weight").shape);
            const uint32_t groups = narrow(static_cast<uint64_t>(arguments.whole("groups", 1)));
            const auto strides = arguments.each("stride", Axes, 1);
            const auto pads = arguments.each("padding", Axes, 0);
            const auto dilations = arguments.each("dilation", Axes, 1);
            const auto extras = arguments.each("output_padding", Axes, 0);
            const auto axis = [&](size_t i) {
                const auto number = [&](const std::vector<int64_t>& of) { return narrow(static_cast<uint64_t>(of[i])); };
                return ConvTranspose::Axis { .kernel = narrow(shape[2 + i]), .stride = number(strides), .pad = number(pads), .dilation = number(dilations), .extra = number(extras) };
            };
            ConvTranspose layer { .c_in = narrow(shape[0]), .c_out = narrow(shape[1]) * groups, .groups = groups, .width = axis(Axes - 1) };
            if constexpr (Axes >= 2) {
                layer.height = axis(Axes - 2);
            }
            if constexpr (Axes == 3) {
                layer.depth = axis(0);
            }
            const Held of = whole_batch(live(input(arguments, "input")), shape.size());
            if constexpr (Axes <= 2) {
                if (auto out = shuffled_up<Axes>(of, layer, input(arguments, "weight"), optional(arguments, "bias"))) {
                    give(node, std::move(*out));
                    return;
                }
            }
            std::vector<Weight> weights { weight(input(arguments, "weight"), shape) };
            if (const auto bias = optional(arguments, "bias")) {
                weights.push_back(weight(*bias, { layer.c_out }));
            }
            give(node, spatial(node, of, m_model.graph.add(layer, { shaped(of, of.shape) }, std::move(weights))));
        }

        /** How the taps of a transposed convolution along one axis lie in a plain one that gives each of stride places as channels. */
        struct Phases {
            uint32_t kernel {};
            uint32_t pad {};
            /** For each phase and each tap of the plain kernel, the tap of the transposed one, or -1. */
            std::vector<std::vector<int64_t>> taps;
            /** Elements too many at the end. */
            uint64_t over {};
        };

        [[nodiscard]] static Phases phases_of(const ConvTranspose::Axis& axis, uint64_t extent)
        {
            const auto stride = static_cast<int64_t>(axis.stride);
            const auto kernel = static_cast<int64_t>(axis.kernel);
            const auto wanted = static_cast<int64_t>(conv_transpose_length(axis, narrow(extent)));
            const int64_t more = (std::max<int64_t>(wanted - static_cast<int64_t>(extent) * stride, 0) + stride - 1) / stride;
            int64_t first = 0;
            int64_t last = 0;
            for (int64_t phase = 0; phase < stride; ++phase) {
                const int64_t ahead = (phase + axis.pad) / stride;
                const int64_t tap = (phase + axis.pad) % stride;
                if (tap < kernel) {
                    first = std::min(first, ahead - (kernel - 1 - tap) / stride);
                    last = std::max(last, ahead);
                }
            }
            const int64_t pad = std::max(-first, last + more);
            Phases out { .kernel = narrow(static_cast<uint64_t>(pad + last + 1)), .pad = narrow(static_cast<uint64_t>(pad)), .taps = {}, .over = 0 };
            for (int64_t phase = 0; phase < stride; ++phase) {
                auto& taps = out.taps.emplace_back();
                for (int64_t offset = -pad; offset <= last; ++offset) {
                    const int64_t tap = phase + static_cast<int64_t>(axis.pad) - stride * offset;
                    taps.push_back(tap >= 0 && tap < kernel ? tap : -1);
                }
            }
            out.over = static_cast<uint64_t>((static_cast<int64_t>(extent) + pad - last) * stride - wanted);
            return out;
        }

        /**
         * A transposed convolution as a plain one with stride times the channels for each axis, which are then laid out
         * side by side. The plain kernel reads its weights in a row and runs many times faster. Nothing for groups, for taps
         * that lie apart, and for planes with two strides.
         */
        template <size_t Axes>
        [[nodiscard]] std::optional<Held> shuffled_up(const Held& of, const ConvTranspose& layer, const Held& taps, const std::optional<Held>& bias)
        {
            const auto& w = layer.width;
            const auto& h = layer.height;
            if (!taps.known || (bias && !bias->known) || layer.groups != 1 || w.dilation != 1 || w.stride == 1
                || (Axes == 2 && (h.stride != w.stride || h.dilation != 1))) {
                return std::nullopt;
            }
            const Phases across = phases_of(w, of.shape.back().size);
            const Phases down = Axes == 2 ? phases_of(h, of.shape[2].size) : Phases { .kernel = 1, .pad = 0, .taps = { { 0 } }, .over = 0 };
            const uint64_t rows = Axes == 2 ? h.kernel : 1;
            const uint64_t phases = down.taps.size() * across.taps.size();
            const uint64_t out = layer.c_out * phases;
            const uint64_t window = uint64_t { down.kernel } * across.kernel;
            const auto from = known_values(taps);
            std::vector<float> values(out * layer.c_in * window, 0.0F);
            for (uint64_t channel = 0; channel < out; ++channel) {
                const auto& ys = down.taps[channel % phases / across.taps.size()];
                const auto& xs = across.taps[channel % phases % across.taps.size()];
                for (uint64_t in = 0; in < layer.c_in; ++in) {
                    for (uint64_t at = 0; at < window; ++at) {
                        const int64_t y = ys[at / across.kernel];
                        const int64_t x = xs[at % across.kernel];
                        if (y >= 0 && x >= 0) {
                            values[(channel * layer.c_in + in) * window + at] = from[((in * layer.c_out + channel / phases) * rows + static_cast<uint64_t>(y)) * w.kernel + static_cast<uint64_t>(x)];
                        }
                    }
                }
            }
            std::vector<uint64_t> shape { out, layer.c_in, across.kernel };
            if (Axes == 2) {
                shape.insert(shape.begin() + 2, down.kernel);
            }
            std::vector<Weight> weights { m_model.graph.weight(tensor_of(values, shape)) };
            if (bias) {
                const auto given = known_values(*bias);
                std::vector<float> each(out);
                for (uint64_t channel = 0; channel < out; ++channel) {
                    each[channel] = given[channel / phases];
                }
                weights.push_back(m_model.graph.weight(tensor_of(each, { out })));
            }

            const Value source = shaped(of, of.shape);
            const auto longer = [](const Extent& extent, const Phases& by) { return Extent { .size = extent.size + 2 * uint64_t { by.pad } - by.kernel + 1, .free = extent.free }; };
            const auto times = [&](const Extent& extent) { return Extent { .size = extent.size * w.stride, .free = extent.free }; };
            const Extent columns = longer(of.shape.back(), across);
            Held result;
            if constexpr (Axes == 2) {
                const Extent lines = longer(of.shape[2], down);
                const Value wide = m_model.graph.add(Conv2d { .c_in = layer.c_in, .c_out = narrow(out), .kernel_h = down.kernel, .kernel_w = across.kernel, .pad = down.pad,
                                                         .across = Conv2d::Axis { .stride = 1, .pad = across.pad, .dilation = 1 } },
                    { source }, std::move(weights));
                const Extents lies { of.shape[0], { .size = layer.c_out }, times(lines), times(columns) };
                result = made({ .shape = lies, .order = counted(4) }, m_model.graph.add(PixelShuffle { .factor = w.stride }, { wide }), lies);
                result = cut_behind(result, 2, down.over);
            } else {
                const Value wide = m_model.graph.add(Conv1d { .c_in = layer.c_in, .c_out = narrow(out), .kernel = across.kernel, .pad = across.pad }, { source }, std::move(weights));
                Held apart = made({ .shape = { of.shape[0], { .size = layer.c_out }, { .size = w.stride }, columns }, .order = counted(4) }, wide, { of.shape[0], { .size = out }, columns });
                result = viewed(moved(std::move(apart), { 0, 1, 3, 2 }), { of.shape[0], { .size = layer.c_out }, times(columns) });
            }
            return cut_behind(result, result.shape.size() - 1, across.over);
        }

        /** A tensor without so many of the last elements of an axis. */
        [[nodiscard]] Held cut_behind(const Held& of, size_t axis, uint64_t count)
        {
            return count == 0 ? of : run_of(of, axis, Slice { .leave = narrow(count) }, { .size = of.shape[axis].size - count, .free = of.shape[axis].free });
        }

        void convolve(const ExportedNode& node, Arguments& arguments, const Held& taken, const std::vector<uint64_t>& shape, InferenceGraph::Layer layer)
        {
            const Held of = whole_batch(taken, shape.size());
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

        void conv3d(const ExportedNode& node, Arguments& arguments)
        {
            const auto shape = sizes_of(input(arguments, "weight").shape);
            const uint32_t groups = narrow(static_cast<uint64_t>(arguments.whole("groups", 1)));
            const auto [of, sides] = padded<3>(arguments, shape);
            const auto strides = arguments.each("stride", 3, 1);
            const auto dilations = arguments.each("dilation", 3, 1);
            std::array<Conv3d::Axis, 3> axes;
            for (size_t i = 0; i < axes.size(); ++i) {
                axes[i] = { .kernel = narrow(shape.at(2 + i)), .stride = narrow(static_cast<uint64_t>(strides[i])), .pad = sides[i], .dilation = narrow(static_cast<uint64_t>(dilations[i])) };
            }
            convolve(node, arguments, of, shape,
                Conv3d { .c_in = narrow(shape[1]) * groups, .c_out = narrow(shape[0]), .groups = groups, .depth = axes[0], .height = axes[1], .width = axes[2] });
        }

        /** How the windows of a pool lie along each axis. */
        template <size_t Axes>
        [[nodiscard]] static std::array<Conv3d::Axis, Axes> windows(Arguments& arguments, const std::array<uint64_t, Axes>& kernels)
        {
            const auto strides = arguments.each("stride", Axes, 0);
            const auto pads = arguments.each("padding", Axes, 0);
            const auto dilations = arguments.each("dilation", Axes, 1);
            std::array<Conv3d::Axis, Axes> out;
            for (size_t i = 0; i < Axes; ++i) {
                const auto number = [&](const std::vector<int64_t>& of) { return narrow(static_cast<uint64_t>(of[i])); };
                out[i] = { .kernel = narrow(kernels[i]), .stride = number(strides), .pad = number(pads), .dilation = number(dilations) };
            }
            return out;
        }

        void max_pool(const ExportedNode& node, Arguments& arguments)
        {
            const auto kernels = arguments.each("kernel_size", 2, 0);
            const auto strides = arguments.each("stride", 2, 0);
            const auto pads = arguments.each("padding", 2, 0);
            const auto alike = [](const std::vector<int64_t>& of) { return of[0] == of[1]; };
            if (arguments.flag("ceil_mode", false) || !alike(kernels) || !alike(strides) || !alike(pads) || arguments.each("dilation", 2, 1) != std::vector<int64_t> { 1, 1 }) {
                pool<2, false>(node, arguments);
                return;
            }
            const Held of = whole_batch(live(input(arguments, "self")), 4);
            const auto kernel = narrow(static_cast<uint64_t>(kernels[0]));
            const MaxPool layer { .kernel = kernel, .stride = strides[0] == 0 ? kernel : narrow(static_cast<uint64_t>(strides[0])), .pad = narrow(static_cast<uint64_t>(pads[0])) };
            give(node, spatial(node, of, m_model.graph.add(layer, { shaped(of, of.shape) })));
        }

        /** The largest or the average of windows over the last Axes axes, the others of a volume being 1. */
        template <size_t Axes, bool Average>
        void pool(const ExportedNode& node, Arguments& arguments)
        {
            if (arguments.find("divisor_override")) {
                throw Unsupported("it divides by a number of its own");
            }
            const Held of = whole_batch(live(input(arguments, "self")), Axes + 2);
            const auto kernels = arguments.each("kernel_size", Axes, 1);
            std::array<uint64_t, Axes> taps {};
            std::ranges::transform(kernels, taps.begin(), [](int64_t kernel) { return static_cast<uint64_t>(kernel); });
            auto axes = windows<Axes>(arguments, taps);
            std::array<Conv3d::Axis, 3> volume;
            for (size_t i = 0; i < Axes; ++i) {
                axes[i].stride = axes[i].stride == 0 ? axes[i].kernel : axes[i].stride;
                volume[3 - Axes + i] = axes[i];
            }
            const auto as_volume = [&](const Extents& shape) {
                Extents lies(shape.begin(), shape.begin() + 2);
                lies.resize(5 - Axes, Extent { .size = 1 });
                lies.insert(lies.end(), shape.begin() + 2, shape.end());
                return lies;
            };
            const Pool layer { .depth = volume[0], .height = volume[1], .width = volume[2], .average = Average, .counts_padding = Average && arguments.flag("count_include_pad", true),
                .rounds_up = arguments.flag("ceil_mode", false) };
            const Value value = m_model.graph.add(layer, { shaped(of, as_volume(of.shape)) });
            Held out = spatial(node, of, value);
            out.lies = as_volume(out.shape);
            give(node, std::move(out));
        }

        /** How interpolate reads between elements. */
        enum class Between : uint8_t {
            Nearest,
            Linear,
            Cubic
        };

        /** interpolate over the last Axes axes, each on its own, by the kernel for planes where it does the same. */
        template <Between How, size_t Axes>
        void resize(const ExportedNode& node, Arguments& arguments)
        {
            Held of = input(arguments, "input");
            arguments.ignore({ "output_size" });
            const bool corners = arguments.flag("align_corners", false);
            const auto* factors = arguments.as<std::vector<double>>("scale_factors");
            const Extents shape = shape_of(node.results.at(0));
            if (of.shape.size() != Axes + 2) {
                throw Unsupported("its input has no batch axis");
            }
            std::array<double, Axes> steps {};
            bool whole = Axes == 2 && How != Between::Cubic && !corners && !of.known;
            for (size_t i = 0; i < Axes; ++i) {
                const Extent from = of.shape[2 + i];
                const uint64_t to = shape[2 + i].size;
                if (from.free) {
                    if (!factors || factors->at(i) < 1.0 || factors->at(i) != std::floor(factors->at(i))) {
                        throw Unsupported("it resizes an axis whose length may vary, and not by a whole factor");
                    }
                    whole = false;
                    steps[i] = 1.0 / factors->at(i);
                    continue;
                }
                const double ratio = static_cast<double>(from.size) / static_cast<double>(to);
                steps[i] = factors ? 1.0 / factors->at(i) : ratio;
                whole = whole && steps[i] == ratio && (to % from.size == 0 || from.size % to == 0);
            }
            if (whole) {
                const Held laid = whole_batch(of, 4);
                give(node, spatial(node, laid, m_model.graph.add(Resize { .height = narrow(shape[2].size), .width = narrow(shape.back().size), .nearest = How == Between::Nearest }, { shaped(laid, laid.shape) })));
                return;
            }
            for (size_t i = 0; i < Axes; ++i) {
                const size_t axis = 2 + i;
                if (of.shape[axis].free) {
                    of = stretched(live(of), axis, static_cast<uint64_t>(factors->at(i)), How, corners);
                    continue;
                }
                of = turned_by(std::move(of), axis, shape[axis].size, reading(How, of.shape[axis].size, shape[axis].size, steps[i], corners));
            }
            give(node, std::move(of));
        }

        /**
         * An axis of a length that may vary made times as long, each element read where reading() would place it. A
         * place is split by whole numbers, as a rounded step would be off by more the further it goes.
         */
        [[nodiscard]] Held stretched(const Held& of, size_t axis, uint64_t times, Between how, bool corners)
        {
            const auto number = [&](double value) { return known({ { .size = 1 } }, { static_cast<float>(value) }); };
            const auto floored = [&](const Held& value) { return combined(value, number(1.0), Arithmetic::FloorDivide); };
            const Extent before = of.shape[axis];
            const Extent after { .size = before.size * times, .free = true };
            std::vector<float> steps(times);
            std::iota(steps.begin(), steps.end(), 0.0F);
            const Held along_it = positions(of, axis);
            const Held rows = mapped(with_unit_behind(along_it), Map { .scale = static_cast<float>(times) });
            const Held out = viewed(combined(rows, known({ { .size = 1 }, { .size = times } }, steps), Arithmetic::Add), Extents { after });
            const Held last = reduced(along_it, 0, Reduce { .op = Portal::Graphics::KernelOp::Max });
            const auto read = [&](const Held& place) {
                const Held inside = combined(combined(place, number(0.0), Arithmetic::Larger), last, Arithmetic::Smaller);
                return picked(of, axis, inside);
            };
            if (how == Between::Nearest) {
                const auto step = static_cast<float>(1.0 / static_cast<double>(times));
                return read(times <= 2 ? combined(out, number(static_cast<double>(times)), Arithmetic::FloorDivide) : floored(mapped(out, Map { .scale = step })));
            }
            const Held turned = corners ? combined(out, last, Arithmetic::Multiply)
                                        : mapped(out, Map { .scale = 2.0F, .shift = 1.0F - static_cast<float>(times) });
            const Held most = corners ? mapped(last, Map { .scale = static_cast<float>(times), .shift = static_cast<float>(times - 1) })
                                      : number(2.0 * static_cast<double>(times));
            const Held at = combined(turned, most, Arithmetic::FloorDivide);
            const Held t = combined(combined(turned, most, Arithmetic::Remainder), most, Arithmetic::Divide);
            const auto weighed = [&](double shift, const Held& weight) {
                Held wide = weight;
                while (wide.shape.size() < of.shape.size() - axis) {
                    wide = with_unit_behind(std::move(wide));
                }
                return combined(read(mapped(at, Map { .shift = static_cast<float>(shift) })), wide, Arithmetic::Multiply);
            };
            if (how == Between::Linear) {
                return combined(weighed(0.0, opposite(t)), weighed(1.0, t), Arithmetic::Add);
            }
            constexpr float a = -0.75F;
            const auto polynomial = [&](const Held& x, std::array<float, 4> by) {
                Held sum = mapped(x, Map { .scale = by[0], .shift = by[1] });
                for (const float next : { by[2], by[3] }) {
                    sum = mapped(combined(sum, x, Arithmetic::Multiply), Map { .shift = next });
                }
                return sum;
            };
            constexpr std::array near { a + 2.0F, -(a + 3.0F), 0.0F, 1.0F };
            constexpr std::array far { a, -5.0F * a, 8.0F * a, -4.0F * a };
            const Held outer = combined(weighed(-1.0, polynomial(mapped(t, Map { .shift = 1.0F }), far)),
                weighed(2.0, polynomial(mapped(t, Map { .scale = -1.0F, .shift = 2.0F }), far)), Arithmetic::Add);
            const Held inner = combined(weighed(0.0, polynomial(t, near)), weighed(1.0, polynomial(opposite(t), near)), Arithmetic::Add);
            return combined(outer, inner, Arithmetic::Add);
        }

        /**
         * The weights with which each of to elements reads the from ones, [to, from], as PyTorch places them: in
         * float32, and with its nearest leaving the factor aside where the size stays or doubles.
         */
        [[nodiscard]] static std::vector<float> reading(Between how, uint64_t from, uint64_t to, double step, bool corners)
        {
            std::vector<float> matrix(to * from, 0.0F);
            const auto last = static_cast<int64_t>(from) - 1;
            for (uint64_t row = 0; row < to; ++row) {
                const auto add = [&](int64_t at, double weight) {
                    float& held = matrix[row * from + static_cast<size_t>(std::clamp<int64_t>(at, 0, last))];
                    held = static_cast<float>(held + weight);
                };
                if (how == Between::Nearest) {
                    const bool even = to == from || to == 2 * from;
                    add(static_cast<int64_t>(even ? row * from / to : std::floor(static_cast<float>(row) * static_cast<float>(step))), 1.0);
                    continue;
                }
                const float apart = corners ? (to > 1 ? static_cast<float>(last) / static_cast<float>(to - 1) : 0.0F) : static_cast<float>(step);
                const float place = corners ? static_cast<float>(row) * apart : (static_cast<float>(row) + 0.5F) * apart - 0.5F;
                const auto at = static_cast<int64_t>(std::floor(place));
                const double t = place - static_cast<float>(at);
                if (how == Between::Linear) {
                    add(at, 1.0 - t);
                    add(at + 1, t);
                    continue;
                }
                const auto weights = cubic_weights(t);
                for (int64_t tap = 0; tap < 4; ++tap) {
                    add(at - 1 + tap, weights[static_cast<size_t>(tap)]);
                }
            }
            return matrix;
        }

        /** An axis turned by a matrix [out, in] made here. Values known beforehand are turned now and not on every run. */
        [[nodiscard]] Held turned_by(const Held& of, size_t axis, uint64_t out, const std::vector<float>& matrix)
        {
            const uint64_t in = of.shape[axis].size;
            if (!of.known) {
                return dense(of, axis, { out, in }, { m_model.graph.weight(tensor_of(matrix, { out, in })) });
            }
            const auto values = known_values(of);
            const uint64_t outer = joined(of.shape, 0, axis).size;
            const uint64_t inner = joined(of.shape, axis + 1, of.shape.size()).size;
            std::vector<float> turned(outer * out * inner);
            for (size_t i = 0; i < turned.size(); ++i) {
                const uint64_t row = i / inner % out;
                double sum = 0.0;
                for (uint64_t k = 0; k < in; ++k) {
                    if (const float weight = matrix[row * in + k]; weight != 0.0F) {
                        sum += static_cast<double>(weight) * values[(i / inner / out * in + k) * inner + i % inner];
                    }
                }
                turned[i] = static_cast<float>(sum);
            }
            Extents shape = of.shape;
            shape[axis] = { .size = out };
            return known(shape, turned);
        }

        [[nodiscard]] Held averaged(Held of, size_t axis) { return reduced(std::move(of), axis, Reduce { .mean = true }); }

        [[nodiscard]] Held reduced(Held of, size_t axis, Reduce layer)
        {
            const auto own = own_axis(of, axis);
            const auto [value, laid] = own ? Around { .value = of.value, .lies = of.lies } : around(of, axis);
            layer.axis = narrow(own.value_or(1));
            Extents lies = laid;
            lies.erase(lies.begin() + layer.axis);
            if (lies.empty()) {
                lies.push_back({ .size = 1 });
            }
            const Value out = m_model.graph.add(layer, { value });
            of = made(of, out, std::move(lies));
            of.shape[axis] = { .size = 1 };
            return of;
        }

        void mean(const ExportedNode& node, Arguments& arguments) { reduce(node, arguments, Reduce { .mean = true }); }

        template <Portal::Graphics::KernelOp Op>
        void gather(const ExportedNode& node, Arguments& arguments) { reduce(node, arguments, Reduce { .op = Op }); }

        /** A reduction of a tensor with a count, over its first axis: of what is there, and not of what lies past it. */
        void reduce_first(const ExportedNode& node, Arguments& arguments, const Reduce& layer, const Held& some)
        {
            using Portal::Graphics::KernelOp;
            arguments.ignore({ "dtype" });
            if (node.results.size() > 1) {
                throw Unsupported("where its result lies is not supported over a count that depends on the values");
            }
            const Order axes = axes_of(arguments, some);
            constexpr float endless = std::numeric_limits<float>::infinity();
            const bool over_rows = std::ranges::contains(axes, 0U);
            const float empty = layer.op == KernelOp::Max ? -endless : (layer.op == KernelOp::Min ? endless : 0.0F);
            Held out = over(only_first(some, over_rows ? empty : 0.0F), axes, over_rows && layer.mean ? Reduce {} : layer);
            if (over_rows && layer.mean) {
                double each = 1.0;
                for (const size_t axis : axes) {
                    if (axis != 0 && some.shape[axis].free) {
                        throw Unsupported("it averages over an axis whose length may vary");
                    }
                    each *= axis == 0 ? 1.0 : static_cast<double>(some.shape[axis].size);
                }
                out = combined(out, mapped(*some.count, Map { .scale = static_cast<float>(each) }), Arithmetic::Divide);
            }
            out = dropped(std::move(out), axes, arguments);
            if (!over_rows) {
                out.count = some.count;
            }
            give(node, std::move(out));
        }

        void reduce(const ExportedNode& node, Arguments& arguments, const Reduce& layer)
        {
            if (const auto* name = arguments.as<ExportedName>("self")) {
                if (const auto some = counted_tensor(name->name)) {
                    reduce_first(node, arguments, layer, *some);
                    return;
                }
            }
            const Held of = live(input(arguments, "self"));
            arguments.ignore({ "dtype" });
            const Order axes = axes_of(arguments, of);
            if (node.results.size() > 1) {
                if (is_read(node.results[1])) {
                    give(node, dropped(place_along(of, axes, layer.op == Portal::Graphics::KernelOp::Max), axes, arguments), 1);
                } else {
                    unmade(node, 1);
                }
                if (!is_read(node.results[0])) {
                    unmade(node, 0);
                    std::ignore = arguments.flag("keepdim", false);
                    return;
                }
            }
            give(node, dropped(over(of, axes, layer), axes, arguments));
        }

        void unmade(const ExportedNode& node, size_t result)
        {
            m_held[node.results.at(result)] = Held { .missing = "its result was not made" };
        }

        /** Where the largest or smallest value lies, along one axis or among all elements. */
        template <bool Most>
        void place_of_one(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            const Order axes = axes_of(arguments, of);
            give(node, dropped(place_along(of, axes, Most), axes, arguments));
        }

        /** As above, the axes it is found along with an extent of 1. More than one are all of them. */
        [[nodiscard]] Held place_along(const Held& of, const Order& axes, bool largest)
        {
            if (axes.size() == 1) {
                return largest_of(rows_along(largest ? of : mapped(of, Map { .scale = -1.0F }), axes.front()), 1, true);
            }
            const Held all = arranged(largest ? of : mapped(of, Map { .scale = -1.0F }), counted(of.shape.size()));
            const Extents lies { { .size = 1 }, joined(all.shape, 0, all.shape.size()) };
            Held out = made(all, m_model.graph.add(Largest { .keep = 1, .places = true }, { shaped(all, lies) }), { { .size = 1 }, { .size = 1 } });
            std::ranges::fill(out.shape, Extent { .size = 1 });
            return out;
        }

        /** A tensor laid out as rows of one of its axes. */
        struct Rows {
            Held of;
            size_t axis {};
            Extents lies;
            Value value;
        };

        [[nodiscard]] Rows rows_along(Held of, size_t axis)
        {
            Order order;
            std::ranges::copy_if(of.order, std::back_inserter(order), [&](size_t other) { return other != axis; });
            order.push_back(axis);
            of = arranged(of, order);
            const Extents laid = in_order(of.shape, order);
            Extents lies { joined(laid, 0, laid.size() - 1), laid.back() };
            const Value value = shaped(of, lies);
            return { .of = std::move(of), .axis = axis, .lies = std::move(lies), .value = value };
        }

        /** The largest values of each row, or where they lie. */
        [[nodiscard]] Held largest_of(const Rows& rows, uint64_t keep, bool places)
        {
            const Extent kept { .size = keep };
            Held out = made(rows.of, m_model.graph.add(Largest { .keep = narrow(keep), .places = places }, { rows.value }), { rows.lies[0], kept });
            out.shape[rows.axis] = kept;
            return out;
        }

        /** Every element of an axis with all before it. */
        template <Portal::Graphics::KernelOp Op>
        void scan(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            arguments.ignore({ "dtype" });
            const size_t axis = axis_of(arguments.whole("dim", 0), of.shape.size());
            for (size_t result = 0; result < node.results.size(); ++result) {
                if (node.results.size() > 1 && !is_read(node.results[result])) {
                    unmade(node, result);
                    continue;
                }
                Scan layer { .axis = 1, .op = Op, .places = result == 1 };
                if (const auto own = own_axis(of, axis)) {
                    layer.axis = narrow(*own);
                    give(node, made(of, m_model.graph.add(layer, { of.value }), of.lies), result);
                } else {
                    give(node, along(of, axis, layer), result);
                }
            }
        }

        /** All the elements over axes multiplied: the last of each running product. */
        void multiply_over(const ExportedNode& node, Arguments& arguments)
        {
            Held of = live(input(arguments, "self"));
            arguments.ignore({ "dtype" });
            const Order axes = axes_of(arguments, of);
            for (const size_t axis : axes) {
                const Extent extent = of.shape[axis];
                of = along(of, axis, Scan { .axis = 1, .op = Portal::Graphics::KernelOp::Multiply });
                of = extent.free ? run_of(of, axis, Slice { .first = 1, .count = 1, .from_end = true }, { .size = 1 })
                                 : cut(of, axis, extent.size - 1, 1);
            }
            give(node, dropped(std::move(of), axes, arguments));
        }

        /** What a transform takes and gives. */
        enum class Turn : uint8_t {
            ToBins, ///< Real samples to half a spectrum
            FromBins, ///< Half a spectrum to real samples
            Forward, ///< Complex to complex
            Backward ///< Complex to complex, the way back
        };

        /** The transform along one axis. Complex values have their parts as one more axis behind the others. */
        [[nodiscard]] Held turned_over(const Held& of, size_t axis, uint64_t asked, Turn how)
        {
            const bool takes_parts = how != Turn::ToBins;
            const bool gives_parts = how != Turn::FromBins;
            const size_t rank = of.shape.size() - (takes_parts ? 1 : 0);
            const Extent extent = of.shape[axis];
            const uint64_t points = asked != 0 ? asked : (how == Turn::FromBins ? 2 * (extent.size - 1) : extent.size);
            if (!std::has_single_bit(points) && points > fourier_any_most) {
                throw Unsupported(std::format("it transforms {} points, and up to {} are supported, or a power of two of them", points, fourier_any_most));
            }

            Held laid = live(of);
            if (takes_parts && laid.order.back() != rank) {
                Order order;
                std::ranges::copy_if(laid.order, std::back_inserter(order), [&](size_t other) { return other != rank; });
                order.push_back(rank);
                laid = arranged(laid, order);
            }
            const Extents extents = in_order(laid.shape, laid.order);
            const size_t at = place_of(laid, axis);
            Extents lies { joined(extents, 0, at), extent, joined(extents, at + 1, rank) };
            if (takes_parts) {
                lies.push_back({ .size = 2 });
            }
            const Value value = m_model.graph.add(Fourier { .axis = 1, .points = asked != 0 ? narrow(points) : 0, .inverse = how == Turn::FromBins || how == Turn::Backward,
                                                      .complex = how == Turn::Forward || how == Turn::Backward },
                { shaped(laid, lies) });

            lies.resize(3);
            lies[1] = { .size = how == Turn::ToBins ? points / 2 + 1 : points, .free = extent.free && asked == 0 };
            Held out = laid;
            out.shape.resize(rank);
            out.order.resize(rank);
            out.shape[axis] = lies[1];
            if (gives_parts) {
                lies.push_back({ .size = 2 });
                out.order.push_back(rank);
                out.shape.push_back({ .size = 2 });
            }
            return made(out, value, lies);
        }

        /** A tensor as complex values, those of a real one without an imaginary part. */
        [[nodiscard]] Held with_parts(Arguments& arguments)
        {
            if (auto both = parts(arguments, "self")) {
                return *both;
            }
            const Held real = with_unit_behind(live(input(arguments, "self")));
            return joined_along({ real, mapped(real, Map { .scale = 0.0F }) }, real.shape.size() - 1);
        }

        /**
         * A transform along the axes named, or the last Axes, or all when that is 0. One to or from half a spectrum has
         * that along the last of them and is complex along the others.
         */
        template <Turn How, size_t Axes>
        void fourier(const ExportedNode& node, Arguments& arguments)
        {
            constexpr bool back = How == Turn::FromBins || How == Turn::Backward;
            if (How == Turn::ToBins && parts(arguments, "self")) {
                throw Unsupported("it takes real numbers and is given complex ones");
            }
            Held of = How == Turn::ToBins ? live(input(arguments, "self")) : with_parts(arguments);
            const size_t rank = of.shape.size() - (How == Turn::ToBins ? 0 : 1);

            std::vector<uint64_t> sizes;
            Order axes;
            if constexpr (Axes == 1) {
                axes.push_back(axis_of(arguments.whole("dim", -1), rank));
                sizes.push_back(static_cast<uint64_t>(arguments.whole("n", 0)));
            } else {
                for (const int64_t size : arguments.all("s")) {
                    sizes.push_back(size > 0 ? static_cast<uint64_t>(size) : 0);
                }
                for (const int64_t axis : arguments.all("dim")) {
                    axes.push_back(axis_of(axis, rank));
                }
                if (axes.empty()) {
                    const size_t count = !sizes.empty() ? sizes.size() : (Axes == 0 ? rank : std::min(Axes, rank));
                    for (size_t i = rank - std::min(count, rank); i < rank; ++i) {
                        axes.push_back(i);
                    }
                }
                sizes.resize(axes.size(), 0);
            }

            double elements = 1.0;
            bool varies = false;
            const auto take = [&](size_t which, Turn how) {
                const size_t axis = axes[which];
                const Extent before = of.shape[axis];
                of = turned_over(of, axis, sizes[which], how);
                elements *= static_cast<double>(how == Turn::ToBins ? (sizes[which] != 0 ? sizes[which] : before.size) : of.shape[axis].size);
                varies = varies || of.shape[axis].free;
            };
            constexpr Turn others = back ? Turn::Backward : Turn::Forward;
            if (How == Turn::ToBins) {
                take(axes.size() - 1, How);
            }
            for (size_t which = 0; which + 1 < axes.size(); ++which) {
                take(which, others);
            }
            if (How != Turn::ToBins) {
                take(axes.size() - 1, How);
            }

            const auto* norm = arguments.as<std::string>("norm");
            if (norm && (*norm == "ortho" || *norm == "forward")) {
                if (varies) {
                    throw Unsupported("it is scaled by a length that may vary");
                }
                const double whole = back ? elements : 1.0 / elements;
                of = mapped(of, Map { .scale = static_cast<float>(*norm == "ortho" ? std::sqrt(whole) : whole) });
            }
            if (How == Turn::FromBins) {
                give(node, std::move(of));
            } else {
                give_complex(node, std::move(of));
            }
        }

        // ------------------------------------------------------------------
        // Picking
        // ------------------------------------------------------------------

        [[nodiscard]] Held line_of(const std::vector<float>& values) { return known({ { .size = values.size() } }, values); }

        /** Elements of one axis at places of one axis, which are the same for every line. Known ones are picked now. */
        [[nodiscard]] Held picked(const Held& of, size_t axis, const Held& places)
        {
            const Extent count = places.shape.at(0);
            if (of.known && places.known) {
                const auto values = known_values(of);
                const auto at = known_values(places);
                const uint64_t inner = joined(of.shape, axis + 1, of.shape.size()).size;
                const uint64_t outer = joined(of.shape, 0, axis).size;
                const uint64_t extent = of.shape[axis].size;
                std::vector<float> out;
                out.reserve(outer * count.size * inner);
                for (uint64_t o = 0; o < outer; ++o) {
                    for (const float place : at) {
                        const auto from = static_cast<int64_t>(place) + (place < 0.0F ? static_cast<int64_t>(extent) : 0);
                        if (from < 0 || std::cmp_greater_equal(from, extent)) {
                            throw Unsupported("it picks an element there is not");
                        }
                        const auto run = values.begin() + static_cast<std::ptrdiff_t>((o * extent + static_cast<uint64_t>(from)) * inner);
                        out.insert(out.end(), run, run + static_cast<std::ptrdiff_t>(inner));
                    }
                }
                Extents shape = of.shape;
                shape[axis] = count;
                return known(shape, out);
            }
            const Held from = live(of);
            auto [value, lies] = around(from, axis);
            const Held line = live(places);
            const Extents column { { .size = 1 }, count, { .size = 1 } };
            lies[1] = count;
            Held out = made(from, m_model.graph.add(Gather { .axis = 1 }, { value, shaped(line, column) }), lies);
            out.shape[axis] = count;
            return out;
        }

        /** How long an axis is, as a tensor of one element. */
        [[nodiscard]] Held length_along(const Held& of, size_t axis)
        {
            if (!of.shape[axis].free) {
                return known({ { .size = 1 } }, { static_cast<float>(of.shape[axis].size) });
            }
            return reduced(mapped(positions(of, axis), Map { .scale = 0.0F, .shift = 1.0F }), 0, Reduce {});
        }

        /** Where every element of an axis comes from: scale * i + shift, which for a length that varies counts from its end when negative. */
        [[nodiscard]] Held places_along(const Held& of, size_t axis, float scale, float shift)
        {
            return mapped(positions(of, axis), Map { .scale = scale, .shift = shift });
        }

        /** Each place one tensor names along an axis, one for every element of the result. */
        void gather_places(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "sparse_grad" });
            Held of = live(input(arguments, "self"));
            const Held places = live(input(arguments, "index"));
            const size_t rank = of.shape.size();
            const size_t axis = axis_of(arguments.whole("dim", 0), rank);
            if (places.shape.size() != rank) {
                throw Unsupported("its places have another number of axes than what it picks from");
            }
            for (size_t other = 0; other < rank; ++other) {
                if (other == axis || same(of.shape[other], places.shape[other])) {
                    continue;
                }
                if (of.shape[other].free || places.shape[other].free || places.shape[other].size > of.shape[other].size) {
                    throw Unsupported("how many of the lines it has places for may vary");
                }
                of = cut(of, other, 0, places.shape[other].size);
            }
            const Held values = arranged(of, counted(rank));
            const Held picks = arranged(places, counted(rank));
            const auto rows = [&](const Extents& shape) { return Extents { joined(shape, 0, axis), shape[axis], joined(shape, axis + 1, rank) }; };
            const Value value = m_model.graph.add(Gather { .axis = 1 }, { shaped(values, rows(of.shape)), shaped(picks, rows(places.shape)) });
            give(node, made(picks, value, rows(places.shape)));
        }

        // ------------------------------------------------------------------
        // Writing by place, and what there is as many of as the values say
        // ------------------------------------------------------------------

        /** A tensor whose first axis has a count, without it, or nothing when it has none. */
        [[nodiscard]] std::optional<Held> counted_tensor(const std::string& name) const
        {
            const auto found = m_held.find(name);
            return found != m_held.end() && found->second.count ? std::optional(found->second) : std::nullopt;
        }

        [[nodiscard]] bool reads_counted(const ExportedNode& node) const
        {
            return std::ranges::any_of(tensors_of(node), [&](const std::string& name) { return counted_tensor(name).has_value(); });
        }

        /** Operators that give each row from the same row of their input, so that a count goes with the rows. */
        [[nodiscard]] static const std::unordered_set<std::string_view>& row_by_row()
        {
            static const std::unordered_set<std::string_view> all {
                "contiguous.default", "clone.default", "to.dtype", "to.device", "to.dtype_layout", "type_as.default",
                "select.int", "slice.Tensor", "squeeze.dim", "squeeze.dims", "unsqueeze.default",
                "relu.default", "sigmoid.default", "tanh.default", "gelu.default", "silu.default", "elu.default", "leaky_relu.default",
                "softplus.default", "hardswish.default", "hardsigmoid.default", "relu6.default", "hardtanh.default", "selu.default",
                "mish.default", "log_sigmoid.default", "log.default", "log1p.default", "log2.default", "log10.default", "exp.default", "sin.default", "cos.default",
                "floor.default", "ceil.default", "round.default", "trunc.default", "sign.default", "tan.default", "asin.default", "acos.default", "atan.default",
                "sinh.default", "cosh.default", "expm1.default", "isnan.default", "isinf.default", "pow.Scalar", "fmod.Scalar", "_to_copy.default",
                "erf.default", "abs.default", "neg.default", "sqrt.default", "rsqrt.default", "square.default", "reciprocal.default", "pow.Tensor_Scalar",
                "clamp.default", "clamp_min.default", "clamp_max.default", "add.Tensor", "sub.Tensor", "rsub.Scalar", "mul.Tensor", "div.Tensor",
                "floor_divide.default", "floor_divide.Scalar", "remainder.Scalar", "maximum.default", "minimum.default",
                "linear.default", "layer_norm.default", "softmax.int", "log_softmax.int",
                "eq.Scalar", "ne.Scalar", "gt.Scalar", "ge.Scalar", "lt.Scalar", "le.Scalar"
            };
            return all;
        }

        /** Runs an operator on tensors that have a count as if they had none, and gives its result the count. */
        void for_first(const ExportedNode& node, Arguments& arguments, Handler handler)
        {
            std::map<std::string, std::shared_ptr<const Held>> counts;
            size_t rank = 0;
            for (const auto& name : tensors_of(node)) {
                if (const auto some = counted_tensor(name)) {
                    counts.emplace(name, some->count);
                    rank = std::max(rank, some->shape.size());
                }
            }
            const auto with = [&](bool held_back) {
                for (const auto& [name, count] : counts) {
                    m_held.at(name).count = held_back ? nullptr : count;
                }
            };
            std::vector<int64_t> axes;
            if (const auto* found = arguments.find("dim"); found && std::holds_alternative<ExportedInt>(*found)) {
                axes.push_back(arguments.whole("dim", 0));
            } else if (found) {
                axes = arguments.all("dim");
            }
            const auto ranked = static_cast<int64_t>(node.target == "unsqueeze.default" ? rank + 1 : rank);
            const bool along_rows = std::ranges::any_of(axes, [&](int64_t axis) { return axis == 0 || axis == -ranked; });
            if (along_rows || (rank == 1 && (node.target == "linear.default" || node.target == "layer_norm.default"))) {
                throw Unsupported("it works along an axis of which there are as many as the values say");
            }
            const auto count = counts.begin()->second;
            const size_t before = m_model.graph.steps().size();
            with(true);
            try {
                (this->*handler)(node, arguments);
            } catch (...) {
                with(false);
                throw;
            }
            with(false);
            Held& out = m_held.at(node.results.at(0));
            out.count = count;
            const auto rows = out.known || out.shape.empty() ? std::nullopt : own_axis(out, 0);
            const auto& steps = m_model.graph.steps();
            if (rows && std::any_of(steps.begin() + static_cast<std::ptrdiff_t>(before), steps.end(), [&](const InferenceGraph::Step& step) { return step.result.index == out.value.index; })) {
                m_model.graph.limit(out.value, count->value, narrow(*rows));
            }
        }

        /** What lies past the count made one number. */
        [[nodiscard]] Held only_first(Held some, float past)
        {
            const auto count = std::exchange(some.count, nullptr);
            Held beyond = combined(positions(some, 0), *count, Arithmetic::AtLeast);
            while (beyond.shape.size() < some.shape.size()) {
                beyond = with_unit_behind(std::move(beyond));
            }
            return combined(some, beyond, Arithmetic::Fill, past);
        }

        /** Remembers how long an axis is made that the file names after values. */
        void name_most(const std::string& result, const Extent& most)
        {
            const auto found = m_program.shapes.find(result);
            if (found != m_program.shapes.end() && !found->second.empty() && !found->second.front().by_values.empty()) {
                m_most.insert_or_assign(found->second.front().by_values, most);
            }
        }

        /** Elements of a source written by place along an axis of a tensor. All have as many axes, and places of 1 serve every line. */
        [[nodiscard]] Held scattered(const Held& over, size_t axis, const Held& places, const Held& source, std::optional<Portal::Graphics::KernelOp> op)
        {
            const size_t rank = over.shape.size();
            const auto rows = [&](const Extents& shape) { return Extents { joined(shape, 0, axis), shape[axis], joined(shape, axis + 1, rank) }; };
            const auto laid = [&](const Held& of) { return shaped(arranged(of, counted(rank)), rows(of.shape)); };
            const Value onto = laid(over);
            const Value at = laid(places);
            const Value values = laid(source);
            Held out { .shape = over.shape, .order = counted(rank) };
            return made(out, m_model.graph.add(Scatter { .axis = 1, .op = op }, { onto, at, values }), rows(over.shape));
        }

        /** The places, in order, at which one line of true and false is true, and how many there are. */
        struct Found {
            Held slots; ///< For each element the how manieth true one it is, or a place that names none
            Held places; ///< [the most there can be]
            std::shared_ptr<const Held> count;
        };

        [[nodiscard]] Found found_in(const Held& line)
        {
            const Held flags = live(line);
            auto total = std::make_shared<Held>(reduced(flags, 0, Reduce {}));
            const Held slots = combined(mapped(along(flags, 0, Scan { .axis = 1 }), Map { .shift = -1.0F }), opposite(flags), Arithmetic::Fill, -std::numeric_limits<float>::infinity());
            const Held none = filled(flags, 0.0F);
            return { .slots = slots, .places = scattered(none, 0, slots, live(positions(flags, 0)), std::nullopt), .count = std::move(total) };
        }

        /** The first axes of a tensor as one. Only the very first may vary in length. */
        [[nodiscard]] Held with_rows(const Held& of, size_t axes)
        {
            const auto behind = of.shape.begin() + static_cast<std::ptrdiff_t>(axes);
            if (std::any_of(of.shape.begin() + 1, behind, [](const Extent& extent) { return extent.free; })) {
                throw Unsupported("it looks for values along an axis behind the first whose length may vary");
            }
            Extents shape { joined(of.shape, 0, axes) };
            shape.insert(shape.end(), behind, of.shape.end());
            return viewed(of, shape);
        }

        /** Where a tensor is not zero: one tensor for each axis, or one with a column for each. */
        template <bool Apart>
        void nonzero(const ExportedNode& node, Arguments& arguments)
        {
            const std::string_view name = arguments.find("self") ? "self" : "condition";
            const Held of = input(arguments, name);
            const size_t rank = of.shape.size();
            if (rank == 0) {
                throw Unsupported("its input has no axes");
            }
            const Held truths = is_truth(arguments.as<ExportedName>(name)->name) ? of : opposite(combined(of, known({}, { 0.0F }), Arithmetic::Equal));
            const Found found = found_in(with_rows(truths, rank));
            const auto number = [&](uint64_t value) { return known({ { .size = 1 } }, { static_cast<float>(value) }); };
            std::vector<Held> columns;
            for (size_t axis = 0; axis < rank; ++axis) {
                Held at = found.places;
                if (const uint64_t behind = joined(of.shape, axis + 1, rank).size; behind > 1) {
                    at = combined(at, number(behind), Arithmetic::FloorDivide);
                }
                columns.push_back(axis == 0 ? at : combined(at, number(of.shape[axis].size), Arithmetic::Remainder));
            }
            const Extent most = found.places.shape[0];
            if constexpr (Apart) {
                for (size_t axis = 0; axis < rank; ++axis) {
                    name_most(node.results.at(axis), most);
                    columns[axis].count = found.count;
                    give(node, std::move(columns[axis]), axis);
                }
            } else {
                name_most(node.results.at(0), most);
                std::ranges::for_each(columns, [](Held& column) { column = with_unit_behind(std::move(column)); });
                Held out = rank == 1 ? columns.front() : joined_along(columns, 1);
                out.count = found.count;
                give(node, std::move(out));
            }
        }

        /** The rows of a tensor where a mask over its first axes is true. */
        void give_where(const ExportedNode& node, const Held& of, const Held& mask)
        {
            const size_t axes = mask.shape.size();
            if (axes == 0 || axes > of.shape.size()) {
                throw Unsupported("its mask does not fit what it picks from");
            }
            const Found found = found_in(with_rows(mask, axes));
            Held out = picked(with_rows(of, axes), 0, found.places);
            name_most(node.results.at(0), found.places.shape[0]);
            out.count = found.count;
            give(node, std::move(out));
        }

        void masked_select(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            const Held mask = truth(arguments, "mask");
            const size_t rank = std::max(of.shape.size(), mask.shape.size());
            const Held a = widened(of, rank);
            const Held b = widened(mask, rank);
            Extents shape;
            for (size_t axis = 0; axis < rank; ++axis) {
                shape.push_back(is_unit(a.shape[axis]) ? b.shape[axis] : a.shape[axis]);
            }
            const auto as_wide = [&](const Held& one, const Held& other) {
                return std::ranges::equal(one.shape, shape, same) ? one : combined(one, filled(other, 0.0F), Arithmetic::Add);
            };
            give_where(node, as_wide(a, b), as_wide(b, a));
        }

        /** Places given as numbers, as a mask, or as where a mask was true. */
        void index_any(const ExportedNode& node, Arguments& arguments)
        {
            const auto* names = arguments.as<std::vector<ExportedName>>("indices");
            std::vector<std::string> given;
            if (names) {
                std::ranges::transform(*names, std::back_inserter(given), &ExportedName::name);
            }
            const auto named = [](const std::string& name) { return !name.empty(); };
            const auto at = std::ranges::find_if(given, named);
            if (at != given.end() && is_truth(*at) && !counted_tensor(*at)) {
                if (at != given.begin() || std::ranges::count_if(given, named) != 1) {
                    throw Unsupported("it picks by a mask and more, or by one that does not begin at the first axis");
                }
                give_where(node, input(arguments, "self"), held(*at));
                return;
            }
            const bool some = std::ranges::any_of(given, [&](const std::string& name) { return named(name) && counted_tensor(name); });
            if (!some) {
                index(node, arguments);
                return;
            }
            if (!named(given.front()) || std::ranges::any_of(given, [&](const std::string& name) { return named(name) && (!counted_tensor(name) || counted_tensor(name)->shape.size() != 1); })) {
                throw Unsupported("it picks by places of which there are as many as the values say, and not along the first axis");
            }
            for_first(node, arguments, &Translator::index);
        }

        void index_select_any(const ExportedNode& node, Arguments& arguments)
        {
            const auto* places = arguments.as<ExportedName>("index");
            const auto some = places ? counted_tensor(places->name) : std::nullopt;
            if (!some) {
                index_select(node, arguments);
                return;
            }
            const Held of = input(arguments, "self");
            if (axis_of(arguments.whole("dim", 0), of.shape.size()) != 0) {
                throw Unsupported("it picks by places of which there are as many as the values say, and not along the first axis");
            }
            Held line = *some;
            line.count.reset();
            Held out = picked(of, 0, line);
            out.count = some->count;
            give(node, std::move(out));
        }

        /** One place for each element of a source, where a tensor has more lines than there are places for. */
        struct Lined {
            Held places;
            Held source;
        };

        /** Places and source as long as the tensor in every other axis, the rest of the places naming none. */
        [[nodiscard]] Lined lined_up(const Held& over, size_t axis, Held places, Held source)
        {
            for (size_t other = 0; other < over.shape.size(); ++other) {
                const Extent most = over.shape[other];
                const Extent count = places.shape[other];
                if (other == axis || same(most, count)) {
                    continue;
                }
                if (most.free || count.free || count.size > most.size) {
                    throw Unsupported("how many of the lines it has places for may vary");
                }
                const auto longer = [&](const Held& of, float value) {
                    const Held from = live(of);
                    auto [value_of, lies] = around(from, other);
                    lies[1].size = most.size;
                    Held out = made(from, m_model.graph.add(Pad { .axis = 1, .after = narrow(most.size - count.size), .value = value }, { value_of }), lies);
                    out.shape[other] = most;
                    return out;
                };
                places = longer(places, -std::numeric_limits<float>::infinity());
                source = longer(source, 0.0F);
            }
            return { .places = std::move(places), .source = std::move(source) };
        }

        [[nodiscard]] static std::optional<Portal::Graphics::KernelOp> joined_by(const std::string& how)
        {
            using Portal::Graphics::KernelOp;
            if (how == "add" || how == "sum" || how == "mean") {
                return KernelOp::Sum;
            }
            if (how == "multiply" || how == "prod") {
                return KernelOp::Multiply;
            }
            if (how == "amax" || how == "amin") {
                return how == "amax" ? KernelOp::Max : KernelOp::Min;
            }
            throw Unsupported(std::format("it joins by {}, which is not supported", how));
        }

        /** scatter and its relatives: each element of a source, or one number, at a place of its own. */
        template <bool Adds = false>
        void scatter(const ExportedNode& node, Arguments& arguments)
        {
            using Portal::Graphics::KernelOp;
            const Held onto = live(input(arguments, "self"));
            const Held given = live(input(arguments, "index"));
            const size_t rank = onto.shape.size();
            const size_t axis = axis_of(arguments.whole("dim", 0), rank);
            if (rank == 0 || given.shape.size() != rank) {
                throw Unsupported("its places have another number of axes than what it writes over");
            }
            Held source;
            if (names_tensor(arguments.find("src"))) {
                source = live(input(arguments, "src"));
                for (size_t other = 0; other < rank; ++other) {
                    if (!same(source.shape[other], given.shape[other])) {
                        if (source.shape[other].free || given.shape[other].free) {
                            throw Unsupported("how much of its source it writes may vary");
                        }
                        source = cut(source, other, 0, given.shape[other].size);
                    }
                }
            } else {
                source = filled(given, static_cast<float>(arguments.number("value", 0.0)));
            }
            const auto* how = arguments.as<std::string>("reduce");
            const bool includes = arguments.flag("include_self", true);
            const auto op = Adds ? std::optional(KernelOp::Sum) : (how ? joined_by(*how) : std::nullopt);
            const bool averages = how && *how == "mean";
            const auto [places, values] = lined_up(onto, axis, given, source);
            if (includes && !averages) {
                give(node, scattered(onto, axis, places, values, op));
                return;
            }

            const Held none = filled(onto, 0.0F);
            const Held touched = scattered(none, axis, places, filled(values, 1.0F), KernelOp::Sum);
            constexpr float endless = std::numeric_limits<float>::infinity();
            const float neutral = op == KernelOp::Sum ? 0.0F : (op == KernelOp::Multiply ? 1.0F : (op == KernelOp::Max ? -endless : endless));
            const Held start = includes ? onto : combined(onto, touched, Arithmetic::Fill, neutral);
            Held out = scattered(start, axis, places, values, op);
            if (averages) {
                const Held count = includes ? mapped(touched, Map { .shift = 1.0F }) : combined(touched, known({}, { 1.0F }), Arithmetic::Larger);
                out = combined(out, count, Arithmetic::Divide);
            }
            give(node, std::move(out));
        }

        /** Whole lines written at places of one axis: index_add, index_copy and index_fill. */
        template <bool Adds>
        void index_lines(const ExportedNode& node, Arguments& arguments)
        {
            const Held onto = live(input(arguments, "self"));
            const size_t rank = onto.shape.size();
            const size_t axis = axis_of(arguments.whole("dim", 0), rank);
            Held places = input(arguments, "index");
            places = places.shape.empty() ? with_unit(std::move(places), 0) : places;
            if (rank == 0 || places.shape.size() != 1) {
                throw Unsupported("its places are not of one axis");
            }
            for (size_t other = 0; other < axis; ++other) {
                places = with_unit(std::move(places), 0);
            }
            while (places.shape.size() < rank) {
                places = with_unit_behind(std::move(places));
            }
            Held source;
            if (names_tensor(arguments.find("source"))) {
                source = mapped(input(arguments, "source"), Map { .scale = static_cast<float>(Adds ? arguments.number("alpha", 1.0) : 1.0) });
            } else {
                const float value = names_tensor(arguments.find("value")) ? known_values(input(arguments, "value")).at(0) : static_cast<float>(arguments.number("value", 0.0));
                source = filled(picked(onto, axis, line_at(places, axis)), value);
            }
            give(node, scattered(onto, axis, places, source, Adds ? std::optional(Portal::Graphics::KernelOp::Sum) : std::nullopt));
        }

        /** Places lined up with the axes of a tensor, as one line again. */
        [[nodiscard]] Held line_at(const Held& places, size_t axis)
        {
            Held line = places;
            for (size_t at = places.shape.size(); at-- > 0;) {
                line = at == axis ? line : without(std::move(line), at);
            }
            return line;
        }

        /** index_put: values at places given for some axes, or where a mask is true. */
        void index_put(const ExportedNode& node, Arguments& arguments)
        {
            using Portal::Graphics::KernelOp;
            const Held onto = live(input(arguments, "self"));
            const auto op = arguments.flag("accumulate", false) ? std::optional(KernelOp::Sum) : std::nullopt;
            const auto* names = arguments.as<std::vector<ExportedName>>("indices");
            const auto* values_name = arguments.as<ExportedName>("values");
            std::vector<size_t> axes;
            for (size_t axis = 0; names && axis < names->size(); ++axis) {
                if (!(*names)[axis].name.empty()) {
                    axes.push_back(axis);
                }
            }
            if (axes.empty() || !values_name) {
                throw Unsupported("it names no places");
            }

            if (is_truth((*names)[axes.front()].name)) {
                if (axes.size() > 1 || axes.front() != 0) {
                    throw Unsupported("it writes by a mask and more, or by one that does not begin at the first axis");
                }
                Held mask = held((*names)[0].name);
                const size_t covers = mask.shape.size();
                const auto some = counted_tensor(values_name->name);
                Held values = some ? *some : input(arguments, "values");
                values.count.reset();
                Held written;
                if (some || values.shape.size() == onto.shape.size() - covers + 1) {
                    const Held slots = found_in(with_rows(mask, covers)).slots;
                    written = viewed(picked(values, 0, combined(slots, known({}, { 0.0F }), Arithmetic::Larger)), onto.shape);
                } else {
                    written = std::move(values);
                }
                while (mask.shape.size() < onto.shape.size()) {
                    mask = with_unit_behind(std::move(mask));
                }
                give(node, op ? combined(onto, combined(written, opposite(mask), Arithmetic::Fill), Arithmetic::Add) : chosen(mask, written, onto));
                return;
            }

            Order order = Order(axes.begin(), axes.end());
            for (size_t axis = 0; axis < onto.shape.size(); ++axis) {
                if (!std::ranges::contains(axes, axis)) {
                    order.push_back(axis);
                }
            }
            size_t rank = 0;
            std::ranges::for_each(axes, [&](size_t axis) { rank = std::max(rank, held((*names)[axis].name).shape.size()); });
            std::optional<Held> place;
            uint64_t limit = 1;
            for (const size_t axis : axes) {
                const Extent extent = onto.shape[axis];
                Held one = widened(held((*names)[axis].name), rank);
                if (extent.free && axis != axes.front()) {
                    throw Unsupported("it writes along two axes at once, of which one behind the first may vary in length");
                }
                if (axes.size() > 1 && !extent.free) {
                    one = combined(one, known(Extents(rank, Extent { .size = 1 }), { static_cast<float>(extent.size) }), Arithmetic::Remainder);
                }
                place = place ? combined(mapped(*place, Map { .scale = static_cast<float>(extent.size) }), one, Arithmetic::Add) : one;
                limit *= extent.size;
            }
            const Extents wanted = place->shape;
            const Held turned = moved(onto, order);
            const auto named_axes = static_cast<std::ptrdiff_t>(axes.size());
            const Extents rest(turned.shape.begin() + named_axes, turned.shape.end());
            const auto with_rest = [&](Extents first) {
                first.insert(first.end(), rest.begin(), rest.end());
                return first;
            };

            const bool together = axes.back() - axes.front() + 1 == axes.size();
            const size_t ahead = together ? axes.front() : 0;
            Extents lies(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(ahead));
            lies.insert(lies.end(), wanted.begin(), wanted.end());
            lies.insert(lies.end(), rest.begin() + static_cast<std::ptrdiff_t>(ahead), rest.end());
            Held values = spread(widened(input(arguments, "values"), lies.size()), lies);
            Order first(rank);
            std::iota(first.begin(), first.end(), ahead);
            for (size_t axis = 0; axis < lies.size(); ++axis) {
                if (axis < ahead || axis >= ahead + rank) {
                    first.push_back(axis);
                }
            }
            const Extent written = joined(wanted, 0, wanted.size());
            const Held source = viewed(moved(live(values), first), with_rest({ written }));
            Held line = viewed(live(*place), Extents { written });
            while (line.shape.size() < rest.size() + 1) {
                line = with_unit_behind(std::move(line));
            }
            const Extent rows { .size = limit, .free = onto.shape[axes.front()].free };
            Held out = scattered(viewed(turned, with_rest({ rows })), 0, line, source, op);
            out = viewed(std::move(out), turned.shape);
            Order back(order.size());
            for (size_t i = 0; i < order.size(); ++i) {
                back[order[i]] = i;
            }
            give(node, moved(std::move(out), back));
        }

        void one_hot(const ExportedNode& node, Arguments& arguments)
        {
            const auto classes = arguments.whole("num_classes", -1);
            if (classes < 1) {
                throw Unsupported("how many classes it has depends on the values");
            }
            std::vector<float> each(static_cast<size_t>(classes));
            std::iota(each.begin(), each.end(), 0.0F);
            const Held of = with_unit_behind(live(input(arguments, "self")));
            give(node, combined(of, known({ { .size = each.size() } }, each), Arithmetic::Equal));
        }

        void like(const ExportedNode& node, Arguments& arguments, float value)
        {
            arguments.ignore({ "dtype", "layout", "device", "pin_memory", "memory_format" });
            const Held of = input(arguments, "self");
            give(node, filled(of, held_as(value, node.results.at(0))));
        }

        /** One number under the shape of a tensor, whatever that holds. */
        [[nodiscard]] Held filled(const Held& of, float value)
        {
            if (std::ranges::any_of(of.shape, &Extent::free)) {
                return mapped(live(of), Map { .function = Activation::Clamp, .first = value, .second = value });
            }
            return live(known(of.shape, std::vector<float>(joined(of.shape, 0, of.shape.size()).size, value)));
        }

        template <int Value>
        void like_of(const ExportedNode& node, Arguments& arguments) { like(node, arguments, static_cast<float>(Value)); }

        void full_like(const ExportedNode& node, Arguments& arguments) { like(node, arguments, static_cast<float>(arguments.number("fill_value", 0.0))); }

        void index_select(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = input(arguments, "self");
            Held places = input(arguments, "index");
            places = places.shape.empty() ? with_unit(std::move(places), 0) : places;
            give(node, picked(of, axis_of(arguments.whole("dim", 0), of.shape.size()), places));
        }

        /**
         * Places given for axes, which the axes of the places then stand in for where those lie side by side. Axes that lie
         * apart are moved to the front first, which is where the axes of the places then are.
         */
        void index(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            Held of = from.of;
            const auto* names = arguments.as<std::vector<ExportedName>>("indices");
            std::vector<size_t> axes;
            for (size_t axis = 0; names && axis < names->size(); ++axis) {
                if (!(*names)[axis].name.empty()) {
                    axes.push_back(axis);
                }
            }
            if (axes.empty()) {
                throw Unsupported("it names no places");
            }
            std::vector<ExportedName> places;
            std::ranges::transform(axes, std::back_inserter(places), [&](size_t axis) { return (*names)[axis]; });
            if (axes.back() - axes.front() + 1 != axes.size()) {
                Order order(axes.begin(), axes.end());
                for (size_t axis = 0; axis < of.shape.size(); ++axis) {
                    if (!std::ranges::contains(axes, axis)) {
                        order.push_back(axis);
                    }
                }
                of = moved(std::move(of), order);
                std::iota(axes.begin(), axes.end(), size_t { 0 });
            }
            size_t rank = 0;
            for (const auto& [name] : places) {
                if (is_truth(name)) {
                    throw Unsupported("how much it picks depends on the values");
                }
                rank = std::max(rank, held(name).shape.size());
            }

            std::optional<Held> place;
            Extent limit { .size = 1 };
            for (size_t i = 0; i < axes.size(); ++i) {
                const Extent extent = of.shape[axes[i]];
                Held one = widened(held(places[i].name), rank);
                if (axes.size() > 1) {
                    const Held length = length_along(of, axes[i]);
                    one = combined(one, length, Arithmetic::Remainder);
                    place = place ? combined(*place, length, Arithmetic::Multiply) : place;
                }
                place = place ? combined(*place, one, Arithmetic::Add) : one;
                limit = { .size = limit.size * extent.size, .free = limit.free || extent.free };
            }

            const size_t first = axes.front();
            if (axes.size() > 1) {
                Extents shape = of.shape;
                shape.erase(shape.begin() + static_cast<std::ptrdiff_t>(first), shape.begin() + static_cast<std::ptrdiff_t>(first + axes.size()));
                shape.insert(shape.begin() + static_cast<std::ptrdiff_t>(first), limit);
                of = viewed(std::move(of), shape);
            }
            const Extents wanted = place->shape;
            const Held line = viewed(*place, { joined(wanted, 0, wanted.size()) });
            Held out = picked(of, first, line);
            Extents shape = out.shape;
            shape.erase(shape.begin() + static_cast<std::ptrdiff_t>(first));
            shape.insert(shape.begin() + static_cast<std::ptrdiff_t>(first), wanted.begin(), wanted.end());
            give_as(from, node, viewed(std::move(out), shape));
        }

        /** A tensor side by side with itself, so often along each axis. */
        void repeat(const ExportedNode& node, Arguments& arguments)
        {
            Held of = input(arguments, "self");
            auto times = arguments.all(arguments.find("repeats") ? "repeats" : "dims");
            while (times.size() < of.shape.size()) {
                times.insert(times.begin(), 1);
            }
            of = widened(std::move(of), times.size());
            for (size_t axis = 0; axis < times.size(); ++axis) {
                if (times[axis] < 1) {
                    throw Unsupported("it repeats a tensor no times");
                }
                if (times[axis] == 1) {
                    continue;
                }
                const Extent extent = of.shape[axis];
                if (extent.free) {
                    of = joined_along(std::vector<Held>(static_cast<size_t>(times[axis]), live(of)), axis);
                    continue;
                }
                std::vector<float> places;
                for (uint64_t i = 0; i < extent.size * static_cast<uint64_t>(times[axis]); ++i) {
                    places.push_back(static_cast<float>(i % extent.size));
                }
                of = picked(of, axis, line_of(places));
            }
            give(node, std::move(of));
        }

        void repeat_each(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "output_size" });
            const Held of = input(arguments, "self");
            const auto times = arguments.whole("repeats", 1);
            if (!arguments.find("dim") && of.shape.size() != 1) {
                throw Unsupported("it names no axis");
            }
            const size_t axis = axis_of(arguments.whole("dim", 0), of.shape.size());
            if (of.shape[axis].free || times < 1) {
                throw Unsupported("it repeats elements along an axis whose length may vary, or no times");
            }
            std::vector<float> places;
            for (uint64_t i = 0; i < of.shape[axis].size * static_cast<uint64_t>(times); ++i) {
                places.push_back(static_cast<float>(i / static_cast<uint64_t>(times)));
            }
            give(node, picked(of, axis, line_of(places)));
        }

        void flip(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            Held of = from.of;
            for (const int64_t dim : arguments.all("dims")) {
                const size_t axis = axis_of(dim, from.rank());
                of = picked(of, axis, places_along(of, axis, -1.0F, -1.0F));
            }
            give_as(from, node, std::move(of));
        }

        /** An axis moved on by so many elements, those past its end coming in at its start. */
        [[nodiscard]] Held rolled(const Held& of, size_t axis, int64_t shift)
        {
            const Extent extent = of.shape[axis];
            if (!extent.free) {
                const auto size = static_cast<int64_t>(extent.size);
                shift = (shift % size + size) % size;
            } else if (shift < 0) {
                throw Unsupported("it moves an axis whose length may vary backwards");
            } else if (std::cmp_greater(shift, extent.size)) {
                length_is_written();
            }
            return shift == 0 ? of : picked(of, axis, places_along(of, axis, 1.0F, -static_cast<float>(shift)));
        }

        void roll(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            Held of = from.of;
            const auto shifts = arguments.all("shifts");
            const auto dims = arguments.all("dims");
            if (dims.size() != shifts.size()) {
                throw Unsupported("it names no axis");
            }
            for (size_t i = 0; i < dims.size(); ++i) {
                of = rolled(of, axis_of(dims[i], from.rank()), shifts[i]);
            }
            give_as(from, node, std::move(of));
        }

        /** The bins of a transform with the one of 0 in the middle, or back. */
        template <bool Back>
        void centred(const ExportedNode& node, Arguments& arguments)
        {
            const Either from = either(arguments);
            Held of = from.of;
            Order axes;
            std::ranges::transform(arguments.all("dim"), std::back_inserter(axes), [&](int64_t axis) { return axis_of(axis, from.rank()); });
            for (const size_t axis : axes.empty() ? counted(from.rank()) : axes) {
                if (of.shape[axis].free) {
                    throw Unsupported("it centres an axis whose length may vary");
                }
                const uint64_t size = of.shape[axis].size;
                of = rolled(of, axis, static_cast<int64_t>(Back ? (size + 1) / 2 : size / 2));
            }
            give_as(from, node, std::move(of));
        }

        /** Every value of an axis in order, and where each was. */
        template <bool PlacesAlone>
        void sort(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "stable" });
            const Held of = live(input(arguments, "self"));
            const size_t axis = axis_of(arguments.whole("dim", -1), of.shape.size());
            const bool descending = arguments.flag("descending", false);
            for (size_t result = 0; result < node.results.size(); ++result) {
                if (!is_read(node.results[result])) {
                    unmade(node, result);
                    continue;
                }
                give(node, sorted(of, axis, descending, PlacesAlone || result == 1), result);
            }
        }

        [[nodiscard]] Held sorted(const Held& of, size_t axis, bool descending, bool places)
        {
            Sort layer { .axis = 1, .descending = descending, .places = places };
            if (const auto own = own_axis(of, axis)) {
                layer.axis = narrow(*own);
                return made(of, m_model.graph.add(layer, { of.value }), of.lies);
            }
            return along(of, axis, layer);
        }

        /** The axes an argument names, all of them when it names none, the last first. */
        [[nodiscard]] static Order axes_of(Arguments& arguments, const Held& of)
        {
            Order axes;
            for (const int64_t axis : arguments.several("dim")) {
                axes.push_back(axis_of(axis, of.shape.size()));
            }
            if (axes.empty()) {
                axes = counted(of.shape.size());
            }
            std::ranges::sort(axes, std::ranges::greater {});
            return axes;
        }

        [[nodiscard]] Held over(Held of, const Order& axes, const Reduce& layer)
        {
            for (const size_t axis : axes) {
                of = reduced(std::move(of), axis, layer);
            }
            return of;
        }

        [[nodiscard]] static Held dropped(Held of, const Order& axes, Arguments& arguments)
        {
            if (!arguments.flag("keepdim", false)) {
                for (const size_t axis : axes) {
                    of = without(std::move(of), axis);
                }
            }
            return of;
        }

        /** The variance over axes, or its root: squares of what is left without the mean, over their count less a correction. */
        template <bool Root>
        void variance(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            const Order axes = axes_of(arguments, of);
            const double correction = arguments.number("correction", arguments.flag("unbiased", true) ? 1.0 : 0.0);
            const Held apart = combined(of, over(of, axes, Reduce { .mean = true }), Arithmetic::Subtract);
            Held out = over(mapped(apart, Map { .function = Activation::Power, .first = 2.0F }), axes, Reduce {});

            double fixed = 1.0;
            std::optional<Held> counted_out;
            for (const size_t axis : axes) {
                if (!of.shape[axis].free) {
                    fixed *= static_cast<double>(of.shape[axis].size);
                    continue;
                }
                const Held length = length_along(of, axis);
                counted_out = counted_out ? combined(*counted_out, length, Arithmetic::Multiply) : length;
            }
            if (counted_out) {
                out = combined(out, mapped(*counted_out, Map { .scale = static_cast<float>(fixed), .shift = static_cast<float>(-correction) }), Arithmetic::Divide);
            } else if (fixed > correction) {
                out = mapped(out, Map { .scale = static_cast<float>(1.0 / (fixed - correction)) });
            } else {
                throw Unsupported("it spreads fewer elements than it corrects for");
            }
            if (Root) {
                out = mapped(out, Map { .function = Activation::Sqrt });
            }
            give(node, dropped(std::move(out), axes, arguments));
        }

        /** How long a vector is: the root of the sum of the squares, or what another order makes of it. */
        void length_over(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "dtype" });
            using Portal::Graphics::KernelOp;
            const double order = arguments.number("ord", 2.0);
            if (std::isnan(order) || (order < 0.0 && !std::isinf(order))) {
                throw Unsupported("it measures a length of an order below 0");
            }
            const Held of = live(input(arguments, "self"));
            const Order axes = axes_of(arguments, of);
            if (order != 2.0) {
                const Held sizes = mapped(of, Map { .function = Activation::Abs });
                if (std::isinf(order)) {
                    give(node, dropped(over(sizes, axes, Reduce { .op = order > 0.0 ? KernelOp::Max : KernelOp::Min }), axes, arguments));
                } else if (order == 0.0) {
                    const Held empty = combined(sizes, known({ { .size = 1 } }, { 0.0F }), Arithmetic::Equal);
                    give(node, dropped(over(opposite(empty), axes, Reduce {}), axes, arguments));
                } else if (order == 1.0) {
                    give(node, dropped(over(sizes, axes, Reduce {}), axes, arguments));
                } else {
                    const Held raised = over(mapped(sizes, Map { .function = Activation::Power, .first = static_cast<float>(order) }), axes, Reduce {});
                    give(node, dropped(mapped(raised, Map { .function = Activation::Power, .first = static_cast<float>(1.0 / order) }), axes, arguments));
                }
                return;
            }
            const Held squares = over(mapped(of, Map { .function = Activation::Power, .first = 2.0F }), axes, Reduce {});
            give(node, dropped(mapped(squares, Map { .function = Activation::Sqrt }), axes, arguments));
        }

        /** The largest or smallest values along an axis, and where they lie. */
        void top(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "sorted" });
            const bool largest = arguments.flag("largest", true);
            const auto keep = arguments.whole("k", 1);
            const Held of = live(input(arguments, "self"));
            const size_t axis = axis_of(arguments.whole("dim", -1), of.shape.size());
            if (keep < 1 || std::cmp_greater(keep, sort_most)) {
                throw Unsupported(std::format("it keeps {} values, and from 1 to {} are supported", keep, sort_most));
            }
            if (std::cmp_greater(keep, largest_most)) {
                for (const size_t result : { size_t { 0 }, size_t { 1 } }) {
                    if (is_read(node.results.at(result))) {
                        give(node, cut(sorted(of, axis, largest, result == 1), axis, 0, static_cast<uint64_t>(keep)), result);
                    } else {
                        unmade(node, result);
                    }
                }
                return;
            }
            const Rows rows = rows_along(largest ? of : mapped(of, Map { .scale = -1.0F }), axis);
            for (const size_t result : { size_t { 0 }, size_t { 1 } }) {
                if (!is_read(node.results.at(result))) {
                    unmade(node, result);
                    continue;
                }
                Held out = largest_of(rows, static_cast<uint64_t>(keep), result == 1);
                give(node, largest || result == 1 ? std::move(out) : mapped(out, Map { .scale = -1.0F }), result);
            }
        }

        /** grid_sample over planes and volumes. */
        void grid_sample(const ExportedNode& node, Arguments& arguments)
        {
            const size_t rank = input(arguments, "input").shape.size() == 5 ? 5 : 4;
            const Held of = whole_batch(live(input(arguments, "input")), rank);
            const Held places = whole_batch(live(input(arguments, "grid")), rank);
            const auto how = arguments.whole("interpolation_mode", 0);
            const auto edge = arguments.whole("padding_mode", 0);
            if (how < 0 || how > 2 || edge < 0 || edge > 2 || (how == 2 && rank == 5)) {
                throw Unsupported("it reads between elements, or past the edge, in a way that is not supported");
            }
            constexpr std::array edges { PadEdge::Value, PadEdge::Hold, PadEdge::Mirror };
            const GridSample layer { .nearest = how == 1, .cubic = how == 2, .aligned = arguments.flag("align_corners", false), .edge = edges[static_cast<size_t>(edge)] };
            Extents shape { of.shape[0], of.shape[1] };
            shape.insert(shape.end(), places.shape.begin() + 1, places.shape.end() - 1);
            shape[0].free = shape[0].free || places.shape[0].free;
            Held out = made(of, m_model.graph.add(layer, { shaped(of, of.shape), shaped(places, places.shape) }), shape);
            out.shape = std::move(shape);
            give(node, std::move(out));
        }

        /** How often one number goes into another, rounded down, or what is then left. */
        template <Arithmetic Op>
        void part_by(const ExportedNode& node, Arguments& arguments)
        {
            give(node, combined(input(arguments, "self"), operand(arguments, "other"), Op));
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
            const size_t axis = axis_of(arguments.whole("dim", -1), of.shape.size());
            if (const auto own = own_axis(of, axis)) {
                give(node, made(of, m_model.graph.add(Softmax { .axis = narrow(*own) }, { of.value }), of.lies));
            } else {
                give(node, along(of, axis, Softmax { .axis = 1 }));
            }
        }

        /** x less the logarithm of the sum of the exponentials, taken from the largest down so that a score far below the rest stays a number. */
        void log_softmax(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "self"));
            arguments.ignore({ "dtype" });
            const size_t axis = axis_of(arguments.whole("dim", -1), of.shape.size());
            const Held below = combined(of, reduced(of, axis, Reduce { .op = Portal::Graphics::KernelOp::Max }), Arithmetic::Subtract);
            const Held total = reduced(mapped(below, Map { .function = Activation::Exp }), axis, Reduce {});
            give(node, combined(below, mapped(total, Map { .function = Activation::Log }), Arithmetic::Subtract));
        }

        // ------------------------------------------------------------------
        // Spectra
        // ------------------------------------------------------------------

        /** What stft and istft are asked for. */
        struct Frames {
            uint64_t points {};
            uint64_t hop {};
            uint64_t bins {};
            /** Both halves of the spectrum, of which the second says what the first does for a real sound. */
            bool whole { false };
            double scale { 1.0 };
            std::vector<double> window {};
        };

        [[nodiscard]] Frames frames(Arguments& arguments)
        {
            Frames out;
            out.points = static_cast<uint64_t>(arguments.whole("n_fft", 0));
            constexpr uint64_t most = 4096;
            if (out.points < 2 || out.points > most) {
                throw Unsupported(std::format("it transforms {} points at once, and from 2 to {} are supported", out.points, most));
            }
            out.hop = static_cast<uint64_t>(arguments.whole("hop_length", static_cast<int64_t>(out.points / 4)));
            out.whole = !arguments.flag("onesided", true);
            out.bins = out.whole ? out.points : out.points / 2 + 1;
            if (arguments.flag("normalized", false)) {
                out.scale = 1.0 / std::sqrt(static_cast<double>(out.points));
            }
            const auto length = static_cast<uint64_t>(arguments.whole("win_length", static_cast<int64_t>(out.points)));
            const auto given = optional(arguments, "window");
            if ((given && !given->known) || length > out.points || out.hop == 0) {
                throw Unsupported("its window is computed while the model runs, or longer than its transform");
            }
            const auto window = given ? known_values(*given) : std::vector<float>(length, 1.0F);
            if (window.size() != length) {
                throw Unsupported("its window has another length than it says");
            }
            out.window.assign(out.points, 0.0);
            std::ranges::copy(window, out.window.begin() + static_cast<std::ptrdiff_t>((out.points - length) / 2));
            return out;
        }

        /**
         * The real rows and then the imaginary ones of a Fourier transform, [2 * bins, 1, points], each through the
         * window. A sine of whole half turns is written as 0, which keeps the phase of the first and last bin.
         */
        template <typename Weigh>
        [[nodiscard]] Weight waves(const Frames& of, Weigh weigh)
        {
            std::vector<double> scales(of.bins);
            for (uint64_t bin = 0; bin < of.bins; ++bin) {
                scales[bin] = weigh(bin);
            }
            auto values = fourier_rows(of.bins, of.points, of.window, scales);
            for (uint64_t at = of.bins * of.points; at < values.size(); ++at) {
                const uint64_t turned = (at / of.points - of.bins) * (at % of.points) % of.points;
                values[at] = 2 * turned % of.points == 0 ? 0.0F : -values[at];
            }
            return m_model.graph.weight(tensor_of(values, { 2 * of.bins, 1, of.points }));
        }

        /** A strided convolution with one wave for each part of each bin. */
        void stft(const ExportedNode& node, Arguments& arguments)
        {
            Held of = live(input(arguments, "self"));
            const Frames frame = frames(arguments);
            const bool complex = arguments.flag("return_complex", false);
            const bool alone = of.shape.size() == 1;
            of = with_unit(alone ? with_unit(std::move(of), 0) : std::move(of), 1);
            const Weight weights = waves(frame, [&](uint64_t) { return frame.scale; });
            const Conv1d layer { .c_in = 1, .c_out = narrow(2 * frame.bins), .kernel = narrow(frame.points), .stride = narrow(frame.hop) };
            const Held laid = arranged(of, counted(3));
            const Value value = m_model.graph.add(layer, { shaped(laid, laid.shape) }, { weights });

            const Extents given = shape_of(node.results.at(0));
            const Extent length { .size = given.at(alone ? 1 : 2).size, .free = of.shape[2].free };
            Held out = made(laid, value, { of.shape[0], { .size = 2 * frame.bins }, length });
            out.shape = { of.shape[0], { .size = frame.bins }, length, { .size = 2 } };
            out.order = { 0, 3, 1, 2 };
            out = alone ? without(std::move(out), 0) : std::move(out);
            if (complex) {
                give_complex(node, std::move(out));
            } else {
                give(node, std::move(out));
            }
        }

        /** The way back: each frame spread out again by a transposed convolution, over what the windows add up to. */
        void istft(const ExportedNode& node, Arguments& arguments)
        {
            auto of = parts(arguments, "self");
            if (!of || arguments.flag("return_complex", false)) {
                throw Unsupported("it does not go from complex numbers to real ones");
            }
            const Frames frame = frames(arguments);
            const auto trimmed = arguments.flag("center", true) ? frame.points / 2 : 0;
            const auto length = arguments.whole("length", 0);
            const bool alone = of->shape.size() == 3;
            Held spectrum = alone ? with_unit(std::move(*of), 0) : std::move(*of);
            if (spectrum.shape.size() != 4 || spectrum.shape[1].size != frame.bins) {
                throw Unsupported("it is given another number of bins than its transform has");
            }
            const Extent steps = spectrum.shape[2];
            spectrum = arranged(spectrum, { 0, 3, 1, 2 });
            const Value halves = shaped(spectrum, { spectrum.shape[0], { .size = 2 * frame.bins }, steps });

            const double each = 1.0 / (static_cast<double>(frame.points) * frame.scale);
            const Weight weights = waves(frame, [&](uint64_t bin) { return frame.whole || bin == 0 || 2 * bin == frame.points ? each : 2.0 * each; });
            ConvTranspose layer { .c_in = narrow(2 * frame.bins), .c_out = 1, .width = { .kernel = narrow(frame.points), .stride = narrow(frame.hop), .pad = narrow(trimmed) } };
            const Extent samples { .size = conv_transpose_length(layer.width, narrow(steps.size)), .free = steps.free };
            Held sound = made(spectrum, m_model.graph.add(layer, { halves }, { weights }), { spectrum.shape[0], { .size = 1 }, samples });
            sound.shape = { spectrum.shape[0], { .size = 1 }, samples };
            sound.order = counted(3);

            std::vector<float> squares;
            std::ranges::transform(frame.window, std::back_inserter(squares), [](double value) { return static_cast<float>(value * value); });
            const Held ones = live(widened(mapped(positions(spectrum, 2), Map { .scale = 0.0F, .shift = 1.0F }), 3));
            layer.c_in = 1;
            Held windows = made(ones, m_model.graph.add(layer, { shaped(ones, ones.shape) }, { m_model.graph.weight(tensor_of(squares, { 1, 1, frame.points })) }), { { .size = 1 }, { .size = 1 }, samples });
            windows.shape = windows.lies;
            windows.order = counted(3);
            Held out = without(combined(sound, windows, Arithmetic::Divide), 1);

            if (length != 0) {
                if (samples.free || static_cast<uint64_t>(length) > samples.size) {
                    throw Unsupported("the length it is asked for is not one its frames reach, or the frames may vary");
                }
                out = cut(out, 1, 0, static_cast<uint64_t>(length) == samples.size ? 0 : static_cast<uint64_t>(length));
            }
            give(node, alone ? without(std::move(out), 0) : std::move(out));
        }

        /** A window made in forward. One that repeats is one longer without its last value. */
        template <std::vector<double> (*Make)(size_t)>
        void taper(const ExportedNode& node, Arguments& arguments)
        {
            arguments.ignore({ "dtype", "layout", "device", "pin_memory" });
            const auto length = static_cast<size_t>(arguments.whole("window_length", 0));
            if (length < 2) {
                throw Unsupported("its window has fewer than 2 values");
            }
            auto values = Make(arguments.flag("periodic", true) ? length + 1 : length);
            values.resize(length);
            give(node, known({ { .size = length } }, std::vector<float>(values.begin(), values.end())));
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

        void rms_norm(const ExportedNode& node, Arguments& arguments)
        {
            const Held of = live(input(arguments, "input"));
            const auto* over = arguments.as<std::vector<ExportedInt>>("normalized_shape");
            if (!over || over->size() != 1) {
                throw Unsupported("it normalises over more than one axis");
            }
            const size_t axis = of.shape.size() - 1;
            const Held normal = along(of, axis, Normalize { .axis = 1, .epsilon = static_cast<float>(arguments.number("eps", std::numeric_limits<float>::epsilon())), .affine = NormAffine::None, .centred = false });
            const auto scale = optional(arguments, "weight");
            give(node, scale ? with_known(normal, *scale, 1.0F, false) : normal);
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
            std::vector<float> scale(channels, 1.0F);
            std::vector<float> shift(channels, 0.0F);
            fold_batch_norm(scale, shift, numbers_or(arguments, "weight", channels, 1.0F), numbers_or(arguments, "bias", channels, 0.0F),
                numbers_or(arguments, "running_mean", channels, 0.0F), numbers_or(arguments, "running_var", channels, 1.0F), static_cast<float>(epsilon));
            give(node, per_index(of, 1, scale, shift));
        }

        void attention(const ExportedNode& node, Arguments& arguments)
        {
            const Held q = live(input(arguments, "query"));
            const Held k = live(input(arguments, "key"));
            const Held v = live(input(arguments, "value"));
            const auto mask = optional(arguments, "attn_mask");
            const bool causal = arguments.flag("is_causal", false);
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
            Value scores = m_model.graph.add(AttentionScores { .heads = narrow(heads.size), .scale = static_cast<float>(scale), .causal = causal }, { flat(q), flat(k) });
            if (mask) {
                const Extents lies { joined(q.shape, 0, rank > 2 ? rank - 3 : 0), heads, q.shape[rank - 2], k.shape[rank - 2] };
                scores = masked(made({ .shape = lies, .order = counted(4) }, scores, lies), mask_values(*mask, arguments), rank);
            }
            const Value weights = m_model.graph.add(Softmax { .axis = 3 }, { scores });
            const Value out = m_model.graph.add(AttentionMix {}, { weights, flat(v) });
            Held result = made(q, out, { joined(q.shape, 0, rank > 2 ? rank - 3 : 0), { .size = heads.size * v.shape[rank - 1].size }, q.shape[rank - 2] });
            result.order = order;
            result.shape[rank - 1] = v.shape[rank - 1];
            give(node, std::move(result));
        }

        /** What a mask adds to the scores. One of true and false adds nothing where it is true and hides where it is not. */
        [[nodiscard]] Held mask_values(const Held& mask, Arguments& arguments)
        {
            if (!is_truth(arguments.as<ExportedName>("attn_mask")->name)) {
                return mask;
            }
            if (!mask.known) {
                const Held shown = mapped(mask, Map { .scale = 0.0F });
                return combined(shown, opposite(mask), Arithmetic::Fill, -std::numeric_limits<float>::infinity());
            }
            auto values = known_values(mask);
            std::ranges::for_each(values, [](float& value) { value = value != 0.0F ? 0.0F : -std::numeric_limits<float>::infinity(); });
            return known(mask.shape, std::move(values));
        }

        /** Scores [batch, heads, queries, keys] with a mask added, whose axes are those of the attention's own tensors. */
        [[nodiscard]] Value masked(const Held& scores, Held mask, size_t rank)
        {
            if (mask.shape.size() > rank || (rank > 4 && std::ranges::any_of(mask.shape | std::views::take(mask.shape.size() - std::min<size_t>(mask.shape.size(), 2)), [](const Extent& extent) { return !is_unit(extent); }))) {
                throw Unsupported("its mask has axes of its own ahead of its queries and keys");
            }
            if (rank == 3 && mask.shape.size() == 3) {
                mask = with_unit(std::move(mask), 1);
            }
            while (mask.shape.size() > 4) {
                mask = without(std::move(mask), 0);
            }
            const Held out = arranged(combined(scores, mask, Arithmetic::Add), counted(4));
            if (sizes_of(out.shape) != sizes_of(scores.shape)) {
                throw Unsupported("its mask does not fit its queries and keys");
            }
            return shaped(out, scores.shape);
        }

        /** An LSTM, a GRU or a plain recurrent network of any number of layers, one way or both. */
        template <typename Cell, bool Rectified = false>
        void recurrent(const ExportedNode& node, Arguments& arguments)
        {
            constexpr bool is_lstm = std::same_as<Cell, Lstm>;
            constexpr bool is_plain = std::same_as<Cell, Rnn>;
            constexpr uint64_t gates = is_lstm ? 4 : (is_plain ? 1 : 3);
            constexpr uint64_t kept = is_lstm ? 2 : 1;
            const Held of = live(input(arguments, "input"));
            const auto* params = arguments.as<std::vector<ExportedName>>("params");
            arguments.ignore({ "dropout" });
            if (arguments.flag("train", false)) {
                throw Unsupported("the model was exported while training; call eval() before exporting it");
            }
            const auto layers = static_cast<size_t>(arguments.whole("num_layers", 1));
            const size_t ways = arguments.flag("bidirectional", false) ? 2 : 1;
            const size_t biased = arguments.flag("has_biases", true) ? 4 : 2;
            const size_t each = is_lstm && params && params->size() == layers * ways * (biased + 1) ? biased + 1 : biased;
            const bool projects = each != biased;
            if (!params || params->size() != layers * ways * each) {
                throw Unsupported("its weights are of a kind that is not supported");
            }
            const size_t time = arguments.flag("batch_first", false) ? 1 : 0;
            if (of.shape.size() != 3) {
                throw Unsupported("its input has no batch axis");
            }
            if (of.shape[1 - time].free && m_state == InferenceGraph::StateUse::Carried) {
                throw Unsupported("how many sequences it runs may vary, so no state can be carried from run to run");
            }
            const Extent batch = of.shape[1 - time];
            const bool varies = batch.free;
            const Extent steps = of.shape[time];
            const Order order { 1 - time, time, 2 };

            std::vector<Held> starts;
            if constexpr (is_lstm) {
                std::ranges::transform(*arguments.as<std::vector<ExportedName>>("hx"), std::back_inserter(starts), [&](const ExportedName& name) { return held(name.name); });
            } else {
                starts.push_back(input(arguments, "hx"));
            }
            const bool from_zero = std::ranges::all_of(starts, [&](const Held& start) {
                return start.known && std::ranges::all_of(known_values(start), [](float value) { return value == 0.0F; });
            });
            if (m_state == InferenceGraph::StateUse::Carried && (ways == 2 || (!from_zero && std::ranges::any_of(starts, [](const Held& start) { return start.known.has_value(); })))) {
                throw Unsupported(ways == 2 ? "it reads its sequence backwards too, so its state cannot be carried from run to run"
                                            : "it starts every run from a state of its own, so none can be carried from run to run");
            }

            Extents lies { batch, steps, of.shape[2] };
            Value value = shaped(arranged(of, order), lies);
            std::vector<InferenceGraph::State> states;
            uint64_t projected = 0;
            for (size_t layer = 0; layer < layers; ++layer) {
                std::vector<Value> both;
                uint64_t hidden = 0;
                uint64_t wide = 0;
                for (size_t way = 0; way < ways; ++way) {
                    const size_t index = layer * ways + way;
                    const Held first = held(params->at(index * each).name);
                    const auto sizes = sizes_of(first.shape);
                    hidden = sizes.at(0) / gates;
                    if (hidden > recurrent_max_hidden) {
                        throw Unsupported(std::format("its state is {} wide, and up to {} is supported", hidden, recurrent_max_hidden));
                    }
                    wide = projects ? sizes_of(held(params->at(index * each + biased).name).shape).at(0) : hidden;
                    std::vector<Weight> weights { weight(first, sizes), weight(held(params->at(index * each + 1).name), { gates * hidden, wide }) };
                    for (size_t bias = 2; bias < biased; ++bias) {
                        weights.push_back(weight(held(params->at(index * each + bias).name), { gates * hidden }));
                    }
                    if (projects) {
                        weights.push_back(weight(held(params->at(index * each + biased).name), { wide, hidden }));
                    }
                    std::vector<Value> from { value };
                    if (!from_zero) {
                        from.push_back(start_of(starts, index, batch, hidden));
                    }
                    states.push_back(m_model.graph.state({ varies ? 0 : batch.size, kept, hidden }, varies ? InferenceGraph::StateUse::Fresh : (from_zero ? m_state : InferenceGraph::StateUse::Carried)));
                    Cell cell { .hidden = narrow(hidden), .width = narrow(sizes.at(1)), .reverse = way == 1 };
                    if constexpr (is_plain) {
                        cell.relu = Rectified;
                    }
                    if constexpr (is_lstm) {
                        cell.projected = projects ? narrow(wide) : 0;
                    }
                    both.push_back(m_model.graph.add(cell, std::move(from), std::move(weights), { states.back() }));
                }
                lies[2] = { .size = ways * wide };
                projected = projects ? wide : 0;
                value = ways == 1 ? both.front() : m_model.graph.add(Concat { .axis = 2 }, both);
            }
            Held out = made(of, value, lies);
            out.order = order;
            out.shape[2] = lies[2];
            give(node, std::move(out));
            for (size_t i = 1; i < node.results.size(); ++i) {
                if (is_read(node.results[i])) {
                    give(node, last_of(states, i - 1, batch, i == 1 ? projected : 0), i);
                }
            }
        }

        /** The state one direction of one layer starts from, [batch, vectors, hidden], out of [layers and ways, batch, hidden] for each vector. */
        [[nodiscard]] Value start_of(const std::vector<Held>& starts, size_t index, const Extent& batch, uint64_t hidden)
        {
            std::vector<Value> vectors;
            for (const Held& start : starts) {
                const Held one = live(cut(start, 0, index, start.shape.at(0).size == 1 ? 0 : 1));
                const uint64_t wide = start.shape.at(2).size;
                const Value vector = shaped(arranged(one, { 1, 0, 2 }), { batch, { .size = 1 }, { .size = wide } });
                vectors.push_back(wide == hidden ? vector : m_model.graph.add(Pad { .axis = 2, .after = narrow(hidden - wide) }, { vector }));
            }
            return vectors.size() == 1 ? vectors.front() : m_model.graph.add(Concat { .axis = 1 }, vectors);
        }

        /** One vector of every state after the run, as [states, batch, hidden], or of the first projected floats of each. */
        [[nodiscard]] Held last_of(const std::vector<InferenceGraph::State>& states, size_t vector, const Extent& batch, uint64_t projected)
        {
            std::vector<Value> lasts;
            Extents lies { batch, { .size = states.size() }, {} };
            for (const auto state : states) {
                const auto& kept = m_model.graph.states().at(state.index);
                lies[2] = { .size = kept.at(2) };
                const Value whole = m_model.graph.add(Recall {}, {}, {}, { state });
                lasts.push_back(kept.at(1) == 1 ? whole : m_model.graph.add(Slice { .axis = 1, .first = narrow(vector), .count = 1 }, { whole }));
            }
            Value value = lasts.size() == 1 ? lasts.front() : m_model.graph.add(Concat { .axis = 1 }, lasts);
            if (projected != 0) {
                value = m_model.graph.add(Slice { .axis = 2, .count = narrow(projected) }, { value });
                lies[2] = { .size = projected };
            }
            const Extents shape { lies[1], lies[0], lies[2] };
            return made({ .shape = shape, .order = { 1, 0, 2 } }, value, lies);
        }

        /** Whether a later step or the caller reads a result. */
        [[nodiscard]] bool is_read(const std::string& name) const
        {
            const auto names = [&](const ExportedName& other) { return other.name == name; };
            return std::ranges::contains(m_program.outputs, name) || std::ranges::any_of(m_program.nodes, [&](const ExportedNode& node) {
                return std::ranges::any_of(node.arguments, [&](const auto& argument) {
                    const auto* one = std::get_if<ExportedName>(&argument.second);
                    const auto* many = std::get_if<std::vector<ExportedName>>(&argument.second);
                    return (one && names(*one)) || (many && std::ranges::any_of(*many, names));
                });
            });
        }

        /** Rows of a table picked by number, the width of the table ahead of the axes of the numbers. */
        void embedding(const ExportedNode& node, Arguments& arguments)
        {
            const Held table = input(arguments, "weight");
            const Held picks = live(input(arguments, "indices"));
            arguments.ignore({ "padding_idx", "scale_grad_by_freq", "sparse" });
            const auto sizes = sizes_of(table.shape);
            Extents lies = picks.lies;
            lies.insert(lies.begin(), Extent { .size = sizes.at(1) });
            Held out = made(picks, m_model.graph.add(Lookup { .rows = narrow(sizes[0]), .width = narrow(sizes[1]) }, { picks.value }, { weight(table, sizes) }), std::move(lies));
            out.order.insert(out.order.begin(), picks.shape.size());
            out.shape.push_back({ .size = sizes[1] });
            give(node, std::move(out));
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
                { "lift_fresh_copy.default", &T::pass },
                { "detach.default", &T::pass },
                { "detach_.default", &T::pass },
                { "sym_size.int", &T::size },
                { "transpose.int", &T::transpose },
                { "t.default", &T::swap_two },
                { "numpy_T.default", &T::turn_around },
                { "permute.default", &T::permute },
                { "movedim.int", &T::move_axes },
                { "movedim.intlist", &T::move_axes },
                { "view.default", &T::view },
                { "reshape.default", &T::view },
                { "flatten.using_ints", &T::reshape },
                { "unflatten.int", &T::reshape },
                { "unsqueeze.default", &T::reshape },
                { "squeeze.default", &T::reshape },
                { "squeeze.dim", &T::reshape },
                { "squeeze.dims", &T::reshape },
                { "expand.default", &T::expand },
                { "expand_as.default", &T::expand },
                { "select.int", &T::select },
                { "slice.Tensor", &T::slice },
                { "slice_scatter.default", &T::slice_scatter },
                { "chunk.default", &T::split },
                { "split.Tensor", &T::split },
                { "split_with_sizes.default", &T::split },
                { "unbind.int", &T::unbind },
                { "broadcast_tensors.default", &T::broadcast },
                { "diff.default", &T::difference },
                { "unfold.default", &T::windowed },
                { "cat.default", &T::join },
                { "concat.default", &T::join },
                { "concatenate.default", &T::join },
                { "stack.default", &T::stack },
                { "meshgrid.default", &T::meshgrid },
                { "meshgrid.indexing", &T::meshgrid },
                { "relu.default", &T::activate<Activation::Relu> },
                { "relu_.default", &T::in_place<&T::activate<Activation::Relu>> },
                { "sigmoid.default", &T::activate<Activation::Sigmoid> },
                { "sigmoid_.default", &T::in_place<&T::activate<Activation::Sigmoid>> },
                { "gelu.default", &T::activate<Activation::Gelu> },
                { "log.default", &T::activate<Activation::Log> },
                { "log10.default", &T::log_ten },
                { "log2.default", &T::log_two },
                { "log1p.default", &T::log_next },
                { "exp.default", &T::activate<Activation::Exp> },
                { "tanh.default", &T::activate<Activation::Tanh> },
                { "tanh_.default", &T::in_place<&T::activate<Activation::Tanh>> },
                { "silu.default", &T::activate<Activation::Silu> },
                { "silu_.default", &T::in_place<&T::activate<Activation::Silu>> },
                { "hardswish.default", &T::activate<Activation::Hardswish> },
                { "hardswish_.default", &T::in_place<&T::activate<Activation::Hardswish>> },
                { "hardsigmoid.default", &T::hardsigmoid },
                { "hardsigmoid_.default", &T::in_place<&T::hardsigmoid> },
                { "relu6.default", &T::relu6 },
                { "relu6_.default", &T::in_place<&T::relu6> },
                { "hardtanh.default", &T::hardtanh },
                { "hardtanh_.default", &T::in_place<&T::hardtanh> },
                { "elu.default", &T::elu },
                { "elu_.default", &T::in_place<&T::elu> },
                { "leaky_relu.default", &T::leaky_relu },
                { "leaky_relu_.default", &T::in_place<&T::leaky_relu> },
                { "selu.default", &T::selu },
                { "selu_.default", &T::in_place<&T::selu> },
                { "mish.default", &T::mish },
                { "mish_.default", &T::in_place<&T::mish> },
                { "log_sigmoid.default", &T::log_sigmoid },
                { "sin.default", &T::activate<Activation::Sin> },
                { "sin_.default", &T::in_place<&T::activate<Activation::Sin>> },
                { "cos.default", &T::activate<Activation::Cos> },
                { "cos_.default", &T::in_place<&T::activate<Activation::Cos>> },
                { "erf.default", &T::activate<Activation::Erf> },
                { "erf_.default", &T::in_place<&T::activate<Activation::Erf>> },
                { "floor.default", &T::activate<Activation::Floor> },
                { "ceil.default", &T::activate<Activation::Ceil> },
                { "round.default", &T::activate<Activation::Round> },
                { "trunc.default", &T::activate<Activation::Truncate> },
                { "sign.default", &T::activate<Activation::Sign> },
                { "tan.default", &T::activate<Activation::Tan> },
                { "asin.default", &T::activate<Activation::Asin> },
                { "acos.default", &T::activate<Activation::Acos> },
                { "atan.default", &T::activate<Activation::Atan> },
                { "sinh.default", &T::activate<Activation::Sinh> },
                { "cosh.default", &T::activate<Activation::Cosh> },
                { "expm1.default", &T::activate<Activation::Expm1> },
                { "isnan.default", &T::activate<Activation::IsNan> },
                { "isinf.default", &T::activate<Activation::IsInfinite> },
                { "atan2.default", &T::choose<Arithmetic::Angle> },
                { "softplus.default", &T::softplus },
                { "prelu.default", &T::prelu },
                { "glu.default", &T::glu },
                { "abs.default", &T::absolute },
                { "real.default", &T::one_part<0> },
                { "imag.default", &T::one_part<1> },
                { "angle.default", &T::angle },
                { "view_as_real.default", &T::as_real },
                { "view_as_complex.default", &T::as_complex },
                { "_conj.default", &T::conjugate },
                { "fft_rfft.default", &T::fourier<Turn::ToBins, 1> },
                { "fft_irfft.default", &T::fourier<Turn::FromBins, 1> },
                { "fft_fft.default", &T::fourier<Turn::Forward, 1> },
                { "fft_ifft.default", &T::fourier<Turn::Backward, 1> },
                { "fft_rfft2.default", &T::fourier<Turn::ToBins, 2> },
                { "fft_irfft2.default", &T::fourier<Turn::FromBins, 2> },
                { "fft_fft2.default", &T::fourier<Turn::Forward, 2> },
                { "fft_ifft2.default", &T::fourier<Turn::Backward, 2> },
                { "fft_rfftn.default", &T::fourier<Turn::ToBins, 0> },
                { "fft_irfftn.default", &T::fourier<Turn::FromBins, 0> },
                { "fft_fftn.default", &T::fourier<Turn::Forward, 0> },
                { "fft_ifftn.default", &T::fourier<Turn::Backward, 0> },
                { "fft_fftshift.default", &T::centred<false> },
                { "fft_ifftshift.default", &T::centred<true> },
                { "stft.default", &T::stft },
                { "istft.default", &T::istft },
                { "hann_window.default", &T::taper<&Kinesis::Discrete::hann> },
                { "hann_window.periodic", &T::taper<&Kinesis::Discrete::hann> },
                { "hamming_window.default", &T::taper<&Kinesis::Discrete::hamming> },
                { "hamming_window.periodic", &T::taper<&Kinesis::Discrete::hamming> },
                { "sqrt.default", &T::activate<Activation::Sqrt> },
                { "rsqrt.default", &T::inverse_root },
                { "square.default", &T::whole_power<2> },
                { "reciprocal.default", &T::whole_power<-1> },
                { "pow.Tensor_Scalar", &T::power },
                { "pow.Scalar", &T::power_of },
                { "fmod.Scalar", &T::rest_of },
                { "fmod.Tensor", &T::rest_of },
                { "neg.default", &T::negate },
                { "clamp.default", &T::clamp },
                { "clamp_.default", &T::in_place<&T::clamp> },
                { "clamp_min.default", &T::clamp },
                { "clamp_max.default", &T::clamp },
                { "add.Tensor", &T::add<1> },
                { "add_.Tensor", &T::in_place<&T::add<1>> },
                { "sub.Tensor", &T::add<-1> },
                { "sub_.Tensor", &T::in_place<&T::add<-1>> },
                { "rsub.Scalar", &T::subtract_from },
                { "mul.Tensor", &T::multiply },
                { "mul_.Tensor", &T::in_place<&T::multiply> },
                { "div.Tensor", &T::divide },
                { "div_.Tensor", &T::in_place<&T::divide> },
                { "floor_divide.default", &T::part_by<Arithmetic::FloorDivide> },
                { "floor_divide.Scalar", &T::part_by<Arithmetic::FloorDivide> },
                { "remainder.Scalar", &T::part_by<Arithmetic::Remainder> },
                { "remainder.Tensor", &T::part_by<Arithmetic::Remainder> },
                { "maximum.default", &T::choose<Arithmetic::Larger> },
                { "minimum.default", &T::choose<Arithmetic::Smaller> },
                { "pad.default", &T::pad },
                { "embedding.default", &T::embedding },
                { "linear.default", &T::linear },
                { "conv1d.default", &T::conv1d },
                { "conv2d.default", &T::conv2d },
                { "conv1d.padding", &T::conv1d },
                { "conv2d.padding", &T::conv2d },
                { "conv3d.padding", &T::conv3d },
                { "conv_transpose1d.default", &T::conv_transpose<1> },
                { "conv_transpose2d.input", &T::conv_transpose<2> },
                { "conv_transpose3d.input", &T::conv_transpose<3> },
                { "conv3d.default", &T::conv3d },
                { "max_pool1d.default", &T::pool<1, false> },
                { "max_pool2d.default", &T::max_pool },
                { "max_pool3d.default", &T::pool<3, false> },
                { "avg_pool1d.default", &T::pool<1, true> },
                { "avg_pool2d.default", &T::pool<2, true> },
                { "avg_pool3d.default", &T::pool<3, true> },
                { "upsample_linear1d.vec", &T::resize<Between::Linear, 1> },
                { "upsample_nearest1d.vec", &T::resize<Between::Nearest, 1> },
                { "upsample_bilinear2d.vec", &T::resize<Between::Linear, 2> },
                { "upsample_nearest2d.vec", &T::resize<Between::Nearest, 2> },
                { "upsample_trilinear3d.vec", &T::resize<Between::Linear, 3> },
                { "upsample_nearest3d.vec", &T::resize<Between::Nearest, 3> },
                { "upsample_bicubic2d.vec", &T::resize<Between::Cubic, 2> },
                { "mean.dim", &T::mean },
                { "mean.default", &T::mean },
                { "adaptive_avg_pool1d.default", &T::average_all<1> },
                { "adaptive_avg_pool2d.default", &T::average_all<2> },
                { "adaptive_avg_pool3d.default", &T::average_all<3> },
                { "log_softmax.int", &T::log_softmax },
                { "softmax.int", &T::softmax },
                { "layer_norm.default", &T::layer_norm },
                { "rms_norm.default", &T::rms_norm },
                { "group_norm.default", &T::group_norm },
                { "batch_norm.default", &T::batch_norm },
                { "_native_batch_norm_legit_no_training.default", &T::batch_norm },
                { "scaled_dot_product_attention.default", &T::attention },
                { "matmul.default", &T::matmul },
                { "bmm.default", &T::matmul },
                { "einsum.default", &T::einsum },
                { "mm.default", &T::matmul },
                { "addmm.default", &T::add_product },
                { "outer.default", &T::outer },
                { "cdist.default", &T::distances },
                { "mse_loss.default", &T::squared_error },
                { "sum.default", &T::gather<Portal::Graphics::KernelOp::Sum> },
                { "sum.dim_IntList", &T::gather<Portal::Graphics::KernelOp::Sum> },
                { "cumsum.default", &T::scan<Portal::Graphics::KernelOp::Sum> },
                { "cumprod.default", &T::scan<Portal::Graphics::KernelOp::Multiply> },
                { "cummax.default", &T::scan<Portal::Graphics::KernelOp::Max> },
                { "cummin.default", &T::scan<Portal::Graphics::KernelOp::Min> },
                { "linalg_vector_norm.default", &T::length_over },
                { "topk.default", &T::top },
                { "sort.default", &T::sort<false> },
                { "sort.stable", &T::sort<false> },
                { "argsort.default", &T::sort<true> },
                { "argsort.stable", &T::sort<true> },
                { "gather.default", &T::gather_places },
                { "index_select.default", &T::index_select_any },
                { "index.Tensor", &T::index_any },
                { "masked_select.default", &T::masked_select },
                { "nonzero.default", &T::nonzero<false> },
                { "nonzero_numpy.default", &T::nonzero<true> },
                { "where.default", &T::nonzero<true> },
                { "scatter.src", &T::scatter<> },
                { "scatter_.src", &T::in_place<&T::scatter<>> },
                { "scatter.value", &T::scatter<> },
                { "scatter_.value", &T::in_place<&T::scatter<>> },
                { "scatter.reduce", &T::scatter<> },
                { "scatter.value_reduce", &T::scatter<> },
                { "scatter_add.default", &T::scatter<true> },
                { "scatter_add_.default", &T::in_place<&T::scatter<true>> },
                { "scatter_reduce.two", &T::scatter<> },
                { "scatter_reduce_.two", &T::in_place<&T::scatter<>> },
                { "index_add.default", &T::index_lines<true> },
                { "index_add_.default", &T::in_place<&T::index_lines<true>> },
                { "index_copy.default", &T::index_lines<false> },
                { "index_copy_.default", &T::in_place<&T::index_lines<false>> },
                { "index_fill.int_Scalar", &T::index_lines<false> },
                { "index_fill.int_Tensor", &T::index_lines<false> },
                { "index_fill_.int_Scalar", &T::in_place<&T::index_lines<false>> },
                { "index_put.default", &T::index_put },
                { "index_put_.default", &T::in_place<&T::index_put> },
                { "one_hot.default", &T::one_hot },
                { "zeros_like.default", &T::like_of<0> },
                { "ones_like.default", &T::like_of<1> },
                { "full_like.default", &T::full_like },
                { "_operator.ge", &T::check_only },
                { "_operator.le", &T::check_only },
                { "_operator.gt", &T::check_only },
                { "_operator.lt", &T::check_only },
                { "_assert_scalar.default", &T::check_only },
                { "repeat.default", &T::repeat },
                { "tile.default", &T::repeat },
                { "repeat_interleave.self_int", &T::repeat_each },
                { "flip.default", &T::flip },
                { "roll.default", &T::roll },
                { "argmax.default", &T::place_of_one<true> },
                { "argmin.default", &T::place_of_one<false> },
                { "grid_sampler.default", &T::grid_sample },
                { "std.default", &T::variance<true> },
                { "std.dim", &T::variance<true> },
                { "std.correction", &T::variance<true> },
                { "var.default", &T::variance<false> },
                { "var.dim", &T::variance<false> },
                { "var.correction", &T::variance<false> },
                { "amax.default", &T::gather<Portal::Graphics::KernelOp::Max> },
                { "max.default", &T::gather<Portal::Graphics::KernelOp::Max> },
                { "max.dim", &T::gather<Portal::Graphics::KernelOp::Max> },
                { "max.other", &T::choose<Arithmetic::Larger> },
                { "min.default", &T::gather<Portal::Graphics::KernelOp::Min> },
                { "min.dim", &T::gather<Portal::Graphics::KernelOp::Min> },
                { "min.other", &T::choose<Arithmetic::Smaller> },
                { "amin.default", &T::gather<Portal::Graphics::KernelOp::Min> },
                { "any.default", &T::judge<Portal::Graphics::KernelOp::Max> },
                { "any.dim", &T::judge<Portal::Graphics::KernelOp::Max> },
                { "any.dims", &T::judge<Portal::Graphics::KernelOp::Max> },
                { "all.default", &T::judge<Portal::Graphics::KernelOp::Min> },
                { "all.dim", &T::judge<Portal::Graphics::KernelOp::Min> },
                { "all.dims", &T::judge<Portal::Graphics::KernelOp::Min> },
                { "prod.default", &T::multiply_over },
                { "prod.dim_int", &T::multiply_over },
                { "eq.Scalar", &T::compare<Arithmetic::Equal> },
                { "eq.Tensor", &T::compare<Arithmetic::Equal> },
                { "ne.Scalar", &T::compare<Arithmetic::Equal, false, true> },
                { "ne.Tensor", &T::compare<Arithmetic::Equal, false, true> },
                { "gt.Scalar", &T::compare<Arithmetic::Greater> },
                { "gt.Tensor", &T::compare<Arithmetic::Greater> },
                { "ge.Scalar", &T::compare<Arithmetic::AtLeast> },
                { "ge.Tensor", &T::compare<Arithmetic::AtLeast> },
                { "lt.Scalar", &T::compare<Arithmetic::Greater, true> },
                { "lt.Tensor", &T::compare<Arithmetic::Greater, true> },
                { "le.Scalar", &T::compare<Arithmetic::AtLeast, true> },
                { "le.Tensor", &T::compare<Arithmetic::AtLeast, true> },
                { "logical_not.default", &T::is_zero },
                { "bitwise_not.default", &T::not_truth },
                { "logical_and.default", &T::join_truths<Arithmetic::Multiply> },
                { "bitwise_and.Tensor", &T::join_truths<Arithmetic::Multiply> },
                { "__and__.Tensor", &T::join_truths<Arithmetic::Multiply> },
                { "logical_or.default", &T::join_truths<Arithmetic::Larger> },
                { "bitwise_or.Tensor", &T::join_truths<Arithmetic::Larger> },
                { "__or__.Tensor", &T::join_truths<Arithmetic::Larger> },
                { "logical_xor.default", &T::differ },
                { "masked_fill.Scalar", &T::masked_fill },
                { "masked_fill.Tensor", &T::masked_fill },
                { "masked_fill_.Scalar", &T::in_place<&T::masked_fill> },
                { "where.self", &T::where },
                { "where.ScalarOther", &T::where },
                { "where.ScalarSelf", &T::where },
                { "where.Scalar", &T::where },
                { "to.dtype", &T::convert },
                { "to.device", &T::convert },
                { "to.dtype_layout", &T::convert },
                { "_to_copy.default", &T::convert },
                { "type_as.default", &T::convert },
                { "_assert_tensor_metadata.default", &T::check_only },
                { "_operator.add", &T::sized_together },
                { "_operator.sub", &T::sized },
                { "_operator.mul", &T::sized_times },
                { "_operator.floordiv", &T::sized },
                { "zeros.default", &T::full_of<0> },
                { "ones.default", &T::full_of<1> },
                { "full.default", &T::full },
                { "new_ones.default", &T::full_of<1> },
                { "new_zeros.default", &T::full_of<0> },
                { "new_full.default", &T::full },
                { "empty.memory_format", &T::full_of<0> },
                { "empty_like.default", &T::like_of<0> },
                { "fill_.Scalar", &T::in_place<&T::fill_over> },
                { "fill_.Tensor", &T::in_place<&T::fill_over> },
                { "zero_.default", &T::in_place<&T::fill_over> },
                { "copy_.default", &T::in_place<&T::copy_over> },
                { "linspace.default", &T::linspace },
                { "arange.default", &T::arange },
                { "arange.start", &T::arange },
                { "arange.start_step", &T::arange },
                { "tril.default", &T::triangle<false> },
                { "triu.default", &T::triangle<true> },
                { "lstm.input", &T::recurrent<Lstm> },
                { "gru.input", &T::recurrent<Gru> },
                { "rnn_tanh.input", &T::recurrent<Rnn> },
                { "rnn_relu.input", &T::recurrent<Rnn, true> },
                { "_weight_norm.default", &T::weight_norm },
            };
            return all;
        }

        const ExportedProgram& m_program;
        const StoredTensor& m_stored;
        InferenceGraph::StateUse m_state;
        bool m_any_length;
        bool m_wrote_length { false };
        ExportedModel m_model;
        std::unordered_map<std::string, Held> m_held;
        std::unordered_map<std::string, Length> m_sizes;
        /** Lengths that are two others added. */
        std::unordered_map<std::string, std::vector<Length>> m_sums;
        /** The most there can be of what the file names after values. */
        std::unordered_map<std::string, Extent> m_most;
        std::unordered_map<std::string, Weight> m_weights;
        /** How often each tensor is read, by a step or as a result. */
        std::unordered_map<std::string, size_t> m_uses;
        /** The place of the last call that reads each tensor, past the last of all for a result of the model, and of the call at hand. */
        std::unordered_map<std::string, size_t> m_last_read;
        size_t m_at { 0 };
        /** The tensors that share the memory of another, and their names in the order they were made. */
        std::unordered_map<std::string, View> m_views;
        std::vector<std::string> m_viewed;
        /** The names of what the results of the model depend on. */
        std::unordered_set<std::string> m_needed;
        /** The layers that end with a call and are asked for, and each tensor they give. */
        std::unordered_map<size_t, std::vector<std::pair<std::string, std::string>>> m_inside;
        /** Why a layer that is asked for cannot be had. */
        std::string m_not_inside;
        /** The call that made each tensor. */
        std::unordered_map<std::string, const ExportedNode*> m_makers;
        /** The tensor each one lies in the memory of, for those that are or may be views. */
        std::unordered_map<std::string, std::string> m_lies_in;
        /** The tensors that a call writes over, themselves or through a view. */
        std::unordered_set<std::string> m_overwritten;
        /** Whole numbers of the graph that a step was given as a tensor. */
        std::unordered_map<std::string, Held> m_numbers;
        /** The stored tensors the model writes over, and the state each is kept in. */
        std::unordered_map<std::string, InferenceGraph::State> m_written;
        std::unordered_map<std::string, std::shared_ptr<const Kakshya::TensorData>> m_loaded;
    };

}

std::expected<ExportedModel, std::string> translate_exported(
    const IO::ExportedProgram& program, const StoredTensor& stored, InferenceGraph::StateUse state, const std::vector<std::string>& inside)
{
    Translator first(program, stored, state, true, inside);
    auto model = first.run();
    if (program.holds_example && first.wrote_length()) {
        return Translator(program, stored, state, false, inside).run();
    }
    return model;
}

std::expected<ExportedModel, std::string> read_exported_model(const std::string& path, InferenceGraph::StateUse state, const std::vector<std::string>& inside)
{
    IO::ExportedProgramReader reader;
    if (!reader.open(path)) {
        return std::unexpected(reader.get_last_error());
    }
    auto model = translate_exported(reader.program(), [&](std::string_view name) { return reader.read(name); }, state, inside);
    if (!model) {
        return std::unexpected(std::format("'{}': {}", path, model.error()));
    }
    return model;
}

std::expected<std::vector<ModelLayer>, std::string> read_exported_layers(const std::string& path)
{
    IO::ExportedProgramReader reader;
    if (!reader.open(path)) {
        return std::unexpected(reader.get_last_error());
    }
    const auto& program = reader.program();
    std::vector<ModelLayer> layers;
    for (const auto& run : module_runs(program)) {
        auto layer = std::ranges::find(layers, run.module.path, &ModelLayer::name);
        if (layer == layers.end()) {
            layer = layers.insert(layer, { .name = run.module.path, .kind = run.module.kind, .depth = run.depth, .calls = 0, .shapes = {} });
        }
        ++layer->calls;
        for (const auto& name : run.gives) {
            auto& shape = layer->shapes.emplace_back();
            std::ranges::transform(program.shapes.at(name), std::back_inserter(shape), [](const IO::ExportedExtent& extent) { return extent.free ? 0 : extent.size; });
        }
    }
    return layers;
}

} // namespace MayaFlux::Yantra
