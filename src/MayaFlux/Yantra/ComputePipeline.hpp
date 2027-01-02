#pragma once

#include "ComputeGrammar.hpp"
#include "ComputeMatrix.hpp"

namespace MayaFlux::Yantra {

/**
 * @class ComputationPipeline
 * @brief Pipeline that uses grammar rules for operation composition
 * @tparam InputType Input data type (defaults to std::vector<Kakshya::DataVariant>)
 * @tparam OutputType Output data type (defaults to InputType)
 *
 * The ComputationPipeline provides a flexible, grammar-aware system for chaining
 * computational operations in sequence. Unlike traditional pipelines that execute
 * operations in a fixed order, this pipeline can dynamically select and apply
 * operations based on grammar rules that match input data characteristics and
 * execution context.
 *
 * ## Key Features
 *
 * **Grammar Integration**: Uses ComputationGrammar to intelligently select and
 * configure operations based on input data properties and context.
 *
 * **Stages of Any Type**: A stage may give another type of data than it takes, as
 * long as the next one takes what it gives. InputType is what the first takes and
 * OutputType what the last gives. A stage that does not fit is refused when added.
 *
 * **Dynamic Configuration**: Operations can be added, configured, and removed
 * at runtime, enabling adaptive processing workflows.
 *
 * **Error Handling**: Comprehensive error handling with operation-specific
 * error reporting and graceful degradation.
 *
 * ## Usage Patterns
 *
 * ### Basic Pipeline Construction
 * ```cpp
 * auto pipeline = std::make_shared<ComputationPipeline<std::vector<Kakshya::DataVariant>>>();
 *
 * // Add operations with names for later reference
 * pipeline->create_operation<MathematicalTransformer<>>("gain_stage")
 *          ->create_operation<SpectralTransformer<>>("frequency_processing")
 *          ->create_operation<TemporalTransformer<>>("time_effects");
 * ```
 *
 * ### Grammar-Driven Processing
 * ```cpp
 * // Pipeline automatically applies grammar rules before operation chain
 * ExecutionContext context;
 * context.facets.set(QualitySettings { .mode = "high_quality" });
 *
 * auto result = pipeline->process(input_data, context);
 * // Grammar rules are evaluated first, then operation chain executes
 * ```
 *
 * ### Stages That Change the Data
 * ```cpp
 * ComputationPipeline<Picture, Kakshya::RegionGroup> find;
 * find.create_operation<ContainerInferenceOperation>("encoder", encoding)
 *     .create_operation<BoxFinder>("boxes");
 *
 * const Kakshya::RegionGroup boxes = find.process(camera).data;
 * ```
 *
 * ### Dynamic Operation Configuration
 * ```cpp
 * // Configure specific operations by name
 * pipeline->configure_operation<MathematicalTransformer<>>("gain_stage",
 *     [](auto op) {
 *         MathematicalTransformerConfig cfg;
 *         cfg.operation = MathematicalOperation::GAIN;
 *         cfg.gain_factor = 2.0;
 *         op->set_config(cfg);
 *     });
 * ```
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = InputType>
class ComputationPipeline {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;
    using Operation = ComputeOperation<InputType, OutputType>;

    /**
     * @brief An operation and the name it was added with, which may be empty or repeated.
     *
     * get_operation gives it as its own type, and input_kind and output_kind say what it takes and gives.
     */
    using Stage = std::pair<std::shared_ptr<OperationBase>, std::string>;

    /**
     * @brief Constructor with optional grammar
     * @param grammar Shared pointer to ComputationGrammar instance (creates new if nullptr)
     *
     * Creates a pipeline with the specified grammar instance. If no grammar is provided,
     * creates a new empty grammar that can be populated with rules later.
     */
    explicit ComputationPipeline(std::shared_ptr<ComputationGrammar> grammar = nullptr)
        : m_grammar(grammar ? std::move(grammar) : std::make_shared<ComputationGrammar>())
    {
    }

    /** @brief Resolve and execute an enum signature through this pipeline's grammar. */
    template <typename Signature>
        requires(std::same_as<Signature, ComputationSignature> || std::is_enum_v<Signature>)
    output_type process(const input_type& input,
        Signature signature,
        const ExecutionContext& context = {})
    {
        return m_grammar->template process<OutputType>(input, std::move(signature), context);
    }

