#include "Notifier.hpp"

#include <windows.h>

namespace MayaFlux::Parallel::Detail {

Gate::Gate() noexcept
    : m_event(CreateEventW(nullptr, FALSE, FALSE, nullptr))
    , m_timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))
{
}

Gate::~Gate()
{
    CloseHandle(m_timer);
    CloseHandle(m_event);
}

void Gate::release() noexcept
{
    SetEvent(m_event);
}

void Gate::acquire() noexcept
{
    WaitForSingleObject(m_event, INFINITE);
}

bool Gate::try_acquire_within(std::chrono::nanoseconds timeout) noexcept
{
    using Ticks = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;

    const auto ticks = std::chrono::ceil<Ticks>(timeout).count();
    if (ticks <= 0) {
        return WaitForSingleObject(m_event, 0) == WAIT_OBJECT_0;
    }

    LARGE_INTEGER due {};
    due.QuadPart = -ticks;
    SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE);

    const HANDLE either[] { m_event, m_timer };
    return WaitForMultipleObjects(2, either, FALSE, INFINITE) == WAIT_OBJECT_0;
}

}
