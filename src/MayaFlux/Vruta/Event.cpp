#include "Event.hpp"

#include "MayaFlux/Journal/Archivist.hpp"
#include "MayaFlux/Transitive/Facet/Accessor.hpp"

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

std::vector<AccessorTree> Event::described_states() const
{
    const auto* kept = states();
    return kept ? kept->described() : std::vector<AccessorTree> {};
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
