#pragma once

#include "ScatterTransformer.hpp"

#include "GrainStage.hpp"

namespace MayaFlux::Vruta {
class TaskScheduler;
}

namespace MayaFlux::Buffers {
class BufferManager;
}

/**
 * @file GrainView.hpp
 * @brief Granular's own view of a stream: where its grains land once scattered, the grains as a population placed
 *        by what they measure, and the voices sounding them.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @enum TintedBy
 * @brief What the colour of a grain says, in the strips of the stage and in the space.
 */
enum class TintedBy : uint8_t {
    PLACE, ///< Where in the source it was cut from, along a ramp from deep blue to pale pink, brighter for a louder grain
    SPECTRUM, ///< What its stretch holds, in the colours of the waveform
    USES, ///< How many times the scatter uses it, none dim, brighter for a louder grain
    FIRST_MEASURE, ///< Its rank by the first measure of the space's settings
    SECOND_MEASURE ///< Its rank by the second
};

/**
 * @class GrainView
 * @brief A window of Granular's own over a source: where its grains come from, where the scatter lays them, and the
 *        voices that sound them.
 *
 * On the left a GrainStage: the source's waveform over the strip of grains it was cut into, ribbons to the strip of
 * the grains the scatter laid down, and a band for each output. On the right, a pane beside what it acts on:
 * - "cut", beside the source: the grain length and hop a cut makes grains of, which of the source's grain lists is
 *   used, how far followed grains stray and the voices of the pool, with "cut" and "follow".
 * - "scatter", beside the arrangement: the level and speed grains are sounded at, whether the arrangement loops, and
 *   the whole ScatterTransformerConfig, steps added and removed in place, with "hear" and "render".
 * - "space", below them: the measures that place the grains in the space's window, and whether it has depth.
 * - "selection", between the scatter and the space while grains are selected on the stage: where they were cut and
 *   land, their levels and measures, with "hear", "follow here", "keep" (a new list of them), "drop" (a new list of the
 *   rest) and "clear".
 * Of each only what is read is shown, and a selected row says on the stage what it changes. In a window of its own, a
 * space with a point for each grain, placed across by the first measure of browse(), up by the second and in depth by
 * where it lies in the source, in the colour the waveform gives its stretch. A middle drag turns the space and the
 * wheel goes nearer. Hovering a point sounds its grain and stands cards facing the eye beside it; pressing takes it.
 * With "depth" off the space lies flat instead.
 *
 * - "cut" makes windows of the source, a grain length long a hop apart, its grain list named "grains", in place of
 *   the one before, and uses that list. Changing the grain length or the hop cuts again and leaves the list used.
 * - "hear" sounds the scatter of those grains through the pool, each grain under its own envelope, round and round
 *   while it loops and once while it does not, and sounds it again from the start whenever a setting changes.
 *   Outputs past the source's are folded onto them at equal power.
 * - "follow" sounds grains around the point a press on the waveform set, a hop apart, each up to the stray either side.
 * - "render" sounds the scatter offline, off the frame, and gives the stream to keep.
 *
 * The level, speed and loop are its own, taken from the source when it opens, so nothing here moves Voiced's playback.
 * The source's grain lists and the grain taken are shared, so Voiced shows the lists as lanes. The scatter drawn and
 * the measures of the space are worked out off the frame whenever what they depend on changes.
 * It holds the source and works on its own window, following itself every frame, and on its first frame cuts the
 * grains itself when the source has none. Its calls change the source another view may be drawing, so they belong
 * to the thread windows are drawn on, as its own controls are; from code, call them from a frame callback.
 * Letting go of it stops what it sounds and closes the window. Needs Portal::Forma running.
 *
 * @code
 * auto grains = std::make_unique<Granular::GrainView>(get_scheduler(), get_buffer_manager(), voiced->active(),
 *     [voiced](std::shared_ptr<Kakshya::DynamicSoundStream> made, std::string name) { voiced->add(made, name); });
 * @endcode
 */
class MAYAFLUX_API GrainView {
public:
    /** @brief Given what "render" made, and the name it suggests. */
    using Keep = std::function<void(std::shared_ptr<Kakshya::DynamicSoundStream>, std::string)>;

    GrainView(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
        std::shared_ptr<Common::AudioSource> source, Keep keep = {}, const std::string& title = "Grains");
    /**
     * @brief The settings and the lanes on a surface of yours, in place of a window of its own, and with no window
     *        for the space.
     */
    GrainView(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
        std::shared_ptr<Common::AudioSource> source, Portal::Forma::Surface surface, Keep keep = {});

