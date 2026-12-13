#include "av/platform/window.hpp"

#include "av/core/clock.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <stdexcept>
#include <system_error>

namespace av {
namespace {

constexpr auto window_class = L"AimVal.Main";

struct Monitors {
    std::array<MONITORINFO, 64> entries{};
    unsigned size{};
};

BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM data)
{
    auto& monitors = *reinterpret_cast<Monitors*>(data);
    if (monitors.size == monitors.entries.size()) {
        return FALSE;
    }
    auto& entry = monitors.entries[monitors.size];
    entry.cbSize = sizeof(entry);
    if (GetMonitorInfoW(monitor, &entry)) {
        ++monitors.size;
    }
    return TRUE;
}

MONITORINFO get_monitor(std::optional<unsigned> index)
{
    Monitors monitors;
    EnumDisplayMonitors(nullptr, nullptr, collect_monitor, reinterpret_cast<LPARAM>(&monitors));
    const auto end = monitors.entries.begin() + monitors.size;
    std::stable_partition(monitors.entries.begin(), end, [](const MONITORINFO& info) {
        return (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    });
    const unsigned selected = index.value_or(2);
    if (selected == 0 || selected > monitors.size) {
        throw std::runtime_error("Requested monitor is unavailable");
    }
    return monitors.entries[selected - 1];
}

[[noreturn]] void window_error(const char* operation)
{
    throw std::system_error(GetLastError(), std::system_category(), operation);
}

bool pump_posted_non_raw_input()
{
    MSG message{};
    // Filtered peeks alone leave Windows' hung-window timer running after Alt+Tab.
    // Acknowledge the whole queue without removing buffered mouse reports.
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    // Leave WM_INPUT in the queue for the buffered read.
    while (PeekMessageW(&message, nullptr, 0, WM_INPUT - 1, PM_REMOVE) ||
           PeekMessageW(&message, nullptr, WM_INPUT + 1, 0xffff, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            return false;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return true;
}

void dispatch_sent_messages()
{
    MSG message{};
    PeekMessageW(&message, nullptr, WM_NULL, WM_NULL, PM_NOREMOVE | PM_QS_SENDMESSAGE);
}

}

static RECT window_rect(const WindowOptions& options)
{
    const auto monitor = get_monitor(options.monitor);
    RECT rect = options.borderless ? monitor.rcMonitor : monitor.rcWork;
    if (!options.borderless) {
        const auto dx = (rect.right - rect.left) / 8;
        const auto dy = (rect.bottom - rect.top) / 8;
        InflateRect(&rect, -dx, -dy);
    }
    return rect;
}

void Window::set_display(const WindowOptions& options)
{
    const auto rect = window_rect(options);
    const auto style = GetWindowLongPtrW(handle_, GWL_STYLE);
    const auto frame = options.borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    if (!SetWindowLongPtrW(handle_, GWL_STYLE, (style & ~(WS_POPUP | WS_OVERLAPPEDWINDOW)) | frame))
        window_error("SetWindowLongPtrW");
    borderless_ = options.borderless;
    if (!SetWindowPos(handle_, nullptr, rect.left, rect.top, rect.right - rect.left,
                      rect.bottom - rect.top, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER))
        window_error("SetWindowPos");
}

Window::Window(const WindowOptions& options)
    : no_activate_(options.no_activate), borderless_(options.borderless)
{
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        // Windows locks process awareness after the first call or a manifest, and answers later
        // calls with ACCESS_DENIED. That is not a window failure, so only other errors throw.
        const DWORD error = GetLastError();
        if (error != ERROR_ACCESS_DENIED &&
            !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(),
                                          DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            window_error("SetProcessDpiAwarenessContext");
        }
    }
    const DWORD style = options.borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    const DWORD ex_style = WS_EX_APPWINDOW | (no_activate_ ? WS_EX_NOACTIVATE : 0);
    const auto rect = window_rect(options);

    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = procedure;
    cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, L"IDI_AIMVAL");
    cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    cls.lpszClassName = window_class;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        window_error("RegisterClassW");
    }
    handle_ = CreateWindowExW(ex_style, window_class, L"AimVal", style, rect.left, rect.top,
                              rect.right - rect.left, rect.bottom - rect.top, nullptr,
                              nullptr, instance, this);
    if (!handle_) {
        window_error("CreateWindowExW");
    }
    if (options.hidden) {
        return;
    }
    if (no_activate_) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        GetStartupInfoW(&startup);
        // A launcher's startup show command can override the first ShowWindow call.
        if (startup.dwFlags & STARTF_USESHOWWINDOW) {
            SetWindowPos(handle_, nullptr, 0, 0, 0, 0,
                         SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
        } else {
            ShowWindow(handle_, SW_SHOWNOACTIVATE);
        }
    } else {
        ShowWindow(handle_, SW_SHOW);
    }
}

Window::~Window()
{
    DestroyWindow(handle_);
}

