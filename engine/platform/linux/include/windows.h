#pragma once

// DXVK Native ships the types. This adds the few user32 and kernel32 calls the shared client
// code makes, backed by SDL3 and POSIX in win32.cpp. New code should not need to grow it.
#include_next <windows.h>

#include "av/input/keys.hpp"

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cwchar>
#include <filesystem>

#include <strings.h>

using WPARAM = std::uintptr_t;
using LPARAM = std::intptr_t;
using LRESULT = std::intptr_t;
using DWORD_PTR = ULONG_PTR;
#define CALLBACK

inline constexpr UINT WM_SIZE = 0x0005;
inline constexpr UINT WM_KILLFOCUS = 0x0008;
inline constexpr UINT WM_CLOSE = 0x0010;
inline constexpr UINT WM_ACTIVATEAPP = 0x001C;
inline constexpr UINT WM_USER = 0x0400;
inline constexpr UINT WM_NCDESTROY = 0x0082;
inline constexpr UINT WM_INPUT = 0x00FF;
inline constexpr UINT WM_KEYDOWN = 0x0100;
inline constexpr UINT WM_KEYUP = 0x0101;
inline constexpr UINT WM_CHAR = 0x0102;
inline constexpr UINT WM_SYSKEYDOWN = 0x0104;
inline constexpr UINT WM_SYSKEYUP = 0x0105;
inline constexpr UINT WM_MOUSEFIRST = 0x0200;
inline constexpr UINT WM_MOUSEMOVE = 0x0200;
inline constexpr UINT WM_LBUTTONDOWN = 0x0201;
inline constexpr WPARAM MK_LBUTTON = 0x0001;
inline constexpr UINT WM_LBUTTONUP = 0x0202;
inline constexpr UINT WM_LBUTTONDBLCLK = 0x0203;
inline constexpr UINT WM_RBUTTONDOWN = 0x0204;
inline constexpr UINT WM_RBUTTONUP = 0x0205;
inline constexpr UINT WM_RBUTTONDBLCLK = 0x0206;
inline constexpr UINT WM_MBUTTONDOWN = 0x0207;
inline constexpr UINT WM_MBUTTONUP = 0x0208;
inline constexpr UINT WM_MBUTTONDBLCLK = 0x0209;
inline constexpr UINT WM_MOUSEWHEEL = 0x020A;
inline constexpr UINT WM_XBUTTONDOWN = 0x020B;
inline constexpr UINT WM_XBUTTONUP = 0x020C;
inline constexpr UINT WM_XBUTTONDBLCLK = 0x020D;
inline constexpr UINT WM_MOUSEHWHEEL = 0x020E;
inline constexpr UINT WM_MOUSELAST = 0x020E;
inline constexpr UINT WM_CAPTURECHANGED = 0x0215;
inline constexpr UINT WM_DROPFILES = 0x0233;
inline constexpr UINT WM_MOUSELEAVE = 0x02A3;
inline constexpr UINT WM_APPCOMMAND = 0x0319;

inline constexpr WPARAM SIZE_MINIMIZED = 1;
inline constexpr int WHEEL_DELTA = 120;
inline constexpr WORD XBUTTON1 = 1;
inline constexpr WORD XBUTTON2 = 2;
inline constexpr int SW_SHOWNORMAL = 1;
inline constexpr UINT CP_UTF8 = 65001;
inline constexpr DWORD MB_ERR_INVALID_CHARS = 8;
inline constexpr DWORD WC_ERR_INVALID_CHARS = 128;
inline constexpr DWORD MOVEFILE_REPLACE_EXISTING = 1;
inline constexpr DWORD MOVEFILE_WRITE_THROUGH = 8;
inline constexpr int THREAD_PRIORITY_HIGHEST = 2;
inline constexpr DWORD PROCESS_MODE_BACKGROUND_BEGIN = 0x00100000;
inline constexpr int THREAD_MODE_BACKGROUND_BEGIN = 0x00010000;
inline constexpr int THREAD_MODE_BACKGROUND_END = 0x00020000;

#ifndef GENERIC_READ
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#endif
inline constexpr DWORD FILE_SHARE_READ = 1;
inline constexpr DWORD FILE_SHARE_WRITE = 2;
inline constexpr DWORD FILE_SHARE_DELETE = 4;
inline constexpr DWORD CREATE_NEW = 1;
inline constexpr DWORD CREATE_ALWAYS = 2;
inline constexpr DWORD OPEN_EXISTING = 3;
inline constexpr DWORD OPEN_ALWAYS = 4;
inline constexpr DWORD FILE_ATTRIBUTE_READONLY = 0x1;
inline constexpr DWORD FILE_ATTRIBUTE_DIRECTORY = 0x10;
inline constexpr DWORD FILE_ATTRIBUTE_NORMAL = 0x80;
inline constexpr DWORD FILE_ATTRIBUTE_REPARSE_POINT = 0x400;
inline constexpr DWORD INVALID_FILE_ATTRIBUTES = 0xffffffff;
inline constexpr DWORD FILE_FLAG_OPEN_REPARSE_POINT = 0x00200000;
inline constexpr DWORD FILE_FLAG_SEQUENTIAL_SCAN = 0x08000000;
inline constexpr DWORD FILE_TYPE_UNKNOWN = 0;
inline constexpr DWORD FILE_TYPE_DISK = 1;
inline constexpr DWORD MAXDWORD = 0xffffffff;
struct BY_HANDLE_FILE_INFORMATION {
    DWORD dwFileAttributes;
};

