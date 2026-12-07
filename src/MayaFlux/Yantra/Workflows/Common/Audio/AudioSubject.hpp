#pragma once

#include "AudioSource.hpp"
#include "AudioSourceUtils.hpp"
#include "SoundRender.hpp"

#include "MayaFlux/Transitive/Facet/AccessorSources.hpp"
#include "MayaFlux/Transitive/Parallel/AsyncGroup.hpp"
#include "MayaFlux/Yantra/Data/DataIO.hpp"

namespace MayaFlux::Vruta {
class TaskScheduler;
}

namespace MayaFlux::Buffers {
class BufferManager;
}

namespace MayaFlux::IO {
class IOManager;
}

/**
 * @file AudioSubject.hpp
 * @brief Audio streams held as material: measured, marked, edited, played and rendered, apart from whatever shows them.
 */

namespace MayaFlux::Yantra::Common {

/**
 * @class AudioSubject
 * @brief The AudioSources held by a workflow, and what is done to them.
 *
 * It holds streams, measures them, makes further sources of what an operation answered for them,
 * marks and edits them, plays their taps and writes them to files. It knows of no surface: what a view
 * needs to know of a change it asks for through Events.
 *
 * Every source made is measured, and apply() also runs its edits, through take_in(). Without a view that is in
 * line and every call belongs to one thread. A view sets adopting and calls adopt() each frame: the work then
 * runs on another thread and the source is held when adopt() hands it back, so take_in() may be called from any
 * thread. A source returned before it is held must not be read for its spectrum, pitch or peak.
 *
 * @code
 * AudioSubject held(get_scheduler(), get_buffer_manager(), get_io_manager(), "data/tensors/swiftf0/weights.pt");
 * held.take_in(held.make_source(stream, "heard"));
 * @endcode
 */
class MAYAFLUX_API AudioSubject {
public:
    /** @brief What a view is told of. Each may be left empty. */
    struct Events {
        std::function<void()> redraw; ///< Marks, edits or curves of the active source changed
        std::function<void()> described; ///< The selection of the active source changed
        std::function<void(std::string)> said; ///< Something to tell the user, such as what a render started
        std::function<void()> added; ///< A source was made and is now the last of those held, and active
    };

    AudioSubject(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        std::shared_ptr<IO::IOManager> io, std::string pitch_weights);

    /** @brief What is done on the frame with a source once it is measured. */
    using Arrived = std::function<void(std::shared_ptr<AudioSource>)>;

    Events events;

    /**
     * @brief Set by a view that calls adopt() each frame, so take_in() works on another thread. A view whose
     *        window closes clears it after adopt(true), and every call then belongs to one thread again.
     */
    bool adopting { false };
    std::vector<std::shared_ptr<AudioSource>> sources;
    std::shared_ptr<AudioSource> active;

    /** @brief The source a scrub is on, the frame it heads for, and whether it plays again once let go. */
    std::weak_ptr<AudioSource> scrubbed;
    std::shared_ptr<double> scrub_target;
    bool resume_after_scrub { false };

    /** @brief Tell the view something, or nothing when there is none. */
    void say(std::string message);

    // ---- curves ----

    /**
     * Run a measure on channel 0 of a source and give the source what it answers.
     * Null when it fails or the answer does not fit its windows.
     */
    std::shared_ptr<Common::AudioCurves> add_measure(const std::shared_ptr<AudioSource>& source, size_t index);

    [[nodiscard]] AccessorTree records() const;

    // ---- sources ----
    [[nodiscard]] bool holds(const std::shared_ptr<AudioSource>& source) const;

    void measure(AudioSource& source);

    void measure_pitch(AudioSource& source, const std::vector<double>& samples);

    /**
     * A source of a stream, not yet measured or held: give it to take_in().
     * Throws std::invalid_argument when there is no stream or it holds under two frames.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> make_source(std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name);

    /**
     * Measure what @p make gives and pass it to @p then: in the background while adopting, @p then running in
     * adopt(), otherwise in line. Without @p then the source is held last, and made active when none is.
     * In line a failure is thrown to the caller; in the background it is logged and said, and @p then does not run.
     */
    void take_in(std::function<std::shared_ptr<AudioSource>()> make, Arrived then = {});

    /** As above, for a source already made. */
    void take_in(std::shared_ptr<AudioSource> made, Arrived then = {});

    /**
     * Hold what take_in() measured since the last call, and draw what toggle_measure() measured. With @p wait,
     * first wait for all of it, for a view that will call this no more. True when a source was handed back.
     */
    bool adopt(bool wait = false);

    [[nodiscard]] static std::vector<std::pair<std::string, std::string>> offered_measures();