    /**
     * @brief Add a concrete operation instance to the pipeline
     * @tparam ConcreteOpType The concrete operation type (must derive from ComputeOperation)
     * @param operation Shared pointer to the operation instance
     * @param name Optional name for the operation (used for later reference)
     * @return Reference to this pipeline for method chaining
     *
     * Adds an existing operation instance to the pipeline. The operation will be executed
     * in the order it was added. Names are optional but recommended for later configuration
     * and debugging.
     *
     * It takes what the last one added gives, or InputType when it is the first.
     *
     * @throws std::invalid_argument When there is no operation, or it takes something else.
     */
    template <typename ConcreteOpType>
    ComputationPipeline& add_operation(std::shared_ptr<ConcreteOpType> operation, const std::string& name = "")
    {
        static_assert(std::derived_from<ConcreteOpType, OperationBase>, "Operation must derive from ComputeOperation");

        if (!operation) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "A pipeline stage requires an operation instance");
        }
        const auto given = m_operations.empty() ? OperationBase::kind_of<InputType>() : m_operations.back().first->output_kind();
        require_fit(given, operation->input_kind(), name);
        m_operations.emplace_back(std::move(operation), name);
        return *this;
    }

    /**
     * @brief Create and add operation by type
     * @tparam ConcreteOpType The concrete operation type to create
     * @tparam Args Constructor argument types
     * @param name Optional name for the operation
     * @param args Constructor arguments for the operation
     * @return Reference to this pipeline for method chaining
     *
     * Creates a new instance of the specified operation type and adds it to the pipeline.
     * This is the most convenient way to add operations when you don't need to configure
     * them before adding to the pipeline.
     *
     * Example:
     * ```cpp
     * SpectralTransformerConfig cfg;
     * cfg.operation = SpectralOperation::PITCH_SHIFT;
     * pipeline->create_operation<MathematicalTransformer<>>("gain")
     *          ->create_operation<SpectralTransformer<>>("pitch_shift", cfg);
     * ```
     */
    template <typename ConcreteOpType, typename... Args>
    ComputationPipeline& create_operation(const std::string& name = "", Args&&... args)
    {
        auto operation = std::make_shared<ConcreteOpType>(std::forward<Args>(args)...);
        return add_operation(operation, name);
    }

    /**
     * @brief Execute the pipeline with grammar rule application
     * @param input Input data to process through the pipeline
     * @param context Execution context containing parameters and metadata
     * @return Processed output data
     *
     * Executes the complete pipeline processing workflow:
     *
     * 1. **Grammar Rule Application**: Searches for grammar rules that match the input
     *    data and execution context. If a matching rule is found, applies it first.
     *
     * 2. **Operation Chain Execution**: Executes all operations in the pipeline in
     *    the order they were added, passing output from each stage as input to the next.
     *    Each is given those records among the context's facets that it needs.
     *
     * The data may change its type from stage to stage, and is OutputType after the last.
     * Nothing is converted. A matching rule may give any type the first stage takes.
     *
     * The pipeline provides comprehensive error handling with operation-specific error
     * messages that include the operation name for debugging.
     *
     * @throws std::invalid_argument If a stage does not take what the one before it gives, as after a
     *         removal, or the last does not give OutputType. Nothing has run then.
     * @throws What an operation in the pipeline throws
     */
    output_type process(const input_type& input, const ExecutionContext& context = {})
    {
        if (!m_grammar->signature().empty()) {
            return process(input, m_grammar->signature(), context);
        }
        require_connected();

        std::any current = input;
        if (const auto best_rule = m_grammar->find_best_match(current, context)) {
            if (auto rule_result = m_grammar->execute_rule(best_rule->name, current, context)) {
                const auto wanted = m_operations.empty() ? OperationBase::kind_of<OutputType>() : m_operations.front().first->input_kind();
                if (std::type_index(rule_result->type()) == wanted.type) {
                    current = std::move(*rule_result);
                } else {
                    MF_ERROR(
                        Journal::Component::Yantra,
                        Journal::Context::Runtime,
                        "Grammar rule '{}' returned a type other than the {} that follows",
                        best_rule->name,
                        wanted.name);
                }
            }
        }

        for (const auto& [operation, name] : m_operations) {
            try {
                operation->hold_needed(context.facets);
                current = operation->apply_any(current);
            } catch (const std::exception& e) {
                error_rethrow(
                    Journal::Component::Yantra, Journal::Context::Runtime, std::source_location::current(),
                    "Pipeline operation '{}' failed: {}", name, e.what());
            }
        }

        if (auto* out = std::any_cast<output_type>(&current)) {
            return std::move(*out);
        }
        error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
            std::source_location::current(), "A pipeline with no stage gives what it is given, which is not {}", OperationBase::kind_of<OutputType>().name);
    }

    /**
     * @brief Get the grammar instance
     * @return Shared pointer to the current ComputationGrammar
     *
     * Provides access to the pipeline's grammar instance for adding rules,
     * querying existing rules, or integrating with other grammar-aware components.
     */
    [[nodiscard]] std::shared_ptr<ComputationGrammar> get_grammar() const
    {
        return m_grammar;
    }

    /**
     * @brief Set grammar instance
     * @param grammar New grammar instance to use
     *
     * Replaces the current grammar with a new instance. Useful for switching
     * between different rule sets or sharing grammars between multiple pipelines.
     */
    void set_grammar(std::shared_ptr<ComputationGrammar> grammar)
    {
        m_grammar = std::move(grammar);
    }

    /**
     * @brief Get operation by name
     * @tparam ConcreteOpType The expected concrete operation type
     * @param name Name of the operation to retrieve
     * @return Shared pointer to the operation, or nullptr if not found or wrong type
     *
     * Retrieves a named operation from the pipeline with automatic type casting.
     * Returns nullptr if no operation with the given name exists or if the
     * operation is not of the expected type.
     *
     * Example:
     * ```cpp
     * auto gain_op = pipeline->get_operation<MathematicalTransformer<>>("gain_stage");
     * if (gain_op) {
     *     MathematicalTransformerConfig cfg;
     *     cfg.gain_factor = 1.5;
     *     gain_op->set_config(cfg);
     * }
     * ```
     */
    template <typename ConcreteOpType>
    std::shared_ptr<ConcreteOpType> get_operation(const std::string& name) const
    {
        for (const auto& [operation, op_name] : m_operations) {
            if (op_name == name) {
                return std::dynamic_pointer_cast<ConcreteOpType>(operation);
            }
        }
        return nullptr;
    }

    /**
     * @brief Configure operation by name
     * @tparam ConcreteOpType The expected concrete operation type
     * @param name Name of the operation to configure
     * @param configurator Function that configures the operation
     * @return True if operation was found and configured, false otherwise
     *
     * Provides a safe way to configure named operations in the pipeline. The
     * configurator function is only called if an operation with the given name
     * exists and is of the expected type.
     *
     * Example:
     * ```cpp
     * bool configured = pipeline->configure_operation<SpectralTransformer<>>("pitch_shift",
     *     [](auto op) {
     *         SpectralTransformerConfig cfg;
     *         cfg.pitch_ratio = 1.5;
     *         cfg.window_size = 2048;
     *         op->set_config(cfg);
     *     });
     * ```
     */
    template <typename ConcreteOpType>
    bool configure_operation(const std::string& name,
        const std::function<void(std::shared_ptr<ConcreteOpType>)>& configurator)
    {
        for (auto& [operation, op_name] : m_operations) {
            if (op_name == name) {
                if (auto concrete_op = std::dynamic_pointer_cast<ConcreteOpType>(operation)) {
                    configurator(concrete_op);
                    return true;
                }
            }
        }
        return false;
    }

    /** @brief Every stage in execution order. Invalid after an add or a removal. */
    [[nodiscard]] const std::vector<Stage>& operations() const { return m_operations; }

    /** @brief The first operation of this type, in execution order, or null. */
    template <typename ConcreteOpType>
    [[nodiscard]] std::shared_ptr<ConcreteOpType> get_operation() const
    {
        for (const auto& [operation, name] : m_operations) {
            if (auto concrete = std::dynamic_pointer_cast<ConcreteOpType>(operation)) {
                return concrete;
            }
        }
        return nullptr;
    }

    /**
     * @brief Configure the first operation of this type.
     * @return False when there is none.
     */
    template <typename ConcreteOpType>
    bool configure_operation(const std::function<void(std::shared_ptr<ConcreteOpType>)>& configurator)
    {
        auto concrete = get_operation<ConcreteOpType>();
        if (!concrete) {
            return false;
        }
        configurator(std::move(concrete));
        return true;
    }

    /**
     * @brief Remove the first stage running this operation.
     * @return False when it is not in the pipeline.
     */
    bool remove_operation(const std::shared_ptr<Operation>& operation)
    {
        const auto it = std::ranges::find(m_operations, operation, &Stage::first);
        if (it == m_operations.end()) {
            return false;
        }
        m_operations.erase(it);
        return true;
    }

    /**
     * @brief Get number of operations in pipeline
     * @return Number of operations currently in the pipeline
     */
    [[nodiscard]] size_t operation_count() const
    {
        return m_operations.size();
    }

    /**
     * @brief Clear all operations
     *
     * Removes all operations from the pipeline, leaving it empty.
     * The grammar instance is preserved.
     */
    void clear_operations()
    {
        m_operations.clear();
    }

    /**
     * @brief Get all operation names in the pipeline
     * @return Vector of operation names in execution order
     *
     * Returns the names of all operations in the pipeline in the order they
     * will be executed. Unnamed operations appear as empty strings.
     */
    [[nodiscard]] std::vector<std::string> get_operation_names() const
    {
        std::vector<std::string> names;
        names.reserve(m_operations.size());
        std::ranges::transform(m_operations, std::back_inserter(names),
            [](const auto& op_pair) { return op_pair.second; });
        return names;
    }

    /**
     * @brief Remove operation by name
     * @param name Name of the operation to remove
     * @return True if operation was found and removed, false otherwise
     *
     * Removes the first operation with the given name from the pipeline.
     * If multiple operations have the same name, only the first one is removed.
     */
    bool remove_operation(const std::string& name)
    {
        auto it = std::ranges::find_if(m_operations,
            [&name](const auto& op_pair) { return op_pair.second == name; });

        if (it != m_operations.end()) {
            m_operations.erase(it);
            return true;
        }
        return false;
    }

