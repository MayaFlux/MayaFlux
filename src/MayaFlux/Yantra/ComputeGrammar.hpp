#pragma once

#include "OperationSpec/GrammarHelper.hpp"
#include "OperationSpec/OperationRegistry.hpp"
#include "ComputeOperation.hpp"

#include "Executors/ShaderExecutionContext.hpp"

namespace MayaFlux::Yantra {

/**
 * @class ComputationGrammar
 * @brief Core grammar system for rule-based computation in Maya Flux
 *
 * The ComputationGrammar provides a powerful, declarative system for defining how
 * computational operations should be applied based on input data characteristics,
 * execution context, and user-defined rules. This enables intelligent, adaptive
 * computation that can select appropriate operations dynamically.
 *
 * ## Core Concepts
 *
 * **Rules**: Define when and how operations should be applied. Each rule contains:
 * - Matching logic to determine if the rule applies to given input
 * - Execution logic that performs the actual computation
 * - Metadata for organization, prioritization, and optimization
 *
 * **Priority System**: Higher priority rules are evaluated first, allowing for
 * hierarchical decision making and exception handling.
 *
 * ## Usage Patterns
 *
 * ### Simple Rule Creation
 * ```cpp
 * ComputationGrammar grammar;
 *
 * // Add a rule for mathematical transformations on double vectors
 * grammar.create_rule("gain_amplification")
 *     .with_priority(100)
 *     .matches_type<std::vector<double>>()
 *     .executes([](const std::any& input, const ExecutionContext& ctx) {
 *         // Custom transformation logic
 *         return input; // simplified
 *     })
 *     .build();
 * ```
 *
 * ### Complex Matcher Combinations
 * ```cpp
 * auto complex_matcher = Matcher::combine_and({
 *     Matcher::create_type_matcher<std::vector<Kakshya::DataVariant>>(),
 *     [](const std::any& input, const ExecutionContext& ctx) { return ctx.facets.get<AudioRange>() != nullptr; }
 * });
 *
 * grammar.create_rule("spectral_filter")
 *     .matches_custom(complex_matcher)
 *     .executes([](const std::any& input, const ExecutionContext& ctx) {
 *         // Spectral filtering logic
 *         return input;
 *     })
 *     .build();
 * ```
 *
 * ### Operation Integration
 * ```cpp
 * // Create rule that automatically applies MathematicalTransformer
 * grammar.add_operation_rule<MathematicalTransformer<>>(
 *     "auto_normalize",
 *     Matcher::create_type_matcher<std::vector<Kakshya::DataVariant>>(),
 *     {{"operation", std::string("normalize")}, {"target_peak", 1.0}},
 *     75 // priority
 * );
 * ```
 */
class MAYAFLUX_API ComputationGrammar {
public:
    class Builder;

    /** @brief Assemble positional configs into persistent rules for an enum signature. */
    static std::shared_ptr<ComputationGrammar> assemble(
        std::shared_ptr<const OperationRegistry> registry,
        ComputationSignature signature, std::span<const OperationConfig> configs = {});

    static std::shared_ptr<ComputationGrammar> assemble(
        std::shared_ptr<const OperationRegistry> registry,
        ComputationSignature signature, std::initializer_list<OperationConfig> configs);

    /** @brief Assemble from the library's own operations, in `make_default_registry()`. */
    static std::shared_ptr<ComputationGrammar> assemble(
        ComputationSignature signature, std::span<const OperationConfig> configs = {});

    static std::shared_ptr<ComputationGrammar> assemble(
        ComputationSignature signature, std::initializer_list<OperationConfig> configs);

    /** @brief The ordered signature established by the fluent builder or assembly. */
    [[nodiscard]] const ComputationSignature& signature() const { return m_signature; }

    /**
     * @struct Rule
     * @brief Represents a computation rule with matching and execution logic
     *
     * Rules are the fundamental building blocks of the grammar system. Each rule
     * encapsulates the logic for determining when it should be applied (matcher)
     * and what computation it should perform (executor), along with metadata
     * for organization and optimization.
     */
    struct MAYAFLUX_API Rule {
        /**
         * @brief Type alias for matcher functions used in computation rules
         */
        using Executor = std::function<std::any(const std::any&, const ExecutionContext&)>;

