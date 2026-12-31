#include "DelayAwaiters.hpp"

namespace MayaFlux::Kriya {

void SampleDelay::await_suspend(std::coroutine_handle<promise_handle> h) noexcept
{
    h.promise().next_sample += samples_to_wait;
    h.promise().active_delay_context = Vruta::DelayContext::SAMPLE_BASED;
}

void FrameDelay::await_suspend(std::coroutine_handle<Vruta::graphics_promise> h) noexcept
{
    h.promise().next_frame += frames_to_wait;
    h.promise().active_delay_context = Vruta::DelayContext::FRAME_BASED;
}

void MultiRateDelay::await_suspend(std::coroutine_handle<Vruta::cross_promise> h) noexcept
{
    auto& promise = h.promise();
    promise.next_sample.fetch_add(samples_to_wait, std::memory_order_relaxed);
    promise.next_frame.fetch_add(frames_to_wait, std::memory_order_relaxed);
    promise.sample_delay_amount = samples_to_wait;
    promise.frame_delay_amount = frames_to_wait;
    promise.active_delay_context.store(
        Vruta::DelayContext::MULTIPLE, std::memory_order_release);
}

}