    /**
     * Draw the method at an index for the active source, or take it away when it is drawn. While adopting it is
     * measured on another thread and drawn when adopt() takes it; pressed again before then, it is taken back.
     */
    void toggle_measure(size_t index);

    /** Start writing each file, in the background, and say which were started. */
    std::vector<std::string> write_files(std::vector<RenderFile> files, const Common::SoundRenderConfig& config);

    std::vector<std::string> render_regions(const std::shared_ptr<Kakshya::RegionGroup>& group, const Common::SoundRenderConfig& config);

    std::vector<std::string> render_lanes(const std::vector<std::shared_ptr<AudioSource>>& asked, const Common::SoundRenderConfig& config);

    /** What every tap of the active source sounds, a file for each, or all of them one after the other. */
    std::vector<std::string> render_taps(const Common::SoundRenderConfig& config);

    void revert();

    /**
     * The active source through the first @p rows of its stack that are on, in order, into a new one, through
     * take_in(). What the edits read is taken when this is called, and what is returned is filled only once it is
     * held. Null when none of them is.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> apply(size_t rows = std::numeric_limits<size_t>::max());

    /**
     * The region of the active source's time selection, the whole source when there is none, and of its band, every
     * bin when there is none. Nothing with neither.
     */
    [[nodiscard]] std::optional<Kakshya::Region> selection_region() const;

    /** Put a row of these operations, which run in the order given, at the end of the stack. */
    bool add_edit(Kakshya::Region region, std::vector<Common::EditConfig> configs);

    /** A row of the active source's selection and band, gained by @p inside and all the rest by @p outside. False without both. */
    bool edit(double inside, double outside);

    /** A row of these operations, as given, over the active source's selection and band. False with neither or none. */
    bool edit(std::vector<Common::EditConfig> configs);

    void remove_row(size_t row);

    void enable_row(size_t row, bool on);

    void select_band(uint64_t first, uint64_t end);

    /**
     * A new source of what was answered for a stretch of one: that stretch replaced
     * when the answer has as many channels as were given, otherwise the answer alone.
     * Null when under two frames would be left.
     */
    std::shared_ptr<AudioSource> splice(const std::shared_ptr<AudioSource>& here, const Stretch& stretch,
        const std::vector<std::vector<double>>& result, size_t as_given, const std::string& what);

    /** Hold channels made from a source as a new one beside it, drawn to its scales and made active, through take_in(). */
    std::shared_ptr<AudioSource> keep(const std::shared_ptr<AudioSource>& here, const std::vector<std::vector<double>>& out,
        const std::string& what, bool carry, std::optional<uint64_t> cut);

    /**
     * Hold what was answered for regions, as the caller chose: written over the stretches they replace, the pieces
     * summed where their regions lie, or the pieces joined one after the other. The length of what is made is what
     * the work gave. Null, with the reason logged, when the choice cannot be carried out.
     */
    [[nodiscard]] std::shared_ptr<AudioSource> place(const std::shared_ptr<AudioSource>& from, const RegionGroupIO& answer,
        bool in_place, uint32_t crossfade, const std::string& what, bool overlap_add = false);

    void mark();

    void erase();

    /** A pipeline for each channel that has an output, channel n on output n, in place of what the source was auditioning. */
    [[nodiscard]] bool open_audition(AudioSource& source);

    /**
     * From the position when there is one: to the end of the selection it lies in,
     * which a loop goes round, else to the end of the source. Otherwise the
     * selection, or what is shown.
     */
    void play();

    /** Head for the source's position, heard on the way. What was playing plays again on release. */
    void scrub(const std::shared_ptr<AudioSource>& source);

    void release_scrub();

    void end_scrub();

    void stop();

    void stop_all();

private:
    std::weak_ptr<Vruta::TaskScheduler> m_scheduler;
    std::weak_ptr<Buffers::BufferManager> m_buffers;
    std::shared_ptr<IO::IOManager> m_io;
    std::string m_pitch_weights;

    /** The follow-up keep() gives a source made from @p here. */
    Arrived kept(std::shared_ptr<AudioSource> here, bool carry, std::optional<uint64_t> cut);

    /** Methods toggle_measure() is measuring, by source and name. */
    std::vector<std::pair<std::weak_ptr<AudioSource>, std::string>> m_measuring;

    /** Last, so they wait for work in flight before the rest goes. */
    Parallel::AsyncGroup<std::shared_ptr<AudioCurves>> m_measures;
    Parallel::AsyncGroup<std::shared_ptr<AudioSource>> m_work;
};

} // namespace MayaFlux::Yantra::Common
