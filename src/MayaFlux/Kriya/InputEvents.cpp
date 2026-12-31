#include "InputEvents.hpp"

#include "Awaiters/EventAwaiter.hpp"
#include "Awaiters/GetPromise.hpp"
#include "Listeners.hpp"
#include "MayaFlux/Core/Backends/Windowing/Window.hpp"
#include "MayaFlux/Vruta/Event.hpp"

namespace MayaFlux::Kriya {

static Vruta::Event listen(
    std::shared_ptr<Core::Window> window,
    WindowListener waits,
    std::function<void(const Core::WindowEvent&)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();
    const auto& listener = promise.set_state(std::move(waits));

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        const auto event = co_await WindowEventAwaiter(source, listener.filter);
        if (promise.should_terminate) {
            break;
        }
        callback(event);
    }
}

Vruta::Event window_event(
    std::shared_ptr<Core::Window> window,
    Vruta::WindowEventFilter filter,
    std::function<void(const Core::WindowEvent&)> callback)
{
    WindowListener waits { .window = window, .filter = std::move(filter), .drags = {} };
    return listen(std::move(window), std::move(waits), std::move(callback));
}

Vruta::Event key_pressed(
    std::shared_ptr<Core::Window> window,
    IO::ModifiedKey key,
    std::function<void()> callback)
{
    Vruta::WindowEventFilter filter { key };
    filter.event_type = Core::WindowEventType::KEY_PRESSED;

    return window_event(std::move(window), filter,
        [callback = std::move(callback)](const Core::WindowEvent&) { callback(); });
}

Vruta::Event key_released(
    std::shared_ptr<Core::Window> window,
    IO::Keys key,
    std::function<void()> callback)
{
    Vruta::WindowEventFilter filter { key };
    filter.event_type = Core::WindowEventType::KEY_RELEASED;

    return window_event(std::move(window), filter,
        [callback = std::move(callback)](const Core::WindowEvent&) { callback(); });
}

Vruta::Event key_held(
    std::shared_ptr<Core::Window> window,
    IO::ModifiedKey key,
    std::function<void()> callback)
{
    return window_event(std::move(window), Vruta::WindowEventFilter { key },
        [callback = std::move(callback)](const Core::WindowEvent& event) {
            if (event.type != Core::WindowEventType::KEY_RELEASED) {
                callback();
            }
        });
}

Vruta::Event text_input(
    std::shared_ptr<Core::Window> window,
    std::function<void(uint32_t)> callback)
{
    return window_event(std::move(window), Core::WindowEventType::TEXT_INPUT,
        [callback = std::move(callback)](const Core::WindowEvent& event) {
            if (const auto* text = std::get_if<Core::WindowEvent::TextData>(&event.data)) {
                callback(text->codepoint);
            }
        });
}

Vruta::Event any_key(
    std::shared_ptr<Core::Window> window,
    std::function<void(IO::Keys)> callback)
{
    return window_event(std::move(window), Core::WindowEventType::KEY_PRESSED,
        [callback = std::move(callback)](const Core::WindowEvent& event) {
            if (const auto* key = std::get_if<Core::WindowEvent::KeyData>(&event.data)) {
                callback(static_cast<IO::Keys>(key->key));
            }
        });
}

Vruta::Event mouse_pressed(
    std::shared_ptr<Core::Window> window,
    IO::MouseButtons button,
    std::function<void(double, double)> callback)
{
    Vruta::WindowEventFilter filter { Core::WindowEventType::MOUSE_BUTTON_PRESSED };
    filter.button = button;

    return window_event(window, filter,
        [window, callback = std::move(callback)](const Core::WindowEvent&) {
            const auto [x, y] = window->get_event_source().get_mouse_position();
            callback(x, y);
        });
}

Vruta::Event mouse_released(
    std::shared_ptr<Core::Window> window,
    IO::MouseButtons button,
    std::function<void(double, double)> callback)
{
    Vruta::WindowEventFilter filter { Core::WindowEventType::MOUSE_BUTTON_RELEASED };
    filter.button = button;

    return window_event(window, filter,
        [window, callback = std::move(callback)](const Core::WindowEvent&) {
            const auto [x, y] = window->get_event_source().get_mouse_position();
            callback(x, y);
        });
}

Vruta::Event mouse_moved(
    std::shared_ptr<Core::Window> window,
    std::function<void(double, double)> callback)
{
    return window_event(std::move(window), Core::WindowEventType::MOUSE_MOTION,
        [callback = std::move(callback)](const Core::WindowEvent& event) {
            if (const auto* position = std::get_if<Core::WindowEvent::MousePosData>(&event.data)) {
                callback(position->x, position->y);
            }
        });
}

Vruta::Event mouse_dragged(
    std::shared_ptr<Core::Window> window,
    IO::MouseButtons button,
    std::function<void(double, double)> callback,
    std::function<void(double, double)> on_start,
    std::function<void(double, double)> on_end)
{
    return listen(window, { .window = window, .filter = {}, .drags = button },
        [window, button, callback = std::move(callback), on_start = std::move(on_start),
            on_end = std::move(on_end), dragging = false](const Core::WindowEvent& event) mutable {
            const auto& source = window->get_event_source();
            const auto at_pointer = [&source](const std::function<void(double, double)>& fn) {
                if (fn) {
                    const auto [x, y] = source.get_mouse_position();
                    fn(x, y);
                }
            };

            if (event.type == Core::WindowEventType::MOUSE_MOTION) {
                const auto* position = std::get_if<Core::WindowEvent::MousePosData>(&event.data);
                if (position && callback && source.is_mouse_pressed(static_cast<int>(button))) {
                    callback(position->x, position->y);
                }
                return;
            }

            const auto* pressed = std::get_if<Core::WindowEvent::MouseButtonData>(&event.data);
            if (!pressed || pressed->button != static_cast<int8_t>(button)) {
                return;
            }

            if (event.type == Core::WindowEventType::MOUSE_BUTTON_PRESSED) {
                if (std::exchange(dragging, true)) {
                    at_pointer(on_end);
                }
                at_pointer(on_start);
            } else if (event.type == Core::WindowEventType::MOUSE_BUTTON_RELEASED && std::exchange(dragging, false)) {
                at_pointer(on_end);
            }
        });
}

Vruta::Event mouse_scrolled(
    std::shared_ptr<Core::Window> window,
    std::function<void(double, double)> callback)
{
    return window_event(std::move(window), Core::WindowEventType::MOUSE_SCROLLED,
        [callback = std::move(callback)](const Core::WindowEvent& event) {
            if (const auto* scroll = std::get_if<Core::WindowEvent::ScrollData>(&event.data)) {
                callback(scroll->x_offset, scroll->y_offset);
            }
        });
}

Vruta::Event window_resized(
    std::shared_ptr<Core::Window> window,
    std::function<void(uint32_t, uint32_t)> callback)
{
    return window_event(std::move(window), Core::WindowEventType::WINDOW_RESIZED,
        [callback = std::move(callback)](const Core::WindowEvent& event) {
            if (const auto* size = std::get_if<Core::WindowEvent::ResizeData>(&event.data)) {
                callback(size->width, size->height);
            }
        });
}

Vruta::Event window_closed(
    std::shared_ptr<Core::Window> window,
    std::function<void()> callback)
{
    return window_event(std::move(window), Core::WindowEventType::WINDOW_CLOSED,
        [callback = std::move(callback)](const Core::WindowEvent&) { callback(); });
}

} // namespace MayaFlux::Kriya
