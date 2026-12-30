#pragma once

#include "MayaFlux/Nodes/Node.hpp"
#include "MayaFlux/Transitive/Facet/Accessor.hpp"
#include "MayaFlux/Transitive/Facet/ControlValue.hpp"
#include "MayaFlux/Transitive/Facet/ControlValueStore.hpp"

namespace MayaFlux::Nodes::Network {

class NodeNetwork;

/**
 * @class Control
 * @brief One named control of a network or operator: empty, a value, or a mapped source.
 *
 * A Control converts implicitly from a number, a bool, an enum, a glm::vec2,
 * glm::vec3 or glm::vec4, from a box (a struct of exactly a glm::vec3 `min` and
 * a glm::vec3 `max`, such as Kinesis::SamplerBounds or Kinesis::AABB3D), from a node (BROADCAST) and from a network
 * (ONE_TO_ONE), so a controls struct reads as designated initializers:
 * `net->set({ .decay = 0.6, .amplitude = bell })` or
 * `op->set({ .gravity = glm::vec3(0, -9.8, 0) })`. An empty Control means
 * "leave this alone". Setting a value replaces any source held before it.
 * The owner reads it back as the type it declared: `pending()` and `value()`
 * give a double, and `pending<glm::vec3>()`, `pending<BoundsMode>()` and so on
 * give that type. A read of another type than was set finds nothing.
 *
 * A value may be set from any thread while a block renders. Numbers are atomic,
 * and a vector is written and read under a sequence lock, so it is never seen
 * half written. A value is never lost to a race, only possibly applied twice
 * with the same content. A Control holds one pending value, so a later value
 * replaces one that no block has applied yet. Integers are carried exactly up to 2^53. Attaching, replacing
 * or removing a node or network source belongs outside the block, as with the
 * operator chain. A consumer calls settle() before it reads the value.
 */
class Control : public ControlValue {
public:
    Control() = default;

    template <typename T>
        requires is_value<T>
    Control(T value) noexcept
        : ControlValue(value)
    {
    }

    template <typename Source>
        requires std::derived_from<Source, Node>
    Control(std::shared_ptr<Source> source)
        : m_node(std::move(source))
    {
        set_blank();
    }

    template <typename Source>
        requires std::derived_from<Source, NodeNetwork>
    Control(std::shared_ptr<Source> source)
        : m_network(std::move(source))
    {
        set_blank();
    }

    /**
     * @brief A Control read from any function, once per block.
     *
     * The function is called where a node source would be read, so it must be
     * safe to call there.
     *
     * @tparam T The type the owner reads the control as.
     */
    template <typename T>
        requires is_value<T>
    [[nodiscard]] static Control reading(std::function<T()> read)
    {
        Control control(read ? read() : T {});
        control.m_read = [read = std::move(read)](Control& self) {
            if (read)
                self.ControlValue::observe(read());
        };
        return control;
    }

    Control(const Control&) = default;
    Control(Control&&) noexcept = default;
    Control& operator=(const Control&) = default;
    Control& operator=(Control&&) noexcept = default;
    ~Control() = default;

    /** @brief True when a node or a network feeds this control. */
    [[nodiscard]] bool sourced() const noexcept { return m_node || m_network || m_read; }

    /** @brief True when a network feeds one value per element. */
    [[nodiscard]] bool per_element() const noexcept { return static_cast<bool>(m_network); }

    /** @brief The node that feeds this control, or null. */
    [[nodiscard]] const std::shared_ptr<Node>& node() const noexcept { return m_node; }

    /** @brief The network that feeds this control, or null. */
    [[nodiscard]] const std::shared_ptr<NodeNetwork>& network() const noexcept { return m_network; }

    /** @brief Node count of the source network, or 0 without one. */
    [[nodiscard]] size_t element_count() const;

    /** @brief Value for one element: the network's output there, else the scalar. */
    [[nodiscard]] std::optional<double> at(size_t index) const;

    /** @brief True when a consumer should apply this control now. */
    [[nodiscard]] bool due() const noexcept
    {
        return has_value() && (sourced() || changed());
    }

    /**
     * @brief The value to apply now as type T, or nullopt when nothing is due.
     *
     * A value is returned once per change, a node source every call. A network
     * source is per element and is never returned here; read it with at(). A
     * control set with another type than T returns nothing.
     */
    template <typename T = double>
        requires is_value<T>
    [[nodiscard]] std::optional<T> pending() noexcept
    {
        if (m_network) {
            return std::nullopt;
        }
        if (m_node || m_read) {
            if (!has_value() || width() != width_of<T>()) {
                return std::nullopt;
            }
            return value<T>();
        }
        return ControlValue::pending<T>();
    }

    /**
     * @brief The value now, asking the node or function that feeds it.
     *
     * For a Control nothing refreshes, such as a member of a state(). A node is read as
     * it last ran, so it has to be registered. Not for a network source, see at(). Otherwise
     * as ControlValue::read().
     */
    template <typename T = double>
        requires is_value<T>
    [[nodiscard]] T read(T otherwise = {})
    {
        refresh();
        return ControlValue::read(otherwise);
    }

    /** @brief Reads the node source into value(). Networks call this once per block. */
    void refresh()
    {
        if (m_node) {
            set_scalar(m_node->get_last_output());
        } else if (m_read) {
            m_read(*this);
        }
    }

    /**
     * @brief Takes everything @p incoming holds, so the next due() is true.
     *
     * Between two values this is safe from any thread. When either side holds
     * a source it replaces the source pointers, which belongs outside the block.
     */
    void assign(const Control& incoming)
    {
        if (sourced() || incoming.sourced()) {
            m_node = incoming.m_node;
            m_network = incoming.m_network;
            m_read = incoming.m_read;
        }
        ControlValue::assign(incoming);
    }

