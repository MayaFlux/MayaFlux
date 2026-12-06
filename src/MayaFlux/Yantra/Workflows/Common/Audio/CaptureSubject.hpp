#pragma once

#include "MayaFlux/Kriya/Capture.hpp"
#include "MayaFlux/Transitive/Memory/PendingQueue.hpp"

/**
 * @file CaptureSubject.hpp
 * @brief What to capture from and how, and the capturing, held apart from whatever shows it.
 */

namespace MayaFlux::Buffers {
class AudioBuffer;
class BufferManager;
}

namespace MayaFlux::IO {
class IOManager;
}

namespace MayaFlux::Kakshya {
class DynamicSoundStream;
}

namespace MayaFlux::Kriya {
class Earshot;
}

namespace MayaFlux::Vruta {
class TaskScheduler;
}

namespace MayaFlux::Yantra::Common {

/**
 * @brief An input channel or an audio buffer, as Kriya::Earshot takes either, or
 *        a stream, which is played from its start into buffers of its own while
 *        it is captured.
 */
using CaptureSource = std::variant<uint32_t, std::shared_ptr<Buffers::AudioBuffer>,
    std::shared_ptr<Kakshya::DynamicSoundStream>>;

/** @brief Everything that says how a take is made, kept so it can be made again. */
struct CaptureRecipe {
    CaptureSource from;
    Kriya::BufferCapture settings;

    /** @brief Take every delivery as a piece of its own, not everything heard as one. */
    bool each_delivery { false };

    /** @brief A take stops by itself after this long. A stream's starts at its own length. */
    double seconds { 60.0 };
};

/**
 * @class CaptureSubject
 * @brief Captures being described and made: the sources, a recipe for each, and the take.
 *
 * Each source keeps its own recipe. Its settings are those of a
 * Kriya::BufferCapture: mode, the numbers each mode takes, processing control
 * and tag. A condition is code, so the triggered mode is not among them.
 *
 * record() makes a Kriya::Earshot for the chosen source and stop() ends it. The
 * take is one stream of everything heard from start to stop, or the latest
 * window of the circular size in circular mode, or with each_delivery a stream
 * for every delivery the mode makes.
 *
 * Hold it by shared_ptr, call follow() once a frame, and use it from the
 * graphics thread.
 *
 * @code
 * auto capture = std::make_shared<CaptureSubject>(get_scheduler(), get_buffer_manager(), get_io_manager());
 * capture->use(0U);
 * capture->recipe(0U).seconds = 8.0;
 * capture->record();
 * // later
 * capture->stop();
 * for (const auto& stream : capture->taken()) { }
 * @endcode
 */
class MAYAFLUX_API CaptureSubject : public std::enable_shared_from_this<CaptureSubject> {
public:
    using Streams = std::vector<std::shared_ptr<Kakshya::DynamicSoundStream>>;

    CaptureSubject(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
        const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
        const std::shared_ptr<IO::IOManager>& io_manager);

    ~CaptureSubject();

    CaptureSubject(const CaptureSubject&) = delete;
    CaptureSubject& operator=(const CaptureSubject&) = delete;
    CaptureSubject(CaptureSubject&&) = delete;
    CaptureSubject& operator=(CaptureSubject&&) = delete;

    /**
     * @brief What can be chosen now: the input channels, the buffers added to the
     *        audio channels, then what was offered or opened.
     *
     * The channel roots are left out, as are buffers supplied to a channel, such
     * as a sampler's. The recipe and choice of a source no longer listed are
     * dropped.
     */
    [[nodiscard]] std::vector<CaptureSource> sources();

    /** @brief Add a source of your own to the list, such as a stream, under a name. */
    void offer(const CaptureSource& source, const std::string& name);

    /** @brief The name a source was offered or opened under, or nothing. */
    [[nodiscard]] std::string offered_name(const CaptureSource& source) const;

    /**
     * @brief How much of a file that is opened is loaded: this many seconds of it, or with of_file this many times its
     *        length, and 0 loads all of it. A file longer than that is cut to it, or with truncate off refused. A
     *        value over the file's length loads it whole.
     */
    double extent { 0.0 };
    bool of_file { false };
    bool truncate { true };

