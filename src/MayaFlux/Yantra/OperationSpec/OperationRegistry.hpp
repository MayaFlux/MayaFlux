#pragma once

#include "GrammarHelper.hpp"
#include "MayaFlux/IO/FileReader.hpp"
#include "MayaFlux/Transitive/Facet/AccessorSources.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Yantra/ComputeOperation.hpp"

namespace MayaFlux::Yantra {

namespace detail {
    template <typename Config>
    constexpr auto selector_field()
    {
        if constexpr (requires { std::declval<Config&>().method; }) {
            return std::type_identity<decltype(std::declval<Config&>().method)> {};
        } else if constexpr (requires { std::declval<Config&>().operation; }) {
            return std::type_identity<decltype(std::declval<Config&>().operation)> {};
        } else if constexpr (requires { std::declval<Config&>().algorithm; }) {
            return std::type_identity<decltype(std::declval<Config&>().algorithm)> {};
        } else {
            return std::type_identity<void> {};
        }
    }
}

/** @brief The enum a config selects its method from, or void when it has no selector. */
template <typename Config>
using selection_t = Reflect::enum_value_t<typename decltype(detail::selector_field<Config>())::type>;

/**
 * @brief The settings an operation begins with: its own default_config(), where it has one, or those of the config type.
 *
 * For a class that is one use of a more general operation, such as a ModelOperation that names its file.
 */
template <typename Op, typename Config>
[[nodiscard]] Config default_settings()
{
    if constexpr (requires { { Op::default_config() } -> std::convertible_to<Config>; }) {
        return Op::default_config();
    } else {
        return {};
    }
}

/** @brief Explicitly owned registrations connecting enum vocabularies, configs, and implementations. */
class OperationRegistry {
public:
    /** @brief A constructed implementation with its erased input and execution contracts. */
    struct Binding {
        std::type_index type { typeid(void) };
        Matcher::MatcherFunc matcher;
        std::function<std::any(const std::any&, const ExecutionContext&)> executor;
        int priority { 50 };
        Target target { targets::cpu };
        Fitness fitness;
        bool sticky { false };
        /** @brief The shared_ptr to the constructed implementation, as the type it was cataloged with. */
        std::any instance;
        /**
         * @brief The same implementation as std::shared_ptr<ComputeOperation<In, Out>> of its
         *        data types, as a ComputeMatrix or ComputationPipeline takes it.
         */
        std::any operation;
        /**
         * @brief A tree for each record the class declares that an answer of it carries.
         *        Each holds its own copy of the record.
         */
        std::function<AccessorTree(const std::any&)> records;
    };

    /** @brief One registered implementation class, whatever selections it was registered for. */
    struct Entry {
        /** @brief The class's name without namespaces or template arguments. */
        std::string name;
        std::type_index type { typeid(void) };
        /** @brief The Datum it takes and the Datum it gives. */
        std::type_index input { typeid(void) };
        std::type_index output { typeid(void) };
        /** @brief Every Datum a binding of it takes: input, then those of its other forms. */
        std::vector<std::type_index> inputs;
        OperationType kind { OperationType::CUSTOM };
        /** @brief Files its default settings read, such as network weights. Empty for most. */
        std::vector<std::string> assets;

        /** @brief Those of assets that are not there now, looked for from the working directory and the project root. */
        [[nodiscard]] std::vector<std::string> missing_assets() const
        {
            std::vector<std::string> missing;
            std::ranges::copy_if(assets, std::back_inserter(missing),
                [](const std::string& path) { return !std::filesystem::exists(IO::FileReader::resolve_path(path)); });
            return missing;
        }

        /**
         * @brief A new instance with its default settings, bound for execution,
         *        and the tree of its configs.
         *
         * The binding owns the instance and the tree reaches it weakly. Throws
         * what construction throws.
         */
        std::function<std::pair<Binding, AccessorTree>()> make;
    };

    /** @brief Every implementation class registered, once each, in the order first registered. */
    [[nodiscard]] const std::vector<Entry>& entries() const { return m_entries; }

    /** @brief Catalog an implementation for an enum vocabulary. A factory may supply its dependencies. */
    template <typename E, typename Op, typename Config = default_config_t<Op>>
        requires std::is_enum_v<E>
    OperationRegistry& catalog(
        std::type_identity_t<std::function<std::shared_ptr<Op>(Config)>> factory = {}, int priority = 50)
    {
        return catalog_impl<E, Op, Config>(std::nullopt, std::move(factory), priority);
    }

