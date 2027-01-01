#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "diagnostics.hpp"
#include "distribution.hpp"

#include <algorithm>
#include <cwchar>
#include <cstring>
#include <fstream>
#include <regex>

namespace av::installer {
namespace {
constexpr std::streamoff tail_bytes = 1600;

std::wstring tail(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto end = stream.tellg();
    if (end <= 0) return {};
    std::string bytes(static_cast<std::size_t>(std::min<std::streamoff>(end, tail_bytes)), '\0');
    stream.seekg(end - static_cast<std::streamoff>(bytes.size()));
    if (!stream.read(bytes.data(), bytes.size())) return {};
    if (end > tail_bytes) {
        const auto newline = bytes.find('\n');
        if (newline == bytes.npos) return L"[long log line omitted]";
        bytes.erase(0, newline + 1);
    }
    return wide(bytes);
}

std::wstring windows_build() {
    using Version = LONG (WINAPI*)(OSVERSIONINFOW*);
    const auto version = reinterpret_cast<Version>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW info{sizeof(info)};
    if (!version || version(&info) != 0) return L"Unavailable";
    const auto family = info.dwBuildNumber >= 22000 ? L"Windows 11" : L"Windows 10";
    return std::wstring(family) + L" (build " + std::to_wstring(info.dwBuildNumber) + L")";
}
}

std::wstring redact_diagnostics(std::wstring text, std::wstring_view user) {
    using namespace std::regex_constants;
    static const std::wregex fields(
        LR"re(\b([\w.-]*(?:token|password|passwd|secret|session|authorization|auth|invite|cookie|credential|api[_-]?key|access[_-]?key)[\w.-]*|key|code)\b['"]?[ \t]*[:=][^\r\n]*)re", icase);
    static const std::wregex join(LR"(\bjoin(?:[ _-]+code)?[ \t]+[\w.-]{4,})", icase);
    static const std::wregex urls(LR"((?:[a-z][a-z0-9+.-]*://|(?:www\.)?discord\.gg/)[^\s<>"']+)", icase);
    static const std::wregex bearer(LR"(\b(?:Bearer|Basic)\s+[\w./+=-]+)", icase);
    static const std::wregex email(LR"([\w.!#$%&'*+/=?^`{|}~-]+@[\w.-]+\.[a-z]{2,})", icase);
    static const std::wregex ipv4(LR"(\b(?:[0-9]{1,3}\.){3}[0-9]{1,3}\b)");
    static const std::wregex ipv6(LR"((?:[0-9a-f]{0,4}:){1,7}(?::[0-9a-f]{0,4}|[0-9a-f]{1,4}\b))", icase);
    static const std::wregex profile(LR"(([/\\]Users[/\\])[^/\\\r\n]+)", icase);
    for (const auto* pattern : {&urls, &fields, &join, &bearer, &email, &ipv4, &ipv6}) {
        text = std::regex_replace(text, *pattern, L"[redacted]");
    }
    text = std::regex_replace(text, profile, L"$1[redacted]");
    if (!user.empty()) {
        for (std::size_t pos = 0; (pos = text.find_first_of(L"/\\", pos)) != text.npos;) {
            ++pos;
            const auto end = pos + user.size();
            if (end <= text.size() && (end == text.size() || text[end] == L'\\' || text[end] == L'/') &&
                CompareStringOrdinal(text.data() + pos, static_cast<int>(user.size()), user.data(),
                                     static_cast<int>(user.size()), TRUE) == CSTR_EQUAL) {
                text.replace(pos, user.size(), L"[redacted]");
                pos += 10;
            }
        }
    }
    return text;
}

std::wstring launcher_diagnostics(const Options& options, std::wstring_view step, std::wstring_view error) {
    namespace fs = std::filesystem;
    const auto root = options.root.is_absolute() ? options.root : fs::path{};
    std::error_code ec;
    const auto space = root.empty() ? fs::space_info{} : fs::space(root.root_path(), ec);
    std::wstring report = L"AimVal launcher " + wide(AIMVAL_LAUNCHER_VERSION) + L"\nChannel: " + wide(options.channel) +
        L"\nWindows: " + windows_build() + L"\nInstall folder: " + options.root.wstring() +
        L"\nCurrent step: " + std::wstring(step.empty() ? L"Idle" : step) +
        L"\nLast error: " + std::wstring(error.empty() ? L"None" : error) + L"\nFree disk space: " +
        (root.empty() || ec ? L"Unavailable" : std::to_wstring(space.available / (1024 * 1024)) + L" MiB") + L"\n";
    const auto append = [&](PCWSTR name, const fs::path& path) {
        const auto recent = path.empty() ? std::wstring{} : tail(path);
        if (!recent.empty()) report += std::wstring(L"\n") + name + L"\n" + recent + L"\n";
    };
    if (!root.empty() && fs::is_regular_file(root / L".aimval-install", ec)) {
        if (const auto* local = _wgetenv(L"LOCALAPPDATA"); local && *local) {
            const auto logs = fs::path(local) / L"AimVal/logs";
            append(L"Game client (local data)", logs / L"aimval.log");
            append(L"Game error (local data)", logs / L"client-error.txt");
        }
        append(L"Launcher and setup", root / L"logs/setup.log");
        append(L"Game file preparation", root / L"logs/content-import.log");
        try {
            const auto slot = installed(options).slot;
            if (!slot.empty()) {
                const auto game = root / L"versions" / slot;
                append(L"Game client", game / L"aimval.log");
                append(L"Game error", game / L"client-error.txt");
            }
        } catch (const std::exception&) {
            report += L"\nCould not read the installed game version.\n";
        }
    } else {
        const auto temp = fs::temp_directory_path(ec);
        if (!ec) append(L"Setup", temp / L"AimVal-setup.log");
    }
    const wchar_t* user = _wgetenv(L"USERNAME");
    report = redact_diagnostics(std::move(report), user ? user : L"");
    constexpr std::size_t report_limit = 7500;
    if (report.size() > report_limit) report = report.substr(0, report_limit) + L"\n[report shortened]\n";
    return report;
}

bool copy_diagnostics(HWND owner, const Options& options, std::wstring_view step, std::wstring_view error) {
    const auto report = launcher_diagnostics(options, step, error);
    const auto size = (report.size() + 1) * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!memory) return false;
    auto* data = GlobalLock(memory);
    if (!data) {
        GlobalFree(memory);
        return false;
    }
    std::memcpy(data, report.c_str(), size);
    GlobalUnlock(memory);
    bool copied = false;
    if (OpenClipboard(owner)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        CloseClipboard();
    }
    if (!copied) GlobalFree(memory);
    return copied;
}
}
