#include "StackView.hpp"

#include "MayaFlux/Portal/Forma/Forma.hpp"
#include "MayaFlux/Portal/Text/Icons.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"

namespace MayaFlux::Yantra::Common {

namespace Forma = Portal::Forma;

namespace {

    using Held = std::shared_ptr<std::vector<EditConfig>>;

    /** The configs of the nth edit among the rows, as a copy that shares them, or null. */
    Held config_of(const AudioSource& source, size_t row)
    {
        if (!source.queued || row >= source.stack.size() || source.stack[row].first != AudioAction::Edit) {
            return nullptr;
        }
        const auto before = static_cast<size_t>(std::count_if(source.stack.begin(),
            source.stack.begin() + static_cast<std::ptrdiff_t>(row),
            [](const auto& entry) { return entry.first == AudioAction::Edit; }));
        if (before >= source.queued->regions.size()) {
            return nullptr;
        }
        const auto* held = source.queued->regions[before].get<std::vector<EditConfig>>();
        return held ? std::make_shared<std::vector<EditConfig>>(*held) : nullptr;
    }

    template <typename E, typename Config>
    std::string operation_name(const Config& config)
    {
        return std::string(Reflect::enum_to_string(static_cast<E>(config.operation)));
    }

    /** The operations of a row, in the order they run, a selection gain with its gain. */
    std::string operations_of(const std::vector<EditConfig>& configs)
    {
        std::string out;
        for (const auto& one : configs) {
            const std::string name = std::visit([](const auto& pointer) -> std::string {
                using Config = std::decay_t<decltype(*pointer)>;
                if constexpr (std::is_same_v<Config, SpectralTransformerConfig>) {
                    if (static_cast<SpectralOperation>(pointer->operation) == SpectralOperation::SELECTION_GAIN) {
                        return std::format("gain x{:.2g}", pointer->inside_gain);
                    }
                    return operation_name<SpectralOperation>(*pointer);
                } else if constexpr (std::is_same_v<Config, TemporalTransformerConfig>) {
                    return operation_name<TemporalOperation>(*pointer);
                } else if constexpr (std::is_same_v<Config, MathematicalTransformerConfig>) {
                    return operation_name<MathematicalOperation>(*pointer);
                } else {
                    return operation_name<ConvolutionOperation>(*pointer);
                }
            },
                one);
            out += (out.empty() ? "" : " + ") + name;
        }
        return out;
    }

