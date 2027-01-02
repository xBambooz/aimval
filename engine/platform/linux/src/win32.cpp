#include "win32_error.hpp"

#include "av/platform/sdl_keys.hpp"

#include <SDL3/SDL.h>
#include <windows.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <compare>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct Subclass {
    HWND window;
    SUBCLASSPROC procedure;
    UINT_PTR id;
    DWORD_PTR data;
};

// Window procedures only run on the thread that pumps messages, like on Windows.
std::vector<Subclass> subclasses;
std::size_t next_subclass;
HWND capture_window;
thread_local DWORD last_error;

SDL_Window* sdl(HWND window) { return static_cast<SDL_Window*>(window); }

DWORD from_errno(int error)
{
    switch (error) {
    case 0: return ERROR_SUCCESS;
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EEXIST: return ERROR_ALREADY_EXISTS;
    case EBUSY: case ETXTBSY: return ERROR_SHARING_VIOLATION;
    default: return ERROR_ACCESS_DENIED;
    }
}

int handle_fd(HANDLE handle) { return static_cast<int>(reinterpret_cast<std::intptr_t>(handle)) - 1; }

DWORD attributes(const struct stat& info)
{
    DWORD result = S_ISDIR(info.st_mode) ? FILE_ATTRIBUTE_DIRECTORY
        : S_ISLNK(info.st_mode) ? FILE_ATTRIBUTE_REPARSE_POINT : 0;
    if (!(info.st_mode & 0222)) result |= FILE_ATTRIBUTE_READONLY;
    return result ? result : FILE_ATTRIBUTE_NORMAL;
}

// The process stays in the C locale, whose character classes stop at ASCII.
locale_t unicode()
{
    static const locale_t value = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
    return value;
}

void sync_path(const std::filesystem::path& path)
{
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    fsync(fd);
    close(fd);
}

}

BOOL SetWindowSubclass(HWND window, SUBCLASSPROC procedure, UINT_PTR id, DWORD_PTR data)
{
    RemoveWindowSubclass(window, procedure, id);
    subclasses.push_back({window, procedure, id, data});
    return TRUE;
}

BOOL RemoveWindowSubclass(HWND window, SUBCLASSPROC procedure, UINT_PTR id)
{
    return std::erase_if(subclasses, [&](const Subclass& entry) {
        return entry.window == window && entry.procedure == procedure && entry.id == id;
    }) != 0;
}

LRESULT DefSubclassProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    // The newest subclass sees a message first.
    while (next_subclass > 0) {
        const auto entry = subclasses[--next_subclass];
        if (entry.window == window) return entry.procedure(window, message, wp, lp, entry.id, entry.data);
    }
    return 0;
}

LRESULT SendMessageW(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    const auto outer = std::exchange(next_subclass, subclasses.size());
    const auto result = DefSubclassProc(window, message, wp, lp);
    next_subclass = outer;
    return result;
}

BOOL PostMessageW(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    static const Uint32 posted = SDL_RegisterEvents(1);
    SDL_Event event{};
    event.type = posted;
    event.user.windowID = SDL_GetWindowID(sdl(window));
    event.user.code = static_cast<Sint32>(message);
    event.user.data1 = reinterpret_cast<void*>(wp);
    event.user.data2 = reinterpret_cast<void*>(lp);
    return SDL_PushEvent(&event);
}

HWND GetForegroundWindow() { return SDL_GetKeyboardFocus(); }
BOOL IsIconic(HWND window) { return (SDL_GetWindowFlags(sdl(window)) & SDL_WINDOW_MINIMIZED) != 0; }
BOOL IsWindowVisible(HWND window) { return (SDL_GetWindowFlags(sdl(window)) & SDL_WINDOW_HIDDEN) == 0; }

BOOL SetWindowPos(HWND window, HWND, int, int, int width, int height, UINT)
{
    const float density = SDL_GetWindowPixelDensity(sdl(window));
    return SDL_SetWindowSize(sdl(window), static_cast<int>(std::lround(width / density)),
                             static_cast<int>(std::lround(height / density))) && SDL_SyncWindow(sdl(window));
}