        std::string name; ///< Unique identifier for this rule
        std::string description; ///< Human-readable description of what the rule does
        ComputationSignature signature;
        /** @brief Stage position for a rule bound by grammar assembly. */
        std::optional<size_t> position;
        int priority = 0; ///< Execution priority (higher values evaluated first)

        Matcher::MatcherFunc matcher; ///< Function that determines if rule applies
        Executor executor; ///< Function that performs the computation

        std::vector<std::string> dependencies; ///< Names of rules that must execute before this one

        std::chrono::milliseconds max_execution_time { 0 }; ///< Maximum allowed execution time (0 = unlimited)
        ExecutionMode preferred_execution_mode = ExecutionMode::SYNC; ///< Preferred execution mode for this rule

        std::type_index target_operation_type = std::type_index(typeid(void)); ///< Type of operation this rule creates (for type-based queries)

        Target target { targets::cpu }; ///< Where the rule's operation runs
        Fitness fitness; ///< How well the rule suits an input; empty counts as neutral
        bool sticky { false }; ///< Keeps its place once chosen while it still accepts input (stateful operations)

        std::vector<std::string> tags; ///< Arbitrary tags for categorization and search

        /** @brief The shared_ptr to the persistent operation this rule runs, empty for a callable. Read with operation(). */
        std::any instance;

        /**
         * @brief The operation this rule runs, when it was given as Op.
         * @return Null for a callable rule or another type.
         */
        template <typename Op>
        [[nodiscard]] std::shared_ptr<Op> operation() const
        {
            return safe_any_cast_or_default<std::shared_ptr<Op>>(instance, nullptr);
        }

        /** @brief Match the declared work, the permitted targets and any additional input conditions. */
        [[nodiscard]] bool accepts(const std::any& input, const ExecutionContext& context) const
        {
            if (const auto* permit = context.facets.get<Permit>(); permit && !target.meets(permit->allowed)) {
                return false;
            }
            return signature == context.signature && (!matcher || matcher(input, context));
        }

        /** @brief Suitability for an input the rule accepts. Larger wins; zero or less declines. */
        [[nodiscard]] float score(const std::any& input) const
        {
            return fitness ? fitness(input) : 1.0F;
        }
    };

    /**
     * @brief Add a rule to the grammar
     * @param rule Rule to add to the grammar system
     *
     * Rules are automatically sorted by priority (highest first).
     * The rule's name must be unique within the grammar.
     *
     * @note Rules with higher priority values are evaluated first during matching
     */
    void add_rule(Rule rule)
    {
        auto insert_pos = std::ranges::upper_bound(m_rules, rule,
            [](const Rule& a, const Rule& b) { return a.priority > b.priority; });
        m_rules.insert(insert_pos, std::move(rule));
    }

    /**
     * @brief Find the best matching rule for the given input
     * @param input Input data to match against rules
     * @param context Execution context containing parameters and metadata
     * @return First rule that matches the input/context, or nullopt if no match
     *
     * Rules are evaluated in priority order (highest first). The first rule whose
     * matcher function returns true is considered the best match. This allows for
     * hierarchical decision making where specific rules can override general ones.
     *
     * @note The matcher function receives both the input data and execution context,
     *       allowing for complex matching logic based on data type, content, and context
     */
    std::optional<Rule> find_best_match(const std::any& input, const ExecutionContext& context) const
    {
        const Rule* best = nullptr;
        float best_score = 0.0F;
        for (const auto& rule : m_rules) {
            if (!rule.accepts(input, context)) {
                continue;
            }
            if (const float score = rule.score(input); score > best_score) {
                best = &rule;
                best_score = score;
            }
        }
        return best ? std::optional<Rule>(*best) : std::nullopt;
    }

