#include "av/platform/window.hpp"

#include "drop_files.hpp"

#include "av/core/clock.hpp"
#include "av/platform/sdl_keys.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace av {
namespace {

[[noreturn]] void window_error(const char* operation)
{
    throw std::runtime_error(std::format("{}: {}", operation, SDL_GetError()));
}

SDL_DisplayID get_display(std::optional<unsigned> index)
{
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    if (!displays) window_error("SDL_GetDisplays");
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    std::stable_partition(displays, displays + count, [&](SDL_DisplayID id) { return id == primary; });
    const unsigned selected = index.value_or(2);
    const SDL_DisplayID result = selected && selected <= static_cast<unsigned>(count) ? displays[selected - 1] : 0;
    SDL_free(displays);
    if (!result) throw std::runtime_error("Requested monitor is unavailable");
    return result;
}

SDL_Rect window_rect(const WindowOptions& options, SDL_DisplayID display)
{
    SDL_Rect rect{};
    if (options.borderless) {
        if (!SDL_GetDisplayBounds(display, &rect)) window_error("SDL_GetDisplayBounds");
        return rect;
    }
    if (!SDL_GetDisplayUsableBounds(display, &rect)) window_error("SDL_GetDisplayUsableBounds");
    rect.x += rect.w / 8;
    rect.y += rect.h / 8;
    rect.w -= rect.w / 4;
    rect.h -= rect.h / 4;
    return rect;
}

// The menus were written against window messages, so they get the same ones here.
void send_mouse(SDL_Window* window, UINT message, unsigned state, float x, float y)
{
    const float density = SDL_GetWindowPixelDensity(window);
    SendMessageW(window, message, MAKEWPARAM(0, state),
                 MAKELPARAM(static_cast<unsigned>(static_cast<int>(x * density)),
                            static_cast<unsigned>(static_cast<int>(y * density))));
}

void send_button(SDL_Window* window, const SDL_MouseButtonEvent& button)
{
    UINT message = 0;
    unsigned state = 0;
    switch (button.button) {
    case SDL_BUTTON_LEFT: message = button.down ? WM_LBUTTONDOWN : WM_LBUTTONUP; break;
    case SDL_BUTTON_RIGHT: message = button.down ? WM_RBUTTONDOWN : WM_RBUTTONUP; break;
    case SDL_BUTTON_MIDDLE: message = button.down ? WM_MBUTTONDOWN : WM_MBUTTONUP; break;
    case SDL_BUTTON_X1: case SDL_BUTTON_X2:
        message = button.down ? WM_XBUTTONDOWN : WM_XBUTTONUP;
        state = button.button == SDL_BUTTON_X1 ? XBUTTON1 : XBUTTON2;
        break;
    default: return;
    }
    send_mouse(window, message, state, button.x, button.y);
}

void send_key(SDL_Window* window, const SDL_KeyboardEvent& event)
{
    const auto* position = key_position(event.scancode);
    if (!position) return;
    unsigned key = layout_key(event.key, *position);
    if (key == VK_LSHIFT || key == VK_RSHIFT) key = VK_SHIFT;
    if (key == VK_LCONTROL || key == VK_RCONTROL) key = VK_CONTROL;
    if (key == VK_LMENU || key == VK_RMENU) key = VK_MENU;
    LPARAM data = 1 | static_cast<LPARAM>(position->scan) << 16;
    if (position->extended) data |= LPARAM{1} << 24;
    if (event.repeat || !event.down) data |= LPARAM{1} << 30;
    if (!event.down) data |= LPARAM{1} << 31;
    const bool system = (event.mod & SDL_KMOD_LALT) && !(event.mod & SDL_KMOD_CTRL);
    SendMessageW(window, event.down ? system ? WM_SYSKEYDOWN : WM_KEYDOWN : system ? WM_SYSKEYUP : WM_KEYUP,
                 key, data);
    // SDL only reports printable text. Windows also sends these as characters.
    if (event.down && (key == VK_BACK || key == VK_RETURN || key == VK_TAB || key == VK_ESCAPE))
        SendMessageW(window, WM_CHAR, key, data);
}

void send_text(SDL_Window* window, const char* text)
{
    while (const Uint32 code = SDL_StepUTF8(&text, nullptr)) {
        if (code < 0x10000) {
            SendMessageW(window, WM_CHAR, code, 1);
        } else {
            SendMessageW(window, WM_CHAR, 0xD800 + ((code - 0x10000) >> 10), 1);
            SendMessageW(window, WM_CHAR, 0xDC00 + ((code - 0x10000) & 0x3FF), 1);
        }
    }
}

std::vector<std::filesystem::path> dropping;

void dispatch(const SDL_Event& event)
{
    SDL_Window* window = SDL_GetWindowFromEvent(&event);
    if (!window) return;
    const bool pointer = !SDL_GetWindowRelativeMouseMode(window);
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
        if (pointer) send_mouse(window, WM_MOUSEMOVE, 0, event.motion.x, event.motion.y);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        if (pointer) send_button(window, event.button);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (!pointer) break;
        if (const int delta = static_cast<int>(event.wheel.y * WHEEL_DELTA))
            send_mouse(window, WM_MOUSEWHEEL, static_cast<unsigned>(delta), event.wheel.mouse_x, event.wheel.mouse_y);
        if (const int delta = static_cast<int>(event.wheel.x * WHEEL_DELTA))
            send_mouse(window, WM_MOUSEHWHEEL, static_cast<unsigned>(delta), event.wheel.mouse_x, event.wheel.mouse_y);
        break;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: send_key(window, event.key); break;
    case SDL_EVENT_TEXT_INPUT: send_text(window, event.text.text); break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: SendMessageW(window, WM_MOUSELEAVE, 0, 0); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: SendMessageW(window, WM_ACTIVATEAPP, 1, 0); break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        SendMessageW(window, WM_KILLFOCUS, 0, 0);
        SendMessageW(window, WM_ACTIVATEAPP, 0, 0);
        break;
    case SDL_EVENT_WINDOW_MINIMIZED: SendMessageW(window, WM_SIZE, SIZE_MINIMIZED, 0); break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        SendMessageW(window, WM_SIZE, 0, MAKELPARAM(static_cast<unsigned>(event.window.data1),
                                                 static_cast<unsigned>(event.window.data2)));
        break;
    case SDL_EVENT_DROP_FILE:
        dropping.emplace_back(event.drop.data);
        break;
    case SDL_EVENT_DROP_COMPLETE:
        if (!dropping.empty()) drop_files(window, std::exchange(dropping, {}));
        break;
    default:
        if (event.type >= SDL_EVENT_USER) {
            SendMessageW(window, static_cast<UINT>(event.user.code), reinterpret_cast<WPARAM>(event.user.data1),
                         reinterpret_cast<LPARAM>(event.user.data2));
        }
        break;
    }
}