private:
    static void require_fit(const OperationBase::Kind& given, const OperationBase::Kind& taken, const std::string& name)
    {
        if (given != taken) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Pipeline operation '{}' takes {}, and what comes before it gives {}", name, taken.name, given.name);
        }
    }

    void require_connected() const
    {
        if (m_operations.empty()) {
            return;
        }
        auto given = OperationBase::kind_of<InputType>();
        for (const auto& [operation, name] : m_operations) {
            require_fit(given, operation->input_kind(), name);
            given = operation->output_kind();
        }
        if (given != OperationBase::kind_of<OutputType>()) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "Pipeline operation '{}' is the last and gives {}, and the pipeline gives {}",
                m_operations.back().second, given.name, OperationBase::kind_of<OutputType>().name);
        }
    }

    std::shared_ptr<ComputationGrammar> m_grammar; ///< Grammar instance for rule-based operation selection
    std::vector<Stage> m_operations; ///< Operations and their names in execution order
};

/**
 * @brief Factory functions for common pipeline configurations
 *
 * The PipelineFactory namespace provides convenience functions for creating
 * pre-configured pipelines for common use cases. These factories set up
 * typical operation chains and grammar rules for specific domains.
 */
namespace PipelineFactory {

    /**
     * @brief Create an audio processing pipeline
     * @tparam DataType The data type for the pipeline (defaults to std::vector<Kakshya::DataVariant>)
     * @return Shared pointer to a configured audio processing pipeline
     *
     * Creates a pipeline pre-configured for audio processing workflows with
     * typical operations for gain control, temporal effects, and spectral processing.
     * The returned pipeline is ready to use but can be further customized.
     *
     * Example:
     * ```cpp
     * auto audio_pipeline = PipelineFactory::create_audio_pipeline<std::vector<Kakshya::DataVariant>>();
     * auto result = audio_pipeline->process(audio_data, context);
     * ```
     */
    template <ComputeData DataType = std::vector<Kakshya::DataVariant>>
    std::shared_ptr<ComputationPipeline<DataType>> create_audio_pipeline()
    {
        auto pipeline = std::make_shared<ComputationPipeline<DataType>>();

        // Add common audio operations
        // pipeline->create_operation<MathematicalTransformer<DataType>>("gain");
        // pipeline->create_operation<TemporalTransformer<DataType>>("time_effects");
        // pipeline->create_operation<SpectralTransformer<DataType>>("frequency_effects");

        return pipeline;
    }

