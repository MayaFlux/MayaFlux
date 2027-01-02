#pragma once

#include "Executors/GpuExecutionContext.hpp"

#include <future>

namespace MayaFlux::Yantra {

class ComputeMatrix;

/**
 * @struct OperationConfig
 * @brief Base of every operation's config struct.
 *
 * Config structs derive from it and are stored whole by
 * ComputeOperation::set_config, keyed by their own type. No string keys are
 * used. MF_DESCRIBE on a config is only needed to read it member by member.
 */
struct OperationConfig {
    OperationConfig() = default;
    OperationConfig(const OperationConfig&) = default;
    OperationConfig(OperationConfig&&) noexcept = default;
    OperationConfig& operator=(const OperationConfig&) = default;
    OperationConfig& operator=(OperationConfig&&) noexcept = default;

    /** @brief Retain a concrete config whole when placed in a parent-config collection. */
    template <typename Config>
        requires(!std::same_as<std::remove_cvref_t<Config>, OperationConfig>
            && std::derived_from<std::remove_cvref_t<Config>, OperationConfig>)
    OperationConfig(Config&& config)
    {
        m_facets.set(std::forward<Config>(config));
    }

    /** @brief Stores a struct under its type identity. */
    template <typename T>
    void set(T value)
    {
        m_facets.set(std::move(value));
    }

    /** @brief The struct of this type, or nullptr when absent. */
    template <typename T>
    [[nodiscard]] const T* get() const
    {
        return m_facets.get<T>();
    }

    /** @brief Apply retained concrete settings to an operation through its parent contract. */
    template <typename Op>
    void apply_to(Op& operation) const
    {
        operation.merge_config(m_facets);
    }

private:
    Facets m_facets;
};

/** @brief Borrowed views of the configs an operation holds. Valid while the operation lives and its configs are not replaced. */
using ConfigRefs = std::vector<std::reference_wrapper<const OperationConfig>>;

/**
 * @struct Supports
 * @brief The config structs an operation class accepts, declared as `using supports`.
 *
 * Single-config is the convention for CPU classes. A class may list several.
 *
 * `using records` lists in the same way the described structs a class attaches
 * to the facets of what it gives. What an operation reads from there beside its
 * data it says with ComputeOperation::needs.
 */
template <typename... Configs>
struct Supports {
    static constexpr size_t count = sizeof...(Configs);

    template <typename C>
    static constexpr bool has = (std::same_as<C, Configs> || ...);

    /** @brief Calls f.template operator()<Config>() for each listed config. */
    template <typename F>
    static void each(F f)
    {
        (f.template operator()<Configs>(), ...);
    }
};

namespace detail {
    template <typename S>
    struct SoleConfig;

    template <typename C>
    struct SoleConfig<Supports<C>> {
        using type = C;
    };
}

/** @brief The only config of a single-config class. Does not compile for a class listing several. */
template <typename Op>
using default_config_t = typename detail::SoleConfig<typename Op::supports>::type;

/**
 * @class OperationBase
 * @brief An operation whatever it takes and gives, for what holds operations of several types.
 */
class OperationBase {
public:
    /** @brief The Datum an operation takes or gives. Equal when the type is. */
    struct Kind {
        std::type_index type;
        /** @brief The name of the type of its data. */
        std::string_view name;

        bool operator==(const Kind& other) const { return type == other.type; }
    };

    /** @brief The Kind of a Datum of this data. */
    template <ComputeData Data>
    [[nodiscard]] static Kind kind_of() { return { .type = typeid(Datum<Data>), .name = Reflect::type_name<Data>() }; }

    virtual ~OperationBase() = default;

    /** @brief What it takes. */
    [[nodiscard]] virtual Kind input_kind() const = 0;

    /** @brief What it gives. */
    [[nodiscard]] virtual Kind output_kind() const = 0;

    /**
     * @brief Run it on a Datum held by an any, as apply_operation does.
     * @return Its output Datum.
     * @throws std::invalid_argument When the any does not hold what input_kind() names.
     */
    [[nodiscard]] virtual std::any apply_any(const std::any& input) = 0;

