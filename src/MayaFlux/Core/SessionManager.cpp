#include "SessionManager.hpp"

#include "MayaFlux/Buffers/BufferManager.hpp"
#include "MayaFlux/Buffers/Input/InputAudioBuffer.hpp"
#include "MayaFlux/Core/Input/InputManager.hpp"
#include "MayaFlux/Core/Backends/Windowing/Window.hpp"
#include "MayaFlux/Core/Windowing/WindowManager.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Nexus/Gallery.hpp"
#include "MayaFlux/Nexus/Tapestry.hpp"
#include "MayaFlux/Nodes/Network/NodeNetwork.hpp"
#include "MayaFlux/Nodes/Node.hpp"
#include "MayaFlux/Nodes/NodeGraphManager.hpp"
#include "MayaFlux/Transitive/Memory/Persist.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"
#include "MayaFlux/Vruta/Scheduler.hpp"

namespace MayaFlux::Core {

namespace {

    template <typename T>
    using List = Registrations::List<T>;

    template <typename Token>
    uint64_t place(Token token, uint32_t channel = 0)
    {
        return (static_cast<uint64_t>(token) << 32U) | channel;
    }

    template <typename T, typename Objects>
    void add_all(List<T>& list, const Objects& objects, uint64_t where = 0)
    {
        for (const auto& object : objects) {
            list.push_back({ .object = object, .where = where });
        }
    }

    template <typename Ids>
    void add_ids(List<void>& list, const Ids& ids)
    {
        for (const auto id : ids) {
            list.push_back({ .object = {}, .where = id });
        }
    }

    /** Appends to @p added what @p now has more often than @p before, in the order of @p now. */
    template <typename T>
    void add_new(List<T>& added, const List<T>& before, const List<T>& now)
    {
        const auto earlier = [](const auto& a, const auto& b) {
            if (a.object.owner_before(b.object)) {
                return true;
            }
            return !b.object.owner_before(a.object) && a.where < b.where;
        };
        std::map<Registered<T>, size_t, decltype(earlier)> known(earlier);
        for (const auto& entry : before) {
            ++known[entry];
        }
        for (const auto& entry : now) {
            if (const auto found = known.find(entry); found != known.end() && found->second != 0) {
                --found->second;
            } else {
                added.push_back(entry);
            }
        }
    }

    /** What @p now has and @p before has not. */
    Registrations difference(const Registrations& before, const Registrations& now)
    {
        Registrations added;
        auto lists = added.lists();
        const auto first = before.lists();
        const auto last = now.lists();
        [&]<size_t... I>(std::index_sequence<I...>) {
            (add_new(std::get<I>(lists), std::get<I>(first), std::get<I>(last)), ...);
        }(std::make_index_sequence<std::tuple_size_v<decltype(lists)>> {});
        return added;
    }

    /** What @p a and @p now both have, in the order of @p now. */
    Registrations common(const Registrations& a, const Registrations& now)
    {
        return difference(difference(a, now), now);
    }

    /** Calls @p remove with each object still alive and its entry, newest first. */
    template <typename T, typename Remove>
    void each_newest_first(const List<T>& list, Remove remove)
    {
        for (const auto& entry : std::views::reverse(list)) {
            if (const auto object = entry.object.lock()) {
                remove(object, entry);
            }
        }
    }

