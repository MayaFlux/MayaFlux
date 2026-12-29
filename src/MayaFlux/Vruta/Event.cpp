#include "Event.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Vruta {

Event event_promise::get_return_object()
{
    return Event { std::coroutine_handle<event_promise>::from_promise(*this) };
}

Event::Event(std::coroutine_handle<promise_type> h)
    : m_handle(h)
{
    if (!m_handle || !m_handle.address()) {
        error<std::invalid_argument>(Journal::Component::Vruta, Journal::Context::EventDispatch, std::source_location::current(),
            "Event: Invalid coroutine handle");
    }
}

Event::Event(Event&& other) noexcept
    : m_handle(std::exchange(other.m_handle, {}))
{
}

Event& Event::operator=(Event&& other) noexcept
{
    if (this != &other) {
        release();
        m_handle = std::exchange(other.m_handle, {});
    }
    return *this;
}

Event::~Event()
{
    release();
}

void Event::release() noexcept
{
    if (const auto frame = std::exchange(m_handle, {})) {
        frame.promise().let_go();
    }
}

ProcessingToken Event::get_processing_token() const
{
    if (!m_handle) {
        return ProcessingToken::ON_DEMAND;
    }
    return m_handle.promise().processing_token;
}

bool Event::is_active() const
{
    if (!m_handle) {
        return false;
    }
    return m_handle.address() != nullptr && !m_handle.done();
}

void Event::set_state_impl(const std::string& key, std::any value)
{
    if (m_handle) {
        m_handle.promise().state[key] = std::move(value);
    }
}

void* Event::get_state_impl_raw(const std::string& key)
{
    if (!m_handle) {
        return nullptr;
    }

    auto& state_map = m_handle.promise().state;
    auto it = state_map.find(key);
    if (it != state_map.end()) {
        return &it->second;
    }
    return nullptr;
}

void Event::resume()
{
    if (m_handle && !m_handle.done()) {
        m_handle.promise().step();
    }
}

std::coroutine_handle<Event::promise_type> Event::get_handle() const
{
    return m_handle;
}

bool Event::done() const
{
    return m_handle ? m_handle.done() : true;
}
}
