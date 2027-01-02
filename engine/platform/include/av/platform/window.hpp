#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#ifndef _WIN32
union SDL_Event;
struct SDL_Window;
#endif

namespace av {

struct WindowOptions {
    // Monitor numbers are one-based, with the primary screen first.
    std::optional<unsigned> monitor{1};
    bool borderless{true};
    bool no_activate{};
    bool hidden{};
    // Exclusive fullscreen while focused. Needs borderless, the look it falls back to.
    bool fullscreen{};
};

class Window {
public:
    explicit Window(const WindowOptions& options);
    ~Window();
    void set_display(const WindowOptions& options);
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    [[nodiscard]] HWND handle() const noexcept { return handle_; }
    [[nodiscard]] bool pump_messages();
    [[nodiscard]] bool focused() const noexcept;
    [[nodiscard]] bool closed() const noexcept { return closed_; }
    [[nodiscard]] std::string recent_messages_summary() const;
#ifndef _WIN32
    // Sees every event for this window as SDL receives it, before the messages are pumped.
    using EventHandler = std::function<void(const SDL_Event&)>;
    void set_event_handler(EventHandler handler) const { event_handler_ = std::move(handler); }
#endif

private:
    struct MessageLog {
        UINT message{};
        std::uintptr_t wp{};
        std::intptr_t lp{};
        std::uint64_t time_ms{};
    };

#ifdef _WIN32
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp);
#else
    void handle_event(const SDL_Event& event);
    SDL_Window* window_{};
    mutable EventHandler event_handler_;
#endif
    HWND handle_{};
    bool no_activate_{};
    bool borderless_{};
    bool closed_{};
    std::array<MessageLog, 16> recent_messages_{};
    std::size_t recent_message_cursor_{};
};

enum class WaitResult : std::uint8_t {
    signaled,
    timed_out,
    quit,
};

// Waits up to `timeout_ms` for `ready()` (or `handle` if `ready` is empty), pumping sent and
// posted non-WM_INPUT messages in bounded slices so the window stays responsive.
[[nodiscard]] WaitResult wait_bounded_pumping(
    HANDLE handle,
    std::uint64_t timeout_ms,
    std::uint64_t slice_ms,
    std::uint64_t watchdog_ms,
    const std::function<bool()>& ready = {},
    const std::function<void(std::uint64_t waited_ms)>& on_watchdog = {},
    const std::function<bool()>& pump_posted = {});

class RoundPriority {
public:
    RoundPriority() noexcept;
    void update(bool active) noexcept;
    ~RoundPriority();
    RoundPriority(const RoundPriority&) = delete;
    RoundPriority& operator=(const RoundPriority&) = delete;

private:
    int previous_;
    bool changed_{};
};

[[nodiscard]] std::filesystem::path executable_folder();

}