    /** @brief Shows the value the owner really has, unless a source is feeding it. */
    template <typename T>
        requires is_value<T>
    void observe(T actual) noexcept
    {
        if (!sourced()) {
            ControlValue::observe(actual);
        }
    }

private:
    std::shared_ptr<Node> m_node;
    std::shared_ptr<NodeNetwork> m_network;
    std::function<void(Control&)> m_read;
};

/**
 * @brief The store of Control members for a NodeNetwork or a NetworkOperator.
 *
 * See ControlValueStore. Every member of the declared struct is a Control or a described struct of them.
 */
using ControlStore = ControlValueStore<Control>;

/**
 * @brief Show in an empty control the value that all of @p elements have, for a read_controls() over several of them.
 *
 * Leaves a control that holds something as it is, and an empty one when there are no elements or they differ.
 */
template <typename Elements, typename Read>
void observe_shared(Control& control, const Elements& elements, const Read& read)
{
    if (control.has_value() || control.sourced() || std::ranges::empty(elements))
        return;
    const auto first = read(*std::ranges::begin(elements));
    if (std::ranges::all_of(elements, [&](const auto& element) { return read(element) == first; }))
        control.observe(first);
}

class NetworkOperator;

/**
 * @struct NetworkFeed
 * @brief One node or network that drives something of a network or an operator.
 */
struct NetworkFeed {
    /** @brief FacetMember<&C::member>::id() of the control it drives, or null for what is not a control. */
    const void* member {};
    bool exciter {}; ///< It excites what it feeds and drives no control
    std::shared_ptr<Node> node;
    std::shared_ptr<NodeNetwork> network; ///< Set instead of node when a network drives it
    std::optional<size_t> element; ///< The one element it drives, or none when it drives them all
};

/**
 * @struct NetworkLink
 * @brief One element of a network acting on another.
 */
struct NetworkLink {
    size_t from {};
    size_t to {};
    double weight { 1.0 };
    const NetworkOperator* by {}; ///< The operator that joins them, or null where the network itself does
};

namespace detail {

    template <typename C>
    void add_feeds(const C& controls, std::vector<NetworkFeed>& feeds)
    {
        std::apply(
            [&](const auto&... member) {
                (
                    [&] {
                        using Described = std::remove_cvref_t<decltype(member)>;
                        using Value = typename Described::value_type;
                        const auto& value = member.get(controls);
                        if constexpr (std::same_as<Value, Control>) {
                            if (value.node() || value.network())
                                feeds.push_back({ .member = FacetMember<Described::pointer>::id(), .node = value.node(), .network = value.network(), .element = {} });
                        } else if constexpr (!ControlSlot<Value>) {
                            add_feeds(value, feeds);
                        }
                    }(),
                    ...);
            },
            Reflect::Generated::Description<C>::members());
    }

    template <typename C>
    [[nodiscard]] const void* control_called(std::string_view name)
    {
        const void* found = nullptr;
        std::apply(
            [&](const auto&... member) {
                ((member.name == name ? void(found = FacetMember<std::remove_cvref_t<decltype(member)>::pointer>::id()) : void()), ...);
            },
            Reflect::Generated::Description<C>::members());
        return found;
    }

}

/**
 * @class DescribedControls
 * @brief What a host says of the struct of controls it declared, for those that do not know its type.
 * @tparam Host NodeNetwork or NetworkOperator.
 */
template <typename Host>
class DescribedControls {
public:
    /** @brief Finds the host again each time, or returns null once it is gone. */
    using Find = std::function<std::shared_ptr<const Host>()>;

    DescribedControls() = default;

    /** @tparam Take Gives the controls of a host as its get() does. */
    template <typename C, C (*Take)(const Host&)>
    [[nodiscard]] static DescribedControls of()
    {
        DescribedControls out;
        out.m_tree = [](const Find& find) {
            const auto taken = std::make_shared<std::optional<C>>();
            const auto take = [find]() -> std::optional<C> {
                const auto host = find();
                return host ? std::optional<C>(Take(*host)) : std::nullopt;
            };
            auto tree = members<C>(Access<C> { .read = [taken, take] { return *taken ? *taken : take(); }, .write = {} },
                std::string(Reflect::short_type_name<C>()));
            tree.sources.push_back({ .refresh = [taken, take] { *taken = take(); }, .release = [taken] { taken->reset(); } });
            return tree;
        };
        out.m_feeds = [](const Host& host) {
            std::vector<NetworkFeed> feeds;
            detail::add_feeds(Take(host), feeds);
            return feeds;
        };
        out.m_called = &detail::control_called<C>;
        return out;
    }

    /** @brief The members of the struct with the values the host holds now, to read. Empty without a struct. */
    [[nodiscard]] AccessorTree tree(const Find& find) const { return m_tree ? m_tree(find) : AccessorTree {}; }

    /** @brief What feeds the controls. */
    [[nodiscard]] std::vector<NetworkFeed> feeds(const Host& host) const { return m_feeds ? m_feeds(host) : std::vector<NetworkFeed> {}; }

    /** @brief The control a parameter mapped by name reaches, or null. */
    [[nodiscard]] const void* called(std::string_view name) const { return m_called ? m_called(name) : nullptr; }

private:
    AccessorTree (*m_tree)(const Find&) = nullptr;
    std::vector<NetworkFeed> (*m_feeds)(const Host&) = nullptr;
    const void* (*m_called)(std::string_view) = nullptr;
};

}