    /**
     * @brief Execute a specific rule by name
     * @param rule_name Name of the rule to execute
     * @param input Input data for the rule's executor
     * @param context Execution context containing parameters and metadata
     * @return Result of rule execution, or nullopt if rule not found or doesn't match
     *
     * Finds the named rule and executes it if its matcher function returns true
     * for the given input and context. This allows for explicit rule invocation
     * when the specific rule to apply is known.
     *
     * @note The rule's matcher is still evaluated even when invoked by name,
     *       ensuring that rules maintain their matching contracts
     */
    std::optional<std::any> execute_rule(const std::string& rule_name,
        const std::any& input,
        const ExecutionContext& context) const
    {
        auto it = std::ranges::find_if(m_rules,
            [&rule_name](const Rule& rule) { return rule.name == rule_name; });

        if (it != m_rules.end() && it->accepts(input, context)) {
            return it->executor(input, context);
        }
        return std::nullopt;
    }

    /** @brief Resolve an ordered signature through registered rules and return its final output. */
    template <ComputeData OutputType, ComputeData InputType>
    Datum<OutputType> process(const Datum<InputType>& input,
        ComputationSignature signature,
        const ExecutionContext& context = {}) const
    {
        std::any current = input;
        size_t resolved = 0;
        while (!signature.empty()) {
            ExecutionContext stage = context;
            const Rule* best = nullptr;
            float best_score = 0.0F;
            std::vector<std::pair<const Rule*, float>> candidates;
            for (const auto& rule : m_rules) {
                if ((rule.position && *rule.position != resolved)
                    || rule.signature.empty() || !signature.starts_with(rule.signature)) {
                    continue;
                }
                stage.signature = rule.signature;
                if (!rule.accepts(current, stage)) {
                    continue;
                }
                const float score = rule.score(current);
                if (score <= 0.0F) {
                    continue;
                }
                candidates.emplace_back(&rule, score);
                if (score > best_score) {
                    best = &rule;
                    best_score = score;
                }
            }
            const Rule* selected = remembered_choice(resolved, candidates, best, best_score);
            if (!selected) {
                error<std::runtime_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                    std::source_location::current(),
                    "No grammar rule accepts operation signature at stage {}", resolved);
            }
            stage.signature = selected->signature;
            current = selected->executor(current, stage);
            resolved += selected->signature.size();
            signature = signature.after(selected->signature.size());
        }
        return safe_any_cast_or_throw<Datum<OutputType>>(current);
    }

    /** @brief Execute the grammar's assembled signature. */
    template <ComputeData DataType>
    Datum<DataType> process(const Datum<DataType>& input, const ExecutionContext& context = {}) const
    {
        return process<DataType>(input, m_signature, context);
    }

    /**
     * @brief Get rules that target a specific operation type
     * @tparam OperationType The operation type to search for
     * @return Vector of rule names that create or target the specified operation type
     *
     * Enables type-based rule discovery, useful for finding all rules that can
     * create instances of a particular operation type or for verifying rule coverage
     * for specific operation types.
     *
     * Example:
     * ```cpp
     * auto math_rules = grammar.get_rules_for_operation_type<MathematicalTransformer<>>();
     * // Returns names of all rules that create MathematicalTransformer instances
     * ```
     */
    template <typename OperationType>
    std::vector<std::string> get_rules_for_operation_type() const
    {
        std::vector<std::string> matching_rules;
        auto target_type = std::type_index(typeid(OperationType));

        for (const auto& rule : m_rules) {
            if (rule.target_operation_type == target_type) {
                matching_rules.push_back(rule.name);
            }
        }
        return matching_rules;
    }

    /**
     * @brief Adds a rule backed by a persistent operation built from its config struct
     * @tparam ConcreteOpType The concrete operation type to instantiate
     * @tparam ConfigType The operation's config type, deduced from config
     * @param rule_name Unique name for this rule
     * @param matcher Matcher function to determine when rule applies
     * @param config Settings of the operation, stored whole in its facets
     * @param priority Execution priority (default: 50)
     *
     * Creates the operation once. Each call merges execution settings and
     * executes the same instance on compatible input.
     *
     * Example:
     * ```cpp
     * MathematicalTransformerConfig cfg;
     * cfg.operation = MathematicalOperation::GAIN;
     * cfg.gain_factor = 1.5;
     * grammar.add_operation_rule<MathematicalTransformer<>>(
     *     "gain_rule",
     *     Matcher::create_type_matcher<std::vector<Kakshya::DataVariant>>(),
     *     cfg,
     *     80);
     * ```
     */
    template <typename ConcreteOpType, typename ConfigType = default_config_t<ConcreteOpType>>
    void add_operation_rule(const std::string& rule_name,
        Matcher::MatcherFunc matcher,
        ConfigType config = {},
        int priority = 50)
    {
        create_rule(rule_name)
            .with_priority(priority)
            .matches_custom(std::move(matcher))
            .uses(create_configured_operation<ConcreteOpType>(config))
            .build();
    }