    ~GrainView();

    GrainView(const GrainView&) = delete;
    GrainView& operator=(const GrainView&) = delete;
    GrainView(GrainView&&) = delete;
    GrainView& operator=(GrainView&&) = delete;

    /** @brief Whether the window of the lanes and settings is open. The space's window may be closed alone. */
    [[nodiscard]] bool open() const;

    /** @brief The window of the lanes and settings. */
    [[nodiscard]] Portal::Forma::Surface& surface();

    /** @brief The space's window, while it was made. */
    [[nodiscard]] std::optional<Portal::Forma::Surface> space() const;

    [[nodiscard]] const std::shared_ptr<Common::AudioSource>& source() const;

    /** @brief The scatter heard, drawn and rendered. Edits from code are heard as edits on the pane are. */
    [[nodiscard]] const std::shared_ptr<ScatterTransformerConfig>& scatter() const;

    /** @brief What places the grains in the space: the first measure across, the second up. */
    [[nodiscard]] const std::shared_ptr<RegionSelectorConfig>& browse() const;

    /** @brief The grain length and hop, in seconds, that cut() and following use. A hop above the length is the length. */
    void set_grain(double seconds, double hop);

    /**
     * @brief The list of the source's grains it works on: the one chosen in the settings or by use(), or the one named
     *        "grains" while none is or the one chosen has left the source. Null when there is none.
     */
    [[nodiscard]] std::shared_ptr<std::vector<Kakshya::RegionSegment>> grains() const;

    /**
     * @brief Work on another list of the source's grains, as choosing it in the settings does.
     * @return False, changing nothing, for a list the source does not hold.
     */
    bool use(const std::shared_ptr<std::vector<Kakshya::RegionSegment>>& list);

    /** @brief Whether the space places grains in depth and turns, or lies flat and faces the eye. In depth to begin with. */
    void set_depth(bool deep);

    [[nodiscard]] bool depth() const;

    /**
     * @brief Stand the space's cards beside a grain, as pointing at its point does but with no sound, or take them down.
     *        Numbers past the grains are ignored. Cards stand only where the space has depth.
     */
    void point_at(std::optional<size_t> number);

    /** @brief What the colour of a grain says. The stage's strips and the space follow. PLACE to begin with. */
    void tint_by(TintedBy by);

    [[nodiscard]] TintedBy tinted_by() const;

    /** @brief Select grains of the list used, by their numbers in it, in place of those selected. None clears the selection. */
    void select(const std::vector<size_t>& numbers);

    /** @brief The numbers in the list used of the grains selected, in order. */
    [[nodiscard]] std::vector<size_t> selected() const;

    /**
     * @brief Make a list of the grains selected, or of those not, and use it. It is named "selection" or "remaining",
     *        in place of one of that name, and shown by Voiced as a lane. The selection is cleared.
     * @param selected True for the grains selected, false for the rest.
     * @return The list, or null where it would be empty or no list is used.
     */
    std::shared_ptr<std::vector<Kakshya::RegionSegment>> keep(bool selected);

    /** @brief Make the source's "grains" list, windows a grain length long a hop apart, and hear that list. */
    void cut();

    /** @brief Sound the scatter of the grains through the pool, or stop it. Nothing sounds with no grains. */
    void hear(bool on);

    /** @brief Sound grains around the play position, or stop. */
    void follow(bool on);

    [[nodiscard]] bool hearing() const;
    [[nodiscard]] bool following() const;

    /** @brief Sound the scatter offline, off the frame; what it makes goes to the Keep given. */
    void render();

    /**
     * @brief A view for VoicedOptions::views: each press opens a GrainView on the active source, kept open with the
     *        workflow, a stream it renders held as a new source.
     */
    [[nodiscard]] static std::pair<std::string,
        std::function<void(const std::shared_ptr<Common::AudioSource>&, std::function<void(std::shared_ptr<Kakshya::DynamicSoundStream>, std::string)>)>>
    offer(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers);

private:
    struct State;

    void begin(const std::shared_ptr<Vruta::TaskScheduler>& scheduler, const std::shared_ptr<Buffers::BufferManager>& buffers,
        std::shared_ptr<Common::AudioSource> source, Portal::Forma::Surface surface, std::optional<Portal::Forma::Surface> space, Keep keep);

    std::shared_ptr<State> m_state;
};

} // namespace MayaFlux::Yantra::Granular