inline constexpr int SM_CMONITORS = 80;

inline constexpr DWORD ERROR_SUCCESS = 0;
inline constexpr DWORD ERROR_FILE_NOT_FOUND = 2;
inline constexpr DWORD ERROR_PATH_NOT_FOUND = 3;
inline constexpr DWORD ERROR_ACCESS_DENIED = 5;
inline constexpr DWORD ERROR_SHARING_VIOLATION = 32;
inline constexpr DWORD ERROR_LOCK_VIOLATION = 33;
inline constexpr DWORD ERROR_HANDLE_EOF = 38;
inline constexpr DWORD ERROR_FILE_EXISTS = 80;
inline constexpr DWORD ERROR_ALREADY_EXISTS = 183;

constexpr WORD LOWORD(std::uint64_t value) noexcept { return static_cast<WORD>(value); }
constexpr WORD HIWORD(std::uint64_t value) noexcept { return static_cast<WORD>(value >> 16); }
constexpr std::uint32_t MAKELONG(unsigned low, unsigned high) noexcept { return (low & 0xffff) | (high << 16); }
constexpr WPARAM MAKEWPARAM(unsigned low, unsigned high) noexcept { return MAKELONG(low, high); }
constexpr LPARAM MAKELPARAM(unsigned low, unsigned high) noexcept { return MAKELONG(low, high); }
constexpr int GET_X_LPARAM(LPARAM value) noexcept { return static_cast<short>(LOWORD(value)); }
constexpr int GET_Y_LPARAM(LPARAM value) noexcept { return static_cast<short>(HIWORD(value)); }
constexpr short GET_WHEEL_DELTA_WPARAM(WPARAM value) noexcept { return static_cast<short>(HIWORD(value)); }

constexpr BYTE GetRValue(DWORD color) noexcept { return static_cast<BYTE>(color); }
constexpr BYTE GetGValue(DWORD color) noexcept { return static_cast<BYTE>(color >> 8); }
constexpr BYTE GetBValue(DWORD color) noexcept { return static_cast<BYTE>(color >> 16); }

using SUBCLASSPROC = LRESULT (*)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
BOOL SetWindowSubclass(HWND window, SUBCLASSPROC procedure, UINT_PTR id, DWORD_PTR data);
BOOL RemoveWindowSubclass(HWND window, SUBCLASSPROC procedure, UINT_PTR id);
LRESULT DefSubclassProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
LRESULT SendMessageW(HWND window, UINT message, WPARAM wp, LPARAM lp);
BOOL PostMessageW(HWND window, UINT message, WPARAM wp, LPARAM lp);

HWND GetForegroundWindow();
BOOL IsIconic(HWND window);
BOOL IsWindowVisible(HWND window);
inline constexpr UINT SWP_NOMOVE = 0x2;
inline constexpr UINT SWP_NOZORDER = 0x4;
inline constexpr UINT SWP_NOACTIVATE = 0x10;
// Only the size. Wayland has no window positions.
BOOL SetWindowPos(HWND window, HWND after, int x, int y, int width, int height, UINT flags);
// SDL keeps every window on the main thread.
DWORD GetWindowThreadProcessId(HWND window, DWORD* process);
inline constexpr UINT SPI_GETCLIENTAREAANIMATION = 0x1042;
BOOL SystemParametersInfoW(UINT action, UINT size, void* out, UINT flags);
constexpr BOOL PtInRect(const RECT* rect, POINT point) noexcept
{
    return point.x >= rect->left && point.x < rect->right && point.y >= rect->top && point.y < rect->bottom;
}
// Pixels. Cursor positions use the same space, with the window at the origin.
BOOL GetClientRect(HWND window, RECT* rect);
BOOL GetCursorPos(POINT* point);
BOOL ScreenToClient(HWND window, POINT* point);
HWND SetCapture(HWND window);
HWND GetCapture();
BOOL ReleaseCapture();
SHORT GetKeyState(int key);
SHORT GetAsyncKeyState(int key);