    /**
     * @brief The most frames of a file to load for an extent, in the frames the file has.
     *
     * @param frames Length of the file, the unit of of_file.
     * @param rate   Frames a second in the file, the unit of seconds.
     * @return Every frame for an extent of 0 or less, one that is not a number, or seconds of a file whose rate is
     *         not known, and otherwise at least one.
     */
    [[nodiscard]] static uint64_t open_bound(double extent, bool of_file, uint64_t frames, double rate);

    /**
     * @brief Ask for an audio file to capture from, then open it as open() does by what extent, of_file and truncate
     *        are now. It arrives with follow().
     */
    void choose_file();

    /**
     * @brief Open the audio file at a path by extent, of_file and truncate. It arrives with follow(), or follow()
     *        sets problem() to why it did not.
     */
    void open(const std::string& path);

    /** @brief Capture from this. */
    void use(CaptureSource source);

    /** @brief What was chosen, or nothing yet. */
    [[nodiscard]] const std::optional<CaptureSource>& source() const { return m_source; }

    /** @brief The recipe of a source, made when first asked for. */
    [[nodiscard]] CaptureRecipe& recipe(const CaptureSource& source);

    /** @brief Offer a recipe's source, take its settings and choose it. */
    void restore(const CaptureRecipe& recipe, const std::string& name);

    /** @brief Give a source a mode, with the numbers it last had. */
    void set_mode(const CaptureSource& source, Kriya::BufferCapture::CaptureMode mode);

    /**
     * @brief Give a capture the settings of a source.
     *
     * A condition set on @p capture afterwards replaces the mode.
     */
    void apply(const CaptureSource& source, Kriya::CaptureBuilder& capture);

    /**
     * @brief Start capturing the chosen source, dropping any take held.
     * @return False when nothing is chosen, a take is running, or it could not
     *         start, which problem() then says.
     */
    bool record();

    /** @brief End the capture and hold its take. Nothing happens when none runs. */
    void stop();

    [[nodiscard]] bool recording() const { return m_ears != nullptr; }

    /** @brief Seconds the running take has been going. */
    [[nodiscard]] double elapsed() const;

    /** @brief Deliveries held so far by a take of each delivery. */
    [[nodiscard]] size_t pieces() const;

    /** @brief What the last take gave. Empty before one, and after discard(). */
    [[nodiscard]] const Streams& taken() const { return m_taken; }

    /** @brief How the take held was made. */
    [[nodiscard]] const std::optional<CaptureRecipe>& taken_by() const { return m_taken_by; }

    /**
     * @brief Hold the chosen stream itself as the take, without capturing it.
     * @return False when no stream is chosen or a take is running.
     */
    bool take_source();

    void discard();

    /** @brief Why the last record() did not start or the last file did not open, empty when it did. */
    [[nodiscard]] const std::string& problem() const { return m_problem; }

    /**
     * @brief Take a file that arrived and stop a take that reached its length.
     * @return True when what there is to show has changed.
     */
    bool follow();

private:
    std::weak_ptr<Vruta::TaskScheduler> m_scheduler;
    std::weak_ptr<Buffers::BufferManager> m_buffer_manager;
    std::weak_ptr<IO::IOManager> m_io_manager;

    void load(const std::string& path, double extent, bool of_file, bool truncate);

    std::optional<CaptureSource> m_source;
    std::map<CaptureSource, CaptureRecipe> m_recipes;
    std::vector<std::pair<CaptureSource, std::string>> m_offered;
    Memory::PendingQueue<std::pair<std::shared_ptr<Kakshya::DynamicSoundStream>, std::string>, 4> m_opened;

    std::shared_ptr<Kriya::Earshot> m_ears;
    std::shared_ptr<Kakshya::DynamicSoundStream> m_record;
    std::shared_ptr<Streams> m_heard;
    std::optional<CaptureRecipe> m_running;
    std::chrono::steady_clock::time_point m_since {};

    Streams m_taken;
    std::optional<CaptureRecipe> m_taken_by;
    std::string m_problem;
};

} // namespace MayaFlux::Yantra::Common
