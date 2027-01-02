#include "updates.hpp"

#include "av/core/json.hpp"
#include "distribution.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#ifndef _WIN32
#include <SDL3/SDL_process.h>
#endif

#include <algorithm>
#include <cctype>
#include <charconv>
#include <stdexcept>
#include <fstream>
#include <chrono>
#include <cstdlib>

namespace aimval {
namespace fs = std::filesystem;
namespace {

constexpr std::size_t max_version = 64;

bool version_token(std::string_view value)
{
    if (value.empty() || value.size() > max_version || value == "." || value == "..") {
        return false;
    }
    bool alphanumeric = false;
    for (const auto character : value) {
        const auto byte = static_cast<unsigned char>(character);
        if (std::isalnum(byte)) {
            alphanumeric = true;
            continue;
        }
        if (character != '.' && character != '_' && character != '+' && character != '-') {
            return false;
        }
    }
    return alphanumeric;
}

std::wstring widen(std::string_view value)
{
    std::wstring result;
    result.reserve(value.size());
    for (const auto character : value) result += static_cast<wchar_t>(character);
    return result;
}

}  // namespace

bool needs_update(std::string_view running, std::string_view channel)
{
    if (running.empty() || channel.empty() || running == channel) return false;
    // Live uses dotted numbers. Dev revisions and local builds have unordered commit IDs.
    if (running.find_first_not_of("0123456789.") != running.npos ||
        channel.find_first_not_of("0123456789.") != channel.npos) return true;
    const auto next = [](std::string_view& version) {
        unsigned value = 0;
        const auto part = version.substr(0, version.find('.'));
        if (!part.empty()) std::from_chars(part.data(), part.data() + part.size(), value);
        version.remove_prefix(std::min(part.size() + 1, version.size()));
        return value;
    };
    while (!running.empty() || !channel.empty()) {
        const auto local = next(running), remote = next(channel);
        if (local != remote) return remote > local;
    }
    return false;
}

bool toast_visible(bool menu_screen, bool modal_open, std::string_view dismissed_version,
                   const std::optional<std::string>& available)
{
    return menu_screen && !modal_open && available && !available->empty() &&
           *available != dismissed_version;
}

std::wstring update_launcher_command(const fs::path& root)
{
    return L"\"" + (root / L"AimValLauncher.exe").wstring() + L"\" --play";
}

#ifdef _WIN32
bool update_and_restart(const fs::path& root)
{
    const auto launcher = root / L"AimValLauncher.exe";
    auto command = update_launcher_command(root);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(launcher.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        root.c_str(), &startup, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}
#else
bool update_and_restart(const fs::path& root)
{
    const auto launcher = (root / "aimval-launcher").string();
    const char* const arguments[]{launcher.c_str(), "--play", nullptr};
    const auto options = SDL_CreateProperties();
    SDL_SetPointerProperty(options, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, const_cast<char**>(arguments));
    SDL_SetBooleanProperty(options, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_Process* process = SDL_CreateProcessWithProperties(options);
    SDL_DestroyProperties(options);
    SDL_DestroyProcess(process);
    return process != nullptr;
}
#endif

UpdateWatcher::UpdateWatcher(const fs::path& executable_folder)
    : root_(executable_folder.parent_path().parent_path()),
      running_(running_build_version(executable_folder))
{
    // Only advertise a version confirmed for this install and channel during this session.
    const char* test = std::getenv("AIMVAL_TEST_UPDATE_AVAILABLE");
    if (!running_.empty() && !(test && *test)) worker_ = std::thread(&UpdateWatcher::run, this);
}

UpdateWatcher::~UpdateWatcher()
{
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

std::optional<std::string> UpdateWatcher::available() const
{
    if (const char* test = std::getenv("AIMVAL_TEST_UPDATE_AVAILABLE"); test && *test)
        return std::string(test);
    std::lock_guard lock(mutex_);
    return pending_;
}

void UpdateWatcher::run()
{
    std::unique_lock lock(mutex_);
    auto delay = std::chrono::seconds(1);
#ifdef AIMVAL_DISTRIBUTION_TEST
    const wchar_t* test_server = _wgetenv(L"AIMVAL_TEST_UPDATE_SERVER");
    const bool local_test = test_server && std::wstring_view(test_server).starts_with(L"http://127.0.0.1:") &&
        std::wstring_view(test_server).find_first_of(L"?#@") == std::wstring_view::npos;
#endif
    while (!wake_.wait_for(lock, delay, [this] { return stopped_; })) {
        delay = std::chrono::seconds(600);
#ifdef AIMVAL_DISTRIBUTION_TEST
        if (local_test) delay = std::chrono::seconds(1);
#endif
        lock.unlock();
        try {
            using namespace av::installer;
            const auto current = av::read_json(root_ / L"current.json");
            const auto channel = current.value("channel", std::string("live"));
            if (channel != "live" && channel != "dev") throw std::runtime_error("Invalid update channel");
            std::wstring key;
            std::string bearer;
            std::wstring url = std::wstring(live_feed_url) + L"channels.json";
#ifdef AIMVAL_DISTRIBUTION_TEST
            if (local_test) {
                url = std::wstring(test_server) + L"/channels.json";
                const auto config = av::read_json(root_ / L"launcher.json");
                key = widen(config.value("key", std::string{}));
            } else
#endif
            if (channel == "dev") {
                bearer = verified_dev_session();
                if (bearer.empty()) throw HttpAccessDenied(403, "Dev access is unavailable.");
                url = std::wstring(dev_feed_url) + L"channels.json";
            }
            const auto temp = fs::temp_directory_path() /
                (L"aimval-channels-" + std::to_wstring(GetCurrentProcessId()) + L".json");
            std::error_code ignored;
            fs::remove(temp, ignored);
            DownloadSession().download(url, key, temp, {}, nullptr, {}, bearer);
            std::ifstream input(temp, std::ios::binary);
            const std::string bytes{std::istreambuf_iterator<char>(input), {}};
            input.close();
            fs::remove(temp, ignored);
            const auto channels = read_channels(bytes);
            const auto found = channels.find(channel);
            if (found != channels.end() && version_token(found->second)) {
                const auto version = needs_update(running_, found->second) ? found->second : std::string{};
                std::lock_guard guard(mutex_);
                pending_ = version.empty() ? std::nullopt : std::optional<std::string>(version);
            }
        } catch (const av::installer::HttpAccessDenied&) {
            std::lock_guard guard(mutex_);
            pending_.reset();
        } catch (const std::exception&) {
            // Retry silently on the next scheduled check.
        }
        lock.lock();
    }
}

std::string running_build_version(const std::filesystem::path& executable_folder)
{
    const auto slot = executable_folder;
    const auto versions = slot.parent_path();
    if (versions.filename() != L"versions" || slot.filename().empty()) return {};
    std::error_code error;
    // A slot keeps its own version after current.json moves on to a newer install.
    const auto marker = slot / L"version.json";
    if (fs::exists(marker, error)) {
        try {
            const auto version = av::read_json(marker).value("version", std::string{});
            if (version_token(version)) return version;
        } catch (const std::exception&) {
            // Fall back to current.json for an unreadable slot marker.
        }
    }
    const auto current = versions.parent_path() / L"current.json";
    if (!fs::exists(current, error)) return {};
    try {
        const auto document = av::read_json(current);
        if (document.value("slot", std::string{}) != slot.filename().string()) return {};
        const auto version = document.value("version", std::string{});
        return version_token(version) ? version : std::string{};
    } catch (const std::exception&) {
        return {};
    }
}

std::wstring updates_uri(std::string_view version)
{
    if (version.empty()) return L"aimval://updates";
    if (!version_token(version)) return {};
    return L"aimval://updates/" + widen(version);
}

bool open_updates_notes(std::string_view version)
{
#ifdef _WIN32
    const auto uri = updates_uri(version);
#else
    // The Linux launcher has no window to show them in.
    const std::wstring uri = version.empty() || version_token(version)
        ? L"https://github.com/xBambooz/aimval/releases" : L"";
#endif
    if (uri.empty()) return false;
    const auto result = ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr,
                                      SW_SHOWNORMAL);
    return reinterpret_cast<std::intptr_t>(result) > 32;
}

}  // namespace aimval