DWORD GetWindowThreadProcessId(HWND, DWORD* process)
{
    if (process) *process = GetCurrentProcessId();
    return static_cast<DWORD>(getpid());
}

// The caller falls back to showing animations.
BOOL SystemParametersInfoW(UINT, UINT, void*, UINT) { return FALSE; }

BOOL GetClientRect(HWND window, RECT* rect)
{
    int width = 0;
    int height = 0;
    if (!SDL_GetWindowSizeInPixels(sdl(window), &width, &height)) return FALSE;
    *rect = {0, 0, width, height};
    return TRUE;
}

BOOL GetCursorPos(POINT* point)
{
    SDL_Window* window = SDL_GetMouseFocus();
    if (!window) return FALSE;
    float x = 0;
    float y = 0;
    SDL_GetMouseState(&x, &y);
    const float density = SDL_GetWindowPixelDensity(window);
    *point = {static_cast<LONG>(std::floor(x * density)), static_cast<LONG>(std::floor(y * density))};
    return TRUE;
}

BOOL ScreenToClient(HWND, POINT*) { return TRUE; }

HWND SetCapture(HWND window)
{
    SDL_CaptureMouse(true);
    return std::exchange(capture_window, window);
}

HWND GetCapture() { return capture_window; }

BOOL ReleaseCapture()
{
    capture_window = nullptr;
    return SDL_CaptureMouse(false);
}

SHORT GetAsyncKeyState(int key)
{
    constexpr SHORT down = static_cast<SHORT>(0x8000);
    const auto modifiers = SDL_GetModState();
    switch (key) {
    case VK_SHIFT: return modifiers & SDL_KMOD_SHIFT ? down : 0;
    case VK_CONTROL: return modifiers & SDL_KMOD_CTRL ? down : 0;
    case VK_MENU: return modifiers & SDL_KMOD_ALT ? down : 0;
    default: break;
    }
    for (unsigned button = 1; button <= 5; ++button) {
        if (av::mouse_key(button) == static_cast<unsigned>(key))
            return SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_MASK(button) ? down : 0;
    }
    int count = 0;
    const bool* keys = SDL_GetKeyboardState(&count);
    SDL_Scancode scancode = SDL_SCANCODE_UNKNOWN;
    if (key >= 'A' && key <= 'Z') scancode = SDL_GetScancodeFromKey(SDLK_A + (key - 'A'), nullptr);
    if (const auto* position = av::key_position(static_cast<unsigned>(key)); position && !scancode)
        scancode = position->scancode;
    return scancode && scancode < count && keys[scancode] ? down : 0;
}

SHORT GetKeyState(int key)
{
    const auto modifiers = SDL_GetModState();
    if (key == VK_CAPITAL) return (modifiers & SDL_KMOD_CAPS) != 0;
    if (key == VK_NUMLOCK) return (modifiers & SDL_KMOD_NUM) != 0;
    return GetAsyncKeyState(key);
}

HANDLE CreateEventW(SECURITY_ATTRIBUTES*, BOOL manual_reset, BOOL initial, LPCWSTR)
{
    // Every event the client creates resets itself when a wait ends.
    if (manual_reset) return nullptr;
    const int fd = eventfd(initial ? 1 : 0, EFD_CLOEXEC | EFD_NONBLOCK);
    return fd < 0 ? nullptr : reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(fd) + 1);
}

BOOL SetEvent(HANDLE event)
{
    const std::uint64_t one = 1;
    return write(handle_fd(event), &one, sizeof(one)) == sizeof(one);
}

BOOL CloseHandle(HANDLE handle) { return handle && close(handle_fd(handle)) == 0; }

DWORD WaitForSingleObject(HANDLE handle, DWORD timeout_ms)
{
    pollfd item{handle_fd(handle), POLLIN, 0};
    const int ready = poll(&item, 1, timeout_ms == INFINITE ? -1 : static_cast<int>(timeout_ms));
    if (ready < 0) return errno == EINTR ? WAIT_TIMEOUT : WAIT_FAILED;
    if (!ready) return WAIT_TIMEOUT;
    std::uint64_t count = 0;
    return read(item.fd, &count, sizeof(count)) == sizeof(count) ? WAIT_OBJECT_0 : WAIT_FAILED;
}

