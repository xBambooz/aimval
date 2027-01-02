#pragma once

#include "av/platform/window.hpp"

#include <cstdlib>
#ifdef _WIN32
#include <tlhelp32.h>
#else
#include <filesystem>
#include <fstream>
#include <string>
#endif

namespace av {

inline const wchar_t* valorant_executable_name()
{
#if defined(AIMVAL_TEST_WATCH_OVERRIDES)
    if (const wchar_t* env = _wgetenv(L"AIMVAL_COEXISTENCE_WATCH"); env && *env) {
        return env;
    }
#endif
    return L"VALORANT-Win64-Shipping.exe";
}

#ifdef _WIN32
inline bool running_executable(const wchar_t* name, const wchar_t* alternate = nullptr)
{
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W process{};
    process.dwSize = sizeof(process);
    bool running = false;
    for (BOOL found = Process32FirstW(snapshot, &process); found;
         found = Process32NextW(snapshot, &process)) {
        if (_wcsicmp(process.szExeFile, name) == 0 ||
            (alternate && _wcsicmp(process.szExeFile, alternate) == 0)) {
            running = true;
            break;
        }
    }
    CloseHandle(snapshot);
    return running;
}
#else
// Also finds Windows programs under Wine, whose command line keeps the .exe path.
inline bool running_executable(const wchar_t* name, const wchar_t* alternate = nullptr)
{
    std::error_code error;
    for (std::filesystem::directory_iterator it("/proc", error), end; !error && it != end; it.increment(error)) {
        const auto id = it->path().filename().string();
        if (id.find_first_not_of("0123456789") != id.npos) continue;
        std::ifstream input(it->path() / "cmdline", std::ios::binary);
        std::string program;
        std::getline(input, program, '\0');
        program.erase(0, program.find_last_of("/\\") + 1);
        if (!program.empty() && (_wcsicmp(program.c_str(), name) == 0 ||
                                 (alternate && _wcsicmp(program.c_str(), alternate) == 0))) return true;
    }
    return false;
}
#endif

inline bool valorant_running()
{
    return running_executable(valorant_executable_name());
}

inline constexpr int valorant_import_deferred = 3;

}
