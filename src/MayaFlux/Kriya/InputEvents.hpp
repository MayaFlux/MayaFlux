#pragma once

#include "MayaFlux/IO/Keys.hpp"
#include "MayaFlux/Vruta/WindowEventSource.hpp"

namespace MayaFlux {
namespace Core {
    class Window;
}

namespace Vruta {
    class TaskScheduler;
    class Event;
    class WindowEventSource;
}
namespace Kriya {

    /**
     * @brief Creates an Event coroutine that triggers on specific key press
     * @param window Window to listen to
     * @param key The key to wait for, with optional modifiers (IO::Keys::V | IO::Modifiers::Ctrl)
     * @param callback Function to call on key press
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = on_key_pressed(window, IO::Keys::Escape,
     *     []() {
     *         // Handle Escape key press
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event key_pressed(
        std::shared_ptr<Core::Window> window,
        IO::ModifiedKey key,
        std::function<void()> callback);

    /**
     * @brief Creates an Event coroutine that triggers on specific key release
     * @param window Window to listen to
     * @param key The key to wait for
     * @param callback Function to call on key release
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = key_released(window, IO::Keys::Enter,
     *     []() {
     *         // Handle Enter key release
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event key_released(
        std::shared_ptr<Core::Window> window,
        IO::Keys key,
        std::function<void()> callback);

    /**
     * @brief Creates an Event coroutine that triggers on key press and repeats while held.
     *
     * Fires the callback on initial press and on each repeat tick until the key
     * is released. Suspends between ticks; does not spin.
     *
     * @param window   Window to listen to.
     * @param key      Key to wait for, with optional modifiers.
     * @param callback Called on press and each repeat tick.
     * @return Event coroutine that can be added to EventManager.
     */
    MAYAFLUX_API Vruta::Event key_held(
        std::shared_ptr<Core::Window> window,
        IO::ModifiedKey key,
        std::function<void()> callback);

    /**
     * @brief Creates an Event coroutine that triggers on resolved text input.
     *
     * Delivers composed Unicode codepoints (shift, layout, dead-key/compose,
     * and IME already resolved by the backend), distinct from key_pressed's
     * raw keycodes. See Core::WindowEventType::TEXT_INPUT.
     *
     * @param window   Window to listen to.
     * @param callback Called with the resolved Unicode codepoint.
     * @return Event coroutine that can be added to EventManager.
     */
    MAYAFLUX_API Vruta::Event text_input(
        std::shared_ptr<Core::Window> window,
        std::function<void(uint32_t)> callback);