    /** @brief Register a selected method with its concrete settings and persistent implementation. */
    template <typename ConcreteOpType, typename E, typename ConfigType = default_config_t<ConcreteOpType>>
        requires std::is_enum_v<E>
    void add_operation_rule(const std::string& rule_name,
        E selection,
        ConfigType config = {},
        int priority = 50)
    {
        config = select_operation(selection, std::move(config));
        create_rule(rule_name)
            .matches(selection)
            .with_priority(priority)
            .uses(create_configured_operation<ConcreteOpType>(config))
            .build();
    }

    /**
     * @class RuleBuilder
     * @brief Fluent interface for building rules with method chaining
     *
     * The RuleBuilder provides a clean, readable way to construct complex rules
     * using method chaining. This pattern makes rule creation more expressive
     * and helps catch configuration errors at compile time.
     *
     * Example usage:
     * ```cpp
     * grammar.create_rule("complex_temporal_rule")
     *     .with_priority(75)
     *     .with_description("Applies gain when signal is quiet")
     *     .matches_type<std::vector<double>>()
     *     .targets_operation<MathematicalTransformer<>>()
     *     .with_tags({"audio", "gain", "dynamic"})
     *     .executes([](const std::any& input, const ExecutionContext& ctx) {
     *         // Custom logic here
     *         return input;
     *     })
     *     .build();
     * ```
     */
    class MAYAFLUX_API RuleBuilder {
    private:
        friend class Builder;

        Rule m_rule; ///< Rule being constructed
        Matcher::MatcherFunc m_operation_matcher;
        ComputationGrammar* m_grammar; ///< Reference to parent grammar

    public:
        /**
         * @brief Constructs a RuleBuilder for the specified grammar
         * @param grammar Parent grammar that will receive the built rule
         * @param name Unique name for the rule being built
         */
        explicit RuleBuilder(ComputationGrammar* grammar, std::string name)
            : m_grammar(grammar)
        {
            m_rule.name = std::move(name);
        }

        /** @brief Declare one operation selection or an ordered combination this rule fulfills. */
        RuleBuilder& matches(ComputationSignature signature)
        {
            m_rule.signature = std::move(signature);
            return *this;
        }