    /**
     * @brief Hold those records among @p facets that this operation needs.
     *
     * A matrix, a pipeline and a grammar call it with the facets of a call's ExecutionContext.
     */
    virtual void hold_needed(const Facets& facets) = 0;

protected:
    OperationBase() = default;
    OperationBase(const OperationBase&) = default;
    OperationBase(OperationBase&&) noexcept = default;
    OperationBase& operator=(const OperationBase&) = default;
    OperationBase& operator=(OperationBase&&) noexcept = default;
};

/**
 * @class ComputeOperation
 * @brief Base interface for all computational operations in the processing pipeline
 *
 * Defines the core contract for operations that transform data from one type to another.
 * Operations can be parameterized, validated, and composed into complex processing networks.
 *
 * @tparam InputType The data type accepted by this operation
 * @tparam OutputType The data type produced by this operation, defaults to InputType
 */
template <ComputeData InputType = std::vector<Kakshya::DataVariant>, ComputeData OutputType = InputType>
class ComputeOperation : public OperationBase {
public:
    using input_type = Datum<InputType>;
    using output_type = Datum<OutputType>;

    ComputeOperation() = default;

    /**
     * @brief Virtual destructor for proper cleanup of derived classes
     */
    ~ComputeOperation() override = default;

    [[nodiscard]] Kind input_kind() const override { return kind_of<InputType>(); }

    [[nodiscard]] Kind output_kind() const override { return kind_of<OutputType>(); }