HANDLE CreateWaitableTimerExW(SECURITY_ATTRIBUTES*, LPCWSTR, DWORD, DWORD)
{
    const int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    return fd < 0 ? nullptr : reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(fd) + 1);
}

HANDLE CreateWaitableTimerW(SECURITY_ATTRIBUTES*, BOOL, LPCWSTR) { return nullptr; }

BOOL SetWaitableTimer(HANDLE timer, const LARGE_INTEGER* due, LONG, void*, void*, BOOL)
{
    const auto ns = std::max<LONGLONG>(-due->QuadPart * 100, 1);
    const itimerspec time{{}, {static_cast<time_t>(ns / 1'000'000'000), static_cast<long>(ns % 1'000'000'000)}};
    return timerfd_settime(handle_fd(timer), 0, &time, nullptr) == 0;
}

void Sleep(DWORD ms)
{
    if (ms) SDL_Delay(ms);
    else sched_yield();
}

HANDLE GetCurrentThread() { return nullptr; }
DWORD GetCurrentThreadId() { return static_cast<DWORD>(gettid()); }
DWORD GetCurrentProcessId() { return static_cast<DWORD>(getpid()); }

BOOL SetThreadPriority(HANDLE, int priority)
{
    // Only the calling thread is ever changed. Nice values are per thread on Linux.
    if (priority == THREAD_PRIORITY_HIGHEST) return SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    const int nice = priority == THREAD_MODE_BACKGROUND_BEGIN ? 10 : 0;
    return setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), nice) == 0;
}

// Only used to step back while another game runs.
BOOL SetPriorityClass(HANDLE, DWORD priority)
{
    return priority == PROCESS_MODE_BACKGROUND_BEGIN && setpriority(PRIO_PROCESS, 0, 10) == 0;
}

DWORD GetLastError() { return last_error; }
void set_last_error(DWORD error) { last_error = error; }

BOOL MoveFileExW(const char* from, const char* to, DWORD flags)
{
    const std::filesystem::path source(from);
    const std::filesystem::path target(to);
    if (flags & MOVEFILE_WRITE_THROUGH) sync_path(source);
    int result;
    if (flags & MOVEFILE_REPLACE_EXISTING) {
        result = rename(source.c_str(), target.c_str());
    } else {
        result = renameat2(AT_FDCWD, source.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE);
        if (result && (errno == EINVAL || errno == ENOSYS)) {
            // FUSE and some network drives have no exclusive rename.
            std::error_code ignored;
            if (std::filesystem::exists(target, ignored)) errno = EEXIST;
            else result = rename(source.c_str(), target.c_str());
        }
    }
    last_error = result ? from_errno(errno) : ERROR_SUCCESS;
    if (!result && (flags & MOVEFILE_WRITE_THROUGH)) sync_path(target.parent_path());
    return result == 0;
}

HANDLE CreateFileW(const char* path, DWORD access, DWORD, SECURITY_ATTRIBUTES*, DWORD mode, DWORD flags, HANDLE)
{
    int open_flags = O_CLOEXEC;
    open_flags |= !(access & GENERIC_WRITE) ? O_RDONLY : access & GENERIC_READ ? O_RDWR : O_WRONLY;
    if (mode == CREATE_NEW) open_flags |= O_CREAT | O_EXCL;
    else if (mode == CREATE_ALWAYS) open_flags |= O_CREAT | O_TRUNC;
    else if (mode == OPEN_ALWAYS) open_flags |= O_CREAT;
    if (flags & FILE_FLAG_OPEN_REPARSE_POINT) open_flags |= O_NOFOLLOW;
    const int fd = open(path, open_flags, 0644);
    last_error = fd >= 0 ? ERROR_SUCCESS : errno == EEXIST ? ERROR_FILE_EXISTS : from_errno(errno);
    if (fd < 0) return INVALID_HANDLE_VALUE;
    if (flags & FILE_FLAG_SEQUENTIAL_SCAN) posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    return reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(fd) + 1);
}

BOOL ReadFile(HANDLE file, void* out, DWORD size, DWORD* count, void*)
{
    *count = 0;
    while (*count < size) {
        const auto result = read(handle_fd(file), static_cast<char*>(out) + *count, size - *count);
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) {
            last_error = from_errno(errno);
            return FALSE;
        }
        if (!result) break;
        *count += static_cast<DWORD>(result);
    }
    return TRUE;
}