        /** @brief Execute a persistent operation instance with the call's typed settings. */
        template <typename Op>
        RuleBuilder& uses(std::shared_ptr<Op> operation)
        {
            if (!operation) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                    std::source_location::current(), "Grammar rule requires an operation instance");
            }
            m_rule.target_operation_type = std::type_index(typeid(Op));
            m_rule.target = target_of_v<Op>;
            m_rule.fitness = fitness_of<Op>();
            m_rule.sticky = stateful_v<Op>;
            using Input = std::remove_cvref_t<decltype(std::declval<typename Op::input_type>().data)>;
            using Output = std::remove_cvref_t<decltype(std::declval<typename Op::output_type>().data)>;
            m_rule.instance = operation;
            std::shared_ptr<ComputeOperation<Input, Output>> base = operation;
            m_operation_matcher = [base](const std::any& input, const ExecutionContext& ctx) {
                const auto* typed = std::any_cast<typename Op::input_type>(&input);
                return typed && base->validate_input(*typed) && base->has_needed(typed->facets, ctx.facets);
            };
            m_rule.executor = [concrete = std::move(operation), operation = std::move(base)](
                                  const std::any& input, const ExecutionContext& ctx) -> std::any {
                apply_context_parameters(concrete, ctx);
                operation->set_last_execution_context(ctx);
                return operation->apply_operation(safe_any_cast_or_throw<typename Op::input_type>(input));
            };
            return *this;
        }

        /**
         * @brief Sets the execution priority for this rule
         * @param priority Priority value (higher values evaluated first)
         * @return Reference to this builder for method chaining
         */
        RuleBuilder& with_priority(int priority)
        {
            m_rule.priority = priority;
            return *this;
        }

        /**
         * @brief Sets a human-readable description for this rule
         * @param description Description of what the rule does
         * @return Reference to this builder for method chaining
         */
        RuleBuilder& with_description(std::string description)
        {
            m_rule.description = std::move(description);
            return *this;
        }

        /**
         * @brief Sets the matcher to check for a specific data type
         * @tparam DataType The ComputeData type to match against
         * @return Reference to this builder for method chaining
         *
         * Creates a type-based matcher that returns true when the input
         * data is of the specified type. This is the most common matching
         * strategy for type-specific operations.
         */
        template <ComputeData DataType>
        RuleBuilder& matches_type()
        {
            m_rule.matcher = Matcher::create_type_matcher<DataType>();
            return *this;
        }

        /**
         * @brief Sets a custom matcher function
         * @param matcher Custom matcher function
         * @return Reference to this builder for method chaining
         *
         * Allows for complex matching logic based on data content, context
         * parameters, or combinations of multiple criteria. Use this when
         * simple type matching is insufficient.
         */
        RuleBuilder& matches_custom(Matcher::MatcherFunc matcher)
        {
            m_rule.matcher = std::move(matcher);
            return *this;
        }

        /**
         * @brief Sets the executor function for this rule
         * @tparam Func Function type (usually a lambda)
         * @param executor Function that performs the computation
         * @return Reference to this builder for method chaining
         *
         * The executor function receives the input data and execution context,
         * and returns the result of the computation. This is where the actual
         * work of the rule is performed.
         */
        template <typename Func>
        RuleBuilder& executes(Func&& executor)
        {
            m_rule.instance.reset();
            m_rule.executor = [func = std::forward<Func>(executor)](
                                  const std::any& input, const ExecutionContext& ctx) -> std::any {
                return func(input, ctx);
            };
            return *this;
        }

        /**
         * @brief Sets the target operation type for this rule
         * @tparam OperationType The operation type this rule creates or targets
         * @return Reference to this builder for method chaining
         *
         * Used for type-based rule queries and validation. Helps organize
         * rules by the types of operations they create or work with.
         */
        template <typename OperationType>
        RuleBuilder& targets_operation()
        {
            m_rule.target_operation_type = std::type_index(typeid(OperationType));
            return *this;
        }

        /**
         * @brief Sets arbitrary tags for this rule
         * @param tags Vector of tag strings for categorization
         * @return Reference to this builder for method chaining
         *
         * Tags provide flexible categorization and search capabilities.
         * Useful for organizing rules by domain, use case, or other
         * arbitrary criteria.
         */
        RuleBuilder& with_tags(std::vector<std::string> tags)
        {
            m_rule.tags = std::move(tags);
            return *this;
        }

        /**
         * @brief Finalizes and adds the rule to the grammar
         *
         * This method must be called to complete rule construction.
         * The built rule is added to the parent grammar and sorted
         * by priority for efficient matching.
         *
         * @note After calling build(), this RuleBuilder should not be used again
         */
        void build()
        {
            if (!m_rule.executor) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                    std::source_location::current(), "Grammar rule requires an implementation");
            }
            if (m_operation_matcher) {
                if (m_rule.matcher) {
                    m_rule.matcher = Matcher::combine_and({ std::move(m_rule.matcher), std::move(m_operation_matcher) });
                } else {
                    m_rule.matcher = std::move(m_operation_matcher);
                }
            }
            m_grammar->add_rule(std::move(m_rule));
        }
    };

    /**
     * @brief Create a rule builder for fluent rule construction
     * @param name Unique name for the rule
     * @return RuleBuilder instance for method chaining
     *
     * This is the entry point for the fluent rule building interface.
     * Returns a RuleBuilder that can be used to configure and build
     * a rule using method chaining.
     *
     * Example:
     * ```cpp
     * auto builder = grammar.create_rule("my_rule");
     * builder.matches_type<std::vector<double>>()
     *        .executes([](const auto& input, const auto& ctx) { return input; })
     *        .build();
     * ```
     */
    RuleBuilder create_rule(const std::string& name)
    {
        return RuleBuilder(this, name);
    }

    /**
     * @brief Get the total number of rules in the grammar
     * @return Number of rules currently registered
     */
    [[nodiscard]] size_t get_rule_count() const { return m_rules.size(); }

    /**
     * @brief Get all rule names in the grammar
     * @return Vector of all rule names, ordered by priority
     */
    [[nodiscard]] std::vector<std::string> get_all_rule_names() const
    {
        std::vector<std::string> names;
        names.reserve(m_rules.size());
        std::ranges::transform(m_rules, std::back_inserter(names),
            [](const Rule& rule) { return rule.name; });
        return names;
    }

    /**
     * @brief Check if a rule with the given name exists
     * @param rule_name Name to check
     * @return True if rule exists, false otherwise
     */
    [[nodiscard]] bool has_rule(const std::string& rule_name) const
    {
        return std::ranges::any_of(m_rules,
            [&rule_name](const Rule& rule) { return rule.name == rule_name; });
    }

    /** @brief Every rule, highest priority first. Invalid after an add, a removal or a priority change. */
    [[nodiscard]] const std::vector<Rule>& rules() const { return m_rules; }

    /** @brief The first rule running an operation given as Op, or null. Invalid as rules(). */
    template <typename Op>
    [[nodiscard]] const Rule* find_rule() const
    {
        const auto it = std::ranges::find_if(m_rules,
            [](const Rule& rule) { return rule.template operation<Op>() != nullptr; });
        return it != m_rules.end() ? &*it : nullptr;
    }

    /** @brief The first rule of this name, or null. Invalid as rules(). */
    [[nodiscard]] const Rule* find_rule(const std::string& rule_name) const
    {
        const auto it = std::ranges::find_if(m_rules,
            [&rule_name](const Rule& rule) { return rule.name == rule_name; });
        return it != m_rules.end() ? &*it : nullptr;
    }

    /**
     * @brief Move a rule to another priority, after those already holding it.
     * @param rule One of rules(), as find_rule() gives it.
     * @return False when it is not a rule of this grammar.
     */
    bool set_priority(const Rule& rule, int priority)
    {
        const auto it = std::ranges::find_if(m_rules,
            [&rule](const Rule& held) { return &held == &rule; });
        if (it == m_rules.end()) {
            return false;
        }
        if (it->priority != priority) {
            Rule moved = std::move(*it);
            m_rules.erase(it);
            moved.priority = priority;
            add_rule(std::move(moved));
        }
        return true;
    }

    /**
     * @brief Remove one of rules().
     * @return False when it is not a rule of this grammar.
     */
    bool remove_rule(const Rule& rule)
    {
        const auto it = std::ranges::find_if(m_rules,
            [&rule](const Rule& held) { return &held == &rule; });
        if (it == m_rules.end()) {
            return false;
        }
        m_rules.erase(it);
        return true;
    }

    /**
     * @brief Remove a rule by name
     * @param rule_name Name of rule to remove
     * @return True if rule was removed, false if not found
     *
     * Removes the rule from the rule list.
     * This is useful for dynamic rule management and grammar updates.
     */
    bool remove_rule(const std::string& rule_name)
    {
        auto it = std::ranges::find_if(m_rules,
            [&rule_name](const Rule& rule) { return rule.name == rule_name; });

        if (it != m_rules.end()) {
            m_rules.erase(it);

            return true;
        }
        return false;
    }

    /**
     * @brief Clear all rules from the grammar
     *
     * Removes all rules. Useful for resetting
     * the grammar to a clean state or for testing scenarios.
     */
    void clear_all_rules()
    {
        m_rules.clear();
    }

    /**
     * @brief How much better a challenger must score before a stateless stage leaves its
     *        last choice. Zero (the default) always takes the best score.
     */
    void set_switch_margin(float margin) { m_switch_margin = std::max(0.0F, margin); }
    [[nodiscard]] float switch_margin() const { return m_switch_margin; }

    /**
     * @brief Forget every stage's last choice.
     *
     * A stateful rule stays on its candidate until it stops accepting its input
     * or until this is called, so call it when the source changes (a seek, a
     * camera switch) and the next call may choose again.
     */
    void reset_choices()
    {
        const std::scoped_lock lock(m_choices.mutex);
        m_choices.last.clear();
    }

