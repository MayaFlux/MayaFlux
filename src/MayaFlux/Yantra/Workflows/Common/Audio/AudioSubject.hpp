#pragma once

#include "AudioSource.hpp"
#include "AudioSourceUtils.hpp"
#include "SoundRender.hpp"

#include "MayaFlux/Transitive/Facet/AccessorSources.hpp"
#include "MayaFlux/Transitive/Memory/PendingQueue.hpp"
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
 * needs to know of a change it asks for through Events. Without a view every call belongs to one thread,
 * and add() may be called from any thread once a view takes in what incoming holds each frame.
 *
 * @code
 * AudioSubject held(get_scheduler(), get_buffer_manager(), get_io_manager(), "data/tensors/swiftf0/weights.pt");
 * const auto source = held.make_source(stream, "heard");
 * held.sources.push_back(source);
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

    Events events;

    /** @brief What add() queued from another thread, taken in by adopt(). */
    Memory::PendingQueue<std::shared_ptr<AudioSource>, 64> incoming;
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

    [[nodiscard]] std::shared_ptr<AudioSource> make_source(std::shared_ptr<Kakshya::DynamicSoundStream> stream, std::string name);

    /** Take in what add() queued. */
    bool adopt();

    [[nodiscard]] static std::vector<std::pair<std::string, std::string>> offered_measures();

    /** Draw the method at an index for the active source, or take it away when it is drawn. */
    void toggle_measure(size_t index);

    /** Start writing each file, in the background, and say which were started. */
    std::vector<std::string> write_files(std::vector<RenderFile> files, const Common::SoundRenderConfig& config);

    std::vector<std::string> render_regions(const std::shared_ptr<Kakshya::RegionGroup>& group, const Common::SoundRenderConfig& config);

    std::vector<std::string> render_lanes(const std::vector<std::shared_ptr<AudioSource>>& asked, const Common::SoundRenderConfig& config);

    /** What every tap of the active source sounds, a file for each, or all of them one after the other. */
    std::vector<std::string> render_taps(const Common::SoundRenderConfig& config);

    void revert();

    /**
     * The active source through the first @p rows of its stack that are on, in order, into a new one.
     * Null when none of them is.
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

    /** Hold channels made from a source as a new one beside it, drawn to its scales. */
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
};

} // namespace MayaFlux::Yantra::Common