    [[nodiscard]] std::any apply_any(const std::any& input) override
    {
        const auto* typed = std::any_cast<input_type>(&input);
        if (!typed) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "The input is not the {} this operation takes", input_kind().name);
        }
        return apply_operation(*typed);
    }

    /**
     * @brief Public synchronous execution interface
     */
    output_type apply_operation(const input_type& input)
    {
        return run_resolved(input, m_last_execution_context);
    }

    /** @brief The same as apply_operation, which runs the dependencies. */
    [[deprecated("apply_operation runs the dependencies")]] output_type apply_operation_with_dependencies(const input_type& input)
    {
        return apply_operation(input);
    }

    /**
     * @brief Convenience overload for direct data processing (backward compatibility)
     * @param data Raw data to be processed
     * @return Transformed output as Datum context
     */
    output_type operator()(const InputType& data)
    {
        return apply_operation(input_type { data });
    }

    /**
     * @brief Convenience overload that extracts just the data from result
     * @param data Raw data to be processed
     * @return Just the transformed data (no metadata/recursion)
     */
    OutputType apply_to_data(const InputType& data)
    {
        return apply_operation(input_type { data }).data;
    }

    /**
     * @brief Validates if the input data meets the operation's requirements
     * @param input Data to validate
     * @return True if input is valid, false otherwise
     */
    virtual bool validate_input(const input_type&) const { return true; }

    /**
     * @brief Get operation name for debugging/introspection
     */
    [[nodiscard]] virtual std::string get_name() const { return "ComputeOperation"; }

    /**
     * @brief Returns the category of this operation for grammar and registry discovery.
     */
    [[nodiscard]] virtual OperationType get_operation_type() const = 0;

    /**
     * @brief OpUnit interface - operations can act as units in dependency graphs
     */
    output_type execute(const input_type& input)
    {
        m_last_execution_context.mode = ExecutionMode::DEPENDENCY;
        return run_resolved(input, m_last_execution_context);
    }

    /** @brief An operation that runs before this one, over the same input. */
    struct Dependency {
        /** @brief The shared_ptr to the operation, as the type it was added with. */
        std::any instance;
        /** @brief Runs it and adds what it leaves to the facets of the input. */
        std::function<void(input_type&)> run;
        /** @brief Whether it leaves a record of this type. */
        std::function<bool(std::type_index)> gives;
    };

    /**
     * @brief Run another operation over the same input before this one, and give this one the records it leaves.
     *
     * It may give any type of data, which is dropped: what comes over are the facets it sets,
     * such as the analysis of an analyzer. They run in the order added, each seeing the records
     * of those before, on every run of this operation: alone, or in a matrix, a chain, a
     * pipeline or a grammar. The input's own containers stay.
     *
     * @throws std::invalid_argument When there is no operation.
     */
    template <typename Op>
        requires std::same_as<typename Op::input_type, input_type>
    void add_dependency(std::shared_ptr<Op> operation)
    {
        require_dependency(operation != nullptr);
        m_dependencies.push_back({
            .instance = operation,
            .run = [operation](input_type& input) { merge_records(input.facets, operation->apply_operation(input).facets); },
            .gives = [operation](std::type_index record) { return leaves_record(*operation, record); },
        });
    }

    /**
     * @brief As above, and put the data it gives in a member of a record.
     * @code
     * decoder->add_dependency(encoder, &Scene::features);
     * @endcode
     */
    template <typename Op, typename Member>
        requires std::same_as<typename Op::input_type, input_type>
        && detail::MemberHolding<Member, std::remove_cvref_t<decltype(std::declval<typename Op::output_type>().data)>>
    void add_dependency(std::shared_ptr<Op> operation, Member member)
    {
        require_dependency(operation != nullptr);
        m_dependencies.push_back({
            .instance = operation,
            .run = [operation, member](input_type& input) {
                const auto result = operation->apply_operation(input);
                merge_records(input.facets, result.facets);
                detail::put_member(input.facets, member, result.data); },
            .gives = [operation](std::type_index record) { return record == typeid(typename detail::member_of<Member>::record_type) || leaves_record(*operation, record); },
        });
    }

    /** @brief The operations that run before this one, in order. */
    [[nodiscard]] const std::vector<Dependency>& get_dependencies() const { return m_dependencies; }

    /**
     * @brief Hold a record for every run whose input carries none of its type.
     *
     * For what stays while the data changes, such as the prompt of a model that watches a camera.
     * It stays until another takes its place.
     */
    template <typename Record>
    void hold(Record record)
    {
        m_facets.set(std::move(record));
    }

    void hold_needed(const Facets& facets) override
    {
        for (const auto& need : m_needs) {
            need.share(m_facets, facets);
        }
    }

    /**
     * @brief Whether every record this operation needs is there.
     *
     * A grammar asks before it chooses an operation.
     * @param carried Facets of the input.
     * @param called Facets of the call's ExecutionContext.
     * @return True when each is carried, comes with the call, is held, or is left by a dependency.
     */
    [[nodiscard]] bool has_needed(const Facets& carried, const Facets& called = {}) const
    {
        return std::ranges::all_of(m_needs, [&](const Need& need) {
            return need.in(carried) || need.in(called) || need.in(m_facets)
                || std::ranges::any_of(m_dependencies, [&](const Dependency& dependency) { return dependency.gives(need.type); });
        });
    }

    /** @brief Whether this operation said with gives() that it leaves a record of this type. */
    [[nodiscard]] bool gives_record(std::type_index record) const { return std::ranges::contains(m_gives, record); }

    void set_last_execution_context(const ExecutionContext& ctx)
    {
        m_last_execution_context = ctx;
    }

    [[nodiscard]] const ExecutionContext& get_last_execution_context() const
    {
        return m_last_execution_context;
    }

    void set_pre_execution_hook(const OperationHookCallback& hook)
    {
        m_last_execution_context.pre_execution_hook = hook;
    }

    void set_post_execution_hook(const OperationHookCallback& hook)
    {
        m_last_execution_context.post_execution_hook = hook;
    }

    void set_reconstruction_callback(const ReconstructionCallback& callback)
    {
        m_last_execution_context.reconstruction_callback = callback;
    }

    /**
     * @brief Stores a config struct, whole, under its own type.
     * @tparam Config A struct deriving from OperationConfig.
     */
    template <typename Config>
        requires std::derived_from<Config, OperationConfig>
    void set_config(Config config)
    {
        m_facets.set(std::move(config));
    }

    /**
     * @brief The stored config struct of type Config, or nullptr when absent.
     */
    template <typename Config>
        requires std::derived_from<Config, OperationConfig>
    [[nodiscard]] const Config* resolved_config() const
    {
        return m_facets.get<Config>();
    }

    /**
     * @brief The stored config struct of type Config, or its defaults when none was set.
     */
    template <typename Config>
        requires std::derived_from<Config, OperationConfig>
    [[nodiscard]] const Config& config() const
    {
        if (const auto* stored = m_facets.get<Config>()) {
            return *stored;
        }
        static const Config defaults {};
        return defaults;
    }

    /**
     * @brief Adds the config structs of @p incoming, replacing stored ones of the same type.
     */
    void merge_config(const Facets& incoming)
    {
        m_facets.merge(incoming);
    }

    /** @brief Everything stored on this operation, its config structs among it. */
    [[nodiscard]] const Facets& stored_facets() const noexcept { return m_facets; }

    /**
     * @brief The base view of the config structs this operation holds.
     *
     * Families and concrete operations override this with stored_configs().
     * The default is empty.
     */
    [[nodiscard]] virtual ConfigRefs configs() const
    {
        return {};
    }

    /**
     * @brief The stored configs among those listed, in listed order.
     */
    template <typename... Configs>
    [[nodiscard]] ConfigRefs stored_configs(Supports<Configs...>) const
    {
        ConfigRefs stored;
        (
            [&] {
                if (const auto* found = resolved_config<Configs>()) {
                    stored.emplace_back(*found);
                }
            }(),
            ...);
        return stored;
    }