    /**
     * @brief Create an analysis pipeline
     * @tparam DataType The data type for the pipeline (defaults to std::vector<Kakshya::DataVariant>)
     * @return Shared pointer to a configured analysis pipeline
     *
     * Creates a pipeline pre-configured for data analysis workflows with
     * operations for feature extraction, statistical analysis, and result processing.
     * Suitable for machine learning preprocessing and data science workflows.
     *
     * Example:
     * ```cpp
     * auto analysis_pipeline = PipelineFactory::create_analysis_pipeline<>();
     * auto features = analysis_pipeline->process(raw_data, analysis_context);
     * ```
     */
    template <ComputeData DataType = std::vector<Kakshya::DataVariant>>
    std::shared_ptr<ComputationPipeline<DataType>> create_analysis_pipeline()
    {
        auto pipeline = std::make_shared<ComputationPipeline<DataType>>();

        // Add analysis operations (examples)
        // pipeline->create_operation<FeatureExtractor<DataType>>("feature_extract");
        // pipeline->create_operation<StandardSorter<DataType>>("sort_results");

        return pipeline;
    }

} // namespace PipelineFactory

/**
 * @class GrammarAwareComputeMatrix
 * @brief ComputeMatrix extension that integrates grammar-based operation selection
 *
 * The GrammarAwareComputeMatrix extends the base ComputeMatrix functionality with
 * grammar-based rule processing. This allows for intelligent operation selection
 * and preprocessing based on input data characteristics and execution context.
 *
 * Unlike pipelines that execute operations in sequence, the grammar-aware matrix
 * can dynamically select which operations to apply based on the current data
 * and context, making it suitable for adaptive and conditional processing workflows.
 *
 * ## Usage Patterns
 *
 * ### Basic Grammar Integration
 * ```cpp
 * auto grammar = std::make_shared<ComputationGrammar>();
 * auto matrix = std::make_unique<GrammarAwareComputeMatrix>(grammar);
 *
 * // Grammar rules are applied before any matrix operations
 * auto result = matrix->execute_with_grammar(input_data, context);
 * ```
 *
 * ### Dynamic Operation Selection
 * ```cpp
 * // Grammar rules can dynamically select operations based on data properties
 * ExecutionContext context;
 * context.facets.set(QualitySettings { .mode = "high" });
 *
 * auto processed_data = matrix->execute_with_grammar(input_data, context);
 * // Appropriate operations selected based on quality settings and the data itself
 * ```
 */