    /** @brief Catalog an implementation for one selection within an enum vocabulary. */
    template <typename Op, typename E, typename Config = default_config_t<Op>>
        requires std::is_enum_v<E>
    OperationRegistry& catalog(E selection,
        std::type_identity_t<std::function<std::shared_ptr<Op>(Config)>> factory = {}, int priority = 50)
    {
        return catalog_impl<E, Op, Config>(selection, std::move(factory), priority);
    }

    /**
     * @brief Catalog an implementation for every config it supports.
     *
     * Each config of Op::supports with a method, operation or algorithm selector is
     * registered under the enum that selector takes. A config without one leaves the
     * implementation listed in entries(), where it can be made, but resolve() and so a
     * grammar signature do not find it. Implementations built from their config are
     * constructed by it. Adding a class already added changes nothing.
     *
     * @param assets Files the default settings read, kept on the entry.
     */
    template <typename Op>
        requires requires { typename Op::supports; }
    OperationRegistry& add(int priority = 50, std::vector<std::string> assets = {})
    {
        return add_class<Op>(priority, std::move(assets));
    }

    /**
     * @brief As add(), for one class that takes several kinds of data.
     *
     * Op is the implementation a binding holds: its instance, its configs and its typed
     * operation. Forms are the same class over other data. The binding also takes what they
     * take, picking one by the type of the input, and runs it with the settings Op holds
     * then. Selections, rules and bindings are counted as if Op had been added alone.
     *
     * Settings and context parameters reach a form from Op. Dependencies of Op do not, and
     * a matrix or pipeline given Binding::operation takes only what Op takes.
     *
     * @tparam Op Shown implementation.
     * @tparam Forms Instantiations of the same class, each taking its own data, none stateful.
     *
     * @code
     * registry.add_forms<MathematicalTransformer<>, MathematicalTransformer<Tensor>>();
     * @endcode
     */
    template <typename Op, typename... Forms>
        requires(sizeof...(Forms) > 0 && requires { typename Op::supports; })
    OperationRegistry& add_forms(int priority = 50)
    {
        static_assert((std::same_as<typename Forms::supports, typename Op::supports> && ...),
            "The forms of an operation accept the same configs");
        static_assert(!stateful_v<Op> && (!stateful_v<Forms> && ...),
            "A stateful operation cannot have forms, as its state would split between them");
        return add_class<Op, Forms...>(priority, {});
    }

    /** @brief Construct all registered implementations accepting this signature and config type. */
    [[nodiscard]] std::vector<Binding> resolve(
        const ComputationSignature& signature, const OperationConfig* config = nullptr) const
    {
        std::vector<Binding> bindings;
        for (const auto& registration : m_registrations) {
            if (auto binding = registration(signature, config)) {
                bindings.push_back(std::move(*binding));
            }
        }
        return bindings;
    }

private:
    template <typename Op, typename... Forms>
    OperationRegistry& add_class(int priority, std::vector<std::string> assets)
    {
        const std::type_index type { typeid(Op) };
        if (std::ranges::find(m_added, type) != m_added.end()) {
            return *this;
        }
        m_added.push_back(type);
        const bool listed = std::ranges::any_of(m_entries, [type](const Entry& entry) { return entry.type == type; });
        Op::supports::each([&]<typename Config>() {
            using Selection = selection_t<Config>;
            if constexpr (std::is_void_v<Selection>) {
                record<Op, Config, Forms...>({}, {}, priority);
            } else {
                catalog_impl<Selection, Op, Config, Forms...>(std::nullopt, {}, priority);
            }
        });
        if (!listed) {
            const auto added = std::ranges::find(m_entries, type, &Entry::type);
            added->assets = std::move(assets);
        }
        return *this;
    }