bool pump_window_events()
{
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT) return false;
        dispatch(event);
    }
    return true;
}

}

Window::Window(const WindowOptions& options)
    : no_activate_(options.no_activate), borderless_(options.borderless)
{
    SDL_SetHint(SDL_HINT_APP_ID, "aimval");
    // The game asks for the pointer by itself. Losing focus must not minimize the window.
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) window_error("SDL_InitSubSystem");

    const auto rect = window_rect(options, get_display(options.monitor));
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
    if (!options.borderless) flags |= SDL_WINDOW_RESIZABLE;
    if (no_activate_) flags |= SDL_WINDOW_NOT_FOCUSABLE;
    window_ = SDL_CreateWindow("AimVal", rect.w, rect.h, flags);
    if (!window_) {
        const std::string error = SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        throw std::runtime_error("SDL_CreateWindow: " + error);
    }
    handle_ = reinterpret_cast<HWND>(window_);
    SDL_SetEventFilter(
        [](void* self, SDL_Event* event) {
            const auto window = static_cast<Window*>(self);
            // Ctrl+C and logging out end up here, maybe while a loading screen pumps the events.
            if (event->type == SDL_EVENT_QUIT) window->closed_ = true;
            if (SDL_GetWindowFromEvent(event) == window->window_) window->handle_event(*event);
            return true;
        },
        this);
    set_display(options);
    if (!options.hidden) SDL_ShowWindow(window_);
    SDL_StartTextInput(window_);
}