class MAYAFLUX_API GrammarAwareComputeMatrix : public ComputeMatrix {
private:
    std::shared_ptr<ComputationGrammar> m_grammar; ///< Grammar instance for rule-based operation selection

public:
    /**
     * @brief Constructor with optional grammar
     * @param grammar Shared pointer to ComputationGrammar instance (creates new if nullptr)
     *
     * Creates a grammar-aware compute matrix with the specified grammar instance.
     * If no grammar is provided, creates a new empty grammar that can be populated
     * with rules later.
     */
    explicit GrammarAwareComputeMatrix(std::shared_ptr<ComputationGrammar> grammar = nullptr)
        : m_grammar(grammar ? std::move(grammar) : std::make_shared<ComputationGrammar>())
    {
    }

    /**
     * @brief Execute operations with grammar rule pre-processing
     * @tparam InputType The input data type
     * @param input Input data to process
     * @param context Execution context containing parameters and metadata
     * @return Processed input data after grammar rule application
     *
     * Applies grammar rules to the input data before any matrix operations.
     * This allows for intelligent preprocessing, operation selection, and
     * parameter configuration based on the input characteristics and context.
     *
     * The process:
     * 1. Wraps input data in Datum structure
     * 2. Searches for matching grammar rules
     * 3. Applies the best matching rule if found
     * 4. Returns processed data or original data if no rules match
     *
     * @note This method focuses on grammar rule application. Use the base
     *       ComputeMatrix methods for actual operation execution.
     */
    template <ComputeData InputType>
    Datum<InputType> execute_with_grammar(const Datum<InputType>& input, const ExecutionContext& context = {})
    {
        static_assert(sizeof(Datum<InputType>) > 0, "Datum incomplete");
        Datum<InputType> current = input;

        if (auto best_rule = m_grammar->find_best_match(current, context)) {
            if (auto rule_result = m_grammar->execute_rule(best_rule->name, current, context)) {
                auto cast_result = safe_any_cast<Datum<InputType>>(*rule_result);
                if (cast_result) {
                    current = *cast_result.value;
                } else {
                    MF_WARN(
                        Journal::Component::Yantra,
                        Journal::Context::Runtime,
                        "Grammar rule '{}' returned incompatible type: {}",
                        best_rule->name,
                        cast_result.error);
                }
            }
        }

        return current;
    }