private:
    /**
     * @brief The rule a stage runs, given the candidates that accept and score above zero.
     *
     * A stateful incumbent is kept while it remains a candidate. A stateless one is
     * kept unless the best candidate beats it by the switch margin; with no margin
     * the best candidate always wins. The choice is remembered per stage.
     */
    const Rule* remembered_choice(size_t stage,
        const std::vector<std::pair<const Rule*, float>>& candidates,
        const Rule* best, float best_score) const
    {
        const std::scoped_lock lock(m_choices.mutex);
        const Rule* chosen = best;
        if (const auto last = m_choices.last.find(stage); last != m_choices.last.end() && best) {
            const auto incumbent = std::ranges::find_if(candidates,
                [&](const auto& candidate) { return candidate.first->name == last->second; });
            if (incumbent != candidates.end()
                && (incumbent->first->sticky
                    || (m_switch_margin > 0.0F && best_score <= incumbent->second + m_switch_margin))) {
                chosen = incumbent->first;
            }
        }
        if (chosen) {
            m_choices.last.insert_or_assign(stage, chosen->name);
        }
        return chosen;
    }

    /** @brief Last rule run at each stage. Copies of a grammar start with none. */
    struct Choices {
        Choices() = default;
        Choices(const Choices&) { }
        Choices& operator=(const Choices&) { return *this; }

        mutable std::mutex mutex;
        mutable std::unordered_map<size_t, std::string> last;
    };

    ComputationSignature m_signature;
    std::vector<Rule> m_rules; ///< All rules sorted by priority (highest first)
    float m_switch_margin { 0.0F };
    Choices m_choices;
};