Window::~Window()
{
    SDL_SetEventFilter(nullptr, nullptr);
    SDL_DestroyWindow(window_);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

void Window::set_display(const WindowOptions& options)
{
    const auto display = get_display(options.monitor);
    const auto rect = window_rect(options, display);
    borderless_ = options.borderless;
    if (!borderless_) {
        SDL_SetWindowFullscreen(window_, false);
        SDL_SetWindowResizable(window_, true);
        SDL_SetWindowSize(window_, rect.w, rect.h);
    }
    // Wayland compositors place windows themselves. Fullscreen still follows this hint.
    SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED_DISPLAY(display),
                          SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    if (borderless_) {
        SDL_SetWindowFullscreenMode(window_, nullptr);
        if (!SDL_SetWindowFullscreen(window_, true)) window_error("SDL_SetWindowFullscreen");
    }
}

bool Window::pump_messages()
{
    return pump_window_events() && !closed_;
}

bool Window::focused() const noexcept
{
    const auto flags = SDL_GetWindowFlags(window_);
    return !no_activate_ && (flags & SDL_WINDOW_INPUT_FOCUS) && !(flags & SDL_WINDOW_MINIMIZED);
}

void Window::handle_event(const SDL_Event& event)
{
    if (event.type != SDL_EVENT_MOUSE_MOTION) {
        recent_messages_[recent_message_cursor_++ % recent_messages_.size()] = {
            event.type, static_cast<std::uintptr_t>(event.window.data1),
            static_cast<std::intptr_t>(event.window.data2), SDL_GetTicks(),
        };
    }
    if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) closed_ = true;
    if (event_handler_) event_handler_(event);
}

std::string Window::recent_messages_summary() const
{
    const auto now_ms = SDL_GetTicks();
    const std::size_t count = std::min(recent_message_cursor_, recent_messages_.size());
    if (count == 0) return "none";
    std::string out;
    for (std::size_t i = recent_message_cursor_ - count; i < recent_message_cursor_; ++i) {
        if (!out.empty()) out += "; ";
        const auto& entry = recent_messages_[i % recent_messages_.size()];
        out += std::format("0x{:04x}(wp=0x{:x},lp=0x{:x},-{}ms)",
                           entry.message, entry.wp, entry.lp, now_ms - entry.time_ms);
    }
    return out;
}

WaitResult wait_bounded_pumping(
    HANDLE handle,
    std::uint64_t timeout_ms,
    std::uint64_t slice_ms,
    std::uint64_t watchdog_ms,
    const std::function<bool()>& ready,
    const std::function<void(std::uint64_t waited_ms)>& on_watchdog,
    const std::function<bool()>& pump_posted)
{
    const auto start_ns = monotonic_ns();
    const auto timeout_ns = timeout_ms * 1'000'000ULL;
    const auto watchdog_ns = watchdog_ms * 1'000'000ULL;
    std::uint64_t last_watchdog_ns = start_ns;
    for (;;) {
        if (ready && ready()) return WaitResult::signaled;
        if (!(pump_posted ? pump_posted() : pump_window_events())) return WaitResult::quit;
        if (ready && ready()) return WaitResult::signaled;
        const auto now_ns = monotonic_ns();
        const auto elapsed_ns = now_ns - start_ns;
        if (watchdog_ns && on_watchdog && elapsed_ns >= watchdog_ns &&
            now_ns - last_watchdog_ns >= watchdog_ns) {
            last_watchdog_ns = now_ns;
            on_watchdog(elapsed_ns / 1'000'000ULL);
        }
        if (elapsed_ns >= timeout_ns) return WaitResult::timed_out;
        const auto slice_ns = std::max<std::uint64_t>(slice_ms, 1) * 1'000'000ULL;
        const auto wait_ms = std::max<std::uint64_t>(std::min(slice_ns, timeout_ns - elapsed_ns) / 1'000'000ULL, 1);
        if (!handle) SDL_Delay(static_cast<Uint32>(wait_ms));
        else if (WaitForSingleObject(handle, static_cast<DWORD>(wait_ms)) == WAIT_OBJECT_0 && !ready)
            return WaitResult::signaled;
    }
}

RoundPriority::RoundPriority() noexcept : previous_(SDL_THREAD_PRIORITY_NORMAL)
{
}

void RoundPriority::update(bool active) noexcept
{
    if (active == changed_) return;
    if (SDL_SetCurrentThreadPriority(active ? SDL_THREAD_PRIORITY_HIGH : SDL_THREAD_PRIORITY_NORMAL))
        changed_ = active;
}

RoundPriority::~RoundPriority()
{
    if (changed_) SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_NORMAL);
}

std::filesystem::path executable_folder()
{
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
}

}
