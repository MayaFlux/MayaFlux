#pragma once

#include "MayaFlux/Kinesis/Spatial/Bounds.hpp"
#include "MayaFlux/Portal/Forma/Primitives/Mapped.hpp"
#include "MayaFlux/Portal/Forma/Surface.hpp"
#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioSource.hpp"
#include "MayaFlux/Yantra/Workflows/Common/View/View.hpp"

/**
 * @file GrainStage.hpp
 * @brief The source, its grains, and where they land, drawn so that what was done to them can be seen.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @brief The colour a grain takes for a place along a scale, from deep blue through violet and magenta to pale pink.
 *
 * A ramp apart from the waveform's colours, which come from what a stretch holds, so what is read from a grain's
 * colour is not mistaken for what the waveform shows. Positions outside 0 to 1 take the colour of the nearer end.
 */
[[nodiscard]] MAYAFLUX_API glm::vec3 grain_ramp(float unit);

/**
 * @class GrainStage
 * @brief A source's waveform over the grains cut from it, joined by ribbons to where those grains land, over what
 *        each output makes.
 *
 * Top to bottom: a time ruler, the source's waveform in colours by what it holds, and under it a strip of the grains
 * it was cut into, stacked where they overlap. A ribbon runs from each grain there to the grain's place in the
 * strip of what the scatter laid down, which is stacked in the same way, each grain divided across the outputs it
 * sounds on and as bright on each as it is loud there. Under that, a band for each output with the samples it makes,
 * in the colour of the grain loudest at each moment. A grain the scatter does not use is dim in the strip of cuts, one
 * it uses twice has two ribbons, and ribbons that cross are grains that changed their order.
 *
 * Pointing at a laid grain brightens its ribbon and the grain it was cut from; pointing at a cut grain brightens the
 * ribbon of each grain made of it. Either also stands a card between the strips: the samples of the grain under the
 * window it is sounded with, in its colour, and for a laid grain a bar for its level on each output. A press on a laid
 * grain takes it and selects it. Grains wide enough on screen are drawn as the window they sound under, narrower ones
 * as blocks.
 *
 * A grain is selected in either strip, and a grain cut from the source and each laid from it are one grain, by its
 * number in the list. A press selects the grain pressed, with Shift added or taken from those selected; a press where
 * none lies clears the selection; a drag along a strip selects every grain it crosses. The selected stand out in both
 * strips and their ribbons are lit, and the card of the one selected last stays up. A left press on the waveform gives the frame to sought and a press on a laid grain
 * gives its number to taken. The wheel zooms either part about the pointer and a middle drag moves along it.
 * Whoever holds it calls draw() once a frame. Use it from the graphics thread, hold it by shared_ptr, build() it and
 * clear() it before letting go.
 */
class MAYAFLUX_API GrainStage {
public:
    /** @brief A voice: the frames [first, end) it reads and the frame it is at, or nothing while silent. */
    using Voices = std::function<std::vector<std::optional<std::pair<Common::Stretch, uint64_t>>>()>;

    /**
     * @brief A grain laid by the scatter: the frames [first, end) it takes in what the scatter makes, its level on each
     *        output, whether a voice sounds it now, its colour, the frames [first, end) of the source it was cut from
     *        and its number in the list of grains.
     */
    using Placed = std::tuple<Common::Stretch, std::vector<double>, bool, glm::vec3, Common::Stretch, size_t>;

    /**
     * @brief The scatter as it sounds: its grains; the frames it makes; where a loop of it is, while one plays; and the
     *        samples each output makes, once worked out.
     */
    using Scatter = std::function<std::tuple<std::vector<Placed>, uint64_t, std::optional<uint64_t>,
        std::shared_ptr<const std::vector<std::vector<double>>>>()>;

    /**
     * @brief The frames [first, end) of each grain cut from the source, in the list's order, and the colour of each.
     *        A grain with no colour is grey.
     */
    using Cut = std::function<std::pair<std::vector<Common::Stretch>, std::vector<glm::vec3>>()>;

    /** @brief The frame grains are followed around, once one is set. */
    using Place = std::function<std::optional<uint64_t>()>;

    /** @brief A part laid out, as area() gives it. */
    enum class Part : uint8_t {
        Waveform,
        Cuts, ///< The strip of the grains the source was cut into
        Ribbons, ///< Between the strips
        Laid, ///< The strip of the grains the scatter laid
        Outputs ///< The bands of what each output makes
    };

    GrainStage(Portal::Forma::Surface surface, std::shared_ptr<Common::AudioSource> source, Voices voices, Scatter scatter,
        Cut cut, Place place);

    ~GrainStage() = default;

    GrainStage(const GrainStage&) = delete;
    GrainStage& operator=(const GrainStage&) = delete;
    GrainStage(GrainStage&&) = delete;
    GrainStage& operator=(GrainStage&&) = delete;

    /** @brief Given the frame a left press on the waveform lies at. */
    std::function<void(uint64_t)> sought;