BOOL WriteFile(HANDLE file, const void* data, DWORD size, DWORD* count, void*)
{
    *count = 0;
    while (*count < size) {
        const auto result = write(handle_fd(file), static_cast<const char*>(data) + *count, size - *count);
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) {
            last_error = from_errno(errno);
            return FALSE;
        }
        *count += static_cast<DWORD>(result);
    }
    return TRUE;
}

BOOL GetFileSizeEx(HANDLE file, LARGE_INTEGER* size)
{
    struct stat info{};
    if (fstat(handle_fd(file), &info)) {
        last_error = from_errno(errno);
        return FALSE;
    }
    size->QuadPart = info.st_size;
    return TRUE;
}

DWORD GetFileType(HANDLE file)
{
    struct stat info{};
    return !fstat(handle_fd(file), &info) && S_ISREG(info.st_mode) ? FILE_TYPE_DISK : FILE_TYPE_UNKNOWN;
}

BOOL GetFileInformationByHandle(HANDLE file, BY_HANDLE_FILE_INFORMATION* out)
{
    struct stat info{};
    if (fstat(handle_fd(file), &info)) {
        last_error = from_errno(errno);
        return FALSE;
    }
    out->dwFileAttributes = attributes(info);
    return TRUE;
}

DWORD GetFileAttributesW(const char* path)
{
    struct stat info{};
    if (lstat(path, &info)) {
        last_error = from_errno(errno);
        return INVALID_FILE_ATTRIBUTES;
    }
    return attributes(info);
}

BOOL DeleteFileW(const char* path)
{
    const bool removed = unlink(path) == 0;
    if (!removed) last_error = from_errno(errno);
    return removed;
}

void* LocalFree(void* memory)
{
    std::free(memory);
    return nullptr;
}

std::uint64_t GetTickCount64() { return SDL_GetTicks(); }

DWORD GetEnvironmentVariableW(LPCWSTR name, LPWSTR out, DWORD size)
{
    const auto* value = _wgetenv(name);
    if (!value) return 0;
    const auto length = static_cast<DWORD>(std::wcslen(value));
    if (length >= size) return length + 1;
    std::wmemcpy(out, value, length + 1);
    return length;
}

int GetSystemMetrics(int index)
{
    int count = 0;
    if (index == SM_CMONITORS) SDL_free(SDL_GetDisplays(&count));
    return count;
}

int _wcsicmp(const wchar_t* left, const wchar_t* right) { return wcscasecmp(left, right); }
int _wcsicmp(const char* left, const wchar_t* right)
{
    return _wcsicmp(std::filesystem::path(left).wstring().c_str(), right);
}
int _wcsicmp(const char* left, const char* right)
{
    return _wcsicmp(left, std::filesystem::path(right).wstring().c_str());
}

DWORD CharLowerBuffW(wchar_t* text, DWORD size)
{
    std::transform(text, text + size, text, [](wchar_t c) { return towlower_l(c, unicode()); });
    return size;
}

BOOL GetStringTypeW(DWORD, LPCWSTR text, int length, WORD* out)
{
    for (int i = 0; i < length; ++i) {
        out[i] = static_cast<WORD>((iswalpha_l(text[i], unicode()) ? C1_ALPHA : 0) |
                                   (iswdigit_l(text[i], unicode()) ? C1_DIGIT : 0));
    }
    return TRUE;
}

int CompareStringOrdinal(LPCWSTR left, int left_length, LPCWSTR right, int right_length, BOOL ignore_case)
{
    const std::wstring_view a = left_length < 0 ? std::wstring_view(left) : std::wstring_view(left, left_length);
    const std::wstring_view b = right_length < 0 ? std::wstring_view(right) : std::wstring_view(right, right_length);
    const auto key = [&](wchar_t c) { return ignore_case ? towupper_l(c, unicode()) : static_cast<wint_t>(c); };
    const auto order = std::lexicographical_compare_three_way(a.begin(), a.end(), b.begin(), b.end(),
        [&](wchar_t x, wchar_t y) { return key(x) <=> key(y); });
    return order < 0 ? CSTR_EQUAL - 1 : order > 0 ? CSTR_EQUAL + 1 : CSTR_EQUAL;
}

