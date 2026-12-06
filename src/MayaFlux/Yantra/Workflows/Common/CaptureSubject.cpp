#include "CaptureSubject.hpp"

#include "MayaFlux/Buffers/AudioBuffer.hpp"
#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Container/StreamSliceProcessor.hpp"
#include "MayaFlux/IO/Audio/SoundFileReader.hpp"
#include "MayaFlux/IO/CodecContext/AudioStreamContext.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Source/StreamSlice.hpp"
#include "MayaFlux/Kriya/Earshot.hpp"
#include "MayaFlux/Portal/System/Dialog/Chooser.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

#include <filesystem>

namespace MayaFlux::Yantra::Common {

namespace {

    using Mode = Kriya::BufferCapture::CaptureMode;
    using Processing = Kriya::BufferCapture::ProcessingControl;
    using Stream = std::shared_ptr<Kakshya::DynamicSoundStream>;

    constexpr uint32_t k_window = 512;
    constexpr uint32_t k_circular = 4096;

    /** A buffer for each channel of a stream, each playing it from the start. */
    std::vector<std::shared_ptr<Buffers::AudioBuffer>> players_of(const Stream& stream, uint32_t block)
    {
        std::vector<std::shared_ptr<Buffers::AudioBuffer>> out;
        for (uint32_t channel = 0; channel < std::max(stream->get_num_channels(), 1U); ++channel) {
            auto buffer = std::make_shared<Buffers::AudioBuffer>(0, block);
            auto processor = std::make_shared<Buffers::StreamSliceProcessor>();
            buffer->set_default_processor(processor);
            auto slice = Kakshya::StreamSlice::from_stream(stream);
            slice.source_channel = channel;
            const uint64_t written = stream->is_circular() ? 0 : stream->get_write_head(0);
            if (written > 1) {
                slice.region.end_coordinates[0] = written - 1;
            }
            processor->load(0, std::move(slice));
            processor->bind(0);
            out.push_back(std::move(buffer));
        }
        return out;
    }

} // namespace

CaptureSubject::CaptureSubject(const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Buffers::BufferManager>& buffer_manager,
    const std::shared_ptr<IO::IOManager>& io_manager)
    : m_scheduler(scheduler)
    , m_buffer_manager(buffer_manager)
    , m_io_manager(io_manager)
{
}

CaptureSubject::~CaptureSubject() = default;

std::vector<CaptureSource> CaptureSubject::sources()
{
    std::vector<CaptureSource> out;
    const auto manager = m_buffer_manager.lock();
    if (!manager) {
        return out;
    }

    for (uint32_t channel = 0; channel < manager->get_num_input_channels(); ++channel) {
        out.emplace_back(channel);
    }

    for (const auto token : manager->get_active_tokens()) {
        if (token != Buffers::ProcessingToken::AUDIO_BACKEND && token != Buffers::ProcessingToken::AUDIO_PARALLEL) {
            continue;
        }
        for (uint32_t channel = 0; channel < manager->get_num_channels(token); ++channel) {
            for (const auto& buffer : manager->get_buffers(token, channel)) {
                out.emplace_back(buffer);
            }
        }
    }

    const auto listed = [&out](const CaptureSource& source) { return std::ranges::find(out, source) != out.end(); };
    for (const auto& [source, name] : m_offered) {
        if (!listed(source)) {
            out.push_back(source);
        }
    }

    std::erase_if(m_recipes, [&listed](const auto& held) { return !listed(held.first); });
    if (m_source && !listed(*m_source)) {
        m_source.reset();
    }
    return out;
}

void CaptureSubject::offer(const CaptureSource& source, const std::string& name)
{
    const auto found = std::ranges::find(m_offered, source, &std::pair<CaptureSource, std::string>::first);
    if (found == m_offered.end()) {
        m_offered.emplace_back(source, name);
    } else {
        found->second = name;
    }
}

std::string CaptureSubject::offered_name(const CaptureSource& source) const
{
    const auto found = std::ranges::find(m_offered, source, &std::pair<CaptureSource, std::string>::first);
    return found == m_offered.end() ? std::string {} : found->second;
}

uint64_t CaptureSubject::open_bound(double extent, bool of_file, uint64_t frames, double rate)
{
    if (!(extent > 0.0) || (!of_file && !(rate > 0.0))) {
        return std::numeric_limits<uint64_t>::max();
    }
    const double wanted = std::ceil(extent * (of_file ? static_cast<double>(frames) : rate));
    if (!(wanted < 1.8e19)) {
        return std::numeric_limits<uint64_t>::max();
    }
    return std::max<uint64_t>(static_cast<uint64_t>(wanted), 1);
}

void CaptureSubject::load(const std::string& path, double extent, bool of_file, bool truncate)
{
    const auto io = m_io_manager.lock();
    if (!io) {
        return;
    }
    const std::string name = std::filesystem::path(path).filename().string();
    const auto refuse = [this, &name](const std::string& why) {
        static_cast<void>(m_opened.push({ nullptr, std::format("{}: {}", name, why) }));
    };

    uint64_t frames = 0;
    double rate = 0.0;
    {
        IO::SoundFileReader probe;
        if (!probe.can_read(path) || !probe.open(path, IO::FileReadOptions::EXTRACT_METADATA)) {
            refuse("cannot be read as audio");
            return;
        }
        frames = probe.get_dimension_sizes().front();
        const auto metadata = probe.get_metadata();
        const auto* info = metadata ? metadata->get<IO::AudioStreamInfo>() : nullptr;
        rate = info ? static_cast<double>(info->sample_rate) : 0.0;
    }

    const uint64_t bound = open_bound(extent, of_file, frames, rate);
    if (!truncate && bound < frames) {
        refuse(std::format("{:.2f} s, longer than the {:.2f} s asked for, and cutting is off",
            static_cast<double>(frames) / std::max(rate, 1.0), static_cast<double>(bound) / std::max(rate, 1.0)));
        return;
    }
    auto stream = io->load_audio_bounded(path, bound, true);
    if (!stream) {
        refuse("could not be loaded");
        return;
    }
    static_cast<void>(m_opened.push({ std::move(stream), name }));
}

void CaptureSubject::open(const std::string& path)
{
    load(path, extent, of_file, truncate);
}

void CaptureSubject::choose_file()
{
    Portal::System::Dialog::open_file(
        [weak = weak_from_this(), extent = extent, of_file = of_file, truncate = truncate](Portal::System::Dialog::ChooserResult result) {
            if (const auto self = weak.lock(); self && result) {
                self->load(result->string(), extent, of_file, truncate);
            }
        },
        { { .name = "Audio", .extensions = { "wav", "aiff", "aif", "flac", "ogg", "mp3", "m4a", "wma" } },
            { .name = "All Files", .extensions = { "*" } } });
}

void CaptureSubject::use(CaptureSource source)
{
    m_source = std::move(source);
}

CaptureRecipe& CaptureSubject::recipe(const CaptureSource& source)
{
    const auto [found, made] = m_recipes.try_emplace(source);
    auto& held = found->second;
    if (made) {
        held.from = source;
        held.settings.with_window(k_window).as_circular(k_circular).for_cycles(1);
        if (const auto* stream = std::get_if<Stream>(&source); stream && *stream) {
            const uint64_t written = (*stream)->is_circular() ? 0 : (*stream)->get_write_head(0);
            const uint64_t frames = written > 0 ? written : (*stream)->get_num_frames();
            held.seconds = static_cast<double>(frames) / std::max<double>((*stream)->get_sample_rate(), 1.0);
        }
    }
    return held;
}

void CaptureSubject::restore(const CaptureRecipe& made, const std::string& name)
{
    offer(made.from, name);
    m_recipes.insert_or_assign(made.from, made);
    m_source = made.from;
}

void CaptureSubject::set_mode(const CaptureSource& source, Mode mode)
{
    auto& held = recipe(source).settings;
    switch (mode) {
    case Mode::ACCUMULATE:
        held.for_cycles(std::max(held.get_cycle_count(), 2U));
        break;
    case Mode::WINDOWED:
        held.with_window(held.get_window_size(), held.get_overlap_ratio());
        break;
    case Mode::CIRCULAR:
        held.as_circular(held.get_circular_size());
        break;
    default:
        held.for_cycles(1);
        break;
    }
}

void CaptureSubject::apply(const CaptureSource& source, Kriya::CaptureBuilder& capture)
{
    const auto& held = recipe(source).settings;
    switch (held.get_mode()) {
    case Mode::WINDOWED:
        capture.with_window(held.get_window_size(), held.get_overlap_ratio());
        break;
    case Mode::CIRCULAR:
        capture.as_circular(held.get_circular_size());
        break;
    default:
        capture.for_cycles(held.get_cycle_count());
        break;
    }

    switch (held.get_processing_control()) {
    case Processing::ON_CAPTURE:
        capture.on_capture_processing();
        break;
    case Processing::MANUAL:
        capture.manual_processing();
        break;
    default:
        capture.auto_processing();
        break;
    }

    if (!held.get_tag().empty()) {
        capture.with_tag(held.get_tag());
    }
}

bool CaptureSubject::record()
{
    const auto scheduler = m_scheduler.lock();
    const auto manager = m_buffer_manager.lock();
    if (!m_source || m_ears || !scheduler || !manager) {
        return false;
    }
    discard();
    m_problem.clear();

    const CaptureRecipe made = recipe(*m_source);
    const auto rate = static_cast<uint32_t>(scheduler->get_rate());
    const bool circular = made.settings.get_mode() == Mode::CIRCULAR;

    try {
        std::shared_ptr<Kriya::Earshot> ears;
        uint32_t channels = 1;
        const bool played = std::holds_alternative<Stream>(made.from);

        if (const auto* channel = std::get_if<uint32_t>(&made.from)) {
            ears = std::make_shared<Kriya::Earshot>(manager, scheduler, *channel);
        } else if (const auto* buffer = std::get_if<std::shared_ptr<Buffers::AudioBuffer>>(&made.from)) {
            ears = std::make_shared<Kriya::Earshot>(manager, scheduler, *buffer);
        } else {
            const auto players = players_of(std::get<Stream>(made.from),
                manager->get_buffer_size(Buffers::ProcessingToken::AUDIO_BACKEND));
            channels = static_cast<uint32_t>(players.size());
            ears = std::make_shared<Kriya::Earshot>(manager, scheduler, players);
        }

        apply(made.from, ears->capture());
        if (played) {
            ears->capture().on_capture_processing();
        }

        m_record.reset();
        m_heard = std::make_shared<Streams>();
        if (made.each_delivery || circular) {
            ears->on_heard([heard = std::weak_ptr<Streams>(m_heard), latest = !made.each_delivery](
                               const Stream& stream, const Kakshya::RegionGroup&) {
                if (const auto held = heard.lock()) {
                    if (latest) {
                        held->clear();
                    }
                    held->push_back(stream);
                }
            });
        } else {
            m_record = std::make_shared<Kakshya::DynamicSoundStream>(rate, channels);
            m_record->ensure_capacity(static_cast<uint64_t>((std::max(made.seconds, 0.0) + 1.0) * rate));
            ears->record_to(m_record);
        }

        ears->start();
        m_ears = std::move(ears);
    } catch (const std::exception& e) {
        m_problem = e.what();
        MF_ERROR(Journal::Component::Yantra, Journal::Context::Runtime,
            "CaptureSubject: could not capture: {}", e.what());
        return false;
    }

    m_running = made;
    m_since = std::chrono::steady_clock::now();
    return true;
}

void CaptureSubject::stop()
{
    if (!m_ears) {
        return;
    }
    m_ears->stop();
    m_ears.reset();

    if (m_record) {
        if (const uint64_t written = m_record->get_write_head(0); written > 1) {
            if (auto copy = m_record->snapshot(written)) {
                m_taken.push_back(std::move(copy));
            }
        }
        m_record.reset();
    } else if (m_heard) {
        for (auto& stream : *m_heard) {
            if (stream && stream->get_num_frames() > 1) {
                m_taken.push_back(std::move(stream));
            }
        }
    }
    m_heard.reset();
    m_taken_by = std::move(m_running);
    m_running.reset();
}

double CaptureSubject::elapsed() const
{
    return m_ears ? std::chrono::duration<double>(std::chrono::steady_clock::now() - m_since).count() : 0.0;
}

size_t CaptureSubject::pieces() const
{
    return m_heard ? m_heard->size() : 0;
}

bool CaptureSubject::take_source()
{
    const auto* stream = m_source ? std::get_if<Stream>(&*m_source) : nullptr;
    if (!stream || !*stream || m_ears) {
        return false;
    }
    m_taken = { *stream };
    m_taken_by = recipe(*m_source);
    m_problem.clear();
    return true;
}

void CaptureSubject::discard()
{
    m_taken.clear();
    m_taken_by.reset();
}

bool CaptureSubject::follow()
{
    bool changed = m_opened.drain([this](std::pair<Stream, std::string>&& opened) {
        if (!opened.first) {
            m_problem = std::move(opened.second);
            return;
        }
        m_problem.clear();
        offer(opened.first, opened.second);
        use(opened.first);
    }) > 0;

    if (m_running && elapsed() >= m_running->seconds) {
        stop();
        changed = true;
    }
    return changed;
}

} // namespace MayaFlux::Yantra::Common