protected:
    /** @brief Say that a run reads this record beside its data. Read it with record_for. */
    template <typename Record>
    void needs()
    {
        if (!std::ranges::contains(m_needs, std::type_index(typeid(Record)), &Need::type)) {
            m_needs.push_back({
                .type = typeid(Record),
                .in = [](const Facets& facets) { return facets.get<Record>() != nullptr; },
                .share = [](Facets& to, const Facets& from) { return to.share<Record>(from); },
            });
        }
    }

    /**
     * @brief Say that a run leaves this record on the facets of what it gives.
     *
     * For what is known when the operation is made. A class that always leaves one lists it in `records`.
     */
    template <typename Record>
    void gives()
    {
        if (!gives_record(typeid(Record))) {
            m_gives.emplace_back(typeid(Record));
        }
    }

    /** @brief The record the input carries, or else the one that is held, or null. */
    template <typename Record>
    [[nodiscard]] const Record* record_for(const input_type& input) const
    {
        const auto* carried = input.facets.template get<Record>();
        return carried ? carried : m_facets.get<Record>();
    }

    /** @brief The input with what the dependencies leave, which they are run for. */
    [[nodiscard]] input_type resolved(const input_type& input) const
    {
        input_type out = input;
        for (const auto& dependency : m_dependencies) {
            dependency.run(out);
        }
        return out;
    }

    /**
     * @brief Executes the computational transformation on the input data
     * @param input Data to be processed
     * @return Transformed output data
     */
    virtual output_type operation_function(const input_type& input) = 0;

    /**
     * @brief Internal execution method - ComputeMatrix can access this
     * @param input Input data wrapped in IO
     * @param context Execution context with mode, threading, etc.
     * @return Processed output
     */
    virtual output_type apply_operation_internal(const input_type& input, const ExecutionContext& context)
    {
        switch (context.mode) {
        case ExecutionMode::ASYNC:
            // Return the result of the future (this might need different handling)
            return apply_operation_async(input).get();

        case ExecutionMode::PARALLEL:
            return apply_operation_parallel(input, context);

        case ExecutionMode::CHAINED:
            return apply_operation_chained(input, context);

        case ExecutionMode::DEPENDENCY:
        case ExecutionMode::SYNC:
        default:
            return apply_hooks(input, context);
        }
    }

    /**
     * @brief Optional async implementation - default delegates to operation_function
     */
    virtual std::future<output_type> apply_operation_async(const input_type& input)
    {
        return std::async(std::launch::async, [this, input]() {
            return apply_hooks(input, m_last_execution_context);
        });
    }

    /**
     * @brief Optional parallel-aware implementation - default delegates to operation_function
     */
    virtual output_type apply_operation_parallel(const input_type& input, const ExecutionContext& ctx)
    {
        return apply_hooks(input, ctx);
    }

    /**
     * @brief Optional chain-aware implementation - default delegates to operation_function
     */
    virtual output_type apply_operation_chained(const input_type& input, const ExecutionContext& ctx)
    {
        return apply_hooks(input, ctx);
    }

    /**
     * @brief Convert processed double data back to OutputType using metadata and optional callback
     */
    output_type convert_result(std::vector<std::vector<double>>& result_data, DataStructureInfo& metadata)
    {
        std::any any_data = metadata;

        if (m_last_execution_context.reconstruction_callback) {
            auto reconstructed = m_last_execution_context.reconstruction_callback(result_data, any_data);
            auto result = safe_any_cast<output_type>(reconstructed);
            if (result) {
                return *result.value;
            }

            MF_WARN(
                Journal::Component::Yantra,
                Journal::Context::Runtime,
                "Reconstruction callback type mismatch: {}",
                result.error);
        }

        return OperationHelper::reconstruct_from_double<output_type>(result_data, metadata);
    }

    output_type apply_hooks(const input_type& input, const ExecutionContext& context)
    {
        if (context.pre_execution_hook) {
            std::any input_any = const_cast<input_type&>(input);
            context.pre_execution_hook(input_any);
        }

        auto result = operation_function(input);

        if (context.post_execution_hook) {
            std::any result_any = &result;
            context.post_execution_hook(result_any);
        }
        return result;
    }

    ExecutionContext m_last_execution_context;