HANDLE CreateEventW(SECURITY_ATTRIBUTES* attributes, BOOL manual_reset, BOOL initial, LPCWSTR name);
BOOL SetEvent(HANDLE event);
BOOL CloseHandle(HANDLE handle);
DWORD WaitForSingleObject(HANDLE handle, DWORD timeout_ms);
inline constexpr DWORD CREATE_WAITABLE_TIMER_HIGH_RESOLUTION = 2;
inline constexpr DWORD TIMER_MODIFY_STATE = 2;
inline constexpr DWORD SYNCHRONIZE = 0x00100000;
HANDLE CreateWaitableTimerExW(SECURITY_ATTRIBUTES* attributes, LPCWSTR name, DWORD flags, DWORD access);
HANDLE CreateWaitableTimerW(SECURITY_ATTRIBUTES* attributes, BOOL manual_reset, LPCWSTR name);
// Only relative times (negative, in 100 ns steps).
BOOL SetWaitableTimer(HANDLE timer, const LARGE_INTEGER* due, LONG period, void* routine, void* argument, BOOL resume);
void Sleep(DWORD ms);
inline void YieldProcessor() noexcept { __builtin_ia32_pause(); }
HANDLE GetCurrentThread();
DWORD GetCurrentThreadId();
DWORD GetCurrentProcessId();
inline HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(-1); }
BOOL SetPriorityClass(HANDLE process, DWORD priority);
BOOL SetThreadPriority(HANDLE thread, int priority);

DWORD GetLastError();
// std::filesystem::path::c_str() is char here, so file calls take that.
BOOL MoveFileExW(const char* from, const char* to, DWORD flags);
HANDLE CreateFileW(const char* path, DWORD access, DWORD share, SECURITY_ATTRIBUTES* attributes, DWORD mode,
                   DWORD flags, HANDLE like);
BOOL ReadFile(HANDLE file, void* out, DWORD size, DWORD* read, void* overlapped);
BOOL WriteFile(HANDLE file, const void* data, DWORD size, DWORD* written, void* overlapped);
BOOL GetFileSizeEx(HANDLE file, LARGE_INTEGER* size);
DWORD GetFileType(HANDLE file);
BOOL GetFileInformationByHandle(HANDLE file, BY_HANDLE_FILE_INFORMATION* info);
DWORD GetFileAttributesW(const char* path);
BOOL DeleteFileW(const char* path);
void* LocalFree(void* memory);
std::uint64_t GetTickCount64();
DWORD GetEnvironmentVariableW(LPCWSTR name, LPWSTR out, DWORD size);
int GetSystemMetrics(int index);
int WideCharToMultiByte(UINT codepage, DWORD flags, LPCWSTR text, int length, LPSTR out, int size,
                        LPCSTR fallback, BOOL* used_fallback);
int MultiByteToWideChar(UINT codepage, DWORD flags, LPCSTR text, int length, LPWSTR out, int size);
HINSTANCE ShellExecuteW(HWND window, LPCWSTR verb, LPCWSTR file, LPCWSTR parameters, LPCWSTR folder, int show);
HINSTANCE ShellExecuteA(HWND window, LPCSTR verb, LPCSTR file, LPCSTR parameters, LPCSTR folder, int show);

// APPDATA and LOCALAPPDATA give the XDG config and data folders. Anything else is the plain variable.
const wchar_t* _wgetenv(const wchar_t* name);
inline int localtime_s(std::tm* out, const std::time_t* time) { return localtime_r(time, out) ? 0 : errno; }
inline int gmtime_s(std::tm* out, const std::time_t* time) { return gmtime_r(time, out) ? 0 : errno; }
std::FILE* _wfopen(const char* path, const wchar_t* mode);
inline int _fseeki64(std::FILE* file, std::int64_t offset, int origin) { return fseeko(file, offset, origin); }
inline std::int64_t _ftelli64(std::FILE* file) { return ftello(file); }
inline int tmpfile_s(std::FILE** file) { return (*file = std::tmpfile()) ? 0 : errno; }
// An empty value removes the variable, like the CRT does.
inline int _putenv_s(const char* name, const char* value)
{
    return *value ? setenv(name, value, 1) : unsetenv(name);
}

inline int _wputenv_s(const wchar_t* name, const std::filesystem::path& value)
{
    return _putenv_s(std::filesystem::path(name).c_str(), value.c_str());
}

inline int _wdupenv_s(wchar_t** out, std::size_t* size, const wchar_t* name)
{
    const auto* value = _wgetenv(name);
    *out = value ? wcsdup(value) : nullptr;
    *size = value ? std::wcslen(value) + 1 : 0;
    return 0;
}
inline int _strnicmp(const char* left, const char* right, std::size_t size) { return strncasecmp(left, right, size); }
inline int _wcsnicmp(const wchar_t* left, const wchar_t* right, std::size_t size) { return wcsncasecmp(left, right, size); }
DWORD CharLowerBuffW(wchar_t* text, DWORD size);
int _wcsicmp(const wchar_t* left, const wchar_t* right);
int _wcsicmp(const char* left, const wchar_t* right);
int _wcsicmp(const char* left, const char* right);

inline constexpr DWORD CT_CTYPE1 = 1;
inline constexpr WORD C1_DIGIT = 0x4;
inline constexpr WORD C1_ALPHA = 0x100;
inline constexpr int CSTR_EQUAL = 2;
BOOL GetStringTypeW(DWORD type, LPCWSTR text, int length, WORD* out);
int CompareStringOrdinal(LPCWSTR left, int left_length, LPCWSTR right, int right_length, BOOL ignore_case);

inline constexpr DWORD PF_AVX2_INSTRUCTIONS_AVAILABLE = 40;
inline BOOL IsProcessorFeaturePresent(DWORD) { return __builtin_cpu_supports("avx2"); }