    /** @brief Given the number in the list of the grain a press on a laid grain or an output took. */
    std::function<void(size_t)> taken;

    /** @brief Called when the selection changed. */
    std::function<void()> selected;

    /** @brief The numbers in the list of the grains selected, in order. */
    [[nodiscard]] const std::vector<size_t>& selection() const { return m_selection; }

    /** @brief Select these grains, the last shown on the card, and none for an empty list. Numbers past the cut are dropped as it is drawn. */
    void select(const std::vector<size_t>& numbers);

    /** @brief Show a key of the ramp the grains are coloured by, beside the first ruler, or not. */
    void key(bool shown);

    /** @brief Lay out in a box of the surface and draw. */
    void build(const Kinesis::AABB2D& box);

    /** @brief Take it off the surface. */
    void clear();

    /** @brief Draw what the source, the cut and the scatter now hold. Call once a frame. */
    void draw();

    /** @brief Where a part is, or nothing before build() and after clear(). */
    [[nodiscard]] std::optional<Kinesis::AABB2D> area(Part part) const;

    /** @brief Where the card of the grain pointed at or kept is, or nothing while there is none. */
    [[nodiscard]] std::optional<Kinesis::AABB2D> card() const { return m_card_box; }

    /** @brief The frames [first, end) of the source the waveform shows. */
    [[nodiscard]] Common::Stretch shown_of_source() const;

    /** @brief The frames [first, end) of what the scatter makes that the strips and bands show. */
    [[nodiscard]] Common::Stretch shown_of_laid() const;

private:
    void listen(const Kinesis::AABB2D& box, bool source_side);
    void listen_overview(const Kinesis::AABB2D& box, bool source_side);
    void centre_on(bool source_side, float x);
    void assign(std::vector<size_t> numbers, std::optional<size_t> focus);
    void pick(std::optional<size_t> number, bool more);
    [[nodiscard]] uint64_t frame_in(const Kinesis::AABB2D& box, const Common::Stretch& view, float x) const;
    void relabel_rulers();
    void draw_waveform();

    Portal::Forma::Surface m_surface;
    std::shared_ptr<Common::AudioSource> m_source;
    Voices m_voices;
    Scatter m_scatter;
    Cut m_cut;
    Place m_place;
    Common::View::Metrics m_metrics;

    Kinesis::AABB2D m_box {};
    Kinesis::AABB2D m_waveform_box {};
    Kinesis::AABB2D m_cuts_box {};
    Kinesis::AABB2D m_ribbons_box {};
    Kinesis::AABB2D m_laid_box {};
    Kinesis::AABB2D m_outputs_box {};
    Kinesis::AABB2D m_source_overview_box {}; ///< The whole source, with where its grains lie and the part shown
    Kinesis::AABB2D m_laid_overview_box {}; ///< The whole of what the scatter makes, as that
    bool m_built { false };

    Common::Stretch m_source_view {}; ///< What a zoom or drag left shown, once one has
    Common::Stretch m_laid_view {};
    bool m_source_zoomed { false };
    bool m_laid_zoomed { false };
    uint64_t m_laid_frames {};

    Portal::Forma::Mapped<std::vector<float>> m_wave;
    Portal::Forma::Mapped<std::vector<float>> m_ribbons;
    Portal::Forma::Mapped<std::vector<float>> m_boxes;
    Portal::Forma::Mapped<std::vector<float>> m_card;
    std::optional<Kinesis::AABB2D> m_card_box;
    std::vector<size_t> m_selection;
    std::optional<size_t> m_focus; ///< The grain selected last, whose card stays up
    std::optional<std::pair<float, float>> m_band; ///< Across, where a drag along a strip began and now is
    bool m_band_source { false }; ///< Whether that strip is the cuts
    bool m_keyed { false };
    std::vector<uint32_t> m_elements;
    std::vector<Common::View::Label> m_source_ruler;
    std::vector<Common::View::Label> m_laid_ruler;

    std::tuple<Common::Stretch, size_t, uint64_t, const void*> m_wave_for {};
    std::vector<float> m_wave_state;
    std::tuple<const void*, Common::Stretch, size_t> m_columns_for {};
    std::vector<std::vector<std::pair<float, float>>> m_columns;

    std::vector<Placed> m_last_laid;
    std::vector<size_t> m_laid_rows;
    size_t m_laid_row_count { 1 };
    std::vector<Common::Stretch> m_last_cut;
    std::vector<size_t> m_cut_rows;
    size_t m_cut_row_count { 1 };
    std::vector<std::vector<std::pair<float, size_t>>> m_loudest;

    std::optional<size_t> m_hover_laid; ///< A laid grain, by its place among them
    std::optional<size_t> m_hover_cut; ///< A cut grain, by its number in the list
    std::optional<float> m_held; ///< Where a middle drag was last, across
};

} // namespace MayaFlux::Yantra::Granular