    /**
     * @brief Execute a named grammar rule explicitly by name.
     * @tparam InputType The input data type.
     * @param rule_name Name of the grammar rule to execute.
     * @param input Input data to process.
     * @param context Execution context containing parameters and metadata.
     * @return Processed data after rule application, or original input if the
     *         rule is not found or returns an incompatible type.
     */
    template <ComputeData InputType>
    Datum<InputType> execute_with_grammar(
        const std::string& rule_name,
        const Datum<InputType>& input,
        const ExecutionContext& context = {})
    {
        Datum<InputType> current = input;
        if (auto rule_result = m_grammar->execute_rule(rule_name, current, context)) {
            auto cast_result = safe_any_cast<Datum<InputType>>(*rule_result);
            if (cast_result) {
                current = *cast_result.value;
            } else {
                MF_WARN(
                    Journal::Component::Yantra,
                    Journal::Context::Runtime,
                    "Grammar rule '{}' returned incompatible type: {}",
                    rule_name,
                    cast_result.error);
            }
        } else {
            MF_WARN(
                Journal::Component::Yantra,
                Journal::Context::Runtime,
                "Grammar rule '{}' not found",
                rule_name);
        }
        return current;
    }

    /**
     * @brief Get the grammar instance
     * @return Shared pointer to the current ComputationGrammar
     *
     * Provides access to the grammar instance for adding rules, querying existing
     * rules, or integrating with other grammar-aware components.
     */
    std::shared_ptr<ComputationGrammar> get_grammar() const
    {
        return m_grammar;
    }

    /**
     * @brief Set grammar instance
     * @param grammar New grammar instance to use
     *
     * Replaces the current grammar with a new instance. Useful for switching
     * between different rule sets or sharing grammars between multiple components.
     */
    void set_grammar(std::shared_ptr<ComputationGrammar> grammar)
    {
        m_grammar = std::move(grammar);
    }

    /**
     * @brief Add a grammar rule directly to the matrix
     * @param rule Rule to add to the grammar
     *
     * Convenience method to add rules directly to the matrix's grammar without
     * needing to access the grammar instance separately. Useful for quick
     * rule addition during matrix configuration.
     */
    void add_grammar_rule(ComputationGrammar::Rule rule)
    {
        m_grammar->add_rule(std::move(rule));
    }

    /**
     * @brief Create a rule builder for this matrix's grammar
     * @param name Unique name for the rule
     * @return RuleBuilder instance for method chaining
     *
     * Provides direct access to the grammar's rule building interface,
     * allowing for fluent rule creation without explicit grammar access.
     *
     * Example:
     * ```cpp
     * matrix->create_grammar_rule("auto_gain")
     *        .matches_type<std::vector<double>>()
     *        .executes([](const auto& input, const auto& ctx) { return input; })
     *        .build();
     * ```
     */
    ComputationGrammar::RuleBuilder create_grammar_rule(const std::string& name)
    {
        return m_grammar->create_rule(name);
    }
};

} // namespace MayaFlux::Yantra
