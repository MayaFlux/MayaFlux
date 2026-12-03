#include "InputEvents.hpp"

#include "Awaiters/EventAwaiter.hpp"
#include "Awaiters/GetPromise.hpp"
#include "MayaFlux/Core/Backends/Windowing/Window.hpp"
#include "MayaFlux/Vruta/Event.hpp"

namespace MayaFlux::Kriya {

Vruta::Event key_pressed(
    std::shared_ptr<Core::Window> window,
    IO::ModifiedKey key,
    std::function<void()> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter { key };
    filter.event_type = Core::WindowEventType::KEY_PRESSED;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;
        callback();
    }
}

Vruta::Event key_released(
    std::shared_ptr<Core::Window> window,
    IO::Keys key,
    std::function<void()> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::KEY_RELEASED;
    filter.key_code = key;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;
        callback();
    }
}

Vruta::Event key_held(
    std::shared_ptr<Core::Window> window,
    IO::ModifiedKey key,
    std::function<void()> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter { key };

    while (true) {
        if (promise.should_terminate)
            break;

        auto ev = co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        if (ev.type == Core::WindowEventType::KEY_RELEASED) {
            continue;
        }

        callback();
    }
}

Vruta::Event text_input(
    std::shared_ptr<Core::Window> window,
    std::function<void(uint32_t)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::TEXT_INPUT;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        auto event = co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        if (auto* text_data = std::get_if<Core::WindowEvent::TextData>(&event.data)) {
            callback(text_data->codepoint);
        }
    }
}

Vruta::Event any_key(
    std::shared_ptr<Core::Window> window,
    std::function<void(IO::Keys)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::KEY_PRESSED;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        auto event = co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        if (auto* key_data = std::get_if<Core::WindowEvent::KeyData>(&event.data)) {
            callback(static_cast<IO::Keys>(key_data->key));
        }
    }
}

Vruta::Event mouse_pressed(
    std::shared_ptr<Core::Window> window,
    IO::MouseButtons button,
    std::function<void(double, double)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::MOUSE_BUTTON_PRESSED;
    filter.button = button;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        auto [x, y] = source.get_mouse_position();
        callback(x, y);
    }
}

Vruta::Event mouse_released(
    std::shared_ptr<Core::Window> window,
    IO::MouseButtons button,
    std::function<void(double, double)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::MOUSE_BUTTON_RELEASED;
    filter.button = button;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        auto [x, y] = source.get_mouse_position();
        callback(x, y);
    }
}

Vruta::Event mouse_moved(
    std::shared_ptr<Core::Window> window,
    std::function<void(double, double)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::MOUSE_MOTION;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        auto event = co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        if (auto* pos_data = std::get_if<Core::WindowEvent::MousePosData>(&event.data)) {
            callback(pos_data->x, pos_data->y);
        }
    }
}

Vruta::Event mouse_dragged(
    std::shared_ptr<Core::Window> window,
    IO::MouseButtons button,
    std::function<void(double, double)> callback,
    std::function<void(double, double)> on_start,
    std::function<void(double, double)> on_end)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();
    bool dragging = false;

    const auto at_pointer = [&source](const std::function<void(double, double)>& fn) {
        if (fn) {
            const auto [x, y] = source.get_mouse_position();
            fn(x, y);
        }
    };

    while (true) {
        if (promise.should_terminate)
            break;

        auto event = co_await WindowEventAwaiter(source, Vruta::WindowEventFilter {});
        if (promise.should_terminate)
            break;

        if (event.type == Core::WindowEventType::MOUSE_MOTION) {
            if (!source.is_mouse_pressed(static_cast<int>(button)))
                continue;
            if (auto* pos = std::get_if<Core::WindowEvent::MousePosData>(&event.data); pos && callback)
                callback(pos->x, pos->y);
            continue;
        }

        const auto* pressed = std::get_if<Core::WindowEvent::MouseButtonData>(&event.data);
        if (!pressed || pressed->button != static_cast<int8_t>(button))
            continue;

        if (event.type == Core::WindowEventType::MOUSE_BUTTON_PRESSED) {
            if (std::exchange(dragging, true))
                at_pointer(on_end);
            at_pointer(on_start);
        } else if (event.type == Core::WindowEventType::MOUSE_BUTTON_RELEASED && std::exchange(dragging, false)) {
            at_pointer(on_end);
        }
    }
}

Vruta::Event mouse_scrolled(
    std::shared_ptr<Core::Window> window,
    std::function<void(double, double)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::MOUSE_SCROLLED;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        auto event = co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        if (auto* scroll_data = std::get_if<Core::WindowEvent::ScrollData>(&event.data)) {
            callback(scroll_data->x_offset, scroll_data->y_offset);
        }
    }
}

Vruta::Event window_resized(
    std::shared_ptr<Core::Window> window,
    std::function<void(uint32_t, uint32_t)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::WINDOW_RESIZED;

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        auto event = co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;

        if (auto* resize_data = std::get_if<Core::WindowEvent::ResizeData>(&event.data)) {
            callback(resize_data->width, resize_data->height);
        }
    }
}

Vruta::Event window_closed(
    std::shared_ptr<Core::Window> window,
    std::function<void()> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    Vruta::WindowEventFilter filter;
    filter.event_type = Core::WindowEventType::WINDOW_CLOSED;

    while (true) {
        if (promise.should_terminate)
            break;

        co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate)
            break;
        callback();
    }
}

Vruta::Event window_event(
    std::shared_ptr<Core::Window> window,
    Vruta::WindowEventFilter filter,
    std::function<void(const Core::WindowEvent&)> callback)
{
    auto& promise = co_await GetEventPromise {};
    auto& source = window->get_event_source();

    while (true) {
        if (promise.should_terminate) {
            break;
        }

        const auto event = co_await WindowEventAwaiter(source, filter);
        if (promise.should_terminate) {
            break;
        }
        callback(event);
    }
}

} // namespace MayaFlux::Kriya