    template <typename E, typename Op, typename Config, typename... Forms>
    OperationRegistry& catalog_impl(std::optional<E> only,
        std::function<std::shared_ptr<Op>(Config)> factory, int priority)
    {
        std::function<void(Config&)> prepare;
        if constexpr (requires(Config settings, E selection) { settings.method = selection; }
            || requires(Config settings, E selection) { settings.operation = selection; }
            || requires(Config settings, E selection) { settings.algorithm = selection; }) {
            if (only) {
                prepare = [selection = *only](Config& settings) {
                    settings = select_operation(selection, std::move(settings));
                };
            }
        }
        record<Op, Config, Forms...>(std::move(prepare), factory, priority);
        m_registrations.push_back(
            [only, factory = std::move(factory), priority](
                const ComputationSignature& signature, const OperationConfig* supplied) -> std::optional<Binding> {
                const auto selection = signature.template selection<E>(0);
                if (signature.size() != 1 || !selection || (only && *only != *selection)) {
                    return std::nullopt;
                }
                Config config = default_settings<Op, Config>();
                if (supplied) {
                    if constexpr (std::same_as<Config, OperationConfig>) {
                        config = *supplied;
                    } else {
                        const auto* typed = supplied->template get<Config>();
                        if (!typed) {
                            return std::nullopt;
                        }
                        config = *typed;
                    }
                }
                if constexpr (requires { config.method = *selection; }
                    || requires { config.operation = *selection; }
                    || requires { config.algorithm = *selection; }) {
                    config = select_operation(*selection, std::move(config));
                } else if (!only) {
                    error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                        std::source_location::current(),
                        "Catalog a single enum selection for an implementation without a method selector");
                }
                return bind<Op, Forms...>(construct<Op, Config>(factory, std::move(config)), priority);
            });
        return *this;
    }

    template <typename Op>
    static AccessorTree records_of(const std::any& answer)
    {
        AccessorTree out { .name = "records" };
        if constexpr (requires { typename Op::records; }) {
            if (const auto* held = std::any_cast<typename Op::output_type>(&answer)) {
                Op::records::each([&]<typename Record>() {
                    if (const Record* record = held->facets.template get<Record>()) {
                        auto kept = std::make_shared<Record>(*record);
                        out.trees.push_back(members_at<Record>([kept] { return kept; }));
                    }
                });
            }
        }
        return out;
    }