bool Window::pump_messages()
{
    if (!pump_posted_non_raw_input()) {
        return false;
    }
    return !closed_;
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
    const auto pump = [&] {
        dispatch_sent_messages();
        return pump_posted ? pump_posted() : pump_posted_non_raw_input();
    };
    if (ready && ready()) {
        return WaitResult::signaled;
    }
    const auto start_ns = av::monotonic_ns();
    const auto timeout_ns = timeout_ms * 1'000'000ULL;
    const auto watchdog_ns = watchdog_ms * 1'000'000ULL;
    std::uint64_t last_watchdog_ns = start_ns;
    // Exclude QS_RAWINPUT so buffered WM_INPUT records do not spin the wait loop.
    constexpr DWORD wake_mask =
        QS_SENDMESSAGE | QS_POSTMESSAGE | QS_ALLPOSTMESSAGE | QS_PAINT | QS_TIMER | QS_MOUSE | QS_KEY;
    for (;;) {
        if (!pump()) {
            return WaitResult::quit;
        }
        if (ready && ready()) {
            return WaitResult::signaled;
        }
        const auto now_ns = av::monotonic_ns();
        const auto elapsed_ns = now_ns >= start_ns ? (now_ns - start_ns) : 0ULL;
        if (watchdog_ns > 0 && on_watchdog && elapsed_ns >= watchdog_ns &&
            now_ns - last_watchdog_ns >= watchdog_ns) {
            last_watchdog_ns = now_ns;
            on_watchdog(elapsed_ns / 1'000'000ULL);
        }
        if (elapsed_ns >= timeout_ns) {
            return WaitResult::timed_out;
        }
        const auto remaining_ms = (timeout_ns - elapsed_ns + 999'999ULL) / 1'000'000ULL;
        const auto step_ms = std::max<std::uint64_t>(
            1ULL, slice_ms ? std::min(slice_ms, remaining_ms) : remaining_ms);
        const DWORD wait_result = MsgWaitForMultipleObjectsEx(
            handle ? 1 : 0, handle ? &handle : nullptr,
            static_cast<DWORD>(step_ms), wake_mask, MWMO_INPUTAVAILABLE);
        if (wait_result == WAIT_OBJECT_0 && handle) {
            if (!ready) {
                return WaitResult::signaled;
            }
            if (ready()) {
                return WaitResult::signaled;
            }
        } else if (wait_result == WAIT_FAILED) {
            return WaitResult::timed_out;
        }
    }
}

bool Window::focused() const noexcept
{
    return !no_activate_ && GetForegroundWindow() == handle_ && !IsIconic(handle_);
}

std::string Window::recent_messages_summary() const
{
    const auto now_ms = GetTickCount64();
    const std::size_t count = std::min(recent_message_cursor_, recent_messages_.size());
    if (count == 0) {
        return "none";
    }
    const std::size_t start = recent_message_cursor_ - count;
    std::string out;
    for (std::size_t i = start; i < recent_message_cursor_; ++i) {
        if (!out.empty()) {
            out += "; ";
        }
        const auto& entry = recent_messages_[i % recent_messages_.size()];
        const auto age_ms = now_ms >= entry.time_ms ? (now_ms - entry.time_ms) : 0;
        out += std::format("0x{:04x}(wp=0x{:x},lp=0x{:x},-{}ms)",
                           entry.message, entry.wp, entry.lp, age_ms);
    }
    return out;
}

LRESULT CALLBACK Window::procedure(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto self = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self) {
        if (message != WM_MOUSEMOVE && message != WM_SETCURSOR &&
            message != WM_NCHITTEST && message != WM_NCMOUSEMOVE) {
            self->recent_messages_[self->recent_message_cursor_++ % self->recent_messages_.size()] = {
                message, static_cast<std::uintptr_t>(wp), static_cast<std::intptr_t>(lp),
                GetTickCount64(),
            };
        }
        switch (message) {
        case WM_CLOSE:
            self->closed_ = true;
            return 0;
        case WM_MOUSEACTIVATE:
            if (self->no_activate_) {
                return MA_NOACTIVATE;
            }
            break;
        case WM_NCRBUTTONUP:
        case WM_CONTEXTMENU:
            if (self->borderless_) {
                return 0;
            }
            break;
        case WM_DPICHANGED: {
            const auto& rect = *reinterpret_cast<const RECT*>(lp);
            SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left,
                         rect.bottom - rect.top, SWP_NOACTIVATE | SWP_NOZORDER);
            return 0;
        }
        default:
            break;
        }
    }
    return DefWindowProcW(window, message, wp, lp);
}

RoundPriority::RoundPriority() noexcept : previous_(GetThreadPriority(GetCurrentThread()))
{
}

void RoundPriority::update(bool active) noexcept
{
    if (previous_ == THREAD_PRIORITY_ERROR_RETURN) return;
    const int desired = active ? std::max(previous_, THREAD_PRIORITY_ABOVE_NORMAL)
                               : THREAD_PRIORITY_NORMAL;
    if (SetThreadPriority(GetCurrentThread(), desired)) changed_ = desired != previous_;
}

RoundPriority::~RoundPriority()
{
    if (changed_) SetThreadPriority(GetCurrentThread(), previous_);
}

std::filesystem::path executable_folder()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            window_error("GetModuleFileNameW");
        }
        if (length < path.size()) {
            path.resize(length);
            return std::filesystem::path(path).parent_path();
        }
        path.resize(path.size() * 2);
    }
}

}