/** @brief Construct a grammar from registered implementations and optional rule refinements. */
class ComputationGrammar::Builder {
public:
    /** @brief Build from the library's own operations, in `make_default_registry()`. */
    Builder()
        : Builder(std::make_shared<const OperationRegistry>(make_default_registry()))
    {
    }

    explicit Builder(std::shared_ptr<const OperationRegistry> registry)
        : m_registry(std::move(registry))
    {
        if (!m_registry) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Grammar construction requires an operation registry");
        }
    }

    Builder& rule(ComputationSignature signature)
    {
        start(std::move(signature), nullptr);
        return *this;
    }

    Builder& rule(ComputationSignature signature, OperationConfig config)
    {
        start(std::move(signature), &config);
        return *this;
    }

    Builder& when(Matcher::MatcherFunc matcher)
    {
        require_rule();
        for (auto& rule : m_pending) {
            rule.matches_custom(matcher);
        }
        return *this;
    }

    /**
     * @brief Restrict the current stage to candidates whose target meets @p target.
     *
     * Throws when no candidate does. An instance given to uses() must meet it too.
     */
    Builder& on(Target target)
    {
        require_rule();
        const auto stage = m_pending.front().m_rule.position.value_or(0);
        std::erase_if(m_pending, [&](const auto& rule) { return rule.m_rule.executor && !rule.m_rule.target.meets(target); });
        if (m_pending.empty()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(),
                "No registered operation at stage {} runs on the requested target", stage);
        }
        m_pin = target;
        return *this;
    }

    /** @brief Set the grammar's switch margin: see ComputationGrammar::set_switch_margin. */
    Builder& switch_margin(float margin)
    {
        m_grammar->set_switch_margin(margin);
        return *this;
    }

    Builder& priority(int value)
    {
        require_rule();
        for (auto& rule : m_pending) {
            rule.with_priority(value);
        }
        return *this;
    }

    template <typename Op>
    Builder& uses(std::shared_ptr<Op> operation)
    {
        require_rule();
        if (!operation) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Grammar rule requires an operation instance");
        }
        if (m_config) {
            m_config->apply_to(*operation);
        }
        if (m_pin && !target_of_v<Op>.meets(*m_pin)) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "The supplied operation does not run on the requested target");
        }
        m_pending.erase(m_pending.begin() + 1, m_pending.end());
        m_pending.front().uses(std::move(operation));
        return *this;
    }

    std::shared_ptr<ComputationGrammar> build()
    {
        finish();
        m_grammar->m_signature = std::move(m_signature);
        return std::move(m_grammar);
    }