int WideCharToMultiByte(UINT, DWORD flags, LPCWSTR text, int length, LPSTR out, int size, LPCSTR, BOOL*)
{
    const std::wstring_view input = length < 0 ? std::wstring_view(text, std::wstring_view(text).size() + 1)
                                               : std::wstring_view(text, static_cast<std::size_t>(length));
    std::string result;
    result.reserve(input.size());
    for (const wchar_t unit : input) {
        auto code = static_cast<char32_t>(unit);
        if (code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)) {
            if (flags & WC_ERR_INVALID_CHARS) return 0;
            code = 0xFFFD;
        }
        if (code < 0x80) {
            result += static_cast<char>(code);
            continue;
        }
        const int extra = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
        constexpr unsigned char lead[]{0, 0xC0, 0xE0, 0xF0};
        result += static_cast<char>(lead[extra] | (code >> (6 * extra)));
        for (int i = extra - 1; i >= 0; --i) result += static_cast<char>(0x80 | ((code >> (6 * i)) & 0x3F));
    }
    if (size == 0) return static_cast<int>(result.size());
    if (result.size() > static_cast<std::size_t>(size)) return 0;
    std::ranges::copy(result, out);
    return static_cast<int>(result.size());
}

int MultiByteToWideChar(UINT, DWORD flags, LPCSTR text, int length, LPWSTR out, int size)
{
    const std::string_view input = length < 0 ? std::string_view(text, std::string_view(text).size() + 1)
                                              : std::string_view(text, static_cast<std::size_t>(length));
    std::wstring result;
    result.reserve(input.size());
    const char* at = input.data();
    std::size_t left = input.size();
    while (left) {
        if (!*at) {
            result += L'\0';
            ++at;
            --left;
            continue;
        }
        const Uint32 code = SDL_StepUTF8(&at, &left);
        if (code == SDL_INVALID_UNICODE_CODEPOINT && (flags & MB_ERR_INVALID_CHARS)) return 0;
        result += static_cast<wchar_t>(code);
    }
    if (size == 0) return static_cast<int>(result.size());
    if (result.size() > static_cast<std::size_t>(size)) return 0;
    std::ranges::copy(result, out);
    return static_cast<int>(result.size());
}

HINSTANCE ShellExecuteA(HWND, LPCSTR, LPCSTR file, LPCSTR, LPCSTR, int)
{
    // Callers treat anything above 32 as success.
    return reinterpret_cast<HINSTANCE>(static_cast<std::intptr_t>(SDL_OpenURL(file) ? 33 : 2));
}

HINSTANCE ShellExecuteW(HWND window, LPCWSTR verb, LPCWSTR file, LPCWSTR, LPCWSTR, int show)
{
    (void)verb;
    return ShellExecuteA(window, "open", std::filesystem::path(file).c_str(), nullptr, nullptr, show);
}

const wchar_t* _wgetenv(const wchar_t* name)
{
    static std::mutex mutex;
    static std::map<std::wstring, std::wstring, std::less<>> values;
    const std::wstring_view wanted(name);
    const auto folder = [](const char* variable, const char* fallback) -> std::filesystem::path {
        if (const char* value = std::getenv(variable); value && *value == '/') return value;
        const char* home = std::getenv("HOME");
        return home ? std::filesystem::path(home) / fallback : std::filesystem::path();
    };
    std::filesystem::path value;
    if (wanted == L"APPDATA") {
        value = folder("XDG_CONFIG_HOME", ".config");
    } else if (wanted == L"LOCALAPPDATA") {
        value = folder("XDG_DATA_HOME", ".local/share");
    } else if (const char* plain = std::getenv(std::filesystem::path(name).c_str())) {
        value = plain;
    }
    if (value.empty()) return nullptr;
    std::scoped_lock lock(mutex);
    return values.insert_or_assign(std::wstring(wanted), value.wstring()).first->second.c_str();
}

std::FILE* _wfopen(const char* path, const wchar_t* mode)
{
    return std::fopen(path, std::filesystem::path(mode).c_str());
}