private:
    struct Need {
        std::type_index type;
        bool (*in)(const Facets&);
        bool (*share)(Facets&, const Facets&);
    };

    output_type run_resolved(const input_type& input, const ExecutionContext& context)
    {
        return m_dependencies.empty() ? apply_operation_internal(input, context) : apply_operation_internal(resolved(input), context);
    }

    static void require_dependency(bool given)
    {
        if (!given) {
            error<std::invalid_argument>(Journal::Component::Yantra, Journal::Context::Runtime,
                std::source_location::current(), "A dependency requires an operation instance");
        }
    }

    static void merge_records(Facets& to, Facets from)
    {
        from.erase(container_key<Kakshya::SignalSourceContainer>());
        from.erase(container_key<Kakshya::CompositeContainer>());
        from.erase(container_key<Kakshya::TensorContainer>());
        from.erase(container_key<Kakshya::MeshAssemblyContainer>());
        to.merge(from);
    }

    template <typename Op>
    [[nodiscard]] static bool leaves_record(const Op& operation, std::type_index record)
    {
        bool listed = operation.gives_record(record);
        if constexpr (requires { typename Op::records; }) {
            Op::records::each([&]<typename Record>() { listed = listed || record == typeid(Record); });
        }
        return listed;
    }

    std::vector<Dependency> m_dependencies;
    std::vector<Need> m_needs;
    std::vector<std::type_index> m_gives;
    Facets m_facets;

    friend class ComputeMatrix;
};

// Type aliases for common operation patterns
using DataOperation = ComputeOperation<Kakshya::DataVariant>;
using ContainerOperation = ComputeOperation<std::shared_ptr<Kakshya::SignalSourceContainer>>;
using RegionOperation = ComputeOperation<Kakshya::Region>;
using RegionGroupOperation = ComputeOperation<Kakshya::RegionGroup>;
using SegmentOperation = ComputeOperation<std::vector<Kakshya::RegionSegment>>;

}
