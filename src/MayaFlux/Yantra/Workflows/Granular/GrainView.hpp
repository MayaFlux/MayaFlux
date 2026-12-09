#pragma once

#include "ScatterTransformer.hpp"

#include "MayaFlux/Yantra/Workflows/Common/Audio/AudioPlayer.hpp"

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
 * @class GrainPlayer
 * @brief The player of a source with the scatter as a lane, and its voices marked on the waveform.
 *
 * The scatter lane is AudioLane::Own: what the scatter makes, start to end across the lane whatever the zoom, a row
 * for each output, each grain a box where it starts and as long as it lasts, as tall as its level there, in the
 * colour the waveform gives the stretch it reads, bright while a voice sounds it, with a line where a loop of it
 * has reached. On the waveform each sounding voice is a tick at the frame it reads, over a wash of its stretch.
 * Each output's band shows the samples it makes, in the colour of the grain loudest there, over a strip with a
 * tick where each grain starts. The wheel over the lane zooms it about the pointer and a drag along it moves what
 * it shows. Hovering names the grain loudest under the pointer, where it was cut from and where it lands, with its
 * level on each output, and marks the stretch it was cut from on the waveform.
 * It lays no regions lane. Use it as Common::AudioPlayer, and call draw_grains() once a frame.
 */
class MAYAFLUX_API GrainPlayer : public Common::AudioPlayer {
public:
    /** @brief A voice: the frames [first, end) it reads and the frame it is at, or nothing while silent. */
    using Voices = std::function<std::vector<std::optional<std::pair<Common::Stretch, uint64_t>>>()>;

    /**
     * @brief The scatter as it sounds: for each grain the frames [first, end) it takes in what the scatter makes,
     *        its level on each output, whether a voice sounds it now, its colour, the frames [first, end) of the
     *        source it was cut from and its number in the grain list; the frames the scatter makes; where a loop of
     *        it is, while one plays; and the samples each output makes, once worked out.
     */
    using Scatter = std::function<std::tuple<std::vector<std::tuple<Common::Stretch, std::vector<double>, bool, glm::vec3, Common::Stretch, size_t>>,
        uint64_t, std::optional<uint64_t>, std::shared_ptr<const std::vector<std::vector<double>>>>()>;

    GrainPlayer(Portal::Forma::Surface surface, std::shared_ptr<Common::AudioSource> source, Events events,
        Voices voices, Scatter scatter);

    /** @brief Draw the scatter and the voices as they are now. */
    void draw_grains();

protected:
    [[nodiscard]] std::vector<LaneSpec> lanes() const override;
    [[nodiscard]] float own_rows() const override { return 3.0F; }
    [[nodiscard]] std::string own_name() const override;
    [[nodiscard]] bool sounding() const override;

    void build_lanes() override;
    void clear_lanes() override;
    void draw_lanes() override;

private:
    /** @brief The frames of a scatter of @p frames its lane shows. */
    [[nodiscard]] Common::Stretch scatter_shown(uint64_t frames) const;

    [[nodiscard]] static size_t scatter_outputs(
        const std::vector<std::tuple<Common::Stretch, std::vector<double>, bool, glm::vec3, Common::Stretch, size_t>>& grains,
        const std::shared_ptr<const std::vector<std::vector<double>>>& sound);

    Voices m_voices;
    Scatter m_scatter;
    std::optional<Portal::Forma::Mapped<std::vector<float>>> m_scatter_boxes;
    std::optional<Portal::Forma::Mapped<std::vector<float>>> m_voice_ticks;
    Common::Stretch m_scatter_shown {}; ///< The frames of the scatter its lane shows; all of them while empty
    std::vector<std::vector<std::pair<float, size_t>>> m_scatter_loudest; ///< Per output and column, the weight and place of the grain loudest there
    std::tuple<const void*, Common::Stretch, size_t> m_columns_for {}; ///< The samples, frames and columns m_columns holds
    std::vector<std::vector<std::pair<float, float>>> m_columns; ///< Per output and column, the least and greatest sample
    std::optional<size_t> m_scatter_hovered; ///< The grain under the pointer, by its place in the scatter
    std::optional<Common::View::Label> m_scatter_note;
    std::optional<float> m_scatter_held; ///< Where a drag along the scatter lane was last
};

/**
 * @class GrainView
 * @brief A window of Granular's own over a source: the scatter of its grains, the grains placed by what they
 *        measure, and a pool of voices heard as the scatter is edited.
 *
 * On the left a GrainPlayer of the source, its scatter lane showing where every grain lands. In a window of its own,
 * a space with a point for each grain, placed across by the first measure of browse(), up by the second and in
 * depth by where it lies in the source, in the colour the waveform gives its stretch. A middle drag turns the space
 * and the wheel goes nearer. Hovering a point sounds its grain and stands cards facing the eye beside it, for it and the
 * grains nearest it, each with the outline of its samples, its number and its time; pressing takes it and moves the
 * play position to it. With "depth" off in the settings the space lies flat instead: the two measures only, facing
 * the eye, no cards and nothing to turn, quicker to sweep. On the right, the settings:
 * the grain length and hop a cut makes grains of, how far grains stray when following the play position, the
 * voices of the pool, whether the space has depth, the measures of the space, and the whole
 * ScatterTransformerConfig, steps added and removed in place. Any list of the source's grains may be heard, chosen in
 * the settings or by pressing a grain in its lane; a list made by an operation in Voiced is drawn, scattered and
 * placed as "grains" is. Of the scatter and the space only what is read is
 * shown: the rows follow the steps' kinds and the measures' analyzers as they change. Selecting a row shows on the
 * stage what it changes and where: the scatter group is the sound, seen in the scatter lane, heard in hear and kept by
 * render, and the space group and "depth" change the space's window alone. Under them:
 * - "cut" makes windows of the source, a grain length long a hop apart, its grain list named "grains", in place of
 *   the one before, and hears that list. Changing the grain length or the hop cuts "grains" again and leaves the
 *   list heard as it is.
 * - "hear" sounds the scatter of those grains through the pool, each grain under its own envelope, round and round
 *   while the source loops and once while it does not, and sounds it again from the start whenever a setting
 *   changes. Outputs past the source's are folded onto them at equal power.
 * - "follow" sounds grains around the play position instead, a hop apart, each up to the stray either side.
 * - "render" sounds the scatter offline, off the frame, and gives the stream to keep.
 *
 * Every grain sounded takes the source's volume as it starts and reads at the source's speed, its envelope lasting
 * as long as it sounds. The scatter drawn and the measures of the space are worked out off the frame whenever what
 * they depend on changes.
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
