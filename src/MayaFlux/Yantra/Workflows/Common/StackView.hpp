#pragma once

#include "AudioPlayer.hpp"
#include "ConfigView.hpp"

#include "MayaFlux/Portal/Forma/Primitives/Located.hpp"

#include "MayaFlux/Yantra/Transformers/ConvolutionTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/MathematicalTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/SpectralTransformer.hpp"
#include "MayaFlux/Yantra/Transformers/TemporalTransformer.hpp"

/**
 * @file StackView.hpp
 * @brief The edits waiting on a source, in the order they were made, each applied up to or on its own.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @brief The settings of one operation of an edit row, held as the transformer that runs them takes them.
 *
 * A row carries a list of these, run in order, so one row is one operation or a combination of several.
 * The row's region holds them as std::vector<EditConfig>.
 */
using EditConfig = std::variant<std::shared_ptr<SpectralTransformerConfig>, std::shared_ptr<TemporalTransformerConfig>,
    std::shared_ptr<MathematicalTransformerConfig>, std::shared_ptr<ConvolutionTransformerConfig>>;

/**
 * @class StackView
 * @brief The rows of an AudioSource's stack: edits of any operations, the pitch drawn and the level drawn.
 *
 * A heading with a close button is above the rows. Each row has a button that takes it in or out ("on", "off"), its name, "to here", which asks
 * for everything from the first row to it to be applied, and "x", which removes it. Under the
 * rows "apply all" asks for every row and "clear" removes them all. Pressing a row's name
 * selects it, and the settings of a selected edit are shown below in a ConfigView, a tree for each
 * operation of the row, where everything of each can be changed. The view asks, and whoever holds it does.
 *
 * It shows the source the given function returns, and lays itself out again when that source's
 * stack, names or the selected row change. Use it from the graphics thread, hold it by
 * shared_ptr, build() it, call follow() once a frame and clear() it before letting go.
 */
class MAYAFLUX_API StackView : public std::enable_shared_from_this<StackView> {
public:
    /** @brief What the view asks of whoever holds it. */
    struct Events {
        std::function<void(size_t)> to_here; ///< Apply this row and every one before it
        std::function<void()> apply_all;
        std::function<void()> clear; ///< Remove every row
        std::function<void(size_t)> remove;
        std::function<void(size_t, bool)> enable;
        std::function<void()> close; ///< The panel's own close button was pressed
        std::function<void()> edit; ///< Show what an edit is made of again, from a button in the heading shown only when this is set
    };

    StackView(Portal::Forma::Surface surface, std::function<std::shared_ptr<AudioSource>()> source, Events events);

    void build(const Kinesis::AABB2D& box);
    void clear();

    /** @brief Lay out again when what it shows has changed, and follow the config. Call once a frame. */
    void follow();

    /** @brief Select a row, or none for an index past the end. */
    void select(size_t row);

    [[nodiscard]] std::optional<size_t> selected() const { return m_selected; }

    /**
     * @brief Where a part is: "close", "edit", "row n", "enable n", "to here n", "remove n", "apply all" or "clear",
     *        counting rows from 0. Nothing for what is not shown.
     */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(std::string_view part) const;

    /** @brief The config of the selected edit, or null. */
    [[nodiscard]] const std::shared_ptr<ConfigView>& config() const { return m_config; }

private:
    [[nodiscard]] std::string signature() const;
    [[nodiscard]] std::string name_of(const AudioSource& source, size_t row) const;
    void layout();

    Portal::Forma::Surface m_surface;
    std::function<std::shared_ptr<AudioSource>()> m_source;
    Events m_events;
    Kinesis::AABB2D m_box {};
    bool m_built { false };
    std::string m_laid;
    std::optional<size_t> m_selected;
    std::vector<uint32_t> m_elements;
    Portal::Forma::Located<std::string> m_parts;
    std::shared_ptr<ConfigView> m_config;
    std::shared_ptr<void> m_held; ///< What the config's tree reads, kept alive with it
};

} // namespace MayaFlux::Yantra::Common