    template <typename Op, typename Config>
    static std::shared_ptr<Op> construct(
        const std::function<std::shared_ptr<Op>(Config)>& factory, Config config)
    {
        std::shared_ptr<Op> operation;
        if (factory) {
            operation = factory(config);
        } else if constexpr (std::constructible_from<Op, Config>) {
            operation = std::make_shared<Op>(config);
        } else if constexpr (std::default_initializable<Op>) {
            operation = std::make_shared<Op>();
        } else {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Catalog a factory for this operation");
        }
        if (!operation) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Catalog factory returned no operation");
        }
        if constexpr (requires { operation->set_config(config); }) {
            operation->set_config(config);
        }
        return operation;
    }

    template <typename Form>
    [[nodiscard]] static bool form_takes(const std::shared_ptr<Form>& form, const std::any& input)
    {
        using Input = std::remove_cvref_t<decltype(std::declval<typename Form::input_type>().data)>;
        using Output = std::remove_cvref_t<decltype(std::declval<typename Form::output_type>().data)>;
        const auto* typed = std::any_cast<typename Form::input_type>(&input);
        const std::shared_ptr<ComputeOperation<Input, Output>> base = form;
        return typed && base->validate_input(*typed);
    }

    /**
     * @brief Run a form on an input of its type, with the settings the shown implementation holds.
     * @return Whether the input is of the form's type.
     */
    template <typename Shown, typename Form>
    static bool run_form(const std::shared_ptr<Shown>& shown, const std::shared_ptr<Form>& form,
        const std::any& input, const ExecutionContext& ctx, std::any& answer)
    {
        using Input = std::remove_cvref_t<decltype(std::declval<typename Form::input_type>().data)>;
        using Output = std::remove_cvref_t<decltype(std::declval<typename Form::output_type>().data)>;
        const auto* typed = std::any_cast<typename Form::input_type>(&input);
        if (!typed) {
            return false;
        }
        const std::shared_ptr<ComputeOperation<Input, Output>> base = form;
        apply_context_parameters(shown, ctx);
        base->merge_config(shown->stored_facets());
        base->set_last_execution_context(ctx);
        answer = base->apply_operation(*typed);
        return true;
    }

    /** @brief Make a binding of the shown implementation take what its other forms take too. */
    template <typename... Forms, typename Shown>
    static void take_forms(Binding& binding, const std::shared_ptr<Shown>& shown)
    {
        const std::tuple forms { std::make_shared<Forms>()... };
        binding.matcher = [forms, own = std::move(binding.matcher)](const std::any& input, const ExecutionContext& ctx) {
            return own(input, ctx)
                || std::apply([&](const auto&... form) { return (form_takes(form, input) || ...); }, forms);
        };
        binding.executor = [shown, forms, own = std::move(binding.executor)](const std::any& input, const ExecutionContext& ctx) -> std::any {
            std::any answer;
            const bool other = std::apply(
                [&](const auto&... form) { return (run_form(shown, form, input, ctx, answer) || ...); }, forms);
            return other ? answer : own(input, ctx);
        };
    }

    template <typename Op, typename... Forms>
    static Binding bind(std::shared_ptr<Op> operation, int priority)
    {
        using Input = std::remove_cvref_t<decltype(std::declval<typename Op::input_type>().data)>;
        using Output = std::remove_cvref_t<decltype(std::declval<typename Op::output_type>().data)>;
        std::any instance = operation;
        std::shared_ptr<ComputeOperation<Input, Output>> base = operation;
        std::any held = base;
        std::shared_ptr<Op> shown = operation;
        Binding binding {
            .type = std::type_index(typeid(Op)),
            .matcher = [base](const std::any& input, const ExecutionContext& ctx) {
                const auto* typed = std::any_cast<typename Op::input_type>(&input);
                return typed && base->validate_input(*typed) && base->has_needed(typed->facets, ctx.facets);
            },
            .executor = [base, concrete = std::move(operation)](const std::any& input, const ExecutionContext& ctx) -> std::any {
                apply_context_parameters(concrete, ctx);
                base->set_last_execution_context(ctx);
                return base->apply_operation(safe_any_cast_or_throw<typename Op::input_type>(input));
            },
            .priority = priority,
            .target = target_of_v<Op>,
            .fitness = fitness_of<Op>(),
            .sticky = stateful_v<Op>,
            .instance = std::move(instance),
            .operation = std::move(held),
            .records = &records_of<Op>,
        };
        if constexpr (sizeof...(Forms) > 0) {
            take_forms<Forms...>(binding, shown);
        }
        return binding;
    }

    template <typename Op>
    static constexpr OperationType kind_of()
    {
        if constexpr (requires(Op& op) { op.get_transformation_type(); }) {
            return OperationType::TRANSFORMER;
        } else if constexpr (requires(Op& op) { op.get_analysis_type(); }) {
            return OperationType::ANALYZER;
        } else if constexpr (requires(Op& op) { op.get_extraction_type(); }) {
            return OperationType::EXTRACTOR;
        } else if constexpr (requires(Op& op) { op.get_sorting_type(); }) {
            return OperationType::SORTER;
        } else {
            return OperationType::CUSTOM;
        }
    }

    template <typename Op, typename Config, typename... Forms>
    void record(std::function<void(Config&)> prepare, std::function<std::shared_ptr<Op>(Config)> factory, int priority)
    {
        const std::type_index type { typeid(Op) };
        if (std::ranges::any_of(m_entries, [type](const Entry& entry) { return entry.type == type; })) {
            return;
        }
        m_entries.push_back(Entry {
            .name = std::string(Reflect::short_type_name<Op>('<')),
            .type = type,
            .input = std::type_index(typeid(typename Op::input_type)),
            .output = std::type_index(typeid(typename Op::output_type)),
            .inputs = { std::type_index(typeid(typename Op::input_type)), std::type_index(typeid(typename Forms::input_type))... },
            .kind = kind_of<Op>(),
            .make = [prepare = std::move(prepare), factory = std::move(factory), priority]() -> std::pair<Binding, AccessorTree> {
                Config settings = default_settings<Op, Config>();
                if (prepare) {
                    prepare(settings);
                }
                auto operation = construct<Op, Config>(factory, std::move(settings));
                AccessorTree controls;
                if constexpr (requires { typename Op::supports; }) {
                    controls = MayaFlux::config(operation);
                }
                return { bind<Op, Forms...>(std::move(operation), priority), std::move(controls) };
            },
        });
    }

    using Registration = std::function<std::optional<Binding>(const ComputationSignature&, const OperationConfig*)>;
    std::vector<Registration> m_registrations;
    std::vector<Entry> m_entries;
    std::vector<std::type_index> m_added;
};

/**
 * @brief A registry holding the library's own operations, each in its standard instantiations.
 *
 * Operations backed by a model are left out, since their weights may not be there:
 * add_model_operations() brings them in. Add your own operations to the returned
 * registry with add().
 */
[[nodiscard]] MAYAFLUX_API OperationRegistry make_default_registry();

/**
 * @brief Add the operations backed by a model, each naming the weights it reads.
 *
 * InferenceOperation is among them and names none: it runs the exported model its settings name.
 *
 * Making one throws while a file is missing, which Entry::missing_assets() tells
 * beforehand. The phoneme analyzers and extractors also resolve by their method
 * selection once added, which constructs them, so add these only where their
 * weights are wanted.
 *
 * @code
 * auto registry = make_default_registry();
 * add_model_operations(registry);
 * @endcode
 */
MAYAFLUX_API void add_model_operations(OperationRegistry& registry);

}