    /** One tree for a row's only operation, or a tree of them for a combination. */
    AccessorTree members_of(const std::vector<EditConfig>& configs)
    {
        AccessorTree root { .name = "edit" };
        for (const auto& one : configs) {
            root.trees.push_back(std::visit([](const auto& pointer) { return members(pointer); }, one));
        }
        return root.trees.size() == 1 ? std::move(root.trees.front()) : std::move(root);
    }

}

StackView::StackView(Forma::Surface surface, std::function<std::shared_ptr<AudioSource>()> source, Events events)
    : m_surface(std::move(surface))
    , m_source(std::move(source))
    , m_events(std::move(events))
{
}

std::string StackView::name_of(const AudioSource& source, size_t row) const
{
    switch (source.stack[row].first) {
    case AudioAction::Pitch:
        return "pitch curve";
    case AudioAction::Level:
        return "level curve";
    case AudioAction::Edit:
        break;
    }
    const auto held = config_of(source, row);
    const auto before = static_cast<size_t>(std::count_if(source.stack.begin(),
        source.stack.begin() + static_cast<std::ptrdiff_t>(row),
        [](const auto& entry) { return entry.first == AudioAction::Edit; }));
    const std::string label = source.queued && before < source.queued->regions.size()
        ? source.queued->regions[before].label.value_or("edit")
        : "edit";
    return held ? std::format("{} {}", label, operations_of(*held)) : label;
}

std::string StackView::signature() const
{
    const auto source = m_source();
    if (!source) {
        return {};
    }
    source->reconcile_stack();
    std::string out = std::format("{}|{}", static_cast<const void*>(source.get()),
        m_selected ? static_cast<long>(*m_selected) : -1L);
    for (size_t row = 0; row < source->stack.size(); ++row) {
        out += std::format("|{}{}{}", static_cast<int>(source->stack[row].first), source->stack[row].second ? '+' : '-',
            name_of(*source, row));
    }
    return out;
}

void StackView::build(const Kinesis::AABB2D& box)
{
    m_box = box;
    m_built = true;
    layout();
}

void StackView::clear()
{
    if (m_config) {
        m_config->clear();
        m_config.reset();
    }
    m_held.reset();
    for (const uint32_t id : m_elements) {
        Forma::destroy(m_surface, id);
    }
    m_elements.clear();
    m_parts.clear();
    m_laid.clear();
    m_built = false;
}

void StackView::select(size_t row)
{
    const auto source = m_source();
    m_selected = source && row < source->stack.size() ? std::optional<size_t> { row } : std::nullopt;
}

void StackView::follow()
{
    if (!m_built) {
        return;
    }
    if (signature() != m_laid) {
        layout();
    }
    if (m_config) {
        m_config->follow();
    }
}

void StackView::layout()
{
    if (m_config) {
        m_config->clear();
        m_config.reset();
    }
    m_held.reset();
    for (const uint32_t id : m_elements) {
        Forma::destroy(m_surface, id);
    }
    m_elements.clear();
    m_parts.clear();

    const auto source = m_source();
    if (!source) {
        m_laid = signature();
        return;
    }
    source->reconcile_stack();
    if (m_selected && *m_selected >= source->stack.size()) {
        m_selected.reset();
    }

    const auto metrics = AudioPlayer::Metrics::of(m_surface);
    AudioPlayer::dress(m_surface, m_elements,
        { .min = { m_box.min.x - metrics.pad.x, m_box.min.y - metrics.pad.y }, .max = { m_box.max.x + metrics.pad.x, m_box.max.y + metrics.pad.y } },
        palette().ground, 6.0F);
    const auto& look = palette();
    const float step = metrics.row + metrics.gap.y;
    const float left = m_box.min.x;
    const float right = m_box.max.x;
    float top = m_box.max.y;

    const auto cell = [&](float from, float to, float y) {
        return Kinesis::AABB2D { .min = { from, y - metrics.row }, .max = { to, y } };
    };

    const float enable_wide = metrics.width_of("off");
    const float here_wide = metrics.width_of("to here");
    const std::string cross = Portal::Text::icon_or(Portal::Text::Icon::Close, "x");
    const float remove_wide = metrics.width_of(cross);
    const float name_left = left + enable_wide + metrics.gap.x;
    const float name_right = right - here_wide - remove_wide - 2.0F * metrics.gap.x;

    const float close_wide = remove_wide;
    float names_end = right - close_wide - metrics.gap.x;
    if (m_events.edit) {
        const float edit_wide = metrics.width_of("edit");
        const auto edit_box = cell(names_end - edit_wide, names_end, top);
        AudioPlayer::button(m_surface, metrics, m_elements, edit_box, "edit", [weak = weak_from_this()] {
            if (const auto self = weak.lock(); self && self->m_events.edit) {
                self->m_events.edit();
            }
        });
        m_parts.emplace_back("edit", edit_box);
        names_end = edit_box.min.x - metrics.gap.x;
    }
    AudioPlayer::label(m_surface, metrics, m_elements, cell(left, names_end, top), "stack", look.heading);
    const auto close_box = cell(right - close_wide, right, top);
    AudioPlayer::button(m_surface, metrics, m_elements, close_box, cross, [weak = weak_from_this()] {
        if (const auto self = weak.lock(); self && self->m_events.close) {
            self->m_events.close();
        }
    });
    m_parts.emplace_back("close", close_box);
    top -= step;

    const size_t fit = static_cast<size_t>(std::max(0.0F, (top - m_box.min.y - 2.0F * step) / step));
    const size_t shown = std::min(source->stack.size(), std::max<size_t>(fit / 2, 1));

    for (size_t row = 0; row < shown; ++row) {
        const bool chosen = m_selected == row;
        const bool on = source->stack[row].second;
        if (chosen) {
            AudioPlayer::dress(m_surface, m_elements, cell(left, right, top), look.chosen_wash, 4.0F);
        }

        const auto enable_box = cell(left, left + enable_wide, top);
        AudioPlayer::button(m_surface, metrics, m_elements, enable_box, on ? "on" : "off",
            [weak = weak_from_this(), row, on] {
                if (const auto self = weak.lock(); self && self->m_events.enable) {
                    self->m_events.enable(row, !on);
                }
            },
            on ? look.chosen_edge : look.control);
        m_parts.emplace_back(std::format("enable {}", row), enable_box);

        const auto name_box = cell(name_left, name_right, top);
        AudioPlayer::button(m_surface, metrics, m_elements, name_box, name_of(*source, row),
            [weak = weak_from_this(), row] {
                if (const auto self = weak.lock()) {
                    self->select(row);
                }
            },
            on ? look.control : look.faded);
        m_parts.emplace_back(std::format("row {}", row), name_box);

        const auto here_box = cell(name_right + metrics.gap.x, name_right + metrics.gap.x + here_wide, top);
        AudioPlayer::button(m_surface, metrics, m_elements, here_box, "to here", [weak = weak_from_this(), row] {
            if (const auto self = weak.lock(); self && self->m_events.to_here) {
                self->m_events.to_here(row);
            }
        });
        m_parts.emplace_back(std::format("to here {}", row), here_box);

        const auto remove_box = cell(right - remove_wide, right, top);
        AudioPlayer::button(m_surface, metrics, m_elements, remove_box, cross, [weak = weak_from_this(), row] {
            if (const auto self = weak.lock(); self && self->m_events.remove) {
                self->m_events.remove(row);
            }
        });
        m_parts.emplace_back(std::format("remove {}", row), remove_box);
        top -= step;
    }
    if (shown < source->stack.size()) {
        AudioPlayer::label(m_surface, metrics, m_elements, cell(left, right, top),
            std::format("{} more rows", source->stack.size() - shown), look.faded);
        top -= step;
    }

    const float apply_wide = metrics.width_of("apply all");
    const auto apply_box = cell(left, left + apply_wide, top);
    AudioPlayer::button(m_surface, metrics, m_elements, apply_box, "apply all", [weak = weak_from_this()] {
        if (const auto self = weak.lock(); self && self->m_events.apply_all) {
            self->m_events.apply_all();
        }
    });
    m_parts.emplace_back("apply all", apply_box);
    const auto clear_box = cell(apply_box.max.x + metrics.gap.x, apply_box.max.x + metrics.gap.x + metrics.width_of("clear"), top);
    AudioPlayer::button(m_surface, metrics, m_elements, clear_box, "clear", [weak = weak_from_this()] {
        if (const auto self = weak.lock(); self && self->m_events.clear) {
            self->m_events.clear();
        }
    });
    m_parts.emplace_back("clear", clear_box);
    top -= step + metrics.gap.y;

    if (m_selected) {
        if (const auto held = config_of(*source, *m_selected); held && top - m_box.min.y > 2.0F * step) {
            m_held = held;
            m_config = std::make_shared<ConfigView>(m_surface, members_of(*held));
            m_config->build({ .min = m_box.min, .max = { right, top } });
        }
    }
    m_laid = signature();
}

std::optional<Kinesis::AABB2D> StackView::area(std::string_view part) const
{
    for (const auto& [name, box] : m_parts) {
        if (name == part) {
            return box;
        }
    }
    return std::nullopt;
}

} // namespace MayaFlux::Yantra::Common