    /**
     * @brief Creates an Event coroutine that triggers on any key press
     * @param window Window to listen to
     * @param callback Function to call with key code when any key is pressed
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = any_key(window,
     *     [](IO::Keys key) {
     *         // Handle any key press, key code in 'key'
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event any_key(
        std::shared_ptr<Core::Window> window,
        std::function<void(IO::Keys)> callback);

    /**
     * @brief Creates an Event coroutine that triggers on specific mouse button press
     * @param window Window to listen to
     * @param button Mouse button to wait for
     * @param callback Function to call on button press
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = mouse_pressed(window, IO::MouseButtons::Left,
     *     [](double x, double y) {
     *         // Handle left mouse button press at (x, y)
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event mouse_pressed(
        std::shared_ptr<Core::Window> window,
        IO::MouseButtons button,
        std::function<void(double, double)> callback);

    /**
     * @brief Creates an Event coroutine that triggers on specific mouse button release
     * @param window Window to listen to
     * @param button Mouse button to wait for
     * @param callback Function to call on button release
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = mouse_released(window, IO::MouseButtons::Right,
     *     [](double x, double y) {
     *         // Handle right mouse button release at (x, y)
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event mouse_released(
        std::shared_ptr<Core::Window> window,
        IO::MouseButtons button,
        std::function<void(double, double)> callback);

    /**
     * @brief Creates an Event coroutine that triggers on mouse movement
     * @param window Window to listen to
     * @param callback Function to call on mouse move
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = mouse_moved(window,
     *     [](double x, double y) {
     *         // Handle mouse move at (x, y)
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event mouse_moved(
        std::shared_ptr<Core::Window> window,
        std::function<void(double, double)> callback);

    /**
     * @brief Creates an Event coroutine that triggers on mouse drag with specific button
     *
     * @p callback is called on motion while the button is held. A drag starts
     * when the button goes down and ends when it comes up, and each start this
     * event saw gets one end, so a click is a start and an end with no motion
     * between. A release whose press it did not see ends nothing. Should a
     * press arrive while a drag is open, that drag is ended first.
     *
     * @param window Window to listen to
     * @param button Mouse button that must be held for drag
     * @param callback Function to call on mouse drag with current position, may be null
     * @param on_start Called with the position of the press, may be null
     * @param on_end Called with the position of the release, may be null
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = mouse_dragged(window, IO::MouseButtons::Left,
     *     [](double x, double y) {
     *         // Handle mouse drag with left button at (x, y)
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event mouse_dragged(
        std::shared_ptr<Core::Window> window,
        IO::MouseButtons button,
        std::function<void(double, double)> callback,
        std::function<void(double, double)> on_start = nullptr,
        std::function<void(double, double)> on_end = nullptr);

    /**
     * @brief Creates an Event coroutine that triggers on mouse scroll
     * @param window Window to listen to
     * @param callback Function to call on scroll with ScrollData
     * @return Event coroutine that can be added to EventManager
     *
     * Example:
     * @code
     * auto task = mouse_scrolled(window,
     *     [](double xoffset, double yoffset) {
     *         // Handle mouse scroll with offsets
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event mouse_scrolled(
        std::shared_ptr<Core::Window> window,
        std::function<void(double, double)> callback);

    /**
     * @brief Creates an Event coroutine that triggers on window resize.
     *
     * Delivers the new logical window size (Core::WindowEventType::WINDOW_RESIZED),
     * the same event the Vulkan backend uses to flag swapchain recreation. Not the
     * framebuffer pixel size (Core::WindowEventType::FRAMEBUFFER_RESIZED).
     *
     * @param window   Window to listen to.
     * @param callback Called with the new (width, height).
     * @return Event coroutine that can be added to EventManager.
     */
    MAYAFLUX_API Vruta::Event window_resized(
        std::shared_ptr<Core::Window> window,
        std::function<void(uint32_t, uint32_t)> callback);

    /**
     * @brief Creates an Event coroutine that passes every window event matching a filter to a callback.
     * @param window   Window to listen to; the coroutine keeps it alive.
     * @param filter   Criteria, ANDed; an empty filter matches every event.
     * @param callback Called with the whole event, on the thread that polls the window.
     * @return Event coroutine that can be added to EventManager.
     *
     * For a consumer that needs the event's data, such as the cursor position or the
     * modifiers. key_pressed and the other helpers pass only what their name says.
     *
     * @code
     * Vruta::WindowEventFilter filter { Core::WindowEventType::MOUSE_MOTION };
     * auto task = window_event(window, filter,
     *     [](const Core::WindowEvent& event) {
     *         // Read event.data
     *     });
     * @endcode
     */
    MAYAFLUX_API Vruta::Event window_event(
        std::shared_ptr<Core::Window> window,
        Vruta::WindowEventFilter filter,
        std::function<void(const Core::WindowEvent&)> callback);

    /**
     * @brief Creates an Event coroutine that triggers on window close.
     *
     * @param window   Window to listen to.
     * @param callback Called when the window is closed.
     * @return Event coroutine that can be added to EventManager.
     */
    MAYAFLUX_API Vruta::Event window_closed(
        std::shared_ptr<Core::Window> window,
        std::function<void()> callback);

} // namespace Kriya
} // namespace MayaFlux
