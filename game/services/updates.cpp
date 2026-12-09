#include "updates.hpp"

#include "av/core/json.hpp"
#include "distribution.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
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
    return !running.empty() && !channel.empty() && running != channel;
}

bool toast_visible(bool menu_screen, bool modal_open, std::string_view dismissed_version,
                   const std::optional<std::string>& available)
{
    return menu_screen && !modal_open && available && !available->empty() &&
           *available != dismissed_version;
}

std::optional<std::string> read_pending_update(const fs::path& path)
{
    try {
        const auto version = av::read_json(path).value("pendingVersion", std::string{});
        if (version_token(version)) return version;
    } catch (const std::exception&) {}
    return std::nullopt;
}

void write_pending_update(const fs::path& path, std::string_view version)
{
    std::error_code error;
    if (version.empty()) {
        fs::remove(path, error);
        return;
    }
    fs::create_directories(path.parent_path(), error);
    if (error) return;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (output) output << nlohmann::json{{"pendingVersion", version}}.dump();
}

std::wstring update_launcher_command(const fs::path& root)
{
    return L"\"" + (root / L"AimValLauncher.exe").wstring() + L"\" --play";
}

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

UpdateWatcher::UpdateWatcher(const fs::path& executable_folder)
    : root_(executable_folder.parent_path().parent_path()),
      running_(running_build_version(executable_folder))
{
    if (const wchar_t* appdata = _wgetenv(L"APPDATA"); appdata && *appdata)
        pending_path_ = fs::path(appdata) / L"AimVal" / L"updates.json";
    if (!running_.empty() && !pending_path_.empty()) {
        pending_ = read_pending_update(pending_path_);
        if (pending_ && !needs_update(running_, *pending_)) {
            pending_.reset();
            write_pending_update(pending_path_, {});
        }
    }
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
    auto delay = std::chrono::seconds(30);
#ifdef AIMVAL_DISTRIBUTION_TEST
    const wchar_t* test_server = _wgetenv(L"AIMVAL_TEST_UPDATE_SERVER");
    const bool local_test = test_server && std::wstring_view(test_server).starts_with(L"http://127.0.0.1:") &&
        std::wstring_view(test_server).find_first_of(L"?#@") == std::wstring_view::npos;
    if (local_test) delay = std::chrono::seconds(1);
#endif
    while (!wake_.wait_for(lock, delay, [this] { return stopped_; })) {
        delay = std::chrono::seconds(600);
#ifdef AIMVAL_DISTRIBUTION_TEST
        if (local_test) delay = std::chrono::seconds(1);
#endif
        lock.unlock();
        try {
            const auto config = av::read_json(root_ / L"launcher.json");
            const auto channel = config.at("channel").get<std::string>();
            const auto key_text = config.at("key").get<std::string>();
            const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, key_text.data(),
                                                   static_cast<int>(key_text.size()), nullptr, 0);
            if (!key_text.empty() && !count) throw std::runtime_error("Invalid access key");
            std::wstring key(count, L'\0');
            if (count) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, key_text.data(),
                                           static_cast<int>(key_text.size()), key.data(), count);
            const auto dev = channel == "dev" ? av::installer::load_dev_access_code(root_) : L"";
            const auto temp = fs::temp_directory_path() /
                (L"aimval-channels-" + std::to_wstring(GetCurrentProcessId()) + L".json");
            std::error_code ignored;
            fs::remove(temp, ignored);
            std::wstring url = L"https://bambooz.dev/aimval/channels.json";
#ifdef AIMVAL_DISTRIBUTION_TEST
            if (local_test) url = std::wstring(test_server) + L"/channels.json";
#endif
            av::installer::download(url, key, temp, {}, dev);
            std::ifstream input(temp, std::ios::binary);
            const std::string bytes{std::istreambuf_iterator<char>(input), {}};
            fs::remove(temp, ignored);
            const auto channels = av::installer::read_channels(bytes);
            const auto found = channels.find(channel);
            if (found != channels.end() && version_token(found->second)) {
                const auto version = needs_update(running_, found->second) ? found->second : std::string{};
                if (!pending_path_.empty()) write_pending_update(pending_path_, version);
                std::lock_guard guard(mutex_);
                pending_ = version.empty() ? std::nullopt : std::optional<std::string>(version);
            }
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
    const auto uri = updates_uri(version);
    if (uri.empty()) return false;
    const auto result = ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr,
                                      SW_SHOWNORMAL);
    return reinterpret_cast<std::intptr_t>(result) > 32;
}

}  // namespace aimval