    /** A root takes up a buffer added while it is processing when that is over. */
    template <typename Root>
    void settle(const std::shared_ptr<Root>& root)
    {
        for (int tries = 0; tries < 200 && root && root->has_pending_operations(); ++tries) {
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
    }

    constexpr std::array k_node_tokens { Nodes::ProcessingToken::AUDIO_RATE, Nodes::ProcessingToken::VISUAL_RATE,
        Nodes::ProcessingToken::EVENT_RATE, Nodes::ProcessingToken::CUSTOM_RATE };

    constexpr std::array k_audio_tokens { Buffers::ProcessingToken::AUDIO_BACKEND, Buffers::ProcessingToken::AUDIO_PARALLEL };

} // namespace

SessionManager::SessionManager(
    const std::shared_ptr<Vruta::TaskScheduler>& scheduler,
    const std::shared_ptr<Vruta::EventManager>& events,
    const std::shared_ptr<Nodes::NodeGraphManager>& nodes,
    const std::shared_ptr<Buffers::BufferManager>& buffers,
    const std::shared_ptr<Nexus::Gallery>& gallery,
    const std::shared_ptr<WindowManager>& windows,
    const std::shared_ptr<InputManager>& input,
    const std::shared_ptr<IO::IOManager>& io)
    : m_scheduler(scheduler)
    , m_events(events)
    , m_nodes(nodes)
    , m_buffers(buffers)
    , m_gallery(gallery)
    , m_windows(windows)
    , m_input(input)
    , m_io(io)
{
}

SessionManager::~SessionManager() = default;

Registrations SessionManager::registered() const
{
    Registrations now;

    if (const auto events = m_events.lock()) {
        add_all(now.events, events->get_all_events());
    }
    if (const auto scheduler = m_scheduler.lock()) {
        add_all(now.tasks, scheduler->get_added_tasks());
    }
    if (const auto input = m_input.lock()) {
        add_all(now.inputs, input->get_nodes());
    }

    if (const auto gallery = m_gallery.lock()) {
        auto fabrics = gallery->loose_fabrics();
        add_all(now.fabrics, fabrics);
        for (const auto& tapestry : gallery->all_tapestries()) {
            now.tapestries.push_back({ .object = tapestry });
            for (const auto& fabric : tapestry->all_fabrics()) {
                fabrics.push_back(fabric);
            }
        }
        for (const auto& fabric : fabrics) {
            for (const uint32_t id : fabric->all_ids()) {
                now.entities.push_back({ .object = fabric, .where = id });
            }
            for (const uint32_t id : fabric->all_expanse_ids()) {
                now.expanses.push_back({ .object = fabric, .where = id });
            }
        }
    }

    if (const auto graph = m_nodes.lock()) {
        for (const auto& node : graph->get_registered_nodes()) {
            const auto token = node->m_registered_token.load();
            if (!token) {
                continue;
            }
            const uint32_t channels = node->get_channel_mask().load();
            for (uint32_t channel = 0; channel < 32; ++channel) {
                if (channels & (1U << channel)) {
                    now.nodes.push_back({ .object = node, .where = place(*token, channel) });
                }
            }
        }
        for (const auto token : k_node_tokens) {
            if (token != Nodes::ProcessingToken::AUDIO_RATE) {
                add_all(now.networks, graph->get_networks(token), place(token));
                continue;
            }
            std::vector<std::shared_ptr<Nodes::Network::NodeNetwork>> networks;
            for (const uint32_t channel : graph->get_all_channels(token)) {
                for (const auto& network : graph->get_networks(token, channel)) {
                    if (!std::ranges::contains(networks, network)) {
                        networks.push_back(network);
                    }
                }
            }
            add_all(now.networks, networks, place(token));
        }
    }

    if (const auto buffers = m_buffers.lock()) {
        for (const auto token : k_audio_tokens) {
            for (uint32_t channel = 0; channel < buffers->get_num_channels(token); ++channel) {
                add_all(now.audio_buffers, buffers->get_buffers(token, channel), place(token, channel));
            }
        }
        const auto graphics = Buffers::ProcessingToken::GRAPHICS_BACKEND;
        if (std::ranges::contains(buffers->get_active_tokens(), graphics)) {
            add_all(now.graphics_buffers, buffers->get_graphics_buffers(graphics), place(graphics));
        }
        for (uint32_t channel = 0; channel < buffers->get_num_input_channels(); ++channel) {
            if (const auto input = buffers->get_input_buffer(channel)) {
                add_all(now.listeners, input->get_listeners(), channel);
            }
        }
    }

    if (const auto windows = m_windows.lock()) {
        add_all(now.windows, windows->get_windows());
    }

    if (const auto io = m_io.lock()) {
        add_ids(now.audio_captures, io->get_audio_capture_ids());
        add_ids(now.video_captures, io->get_video_capture_ids());
        add_ids(now.volume_captures, io->get_volume_capture_ids());
        add_ids(now.spatial_captures, io->get_spatial_capture_ids());
        add_ids(now.video_readers, io->get_video_reader_ids());
        add_ids(now.cameras, io->get_camera_reader_ids());
    }

    add_all(now.stored, MayaFlux::internal::held_objects());
    for (const auto& state : MayaFlux::internal::held_states()) {
        now.states.push_back({ .object = state.object });
    }
    return now;
}

Registrations SessionManager::registered_settled() const
{
    if (const auto buffers = m_buffers.lock()) {
        for (const auto token : k_audio_tokens) {
            for (uint32_t channel = 0; channel < buffers->get_num_channels(token); ++channel) {
                settle(buffers->get_root_audio_buffer(token, channel));
            }
        }
        const auto graphics = Buffers::ProcessingToken::GRAPHICS_BACKEND;
        if (std::ranges::contains(buffers->get_active_tokens(), graphics)) {
            settle(buffers->get_root_graphics_buffer(graphics));
        }
    }
    return registered();
}

Registrations SessionManager::registered_by(const std::shared_ptr<Session>& session, const Registrations& now) const
{
    if (session != active_session()) {
        return session->contents();
    }
    Session all;
    all.list(session->contents());
    all.list(difference(m_before, now));
    return all.contents();
}

Registrations SessionManager::registered(const std::shared_ptr<Session>& session) const
{
    if (!session) {
        return {};
    }
    const auto now = registered();
    return common(registered_by(session, now), now);
}

Registrations SessionManager::outside() const
{
    const auto now = registered();
    Session every;
    for (const auto& session : m_sessions) {
        every.list(registered_by(session, now));
    }
    return difference(every.contents(), now);
}

std::vector<std::shared_ptr<Session>> SessionManager::sessions_with(const std::shared_ptr<const void>& object) const
{
    std::vector<std::shared_ptr<Session>> having;
    if (object.use_count() == 0) {
        return having;
    }
    const auto now = registered();
    const auto has = [&object](const auto& list) {
        return std::ranges::any_of(list, [&object](const auto& entry) {
            return !entry.object.owner_before(object) && !object.owner_before(entry.object);
        });
    };
    std::ranges::copy_if(m_sessions, std::back_inserter(having), [&](const auto& session) {
        const auto held = common(registered_by(session, now), now);
        return std::apply([&has](const auto&... list) { return (has(list) || ...); }, held.lists());
    });
    return having;
}

std::vector<std::shared_ptr<Session>> SessionManager::open_sessions() const
{
    std::vector<std::shared_ptr<Session>> open;
    std::ranges::transform(m_open, std::back_inserter(open), &Opened::session);
    return open;
}

std::shared_ptr<Session> SessionManager::create_session(std::string name)
{
    return m_sessions.emplace_back(std::make_shared<Session>(std::move(name)));
}

void SessionManager::keep(const std::shared_ptr<Session>& session)
{
    if (!std::ranges::contains(m_sessions, session)) {
        m_sessions.push_back(session);
    }
}

void SessionManager::settle_open()
{
    if (m_open.empty()) {
        return;
    }
    auto now = registered_settled();
    m_open.back().session->list(difference(m_before, now));
    m_before = std::move(now);
}

uint64_t SessionManager::push(const std::shared_ptr<Session>& session)
{
    keep(session);
    if (m_open.empty()) {
        m_before = registered_settled();
    } else {
        settle_open();
    }
    m_open.push_back({ .session = session, .id = ++m_last_id });
    return m_last_id;
}

void SessionManager::pop(uint64_t id)
{
    const auto opened = std::ranges::find_if(m_open, [id](const Opened& each) { return each.id >= id; });
    if (opened == m_open.end()) {
        return;
    }
    const auto from = std::distance(m_open.begin(), opened);
    settle_open();
    m_open.erase(m_open.begin() + from, m_open.end());
    if (m_open.empty()) {
        m_before = {};
    }
}

void SessionManager::open(const std::shared_ptr<Session>& session)
{
    if (session && session != active_session()) {
        push(session);
    }
}

void SessionManager::close(const std::shared_ptr<Session>& session)
{
    const auto last = std::ranges::find(m_open.rbegin(), m_open.rend(), session, &Opened::session);
    if (!session || last == m_open.rend()) {
        return;
    }
    const auto index = std::distance(last, m_open.rend()) - 1;
    settle_open();
    m_open.erase(m_open.begin() + index);
    if (m_open.empty()) {
        m_before = {};
    }
}

void SessionManager::run(const std::shared_ptr<Session>& session)
{
    if (!session || std::ranges::contains(m_running, session)) {
        return;
    }
    const auto kept = session;

    while (const auto code = kept->next()) {
        const uint64_t opening = push(kept);
        const auto earlier = kept->contents();
        m_running.push_back(kept);

        try {
            code();
        } catch (...) {
            pop(opening);
            if (std::erase(m_running, kept) != 0) {
                remove_registrations(difference(earlier, kept->exchange(earlier)));
            }
            throw;
        }

        pop(opening);
        if (std::erase(m_running, kept) == 0) {
            return;
        }
        kept->advance();
    }
}

void SessionManager::release(const std::shared_ptr<Session>& session)
{
    if (!session) {
        return;
    }
    const auto kept = session;
    settle_open();
    std::erase_if(m_open, [&kept](const Opened& opened) { return opened.session == kept; });
    std::erase(m_running, kept);
    kept->rewind();
    remove_registrations(kept->exchange());
}

void SessionManager::release_all()
{
    const auto sessions = m_sessions;
    for (const auto& session : std::views::reverse(sessions)) {
        release(session);
    }
}

void SessionManager::remove(const std::shared_ptr<Session>& session)
{
    if (!session) {
        return;
    }
    const auto kept = session;
    release(kept);
    std::erase(m_sessions, kept);
    kept->drop_code();
}

void SessionManager::remove_registrations(const Registrations& held)
{
    if (const auto io = m_io.lock()) {
        const auto stop = [](const List<void>& captures, const std::vector<uint32_t>& running, auto end) {
            for (const auto& capture : captures) {
                if (const auto id = static_cast<uint32_t>(capture.where); std::ranges::contains(running, id)) {
                    end(id);
                }
            }
        };
        stop(held.audio_captures, io->get_audio_capture_ids(), [&io](uint32_t id) { io->stop_audio_capture(id); });
        stop(held.video_captures, io->get_video_capture_ids(), [&io](uint32_t id) { io->stop_video_capture(id); });
        stop(held.volume_captures, io->get_volume_capture_ids(), [&io](uint32_t id) { io->stop_volume_capture(id); });
        stop(held.spatial_captures, io->get_spatial_capture_ids(), [&io](uint32_t id) { io->stop_spatial_capture(id); });
    }

    if (const auto events = m_events.lock()) {
        each_newest_first(held.events, [&events](const auto& event, const auto&) { events->cancel_event(event); });
    }
    if (const auto input = m_input.lock()) {
        each_newest_first(held.inputs, [&input](const auto& node, const auto&) { input->unregister_node(node); });
    }
    if (const auto scheduler = m_scheduler.lock()) {
        each_newest_first(held.tasks, [&scheduler](const auto& task, const auto&) {
            task->set_should_terminate(true);
            scheduler->cancel_task(task);
        });
    }

    each_newest_first(held.entities, [](const auto& fabric, const auto& entry) { fabric->remove(static_cast<uint32_t>(entry.where)); });
    each_newest_first(held.expanses, [](const auto& fabric, const auto& entry) { fabric->remove_expanse(static_cast<uint32_t>(entry.where)); });
    if (const auto gallery = m_gallery.lock()) {
        each_newest_first(held.fabrics, [&gallery](const auto& fabric, const auto&) { gallery->remove_fabric(fabric); });
        each_newest_first(held.tapestries, [&gallery](const auto& tapestry, const auto&) { gallery->remove_tapestry(tapestry); });
    }

    if (const auto graph = m_nodes.lock()) {
        each_newest_first(held.networks, [&graph](const auto& network, const auto& entry) {
            graph->remove_network(network, entry.template token<Nodes::ProcessingToken>());
        });
        each_newest_first(held.nodes, [&graph](const auto& node, const auto& entry) {
            graph->remove_from_root(node, entry.template token<Nodes::ProcessingToken>(), entry.channel());
        });
    }

    if (const auto buffers = m_buffers.lock()) {
        each_newest_first(held.listeners, [&buffers](const auto& buffer, const auto& entry) {
            buffers->unregister_input_listener(buffer, entry.channel());
        });
        const auto remove = [&buffers](const auto& buffer, const auto& entry) {
            buffers->remove_buffer(buffer, entry.template token<Buffers::ProcessingToken>(), entry.channel());
        };
        each_newest_first(held.audio_buffers, remove);
        each_newest_first(held.graphics_buffers, remove);
    }

    each_newest_first(held.windows, [](const auto& window, const auto&) { window->request_close(); });

    if (const auto io = m_io.lock()) {
        for (const auto& reader : held.video_readers) {
            if (std::ranges::contains(io->get_video_reader_ids(), reader.where)) {
                io->release_video_reader(reader.where);
            }
        }
        for (const auto& camera : held.cameras) {
            if (std::ranges::contains(io->get_camera_reader_ids(), camera.where)) {
                io->release_camera_source(camera.where);
            }
        }
    }

    std::vector<std::shared_ptr<void>> leaving;
    for (const auto* kept : { &held.states, &held.stored }) {
        for (const auto& entry : *kept) {
            if (auto object = entry.object.lock()) {
                leaving.push_back(std::move(object));
            }
        }
    }
    MayaFlux::internal::release_held(leaving);
    while (!leaving.empty()) {
        leaving.pop_back();
    }

    if (m_open.empty()) {
        m_before = {};
    } else {
        const auto now = registered_settled();
        m_before = common(m_before, now);
    }
}

} // namespace MayaFlux::Core