private:
    void start(ComputationSignature signature, const OperationConfig* config)
    {
        if (signature.empty()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Grammar rule requires a nonempty signature");
        }
        finish();
        m_config = config ? std::optional<OperationConfig>(*config) : std::nullopt;
        auto bindings = m_registry->resolve(signature, config);
        const auto count = std::max(size_t { 1 }, bindings.size());
        for (size_t i = 0; i < count; ++i) {
            auto& rule = m_pending.emplace_back(m_grammar.get(),
                "stage_" + std::to_string(m_position) + "_" + std::to_string(i));
            rule.matches(signature);
            rule.m_rule.position = m_position;
            if (!bindings.empty()) {
                rule.m_operation_matcher = std::move(bindings[i].matcher);
                rule.m_rule.executor = std::move(bindings[i].executor);
                rule.m_rule.target_operation_type = bindings[i].type;
                rule.m_rule.target = bindings[i].target;
                rule.m_rule.fitness = std::move(bindings[i].fitness);
                rule.m_rule.sticky = bindings[i].sticky;
                rule.m_rule.instance = std::move(bindings[i].instance);
                rule.with_priority(bindings[i].priority);
            }
        }
        m_position += signature.size();
        m_signature = m_signature | signature;
    }

    void finish()
    {
        for (const auto& rule : m_pending) {
            if (!rule.m_rule.executor) {
                error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                    std::source_location::current(),
                    "No registered operation implements the selection at stage {}; supply one with uses() or build from a registry that contains it",
                    rule.m_rule.position.value_or(0));
            }
        }
        for (auto& rule : m_pending) {
            rule.build();
        }
        m_pending.clear();
        m_config.reset();
        m_pin.reset();
    }

    void require_rule() const
    {
        if (m_pending.empty()) {
            error<std::logic_error>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Declare a rule before refining it");
        }
    }

    std::shared_ptr<const OperationRegistry> m_registry;
    std::shared_ptr<ComputationGrammar> m_grammar { std::make_shared<ComputationGrammar>() };
    std::vector<RuleBuilder> m_pending;
    std::optional<OperationConfig> m_config;
    std::optional<Target> m_pin;
    ComputationSignature m_signature;
    size_t m_position {};
};

inline std::shared_ptr<ComputationGrammar> ComputationGrammar::assemble(
    std::shared_ptr<const OperationRegistry> registry,
    ComputationSignature signature, std::span<const OperationConfig> configs)
{
    if (!configs.empty() && configs.size() != signature.size()) {
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "Config count must match the computation signature");
    }
    Builder builder(std::move(registry));
    for (size_t i = 0; i < signature.size(); ++i) {
        if (configs.empty()) {
            builder.rule(signature.at(i));
        } else {
            builder.rule(signature.at(i), configs[i]);
        }
    }
    return builder.build();
}

inline std::shared_ptr<ComputationGrammar> ComputationGrammar::assemble(
    std::shared_ptr<const OperationRegistry> registry,
    ComputationSignature signature, std::initializer_list<OperationConfig> configs)
{
    return assemble(std::move(registry), std::move(signature),
        std::span<const OperationConfig>(configs.begin(), configs.size()));
}

inline std::shared_ptr<ComputationGrammar> ComputationGrammar::assemble(
    ComputationSignature signature, std::span<const OperationConfig> configs)
{
    return assemble(std::make_shared<const OperationRegistry>(make_default_registry()),
        std::move(signature), configs);
}

inline std::shared_ptr<ComputationGrammar> ComputationGrammar::assemble(
    ComputationSignature signature, std::initializer_list<OperationConfig> configs)
{
    return assemble(std::move(signature),
        std::span<const OperationConfig>(configs.begin(), configs.size()));
}

} // namespace MayaFlux::Yantra
