#include "distribution.hpp"
#include "release_integrity.hpp"
#include "progress_display.hpp"
#include "av/platform/valorant_running.hpp"
#include "protocol.hpp"
#include <nlohmann/json.hpp>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wofapi.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cwchar>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <semaphore>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <iostream>
#include <vector>

namespace av::installer {
namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {
bool fixture_server(const Options& options) {
    return options.server.starts_with(L"http://127.0.0.1:") &&
        options.server.find_first_of(L"?#@") == options.server.npos;
}

bool uses_fixture_access(const Options& options) {
    return options.test && fixture_server(options) && options.fixture_dev_access;
}

void deny_dev_access() {
    throw HttpAccessDenied(403, "Dev access is unavailable. Sign in to an approved Discord account in AimVal.");
}

std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + utf8(path.wstring()));
    return {std::istreambuf_iterator<char>(input), {}};
}

void write(const fs::path& path, const Json& json) {
    auto staged = path;
    staged += L".tmp";
    std::ofstream output(staged, std::ios::binary | std::ios::trunc);
    output << json.dump();
    output.close();
    if (!output) throw std::runtime_error("Cannot write " + utf8(path.wstring()));
    replace_file(staged, path);
}

struct InstallLock {
    HANDLE handle;
    explicit InstallLock(const fs::path& root)
        : handle(CreateFileW((root / L".lock").c_str(), GENERIC_WRITE, 0, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (handle == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_ACCESS_DENIED)
                throw std::runtime_error("Cannot write to the install folder. Choose a writable folder.");
            throw std::runtime_error("Install folder is busy or read-only. Close other AimVal windows and retry.");
        }
    }
    ~InstallLock() { CloseHandle(handle); }
};

class InstalledFilesLock {
public:
    // Only isolated fixtures set client_watch. Never block them on a player's real update.
    explicit InstalledFilesLock(const Options& options)
        : handle(CreateMutexW(nullptr, FALSE, (L"Local\\AimValInstalledFiles" + options.client_watch).c_str()),
                 CloseHandle) {
        if (!handle) {
            throw std::system_error(GetLastError(), std::system_category(), "Open AimVal files lock");
        }
    }
    ~InstalledFilesLock() { release(); }

    bool acquire(DWORD timeout = INFINITE) {
        const auto result = WaitForSingleObject(handle.get(), timeout);
        if (result == WAIT_TIMEOUT) return false;
        if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) {
            throw std::system_error(GetLastError(), std::system_category(), "Lock AimVal files");
        }
        locked = true;
        return true;
    }

    void release() {
        if (locked) ReleaseMutex(handle.get());
        locked = false;
    }

private:
    std::unique_ptr<void, decltype(&CloseHandle)> handle;
    bool locked{};
};

bool installed_client_running(const Options& options) {
    const wchar_t* client = options.client_watch.empty() ? L"aimval.exe" : options.client_watch.c_str();
    const auto versions = options.root / L"versions";
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    const std::unique_ptr<void, decltype(&CloseHandle)> processes(snapshot, CloseHandle);
    PROCESSENTRY32W process{};
    process.dwSize = sizeof(process);
    std::wstring image(32768, L'\0');
    for (BOOL found = Process32FirstW(snapshot, &process); found; found = Process32NextW(snapshot, &process)) {
        if (_wcsicmp(process.szExeFile, client) != 0) continue;
        const std::unique_ptr<void, decltype(&CloseHandle)> handle(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process.th32ProcessID), CloseHandle);
        if (!handle) {
            if (GetLastError() == ERROR_ACCESS_DENIED) return true;
            continue;
        }
        auto size = static_cast<DWORD>(image.size());
        if (QueryFullProcessImageNameW(handle.get(), 0, image.data(), &size)) {
            const fs::path path(std::wstring_view(image.data(), size));
            std::error_code error;
            if (fs::equivalent(path.parent_path().parent_path(), versions, error)) return true;
        } else if (GetLastError() == ERROR_ACCESS_DENIED) {
            return true;
        }
    }
    return false;
}

void lock_content(const Options& options, InstalledFilesLock& lock, UpdateControl& update, bool headless,
                  const UpdatePause& pause = {}, const std::atomic<bool>* batch_cancel = nullptr) {
    struct GameWait {
        std::atomic<unsigned>& count;
        bool active{};
        ~GameWait() { if (active) --count; }
    } waiting{update.waiting_for_aimval};
    const auto started = GetTickCount64();
    for (;;) {
        if (update.cancelled || (batch_cancel && *batch_cancel)) {
            throw std::runtime_error("Update cancelled.");
        }
        if (pause && pause()) {
            Sleep(250);
            continue;
        }
        if (lock.acquire(250)) {
            if (!installed_client_running(options)) return;
            lock.release();
            if (!waiting.active) {
                waiting.active = true;
                if (++waiting.count == 1 && headless) std::wcerr << aimval_wait_message << L'\n';
            }
            Sleep(250);
        }
        if (headless && GetTickCount64() - started >= 30'000) {
            throw std::runtime_error("Update deferred. Close AimVal and try again.");
        }
    }
}

// Setup closed while it prepared game files used to leave its importer running. Windows cannot replace a
// running program, so every later install failed. The caller holds the install lock, so none is in use.
void stop_abandoned_importers(const fs::path& staging) {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;
    const std::unique_ptr<void, decltype(&CloseHandle)> processes(snapshot, CloseHandle);
    PROCESSENTRY32W process{};
    process.dwSize = sizeof(process);
    std::wstring image(32768, L'\0');
    for (BOOL found = Process32FirstW(snapshot, &process); found; found = Process32NextW(snapshot, &process)) {
        if (_wcsicmp(process.szExeFile, L"aimval_import.exe") != 0) continue;
        const std::unique_ptr<void, decltype(&CloseHandle)> handle(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
                        process.th32ProcessID), CloseHandle);
        auto size = static_cast<DWORD>(image.size());
        if (!handle || !QueryFullProcessImageNameW(handle.get(), 0, image.data(), &size)) continue;
        std::error_code error;
        if (!fs::equivalent(fs::path(std::wstring_view(image.data(), size)).parent_path(), staging, error)) continue;
        if (!TerminateProcess(handle.get(), ERROR_CANCELLED) ||
            WaitForSingleObject(handle.get(), 5000) != WAIT_OBJECT_0) {
            throw std::runtime_error("An earlier setup is still preparing game files.\n"
                                     "Restart your PC, then select Retry.");
        }
    }
}

void prepare_staging(const fs::path& staging, const std::vector<File>& files) {
    // Keep reusable files from an interrupted attempt without carrying files from a different build.
    const auto flags = GetFileAttributesW(staging.c_str());
    if (flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw std::runtime_error("The temporary update folder is linked to another folder. Select a local install folder.");
    }
    if (fs::create_directory(staging)) return;
    stop_abandoned_importers(staging);
    std::map<fs::path, bool> expected;
    for (const auto& file : files) {
        const auto path = staging / file.path;
        expected.emplace(path, false);
        for (auto parent = path.parent_path(); parent != staging; parent = parent.parent_path()) {
            expected.emplace(parent, true);
        }
    }
    for (fs::recursive_directory_iterator it(staging), end; it != end;) {
        const auto entry = *it;
        const auto match = expected.find(entry.path().lexically_normal());
        const auto type = entry.symlink_status().type();
        if (match != expected.end() && type == (match->second ?
            fs::file_type::directory : fs::file_type::regular)) {
            ++it;
        } else {
            it.disable_recursion_pending();
            ++it;
            fs::remove_all(entry.path());
        }
    }
}

void prepare_root(const fs::path& root) {
    fs::create_directories(root);
    const auto marker = root / L".aimval-install";
    if (!fs::exists(marker)) {
        for (const auto& entry : fs::directory_iterator(root)) {
            const auto name = entry.path().filename();
            if (name != L".lock" && name != L".skip-dev-warning") {
                throw std::runtime_error("Choose an empty install folder.");
            }
        }
        write(marker, "AimVal");
    }
}

bool component(const std::string& value) {
    return !value.empty() && value.back() != '.' && !value.starts_with('.') &&
        value.find("..") == value.npos &&
        value.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-") == value.npos;
}

std::wstring encoded(std::string_view path) {
    std::wstring result;
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    for (unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-') {
            result += static_cast<wchar_t>(c);
        } else {
            result += L'%';
            result += hex[c >> 4];
            result += hex[c & 15];
        }
    }
    return result;
}

std::wstring size_text(std::uint64_t bytes) {
    if (bytes < 1024) return std::to_wstring(bytes) + L" B";
    const bool large = bytes >= (1ull << 30);
    const bool small = bytes < (1ull << 20);
    const double unit = large ? 1073741824.0 : small ? 1024.0 : 1048576.0;
    wchar_t value[48]{};
    std::swprintf(value, std::size(value), L"%.2f %ls", bytes / unit,
                  large ? L"GiB" : small ? L"KiB" : L"MiB");
    return value;
}

class DiskSpaceError : public std::runtime_error {
public:
    DiskSpaceError(const fs::path& path, std::uint64_t needed, std::uint64_t available)
        : std::runtime_error(utf8(disk_space_message(path, needed, available))) {}
};

void require_space(const fs::path& path, std::uint64_t bytes) {
    const auto available = fs::space(path).available;
    if (bytes > available) throw DiskSpaceError(path, bytes, available);
}

void file_progress(const Progress& progress, std::wstring_view label, std::size_t done, std::size_t total) {
    const int percent = total ? static_cast<int>(100 * done / total) : 100;
    progress(std::wstring(label) + L" " + std::to_wstring(percent) + L"%    " +
             std::to_wstring(done) + L" of " + std::to_wstring(total), percent);
}

struct FileInfo {
    std::pair<std::uint64_t, std::uint64_t> stamp; // size, last write time
    DWORD links{};
    std::uint64_t id{}; // Shared by every hard link. Zero for a symbolic link.
    std::uint64_t placed{}; // The later of creation and last write.
};

// A directory listing reports stale sizes and times for hard links, so ask each file.
std::optional<FileInfo> file_info(const fs::path& path) {
    const auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    const bool read_info = GetFileInformationByHandle(file, &info);
    CloseHandle(file);
    if (!read_info) return {};
    const auto join = [](DWORD high, DWORD low) { return (std::uint64_t{high} << 32) | low; };
    const auto time = [&](FILETIME value) { return join(value.dwHighDateTime, value.dwLowDateTime); };
    const auto written = time(info.ftLastWriteTime);
    return FileInfo{{join(info.nFileSizeHigh, info.nFileSizeLow), written}, info.nNumberOfLinks,
        info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? 0 : join(info.nFileIndexHigh, info.nFileIndexLow),
        std::max(written, time(info.ftCreationTime))};
}

bool supports_links(const fs::path& path) {
    wchar_t volume[MAX_PATH + 1]{};
    DWORD flags{};
    return GetVolumePathNameW(path.c_str(), volume, MAX_PATH) &&
        GetVolumeInformationW(volume, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) &&
        (flags & FILE_SUPPORTS_HARD_LINKS);
}

// verified.json remembers the hash of every checked file by file ID, size and write time, so an
// update only reads files that changed. Hard links and renamed slots keep their file ID.
class VerifiedFiles {
public:
    void open(const fs::path& root, bool repair) {
        const std::scoped_lock lock(mutex);
        path = root / L"verified.json";
        entries.clear();
        if (repair || !supports_links(root)) return;
        try {
            if (fs::exists(path)) entries = Json::parse(read(path)).get<decltype(entries)>();
        } catch (const std::exception&) {
            entries.clear();
        }
    }

    bool matches(const fs::path& file, const File& expected, bool blob) {
        // Executable identities must never come from the mutable timestamp/hash cache.
        if (!blob && runtime_binary(expected.path)) {
            const auto flags = GetFileAttributesW(file.c_str());
            if (flags == INVALID_FILE_ATTRIBUTES ||
                (flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
                return false;
            try { verify_file(file, expected); return true; }
            catch (const std::exception&) { return false; }
        }
        const auto info = file_info(file);
        if (!info) return false;
        if (info->id) {
            if (info->stamp.first != expected.size) return false;
            const std::scoped_lock lock(mutex);
            const auto found = entries.find(info->id);
            if (found != entries.end()) {
                auto& [size, written, hash, seen] = found->second;
                if (std::pair{size, written} == info->stamp && hash.size() == expected.hash.size()) {
                    seen = now();
                    return hash == expected.hash;
                }
            }
        }
        try {
            // The stamp was read first, so a write during the hash leaves a stale stamp behind.
            const auto hash = blob ? git_blob_sha1(file) : sha256(file);
            if (info->id) {
                const std::scoped_lock lock(mutex);
                entries[info->id] = {info->stamp.first, info->stamp.second, hash, now()};
                if (info->placed + hour > now()) recent.insert(info->id);
                else recent.erase(info->id);
            }
            return hash == expected.hash && fs::file_size(file) == expected.size;
        } catch (const std::exception&) {
            return false;
        }
    }

    // A power cut can still lose bytes of a file written moments ago, so new files are read once
    // more by the next update before their hash is kept.
    void save() {
        const std::scoped_lock lock(mutex);
        std::erase_if(entries, [&](const auto& entry) {
            return recent.contains(entry.first) || std::get<3>(entry.second) + 60 * 24 * hour < now();
        });
        recent.clear();
        try {
            write(path, entries);
        } catch (const std::exception&) {
            // Without the record the next update hashes the files again.
        }
    }

private:
    static constexpr std::uint64_t hour = 36'000'000'000;
    static std::uint64_t now() {
        FILETIME time{};
        GetSystemTimeAsFileTime(&time);
        return (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
    }
    std::mutex mutex;
    fs::path path;
    // File ID to size, last write time, hash and last use.
    std::map<std::uint64_t, std::tuple<std::uint64_t, std::uint64_t, std::string, std::uint64_t>> entries;
    std::set<std::uint64_t> recent;
};

// The install lock allows one update at a time.
VerifiedFiles verified_files;

bool matches(const fs::path& path, const File& file, bool blob = false) {
    return verified_files.matches(path, file, blob);
}

bool overlaps(const fs::path& first, const fs::path& second) {
    std::error_code error;
    auto a = fs::weakly_canonical(first, error).wstring() + L'\\';
    auto b = fs::weakly_canonical(second, error).wstring() + L'\\';
    const auto length = static_cast<int>(std::min(a.size(), b.size()));
    return error || CompareStringOrdinal(a.c_str(), length, b.c_str(), length, TRUE) == CSTR_EQUAL;
}

// openVaim's copy of an upstream file, or empty when it must not be shared.
fs::path openvaim_candidate(const fs::path& openvaim, const File& file) {
    if (openvaim.empty()) return {};
    const std::string_view path = file.path;
    fs::path candidate = openvaim / L"resources";
    if (path.starts_with("app/site/")) candidate /= path.substr(4);
    else if (path.starts_with("base/")) candidate /= path;
    else return {};
    candidate.make_preferred();
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(candidate.c_str(), GetFileExInfoStandard, &data) ||
        (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
            FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_OFFLINE)) ||
        ((std::uint64_t{data.nFileSizeHigh} << 32) | data.nFileSizeLow) != file.size) return {};
    const auto top = openvaim / L"resources";
    for (auto folder = candidate.parent_path(); folder.has_relative_path(); folder = folder.parent_path()) {
        const auto flags = GetFileAttributesW(folder.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
        if (folder == top) break;
    }
    return candidate;
}

enum class Placed { no, linked, copied };

struct Staged {
    Placed how = Placed::no;
    fs::path path;
    std::pair<std::uint64_t, std::uint64_t> stamp;
};

// Puts a verified link (or copy) of source beside target. Verifying the link itself leaves no
// gap between the check and the link. publish() then renames it over target, so a file that is
// shared with another program is replaced and never written through.
Staged stage(const fs::path& source, const fs::path& target, const File& file, bool link, bool copy) {
    Staged staged{Placed::no, target};
    staged.path += L".share";
    std::error_code error;
    if (fs::equivalent(source, target, error)) return staged;
    fs::remove(staged.path, error);
    if (link && CreateHardLinkW(staged.path.c_str(), source.c_str(), nullptr)) staged.how = Placed::linked;
    else if (copy && CopyFileW(source.c_str(), staged.path.c_str(), TRUE)) staged.how = Placed::copied;
    const auto info = file_info(staged.path);
    if (staged.how == Placed::no || !info || !matches(staged.path, file, true)) {
        staged.how = Placed::no;
        fs::remove(staged.path, error);
    } else {
        staged.stamp = info->stamp;
    }
    return staged;
}

// content/<commit>/shared.json remembers [size, write time] of every linked upstream file.
class SharedContent {
public:
    explicit SharedContent(fs::path content) : path(std::move(content) / L"shared.json") {
        try {
            if (!fs::exists(path)) return;
            exists = true;
            stamps = Json::parse(read(path)).get<decltype(stamps)>();
        } catch (const std::exception&) {
            stamps.clear();
        }
    }

    bool publish(const Staged& staged, const fs::path& target, const File& file) {
        if (staged.how == Placed::no) return false;
        try {
            replace_file(staged.path, target);
        } catch (const std::exception&) {
            std::error_code ignored;
            fs::remove(staged.path, ignored);
            return false;
        }
        const std::scoped_lock lock(mutex);
        if (staged.how == Placed::linked) {
            stamps[file.path] = staged.stamp;
            ++linked;
            linked_bytes += file.size;
        } else {
            stamps.erase(file.path);
            ++copied;
            copied_bytes += file.size;
        }
        return true;
    }

    // Returns the recorded or linked files that are missing or no longer hold their bytes.
    std::vector<const File*> damaged(const std::vector<File>& files, const fs::path& upstream,
                                     const Progress& progress, const UpdateControl& update) {
        std::vector<const File*> result;
        auto next = GetTickCount64();
        for (std::size_t i = 0; i < files.size(); ++i) {
            if (update.cancelled) throw std::runtime_error("Update cancelled.");
            const auto& file = files[i];
            const auto target = upstream / file.path;
            const auto info = file_info(target);
            const auto found = stamps.find(file.path);
            const bool recorded = found != stamps.end();
            if (info ? (recorded ? found->second == info->stamp : info->links < 2) : !recorded) continue;
            if (const auto now = GetTickCount64(); now >= next) {
                file_progress(progress, L"Checking files already on this PC", i, files.size());
                next = now + 150;
            }
            if (info && matches(target, file, true)) {
                stamps[file.path] = info->stamp;
            } else {
                result.push_back(&file);
                ++repaired;
                repaired_bytes += file.size;
            }
        }
        return result;
    }

    // Keeps only files that are still linked: a private copy cannot change behind our back.
    void save(const fs::path& upstream) {
        std::erase_if(stamps, [&](const auto& entry) {
            const auto info = file_info(upstream / entry.first);
            return !info || info->links < 2;
        });
        try {
            if (!stamps.empty()) write(path, stamps);
            else if (exists) fs::remove(path);
            exists = !stamps.empty();
        } catch (const std::exception&) {
            // Without the record the linked files are simply hashed again next time.
        }
    }

    void log(const Options& options) const {
        if (!linked && !copied && !repaired) return;
        const auto part = [](std::size_t count, std::uint64_t bytes) {
            return std::to_string(count) + " (" + std::to_string(bytes) + " bytes)";
        };
        setup_log(options, "Shared files: linked " + part(linked, linked_bytes) + ", copied " +
            part(copied, copied_bytes) + ", repaired " + part(repaired, repaired_bytes));
    }

    bool exists{};

private:
    fs::path path;
    std::mutex mutex;
    std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> stamps;
    std::size_t linked{}, copied{}, repaired{};
    std::uint64_t linked_bytes{}, copied_bytes{}, repaired_bytes{};
};

// Swaps private copies of current content for links to identical openVaim files. Purely a space
// saving: it gives up instead of waiting, and no failure here reaches the update.
void share_existing(const Options& options, const fs::path& openvaim, const std::vector<File>& files,
                    const fs::path& upstream, SharedContent& shared, const Progress& progress,
                    UpdateControl& update, const UpdatePause& pause) {
    struct Swap {
        const File* file;
        fs::path target;
        Staged staged;
    };
    std::vector<Swap> swaps;
    const auto discard = [&] {
        for (const auto& swap : swaps) {
            std::error_code ignored;
            fs::remove(swap.staged.path, ignored);
        }
        swaps.clear();
    };
    try {
        if (openvaim.empty() || !supports_links(upstream) || installed_client_running(options)) return;
        InstalledFilesLock lock(options);
        // Short holds: hash outside the lock and recheck for a client right before renaming.
        const auto commit = [&] {
            if (!swaps.empty() && lock.acquire(0)) {
                if (!installed_client_running(options)) {
                    for (const auto& swap : swaps) shared.publish(swap.staged, swap.target, *swap.file);
                }
                lock.release();
            }
            discard();
        };
        auto next = GetTickCount64();
        for (std::size_t i = 0; i < files.size(); ++i) {
            if (update.cancelled || pause()) break;
            const auto candidate = openvaim_candidate(openvaim, files[i]);
            if (candidate.empty()) continue;
            const auto target = upstream / files[i].path;
            std::error_code error;
            if (fs::equivalent(candidate, target, error)) continue;
            if (const auto now = GetTickCount64(); now >= next) {
                file_progress(progress, L"Checking files already on this PC", i, files.size());
                next = now + 150;
            }
            auto staged = stage(candidate, target, files[i], true, false);
            if (staged.how != Placed::no) swaps.push_back({&files[i], target, std::move(staged)});
            if (swaps.size() >= 64) commit();
        }
        commit();
    } catch (const std::exception& error) {
        discard();
        setup_log(options, std::string("Sharing with openVaim skipped: ") + error.what());
    }
}

struct BatchProgress {
    const Progress& callback;
    std::uint64_t remaining;
    std::size_t files;
    std::size_t total_files = files;
    std::mutex mutex;
    struct Activity {
        std::wstring status;
        std::uint64_t unpacked{}, unpack_total{};
    };
    std::map<std::thread::id, Activity> activity;
    std::uint64_t received{}, sample{};
    using Clock = std::chrono::steady_clock;
    Clock::time_point sampled = Clock::now(), last_data = sampled;
    double speed{};
    int percent{};

    void phase(std::wstring text) {
        std::lock_guard lock(mutex);
        activity[std::this_thread::get_id()] = {std::move(text)};
    }

    void unpack(std::uint64_t bytes, std::uint64_t total) {
        std::lock_guard lock(mutex);
        auto& task = activity[std::this_thread::get_id()];
        task.unpacked = bytes;
        task.unpack_total = total;
    }

    void finish(std::size_t count) {
        std::lock_guard lock(mutex);
        files -= count;
        activity.erase(std::this_thread::get_id());
    }

    void transfer(std::uint64_t& pending, std::uint64_t left, std::uint64_t delta) {
        std::lock_guard lock(mutex);
        remaining = remaining - pending + left;
        pending = left;
        received += delta;
        if (delta) {
            activity[std::this_thread::get_id()] = {};
            last_data = Clock::now();
        }
    }

    void emit() {
        std::lock_guard lock(mutex);
        if (!files) return;
        const auto now = Clock::now();
        const double elapsed = std::chrono::duration<double>(now - sampled).count();
        if (elapsed >= 0.5 && received > sample) {
            const double rate = (received - sample) / elapsed;
            speed = speed ? speed * 0.7 + rate * 0.3 : rate;
            sample = received;
            sampled = now;
        }
        // Restarts and raw fallbacks can add work. Keep the bar steady until it catches up.
        const auto total = received + remaining;
        if (total) percent = std::max(percent, std::min(99, static_cast<int>(received * 100 / total)));
        std::wstring status;
        const Activity* unpacking = nullptr;
        bool downloading = false;
        for (const auto& [id, task] : activity) {
            if (task.unpack_total && !unpacking) unpacking = &task;
            if (task.status.empty()) downloading = true;
            else if (status.empty() || task.status.find(L"retrying") != task.status.npos) status = task.status;
        }
        if (downloading && now - last_data < std::chrono::seconds(3)) {
            status = speed >= 1 ? size_text(static_cast<std::uint64_t>(speed)) + L"/s" :
                                 L"Receiving data";
        } else if (status.empty()) {
            status = remaining ? L"Waiting for the download server" : L"Checking files";
        }
        const auto done = total_files - files;
        const auto file_percent = static_cast<int>(100 * done / total_files);
        const auto count = std::to_wstring(done) + L" of " + std::to_wstring(total_files) + L" files";
        if (!remaining && unpacking) {
            const int unpack_percent = static_cast<int>(100 * unpacking->unpacked / unpacking->unpack_total);
            callback(L"Unpacking a download " + std::to_wstring(unpack_percent) + L"%    " +
                     size_text(unpacking->unpacked) + L" of " + size_text(unpacking->unpack_total) +
                     L"\n" + count, unpack_percent);
            return;
        }
        const auto summary = remaining ? L"Downloading AimVal " + std::to_wstring(percent) + L"%    " +
            size_text(received) + L" of " + size_text(total) : L"Preparing downloaded files " + std::to_wstring(file_percent) + L"%";
        callback(summary + L"\n" + count + L"    " + status, remaining ? percent : file_percent);
    }
};

struct DownloadItem {
    const File* file{};
    fs::path target;
    fs::path reuse;
    std::string_view commit;
    bool shared_content{};
    // The last item of its hash group moves the cached download into place instead of copying.
    bool take_cache{};
    std::uint64_t remaining{};
    bool packed{};
    fs::path openvaim;
    bool target_ok{}, reuse_ok{};
};

void obtain_one(const Options& options, DownloadSession& session, const DownloadItem& item,
                BatchProgress& batch, const std::atomic<bool>& cancel, const UpdatePause& pause,
                UpdateControl& update, bool headless, SharedContent& shared, std::string_view bearer) {
    const auto& file = *item.file;
    const bool blob = !item.commit.empty();
    batch.phase(L"Verifying files");
    // A cancelled update can leave a hard link into the active slot. Never overwrite it.
    if (!blob) fs::remove(item.target);
    // A rename or hard link preserves the verified bytes. Copies need a new hash check.
    const auto install_copy = [&](const fs::path& source, bool move = false) {
        std::optional<InstalledFilesLock> lock;
        if (item.shared_content) {
            lock.emplace(options);
            lock_content(options, *lock, update, headless, {}, &cancel);
        }
        if (move) {
            std::error_code error;
            fs::rename(source, item.target, error);
            if (!error) return true;
        } else if (!blob && fs::is_regular_file(fs::symlink_status(source))) {
            std::error_code error;
            fs::create_hard_link(source, item.target, error);
            if (!error) return true;
        }
        if (blob) {
            // The target may be shared with openVaim, so never write into it. Cached downloads
            // are copied: nothing in downloads may be a link that a later transfer appends to.
            const bool link = source.parent_path() != options.root / L"downloads";
            if (!shared.publish(stage(source, item.target, file, link, true), item.target, file)) {
                throw std::runtime_error("Cannot install " + file.path);
            }
            return true;
        }
        fs::copy_file(source, item.target, fs::copy_options::overwrite_existing);
        return false;
    };
    const auto cache = options.root / L"downloads";
    const auto complete = cache / file.hash;
    const auto partial = cache / (file.hash + ".partial");
    if (!item.reuse.empty()) {
        if (!install_copy(item.reuse)) verify_file(item.target, file, blob);
        return;
    }
    if (!matches(complete, file, blob)) {
        if (blob && !options.mirror.empty()) {
            fs::copy_file(options.mirror / file.path, partial, fs::copy_options::overwrite_existing);
            if (!verify_download(partial, file, blob)) {
                fs::remove(partial);
                throw std::runtime_error("Hash mismatch for " + file.path + ".");
            }
        } else {
            std::error_code error;
            if (fs::file_size(partial, error) >= file.size && !error) fs::remove(partial);
            const auto url = blob
                ? L"https://raw.githubusercontent.com/unkwsr/open-aim/" + wide(item.commit) +
                    L"/" + encoded(file.path)
                : options.server + L"blobs/" + wide(file.hash);
            auto remaining = item.remaining;
            const auto fetch = [&](const std::wstring& address, const fs::path& into,
                                   std::uint64_t wire_size) {
                batch.phase({});
                session.download(address, blob ? L"" : options.key, into,
                                 [&](std::uint64_t written, std::uint64_t delta) {
                                     if (written > wire_size) throw std::runtime_error("Oversized download");
                                     batch.transfer(remaining, wire_size - written, delta);
                                 },
                                 &cancel, pause, blob ? std::string_view{} : bearer);
                batch.phase(L"Verifying files");
            };
            bool unpacked = false;
            if (item.packed) {
                // The signed manifest offers a raw blob if the compressed transfer is unusable.
                const auto packed = cache / (file.hash + ".zst.partial");
                try {
                    std::error_code error;
                    if (fs::file_size(packed, error) > file.packed_size && !error) fs::remove(packed);
                    if (fs::file_size(packed, error) != file.packed_size || error) {
                        fetch(url + L".zst", packed, file.packed_size);
                    }
                    if (fs::file_size(packed) != file.packed_size) {
                        throw std::runtime_error("Compressed size mismatch");
                    }
                    batch.phase(L"Unpacking downloaded files");
                    require_space(cache, file.size);
                    unpack_zstd(packed, partial, file.size, [&](std::uint64_t written) {
                        if (cancel || update.cancelled) throw std::runtime_error("Update cancelled.");
                        batch.unpack(written, file.size);
                    });
                    fs::remove(packed);
                    batch.phase(L"Verifying files");
                    if (!verify_download(partial, file, blob)) {
                        throw std::runtime_error("File hash or size mismatch");
                    }
                    unpacked = true;
                } catch (const DiskSpaceError&) {
                    throw;
                } catch (const HttpAccessDenied&) {
                    throw;
                } catch (const DownloadVerificationError&) {
                    throw;
                } catch (const std::exception& problem) {
                    if (cancel.load(std::memory_order_relaxed) || update.cancelled) throw;
                    setup_log(options, file.path + ".zst: " + problem.what() + ". Trying original file.");
                    batch.transfer(remaining, file.size, 0);
                }
                if (!unpacked) {
                    std::error_code ignored;
                    fs::remove(packed, ignored);
                    fs::remove(partial, ignored);
                }
            }
            if (!unpacked) fetch(url, partial, file.size);
            // An unpacked copy was hashed right after unpacking; hashing it again only stalls.
            if (!unpacked && !verify_download(partial, file, blob)) {
                fs::remove(partial);
                throw std::runtime_error("Hash mismatch for " + file.path + ".");
            }
        }
        promote_download(partial, complete, file);
    }
    if (!install_copy(complete, item.take_cache)) verify_file(item.target, file, blob);
}

using DownloadGroup = std::vector<DownloadItem*>;
using DownloadGroups = std::map<std::string_view, DownloadGroup>;

struct BundleDownload {
    DownloadGroup members;
    fs::path path;
    std::uint64_t size{}, remaining{}, individual{};
};

// The bundle and each extracted file are still verified against the signed manifest.
bool obtain_bundle(const Options& options, DownloadSession& session, const BundleDownload& bundle,
                   const DownloadGroups& by_hash, BatchProgress& batch,
                   const std::atomic<bool>& cancel, const UpdatePause& pause, UpdateControl& update,
                   std::string_view bearer) {
    const auto& digest = bundle.members.front()->file->bundle;
    auto remaining = bundle.remaining;
    batch.phase({});
    try {
        if (remaining) {
            session.download(options.server + L"blobs/" + wide(digest), options.key, bundle.path,
                [&](std::uint64_t written, std::uint64_t delta) {
                    if (written > bundle.size) throw std::runtime_error("Oversized bundle");
                    batch.transfer(remaining, bundle.size - written, delta);
                }, &cancel, pause, bearer);
        }
        batch.phase(L"Verifying files");
        if (remaining || fs::file_size(bundle.path) != bundle.size || sha256(bundle.path) != digest) {
            throw std::runtime_error("Invalid bundle");
        }
    } catch (const HttpAccessDenied&) {
        throw;
    } catch (const std::exception& problem) {
        if (cancel || update.cancelled) throw;
        setup_log(options, digest + ": " + problem.what() + ". Trying individual files.");
        batch.transfer(remaining, bundle.individual, 0);
        std::error_code ignored;
        fs::remove(bundle.path, ignored);
        return false;
    }
    std::ifstream input(bundle.path, std::ios::binary);
    std::vector<char> buffer;
    for (const auto* member : bundle.members) {
        if (cancel || update.cancelled) throw std::runtime_error("Update cancelled.");
        const auto& group = by_hash.at(member->file->hash);
        if (group.empty() || !group.front()->remaining) {
            input.seekg(static_cast<std::streamoff>(member->file->size), std::ios::cur);
            continue;
        }
        const auto* item = group.front();
        buffer.resize(static_cast<std::size_t>(member->file->size));
        if (!input.read(buffer.data(), buffer.size())) throw std::runtime_error("Incomplete bundle");
        // Staging may still be hard linked to the currently playable slot.
        fs::remove(item->target);
        std::ofstream output(item->target, std::ios::binary);
        output.write(buffer.data(), buffer.size());
        output.close();
        if (!output) throw std::runtime_error("Cannot install " + item->file->path);
        if (!verify_download(item->target, *item->file)) {
            throw std::runtime_error("File hash or size mismatch: " + item->file->path);
        }
    }
    input.close();
    return true;
}

// Checks the files already on disk on several threads, so a first or repair check stays short.
void check_existing(std::vector<std::vector<DownloadItem*>*>& groups, const wchar_t* label,
                    const Progress& progress, const UpdateControl& update) {
    if (groups.empty()) return;
    const auto workers = std::min(groups.size(), std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 1, 8));
    std::atomic<std::size_t> next{}, active{workers};
    std::binary_semaphore done{0};
    std::atomic<bool> stop{};
    const auto run = [&] {
        for (std::size_t i; !stop && !update.cancelled && (i = next++) < groups.size();) {
            bool found = false;
            for (auto* item : *groups[i]) {
                const bool blob = !item->commit.empty();
                item->target_ok = matches(item->target, *item->file, blob);
                if (!item->target_ok && !found && !item->reuse.empty() && item->reuse != item->target) {
                    item->reuse_ok = matches(item->reuse, *item->file, blob);
                }
                found |= item->target_ok || item->reuse_ok;
            }
        }
        if (--active == 0) done.release();
    };
    std::vector<std::jthread> threads;
    struct Stop {
        std::atomic<bool>& stop;
        ~Stop() { stop = true; }
    } stop_threads{stop};
    for (std::size_t i = 0; i < workers; ++i) threads.emplace_back(run);
    do {
        file_progress(progress, label, std::min(next.load(), groups.size()), groups.size());
    } while (!done.try_acquire_for(std::chrono::milliseconds(150)));
    if (update.cancelled) throw std::runtime_error("Update cancelled.");
}

void obtain_batch(const Options& options, std::vector<DownloadItem>& items,
                  const Progress& progress, const UpdatePause& pause,
                  UpdateControl& update, bool headless, SharedContent& shared, std::string_view bearer) {
    if (items.empty()) return;
    const auto cache = options.root / L"downloads";
    fs::create_directories(cache);
    DownloadGroups by_hash;
    std::map<std::string_view, BundleDownload> bundles;
    std::map<std::string_view, std::size_t> bundle_memberships;
    fs::path folder;
    for (auto& item : items) {
        if (auto parent = item.target.parent_path(); parent != folder) {
            fs::create_directories(parent);
            folder = std::move(parent);
        }
        by_hash[item.file->hash].push_back(&item);
        if (!item.file->bundle.empty()) {
            bundles[item.file->bundle].members.push_back(&item);
            ++bundle_memberships[item.file->hash];
        }
    }
    struct Job {
        const DownloadGroup* group;
        const BundleDownload* bundle;
        std::uint64_t remaining;
    };
    std::vector<Job> jobs;
    jobs.reserve(by_hash.size());
    std::uint64_t total = 0, install_bytes = 0;
    std::vector<std::uint64_t> temporary;
    std::size_t files = 0;
    std::size_t checked = 0;
    const bool links = supports_links(cache);
    const auto label = std::ranges::any_of(items, [](const auto& item) { return !item.openvaim.empty(); })
        ? L"Checking files already on this PC" : L"Checking existing files";
    std::vector<std::vector<DownloadItem*>*> existing;
    for (auto& [hash, group] : by_hash) existing.push_back(&group);
    check_existing(existing, label, progress, update);
    // Only linking new openVaim files still takes time here.
    auto next_check = GetTickCount64() + 1000;
    for (auto& [hash, group] : by_hash) {
        if (const auto now = GetTickCount64(); now >= next_check) {
            file_progress(progress, label, checked, by_hash.size());
            next_check = now + 150;
        }
        ++checked;
        if (update.cancelled) throw std::runtime_error("Update cancelled.");
        const auto& file = *group.front()->file;
        const bool blob = !group.front()->commit.empty();
        fs::path source;
        std::erase_if(group, [&](const DownloadItem* item) {
            if (item->target_ok) {
                source = item->target;
                return true;
            }
            if (!item->openvaim.empty()) {
                const auto staged = stage(item->openvaim, item->target, file, true, true);
                std::optional<InstalledFilesLock> lock;
                if (staged.how != Placed::no && item->shared_content) {
                    lock.emplace(options);
                    lock_content(options, *lock, update, headless);
                }
                if (shared.publish(staged, item->target, file)) {
                    source = item->target;
                    return true;
                }
            }
            if (source.empty() && item->reuse_ok) source = item->reuse;
            return false;
        });
        if (group.empty()) {
            std::error_code ignored;
            fs::remove(cache / hash, ignored);
            continue;
        }
        files += group.size();
        for (auto* item : group) item->reuse = source;
        // Upstream files link to an installed copy. Downloads are copied to all but one target.
        if (blob && (source.empty() || !links)) install_bytes += file.size * (group.size() - (source.empty() ? 1 : 0));
        if (!source.empty()) continue;

        const auto complete = cache / file.hash;
        const auto partial = cache / (file.hash + ".partial");
        if (matches(complete, file, blob)) continue;
        std::error_code error;
        const auto raw = fs::file_size(partial, error);
        if (!error && raw == file.size && verify_download(partial, file, blob)) {
            promote_download(partial, complete, file);
            continue;
        }
        if (blob && !options.mirror.empty()) {
            install_bytes += file.size;
            continue;
        }
        // A partial original can survive an interrupted fallback. Resume it directly.
        const bool packed = !blob && file.packed_size != 0 && (error || !raw || raw >= file.size);
        group.front()->packed = packed;
        const auto size = packed ? file.packed_size : file.size;
        const auto offset = fs::file_size(packed ? cache / (file.hash + ".zst.partial") : partial, error);
        const auto remaining = !error && (offset < size || (packed && offset == size)) ? size - offset : size;
        install_bytes += packed ? file.size : remaining;
        if (packed) temporary.push_back(remaining);
        group.front()->remaining = remaining;
        total += remaining;
    }
    std::set<std::string_view> bundled_hashes;
    // Resume even after some members were extracted. For a new bundle, keep sparse updates
    // on the individual blobs so they never transfer already installed members.
    for (auto& [digest, bundle] : bundles) {
        if (bundle.members.size() < 2 || !std::ranges::all_of(bundle.members, [&](const auto* item) {
            return item->file->size && item->file->size <= 262144 &&
                bundle_memberships.at(item->file->hash) == 1;
        })) continue;
        for (const auto* member : bundle.members) {
            bundle.size += member->file->size;
            const auto& group = by_hash.at(member->file->hash);
            if (!group.empty()) bundle.individual += group.front()->remaining;
        }
        bundle.path = cache / (std::string(digest) + ".bundle");
        std::error_code error;
        auto offset = fs::file_size(bundle.path, error);
        if (error) offset = 0;
        if (offset > bundle.size || !bundle.individual) {
            fs::remove(bundle.path, error);
            offset = 0;
        }
        const auto remaining = bundle.size - offset;
        if (!bundle.individual || remaining > bundle.individual ||
            (!offset && bundle.individual != bundle.size)) continue;
        bundle.remaining = remaining;
        for (const auto* member : bundle.members) bundled_hashes.insert(member->file->hash);
        total -= bundle.individual - remaining;
        temporary.push_back(remaining);
        jobs.push_back({nullptr, &bundle, remaining});
    }
    for (const auto& [hash, group] : by_hash)
        if (!group.empty() && !bundled_hashes.contains(hash))
            jobs.push_back({&group, nullptr, group.front()->remaining});
    std::ranges::sort(jobs, std::greater{}, &Job::remaining);
    if (jobs.empty()) return;
    const std::size_t workers = std::min<std::size_t>(8, jobs.size());
    // Packed downloads coexist with their output until verification, one per worker.
    std::ranges::sort(temporary, std::greater{});
    for (std::size_t i = 0; i < std::min(workers, temporary.size()); ++i) install_bytes += temporary[i];
    require_space(cache, install_bytes);
    BatchProgress batch{progress, total, files};
    if (total) progress(L"Downloading AimVal 0%    0 B of " + size_text(total), 0);
    std::atomic<std::uint64_t> aimval_retry_at{}, github_retry_at{};
    std::atomic<std::size_t> next{0};
    std::atomic<bool> cancel{false};
    std::mutex error_mutex;
    std::exception_ptr first_error;

    std::atomic<std::size_t> active{workers};
    std::binary_semaphore done{0};
    auto run = [&] {
        struct Leave {
            std::atomic<std::size_t>& count;
            std::binary_semaphore& done;
            ~Leave() { if (--count == 0) done.release(); }
        } leave{active, done};
        try {
            DownloadSession session;
            for (;;) {
                if (cancel.load(std::memory_order_relaxed)) break;
                const auto index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= jobs.size()) break;
                const auto* group = jobs[index].group;
                const auto* bundle = jobs[index].bundle;
                const auto* first = group ? group->front() : bundle->members.front();
                session.background = update.override_wait.load();
                auto* current_file = first->file;
                session.retry_at = first->commit.empty() ? &aimval_retry_at : &github_retry_at;
                session.notice = [&](std::string status, std::string detail) {
                    setup_log(options, current_file->path + ": " + status + " " + detail);
                    batch.phase(wide(status));
                };
                try {
                    const auto install_group = [&](const DownloadGroup& pending, bool extracted) {
                        for (const auto* item : pending) {
                            if (cancel || update.cancelled) throw std::runtime_error("Update cancelled.");
                            current_file = item->file;
                            if (!extracted || item != pending.front()) {
                                session.background = update.override_wait.load();
                                auto current = *item;
                                if (extracted) current.reuse = pending.front()->target;
                                current.take_cache = item == pending.back();
                                obtain_one(options, session, current, batch, cancel, pause, update, headless,
                                           shared, bearer);
                            }
                            batch.finish(1);
                        }
                        if (!pending.empty()) {
                            std::error_code ignored;
                            fs::remove(cache / pending.front()->file->hash, ignored);
                            if (extracted) {
                                fs::remove(cache / (pending.front()->file->hash + ".partial"), ignored);
                            }
                        }
                    };
                    if (bundle) {
                        const bool fetched = obtain_bundle(options, session, *bundle, by_hash, batch, cancel,
                                                           pause, update, bearer);
                        for (const auto* member : bundle->members) {
                            const auto& pending = by_hash.at(member->file->hash);
                            install_group(pending, fetched && !pending.empty() && pending.front()->remaining);
                        }
                        if (fetched) fs::remove(bundle->path);
                    } else {
                        install_group(*group, false);
                    }
                } catch (const DiskSpaceError&) {
                    throw;
                } catch (const HttpAccessDenied&) {
                    throw;
                } catch (const DownloadVerificationError&) {
                    throw;
                } catch (const std::exception& error) {
                    throw std::runtime_error(current_file->path + ": " + error.what());
                }
            }
        } catch (...) {
            std::lock_guard lock(error_mutex);
            if (!first_error) first_error = std::current_exception();
            cancel.store(true, std::memory_order_relaxed);
        }
    };

    std::vector<std::jthread> threads;
    threads.reserve(workers);
    for (std::size_t i = 0; i < workers; ++i) threads.emplace_back(run);
    // Refresh even when no bytes arrive. Only the coordinator publishes progress.
    while (!done.try_acquire_for(std::chrono::milliseconds(200))) batch.emit();
    for (auto& thread : threads) thread.join();
    if (first_error) std::rethrow_exception(first_error);
    progress(L"Downloaded files ready 100%", 100);
}

struct ReleaseProof {
    Manifest manifest;
    std::string channels;
    std::string envelope;
};

std::optional<ReleaseProof> fetch(const Options& options, const UpdatePause& pause, std::string_view key,
               const Progress& progress, std::string_view bearer, std::string_view verified_version) {
    const auto partial = options.root / L"manifest.partial";
    DownloadSession session;
    const auto get = [&](std::wstring_view name) {
        fs::remove(partial);
        session.notice = [&, name](std::string status, std::string detail) {
            setup_log(options, utf8(name) + ": " + status + " " + detail);
            progress(wide(status), -1);
        };
        try {
            session.download(options.server + std::wstring(name), options.key, partial, {}, nullptr, pause, bearer);
        } catch (const HttpAccessDenied&) {
            throw;
        } catch (const std::exception& error) {
            throw std::runtime_error(utf8(name) + ": " + error.what());
        }
        auto bytes = read(partial);
        fs::remove(partial);
        return bytes;
    };
    for (int attempt = 0; attempt != 3; ++attempt) {
        file_progress(progress, L"Checking for updates", 0, 2);
        auto signed_channels = get(L"channels.json");
        const auto channels = read_channels(signed_channels, key);
        const auto version = channels.find(options.channel);
        if (version == channels.end()) {
            throw std::runtime_error("No build is available yet. Try again later.");
        }
        if (!verified_version.empty() && version->second == verified_version) return std::nullopt;
        file_progress(progress, L"Checking for updates", 1, 2);
        auto envelope = get(wide(options.channel) + L"/manifest.json");
        auto manifest = read_manifest(envelope, key);
        if (manifest.version == version->second)
            return ReleaseProof{std::move(manifest), std::move(signed_channels), std::move(envelope)};
    }
    throw std::runtime_error("The channel is being published. Retry in a moment.");
}

Manifest installed_release_proof(const Options& options, const Installed& state, std::string_view key) {
    try {
        const auto path = options.root / L"versions" / state.slot / release_proof_name;
        if (fs::file_size(path) > 64ull * 1024 * 1024)
            throw std::runtime_error("Installed release proof is too large.");
        const auto proof = Json::parse(read(path));
        return verify_release_proof(proof.at("channels").get<std::string>(),
            proof.at("manifest").get<std::string>(), state.channel, state.version, state.content, key);
    } catch (const std::exception&) {
        throw std::runtime_error("Installed release signature missing or invalid. Run AimVal Repair while online.");
    }
}

struct RuntimeLayout {
    bool readable = true;
    bool unexpected_managed_executable{};
    std::vector<fs::path> extra_dlls;
    bool valid() const { return readable && !unexpected_managed_executable; }
};

RuntimeLayout inspect_runtime_layout(const fs::path& directory, const Manifest* manifest) {
    RuntimeLayout result;
    std::error_code error;
    for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        const auto path = utf8(it->path().filename().wstring());
        const auto kind = manifest ? extra_runtime_file(*manifest, path) :
            (fold_release_path(path).ends_with(".dll") ? ExtraRuntimeFile::warn_dll : ExtraRuntimeFile::none);
        if (kind == ExtraRuntimeFile::warn_dll) result.extra_dlls.push_back(it->path());
        else if (kind == ExtraRuntimeFile::reject_managed_executable) result.unexpected_managed_executable = true;
    }
    result.readable = !error;
    std::ranges::sort(result.extra_dlls);
    return result;
}

bool runtime_layout_matches(const fs::path& directory, const Manifest& manifest) {
    return inspect_runtime_layout(directory, &manifest).valid();
}

// Keep retired slots containing user DLLs in place. Do not copy/delete them or
// load them into a new signed release. Legacy slots without authenticated
// inventory conservatively retain every root DLL. Read errors retain the slot.
bool may_prune_retired_slot(const Options& options, const fs::path& slot,
                            std::string_view key, const Progress& progress) {
    try {
        const auto flags = GetFileAttributesW(slot.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES) return false;
        if (flags & FILE_ATTRIBUTE_REPARSE_POINT)
            throw std::runtime_error("Retired slot is linked to another folder");
        if (!(flags & FILE_ATTRIBUTE_DIRECTORY)) return true;
        std::optional<Manifest> manifest;
        try {
            const auto proof_path = slot / release_proof_name;
            if (fs::file_size(proof_path) > 64ull * 1024 * 1024)
                throw std::runtime_error("Retired release proof too large");
            const auto proof = Json::parse(read(proof_path));
            auto signed_manifest = read_manifest(proof.at("manifest").get<std::string>(), key);
            const auto channels = read_channels(proof.at("channels").get<std::string>(), key);
            if (std::ranges::any_of(channels, [&](const auto& channel) {
                return channel.second == signed_manifest.version;
            })) manifest = std::move(signed_manifest);
        } catch (const std::exception&) {
            // No usable old proof: preserve all root DLLs, not just presumed extras.
        }
        const auto layout = inspect_runtime_layout(slot, manifest ? &*manifest : nullptr);
        if (!layout.readable) throw std::runtime_error("Cannot enumerate retired slot");
        if (layout.extra_dlls.empty()) return true;
        const auto message = L"Retained old build " + slot.filename().wstring()
            + L" to preserve unverified DLLs. It uses disk space; you can remove it manually after backing up those DLLs."
              L" They are not loaded into the new release.";
        setup_log(options, utf8(message));
        if (options.headless) std::wcerr << message << L'\n';
        progress(message, -1);
        return false;
    } catch (const std::exception& error) {
        setup_log(options, "Retained old slot to avoid deleting user DLLs: " + std::string(error.what()));
        return false;
    }
}

// Keep the verified file open without write/delete sharing until CreateProcess.
// This assumes the install directory tree is stable (the existing installer lock
// coordinates our own updates). It is not a sandbox against another process
// concurrently moving/repointing ancestors or running as the same user.
VerifiedFileLock lock_verified_file(const fs::path& path, const File& file) {
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Cannot verify " + file.path + ". Run AimVal Repair.");
    VerifiedFileLock locked(handle, [](void* value) { CloseHandle(value); });
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
        throw std::runtime_error("Cannot verify " + file.path + ". Run AimVal Repair.");
    verify_file(path, file);
    return locked;
}

struct VerifiedRuntime {
    std::vector<VerifiedFileLock> handles;
    std::vector<fs::path> extra_dlls;
};

auto verify_runtime(const fs::path& directory, const Manifest& manifest, std::string_view required) {
    if (!signed_game_binary(manifest, required))
        throw std::runtime_error("The signed release is missing " + std::string(required) + ".");
    auto layout = inspect_runtime_layout(directory, &manifest);
    if (!layout.valid())
        throw std::runtime_error("Unexpected managed executable or unreadable installed game. Run AimVal Repair.");
    VerifiedRuntime verified;
    verified.extra_dlls = std::move(layout.extra_dlls);
    for (const auto& file : manifest.files) {
        if (runtime_binary(file.path)) verified.handles.push_back(lock_verified_file(directory / file.path, file));
    }
    return verified;
}

DWORD start(const fs::path& exe, const std::wstring& args, bool wait,
            const fs::path& content, const fs::path& log = {}, const Progress& progress = {},
            const UpdateControl* update = nullptr, bool validate_release_packs = false,
            const std::function<bool()>& recover_space = {}) {
    auto command = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION process{};
    const std::unique_ptr<void, decltype(&CloseHandle)> output(
        log.empty() ? nullptr : [&] {
            SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
            const auto handle = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                            &attributes, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                            nullptr);
            if (handle == INVALID_HANDLE_VALUE) {
                throw std::system_error(GetLastError(), std::system_category(),
                                        "Could not open the content import log");
            }
            return handle;
        }(), CloseHandle);
    if (output) {
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = output.get();
        startup.hStdError = output.get();
    }
    // Closing the job ends the importer with setup, even when setup crashes or is closed in Task Manager.
    const std::unique_ptr<void, decltype(&CloseHandle)> job(
        wait ? CreateJobObjectW(nullptr, nullptr) : nullptr, CloseHandle);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    BOOL created{};
    DWORD launch_error{};
    {
        // Play can start the installed game while the update worker starts its importer.
        static std::mutex launch_mutex;
        const std::scoped_lock lock(launch_mutex);
        if (!content.empty()) {
            SetEnvironmentVariableW(L"AIMVAL_UPSTREAM", (content / L"upstream").c_str());
            SetEnvironmentVariableW(L"AIMVAL_PACK_ROOT", (content / L"packs").c_str());
        }
        constexpr auto gate = L"AIMVAL_RELEASE_PACK_VALIDATION";
        std::wstring previous_gate;
        bool had_gate = false;
        if (validate_release_packs) {
            const auto length = GetEnvironmentVariableW(gate, nullptr, 0);
            if (length) {
                previous_gate.resize(length);
                const auto copied = GetEnvironmentVariableW(gate, previous_gate.data(), length);
                if (copied < length) {
                    previous_gate.resize(copied);
                    had_gate = true;
                }
            }
            if (!SetEnvironmentVariableW(gate, L"1"))
                throw std::system_error(GetLastError(), std::system_category(),
                                        "Could not enable release pack validation");
        }
        created = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, !!output,
                                 CREATE_NO_WINDOW | (job ? CREATE_SUSPENDED : 0), nullptr, exe.parent_path().c_str(),
                                 &startup, &process);
        if (!created) launch_error = GetLastError();
        if (validate_release_packs) {
            // Older importers ignore this environment key; unlike changing
            // command-line arguments it preserves rollback compatibility.
            SetEnvironmentVariableW(gate, had_gate ? previous_gate.c_str() : nullptr);
        }
    }
    if (!created) {
        throw std::system_error(launch_error, std::system_category(),
                                "Could not start " + utf8(exe.filename().wstring()));
    }
    if (job) {
        AssignProcessToJobObject(job.get(), process.hProcess);
        ResumeThread(process.hThread);
    }
    CloseHandle(process.hThread);
    DWORD result = process.dwProcessId;
    if (wait) {
        const std::unique_ptr<void, decltype(&CloseHandle)> handle(process.hProcess, CloseHandle);
        std::uintmax_t log_size = 0, observed_size = 0;
        const auto started = GetTickCount64();
        auto last_activity = started;
        PreparationProgress preparation;
        std::wstring displayed;
        while (WaitForSingleObject(handle.get(), update ? 250 : INFINITE) == WAIT_TIMEOUT) {
            std::error_code io;
            const auto size = fs::file_size(log, io);
            if (!io && size > observed_size) {
                observed_size = size;
                std::ifstream input(log, std::ios::binary);
                input.seekg(static_cast<std::streamoff>(log_size));
                for (std::string line; std::getline(input, line) && !input.eof(); ) {
                    preparation.read(line);
                    const auto offset = input.tellg();
                    if (offset >= 0) log_size = static_cast<std::uintmax_t>(offset);
                }
                last_activity = GetTickCount64();
            }
            auto label = preparation.text((GetTickCount64() - started) / 1000);
            if (label != displayed) {
                displayed = std::move(label);
                progress(displayed, preparation.percent);
            }
            if (update && (update->cancelled || GetTickCount64() - last_activity >= 30 * 60 * 1000)) {
                const bool cancelled = update->cancelled;
                if (TerminateProcess(handle.get(), ERROR_CANCELLED)) WaitForSingleObject(handle.get(), 5000);
                throw std::runtime_error(cancelled ? "Update cancelled." :
                    "Preparing game files stopped responding. Select Retry.");
            }
            if (recover_space) {
                try {
                    if (recover_space()) last_activity = GetTickCount64();
                } catch (...) {
                    if (TerminateProcess(handle.get(), ERROR_CANCELLED)) WaitForSingleObject(handle.get(), 5000);
                    throw;
                }
            }
        }
        if (!GetExitCodeProcess(handle.get(), &result) || result == STILL_ACTIVE) {
            throw std::runtime_error("Could not confirm that game file preparation finished. Select Retry.");
        }
    } else {
        CloseHandle(process.hProcess);
    }
    return result;
}

std::vector<fs::path> uncompressed_packs(const fs::path& root) {
    if (GetFileAttributesW(root.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return {};
    std::vector<fs::path> packs;
    std::error_code error;
    for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        const auto flags = GetFileAttributesW(it->path().c_str());
        if (flags & FILE_ATTRIBUTE_REPARSE_POINT) {
            it.disable_recursion_pending();
        } else if (!(flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_COMPRESSED)) &&
                   it->path().extension() == L".pack" && it->file_size(error) >= 4096 && !error) {
            // WOF files can report only the ordinary Archive attribute.
            BOOL external = FALSE;
            const auto shared_file = file_info(it->path());
            if (SUCCEEDED(WofIsExternalFile(it->path().c_str(), &external, nullptr, nullptr, nullptr)) &&
                !external && shared_file && shared_file->links == 1) packs.push_back(it->path());
        }
    }
    return packs;
}

// Windows reads LZX packs transparently. It owns the conversion of each completed file.
HRESULT compress_pack(const fs::path& path) {
    WOF_FILE_COMPRESSION_INFO info{FILE_PROVIDER_COMPRESSION_LZX, 0};
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    const std::unique_ptr<void, decltype(&CloseHandle)> file(handle, CloseHandle);
    BY_HANDLE_FILE_INFORMATION status{};
    if (!GetFileInformationByHandle(file.get(), &status) || status.nNumberOfLinks != 1 ||
        (status.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_COMPRESSED))) return S_FALSE;
    return WofSetFileDataLocation(file.get(), WOF_PROVIDER_FILE, &info, sizeof(info));
}

size_t compress_packs(const fs::path& root, const Progress& progress, const UpdatePause& pause,
                      size_t limit = SIZE_MAX) {
    const auto packs = uncompressed_packs(root);
    size_t compressed = 0;
    for (size_t i = 0; i < packs.size() && compressed < limit; ++i) {
        while (pause()) Sleep(250);
        if (progress) file_progress(progress, L"Saving disk space", i, packs.size());
        const auto result = compress_pack(packs[i]);
        if (result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)) break;
        if (result == S_OK) ++compressed;
    }
    return compressed;
}

bool tight_pack_space(const fs::path& root) {
    // Cover the observed 43.1 GB cold replay plus space needed to finish the install.
    constexpr std::uint64_t reserve = 48ull * 1024 * 1024 * 1024;
    std::error_code error;
    return fs::space(root, error).available < reserve || error;
}

void collect_packs(const fs::path& version, const fs::path& shared) {
    // Older importers write content beside the version instead of reading AIMVAL_PACK_ROOT.
    const auto local = version / L"content";
    if (!fs::is_directory(local)) return;
    for (const auto& entry : fs::recursive_directory_iterator(local)) {
        if (!entry.is_regular_file() || entry.path().extension() != L".pack") continue;
        const auto target = shared / entry.path().lexically_relative(local);
        fs::create_directories(target.parent_path());
        auto staged = target;
        staged += L".import";
        fs::copy_file(entry.path(), staged, fs::copy_options::overwrite_existing);
        replace_file(staged, target);
    }
}

void remove_partial_packs(const fs::path& root) {
    if (GetFileAttributesW(root.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return;
    std::error_code error;
    for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        const auto flags = GetFileAttributesW(it->path().c_str());
        if (flags & FILE_ATTRIBUTE_REPARSE_POINT) {
            it.disable_recursion_pending();
            continue;
        }
        if (flags & FILE_ATTRIBUTE_DIRECTORY) continue;
        const auto name = it->path().filename().wstring();
        const auto marker = name.rfind(L".pack.tmp-");
        if (marker == name.npos) continue;
        const auto suffix = name.substr(marker + 10);
        if (std::ranges::count(suffix, L'-') != 2 || suffix.find_first_not_of(L"0123456789-") != suffix.npos ||
            suffix.starts_with(L'-') || suffix.ends_with(L'-') || suffix.find(L"--") != suffix.npos) continue;
        const auto pid = suffix.substr(suffix.find(L'-') + 1);
        wchar_t* end_pid = nullptr;
        const auto owner = std::wcstoul(pid.c_str(), &end_pid, 10);
        if (!owner || *end_pid != L'-') continue;
        if (const auto process = OpenProcess(SYNCHRONIZE, FALSE, owner)) {
            const auto running = WaitForSingleObject(process, 0) != WAIT_OBJECT_0;
            CloseHandle(process);
            if (running) continue;
        } else if (GetLastError() != ERROR_INVALID_PARAMETER) continue;
        std::error_code ignored;
        fs::remove(it->path(), ignored);
    }
}
}

std::wstring disk_space_message(const fs::path& path, std::uint64_t required, std::uint64_t available) {
    return L"Not enough space on " + path.root_name().wstring() + L". Need " + size_text(required) +
           L", with " + size_text(available) + L" free.\nFree up disk space, then select Retry.";
}

Installed installed(const Options& options) {
    const auto path = options.root / L"current.json";
    if (!fs::exists(path)) return {};
    const auto json = Json::parse(read(path));
    Installed state{json.at("version"), json.at("slot"), json.at("content"),
                    json.value("notes", std::string{}), json.value("channel", std::string{})};
    if (!component(state.version) || !component(state.slot) || !component(state.content)) {
        throw std::runtime_error("Invalid current.json. Run AimVal Setup to repair the install.");
    }
    return state;
}

bool has_dev_access(const Options& options, bool require_available) {
    if (uses_fixture_access(options)) return options.fixture_dev_access();
    return !options.test && !verified_dev_session(false, require_available).empty();
}

bool UpdateControl::pause_for_valorant(bool headless) {
    if (cancelled) throw std::runtime_error("Update cancelled.");
    const std::scoped_lock lock(scan_mutex);
    if (override_wait) {
        waiting = false;
        return false;
    }
    const auto now = GetTickCount64();
    if (now >= next_scan) {
        const wchar_t* watched = coexistence_watch.empty() ?
            av::valorant_executable_name() : coexistence_watch.c_str();
        game_running = av::running_executable(watched);
        next_scan = now + 250;
    }
    waiting = game_running;
    if (headless && game_running) {
        if (!wait_started) {
            std::wcerr << update_wait_message << L"\nWaiting up to 30 seconds.\n";
            wait_started = now;
        }
        if (now - wait_started >= 30'000) {
            throw std::runtime_error("Update deferred. Close VALORANT and try again.");
        }
    } else {
        wait_started = 0;
    }
    return game_running;
}

bool can_reuse_install(const Options& options, const Installed& state, std::string_view verified_slot,
                       std::string_view verification_key) {
    std::error_code error;
    if (options.repair || verified_slot.empty() || state.slot != verified_slot ||
        state.channel != options.channel ||
        !fs::is_regular_file(options.root / L"versions" / state.slot / L"aimval.exe", error) ||
        !fs::is_regular_file(options.root / L"content" / state.content / L"ready.json", error)) return false;
    try {
        (void)installed_release_proof(options, state, verification_key);
        return true;
    } catch (const std::exception&) {
        return false; // Old installs need one verified update before offline Play.
    }
}

bool apply_release(const Options& requested, const Progress& progress, UpdateControl* control,
                   std::string_view verification_key) {
    auto options = requested;
    if (options.channel != "live" && options.channel != "dev")
        throw std::runtime_error("Invalid update channel.");
    std::string bearer;
    if (!fixture_server(options)) options.key.clear();
    if (options.channel == "dev") {
        if (uses_fixture_access(options)) {
            if (!has_dev_access(options)) deny_dev_access();
        } else {
            if (!options.test) bearer = verified_dev_session(false, true);
            if (bearer.empty()) deny_dev_access();
            options.server = dev_feed_url;
        }
    }
    UpdateControl headless;
    auto& update = control ? *control : headless;
    if (update.coexistence_watch.empty() && !options.coexistence_watch.empty()) {
        update.coexistence_watch = options.coexistence_watch;
    }
    struct ResetActivity {
        UpdateControl& update;
        ~ResetActivity() {
            update.waiting = false;
            update.shared_import = false;
        }
    } reset{update};
    const bool unattended = !control;
    const UpdatePause cancel_only = [&] {
        if (update.cancelled) throw std::runtime_error("Update cancelled.");
        return false;
    };
    const UpdatePause pause = [&] { return update.pause_for_valorant(unattended); };
    // Check the selected path before canonicalization follows junctions. Existing installs
    // can still be updated or removed after their parent folder has moved.
    std::error_code path_error;
    if (!fs::exists(options.root / L".aimval-install", path_error)) {
        for (auto path = options.root; path.has_relative_path(); path = path.parent_path()) {
            const auto flags = GetFileAttributesW(path.c_str());
            if (flags == INVALID_FILE_ATTRIBUTES) continue;
            if (!(flags & FILE_ATTRIBUTE_DIRECTORY))
                throw std::runtime_error("The install path contains a file. Choose a different folder.");
            if (flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE))
                throw std::runtime_error("Choose a local folder outside OneDrive and linked folders.");
        }
    }
    check_install_root(options.root);
    fs::create_directories(options.root, path_error);
    if (path_error) throw std::runtime_error("Cannot create the install folder (Windows error " +
        std::to_string(path_error.value()) + "). Choose a writable folder.");
    InstallLock lock(options.root);
    prepare_root(options.root);
    verified_files.open(options.root, options.repair);
    // A cancelled or failed update keeps the checks it finished.
    struct SaveVerified {
        ~SaveVerified() { verified_files.save(); }
    } save_verified;
    const auto old = installed(options);
    const auto versions = options.root / L"versions";
    fs::create_directories(versions);
    const auto old_dir = versions / old.slot;
    const bool checked = options.play && can_reuse_install(options, old, update.verified_slot, verification_key);
    const auto release = fetch(options, cancel_only, verification_key, progress, bearer, checked ? old.version : "");
    if (!release) {
        setup_log(options, "Already current " + old.version);
        return false;
    }
    update.verified_slot.clear();
    const auto& manifest = release->manifest;
    if (!component(manifest.version) || !manifest.launcher || !signed_game_binary(manifest, "aimval.exe") ||
        signed_game_binary(manifest, release_proof_name)) {
        throw std::runtime_error("The signed release is missing the launcher or game.");
    }

    auto slot = manifest.version;
    auto target = versions / slot;
    if (old.version == manifest.version && !old.slot.empty()) {
        slot = old.slot;
        target = old_dir;
    }
    const auto valid = [&] {
        if (!fs::is_regular_file(target / L"aimval.exe") || !runtime_layout_matches(target, manifest)) return false;
        std::size_t verified = 0;
        return std::ranges::all_of(manifest.files, [&](const File& file) {
            if (verified % 8 == 0) file_progress(progress, L"Checking the installed game", verified, manifest.files.size());
            ++verified;
            return matches(target / file.path, file);
        });
    };
    const bool incomplete = std::ranges::any_of(manifest.files, [&](const File& file) {
        std::error_code error;
        const auto path = target / file.path;
        return !fs::is_regular_file(path, error) || error ||
               fs::file_size(path, error) != file.size || error;
    });
    bool need_build = (options.repair || old.version != manifest.version ||
                             old.channel != options.channel || incomplete ||
                             !runtime_layout_matches(target, manifest) ||
                             !runtime_files_match(manifest, [&](const File& file) {
                                 return matches(target / file.path, file);
                             })) && !valid();
    const auto content = options.root / L"content" / manifest.upstream_commit;
    const auto ready = content / L"ready.json";
    constexpr auto pack_version_path = "data/pack-version.txt";
    // A previous attempt can leave files in this folder without making the content playable.
    const bool shared_content = old.content == manifest.upstream_commit || fs::exists(ready);
    Json inputs = Json::object();
    for (const auto& file : manifest.content) {
        inputs[file.path] = file.hash;
    }
    for (const auto& file : manifest.files) {
        if (file.path.starts_with("data/overrides/") || file.path == pack_version_path ||
            file.path == "aimval_import.exe" || file.path == "data/maps.json" ||
            file.path == "data/skins/registry.json" || file.path == "data/viewmodels.json") {
            inputs[file.path] = file.hash;
        }
    }
    // The client loads these images directly. Older ready files include them too.
    const auto discard_ui = [](Json& files) {
        if (!files.is_object()) return;
        for (auto it = files.begin(); it != files.end();) {
            if (it.key().starts_with("data/overrides/ui/") ||
                it.key().starts_with("data/overrides/aim-ui/collection/")) it = files.erase(it);
            else ++it;
        }
    };
    discard_ui(inputs);
    auto previous_inputs = fs::exists(ready) ? Json::parse(read(ready), nullptr, false) : Json{};
    discard_ui(previous_inputs);
    const bool need_content = options.repair || previous_inputs != inputs;
    // Do not run an unattended importer beside an unverified DLL. Prepare a clean
    // signed slot and preserve user DLLs from the retired slot before cleanup.
    if (need_content && !need_build && !inspect_runtime_layout(target, &manifest).extra_dlls.empty())
        need_build = true;
    const auto openvaim = options.openvaim.empty() || overlaps(options.openvaim, options.root)
        ? fs::path{} : options.openvaim;
    const auto upstream = content / L"upstream";
    SharedContent shared(content);
    // Current content is only rechecked where a shared file could have changed under us.
    std::vector<const File*> content_files;
    if (need_content) {
        for (const auto& file : manifest.content) content_files.push_back(&file);
    } else if (!openvaim.empty() || shared.exists) {
        content_files = shared.damaged(manifest.content, upstream, progress, update);
    }
    // A failed update can still launch the old client from the shared packs.
    const bool compress_import = inputs.contains(pack_version_path) &&
        (old.slot.empty() || fs::is_regular_file(old_dir / pack_version_path));

    const auto staging = versions / L".staging";
    std::vector<DownloadItem> items;
    items.reserve((need_build ? manifest.files.size() : 0) + content_files.size() + 1);
    if (need_build) {
        // A retained slot can still be serving a game started before a channel switch.
        for (unsigned suffix = 1; slot == old.slot || fs::exists(target); ++suffix) {
            slot = manifest.version + "-repair-" + std::to_string(suffix);
            target = versions / slot;
        }
        prepare_staging(staging, manifest.files);
        for (const auto& file : manifest.files) {
            items.push_back(DownloadItem{
                &file,
                staging / file.path,
                old.slot.empty() ? fs::path{} : old_dir / file.path,
                {},
            });
        }
    }

    for (const auto* file : content_files) {
        items.push_back(DownloadItem{
            file,
            upstream / file->path,
            old.content.empty() ? fs::path{} :
                options.root / L"content" / old.content / L"upstream" / file->path,
            manifest.upstream_commit,
            shared_content,
        });
        items.back().openvaim = openvaim_candidate(openvaim, *file);
    }

    const auto launcher = options.root / L"AimValLauncher.exe";
    const auto next = options.root / L"AimValLauncher.new.exe";
    const auto previous = options.root / L"AimValLauncher.old.exe";
    const bool self = executable() == launcher;
    const bool replace_launcher = !matches(launcher, *manifest.launcher);
    setup_log(options, (!items.empty() || replace_launcher || need_content || old.channel != options.channel
                        ? "Installing " : "Already current ") + manifest.version);
    if (replace_launcher) {
        items.push_back({&*manifest.launcher, next, {}, {}});
    }
    obtain_batch(options, items, progress, pause, update, unattended, shared, bearer);
    shared.save(upstream);
    update.waiting = false;
    cancel_only();

    if (need_content) {
        fs::create_directories(content / L"packs");
        const auto& import_dir = need_build ? staging : target;
        const auto importer = import_dir / L"aimval_import.exe";
        if (!signed_game_binary(manifest, "aimval_import.exe") || !fs::is_regular_file(importer)) {
            throw std::runtime_error("The signed release is missing aimval_import.exe.");
        }
        if (!options.test || !manifest.content.empty()) {
            const auto log = options.root / L"logs" / L"content-import.log";
            fs::create_directories(log.parent_path());
            // The importer exits between files and reuses the packs it already completed.
            for (;;) {
                std::optional<InstalledFilesLock> import_guard;
                if (shared_content || !need_build) {
                    import_guard.emplace(options);
                    lock_content(options, *import_guard, update, unattended, pause);
                } else {
                    while (pause()) Sleep(250);
                }
                update.shared_import = import_guard.has_value();
                remove_partial_packs(content / L"packs");
                progress(std::wstring(prepare_message), -1);
                const bool defer = !update.override_wait;
                std::wstring args = defer ? L"--all --defer-for-valorant" : L"--all";
                if (compress_import) args += L" --compress-packs";
                const auto packs = content / L"packs";
                ULONGLONG next_space_check = 0;
                const auto recover_space = [&] {
                    const auto now = GetTickCount64();
                    if (now < next_space_check) return false;
                    next_space_check = now + 2000;
                    if (!tight_pack_space(packs)) return false;
                    // The importer writes partial packs under temporary names and renames
                    // them only when complete. Only compress published .pack files.
                    const UpdatePause no_pause = [] { return false; };
                    return compress_packs(packs, {}, no_pause, 1) != 0;
                };
                const auto verified_runtime = verify_runtime(import_dir, manifest, "aimval_import.exe");
                const auto current_layout = inspect_runtime_layout(import_dir, &manifest);
                if (!current_layout.valid() || !verified_runtime.extra_dlls.empty() || !current_layout.extra_dlls.empty())
                    throw std::runtime_error("Unexpected unverified DLL or invalid runtime layout in content preparation. Run AimVal Repair.");
                const auto code = start(importer, args, true, content, log, progress, &update, true, recover_space);
                cancel_only();
                if (defer && code == av::valorant_import_deferred) {
                    update.shared_import = false;
                    continue;
                }
                if (code == 0) {
                    collect_packs(import_dir, content / L"packs");
                    if (tight_pack_space(packs)) compress_packs(packs, progress, pause);
                    if (!compress_import) inputs.erase(pack_version_path);
                    write(ready, inputs);
                    update.shared_import = false;
                    break;
                }
                std::istringstream output(read(log));
                std::string line;
                bool retry_for_space = false;
                while (std::getline(output, line)) {
                    if (line.starts_with("aimval_import: ")) {
                        const auto reclaim = [&] {
                            const auto before = fs::space(packs).available;
                            return compress_packs(packs, progress, pause) && fs::space(packs).available > before;
                        };
                        constexpr std::string_view disk = "AIMVAL_DISK_SPACE ";
                        if (const auto at = line.find(disk); at != line.npos) {
                            std::uint64_t needed{}, available{};
                            std::istringstream counts(line.substr(at + disk.size()));
                            if (counts >> needed >> available) {
                                if ((retry_for_space = reclaim())) break;
                                throw DiskSpaceError(content, needed, available);
                            }
                        }
                        if (line.find("os error 112") != line.npos) {
                            if ((retry_for_space = reclaim())) break;
                            const auto available = fs::space(content).available;
                            throw std::runtime_error(utf8(L"Not enough space on " + content.root_name().wstring() +
                                L". " + size_text(available) + L" free.\nFree up disk space, then select Retry."));
                        }
                        throw std::runtime_error(line);
                    }
                }
                if (retry_for_space) continue;
                setup_log(options, "Game file preparation exited with code " + std::to_string(code));
                throw std::runtime_error("Could not prepare the game files.\nSelect Retry or Copy logs for support.");
            }
        } else {
            write(ready, inputs);
        }
    }
    cancel_only();
    share_existing(options, openvaim, manifest.content, upstream, shared, progress, update, pause);
    shared.save(upstream);
    shared.log(options);
    cancel_only();
    if (options.channel == "dev" && !has_dev_access(options, true)) deny_dev_access();
    file_progress(progress, L"Finishing the update", 0, 3);
    if (need_build) install_directory(staging, target);

    const bool restart = replace_launcher && self;
    if (replace_launcher) {
        if (self) replace_file(launcher, previous);
        try {
            replace_file(next, launcher);
        } catch (...) {
            if (self) replace_file(previous, launcher);
            throw;
        }
    }

    file_progress(progress, L"Finishing the update", 1, 3);
    Json settings{{"channelPreference", options.channel}};
#ifdef AIMVAL_DISTRIBUTION_TEST
    settings["testBuild"] = AIMVAL_LOCAL_REVISION;
    if (options.test && fixture_server(options) && !options.key.empty()) settings["key"] = utf8(options.key);
#endif
    write(options.root / L"launcher.json", settings);
    const auto current = options.root / L"current.json";
    if (need_build || old.channel != options.channel || !fs::exists(target / L"version.json")) {
        write(target / L"version.json", {{"version", manifest.version}, {"channel", options.channel}});
    }
    bool can_prune;
    {
        InstalledFilesLock launch_guard(options);
        launch_guard.acquire();
        write(target / release_proof_name, {{"channels", release->channels}, {"manifest", release->envelope}});
        write(current, {{"version", manifest.version}, {"slot", slot}, {"channel", options.channel},
              {"content", manifest.upstream_commit}, {"notes", manifest.notes}});
        // After the switch Play can only start the slot we are keeping.
        can_prune = !installed_client_running(options);
    }
    try {
        // Notes are auxiliary: a cache write failure must not fail a verified update.
        const auto notes = options.root / L"notes";
        fs::create_directories(notes);
        write(notes / (manifest.version + ".json"),
              {{"version", manifest.version}, {"notes", manifest.notes}});
    } catch (const std::exception&) {
        // The version match against current.json still serves notes for the active build.
    }
    file_progress(progress, L"Finishing the update", 2, 3);
    // Prune only after committing the new slot. Interrupted updates keep their resume data.
    const auto prune = [](const fs::path& dir, const auto& stale) {
        std::error_code scan;
        for (fs::directory_iterator it(dir, scan), end; !scan && it != end; it.increment(scan)) {
            std::error_code error;
            const auto name = it->path().filename().wstring();
            if (stale(name)) fs::remove_all(it->path(), error);
        }
    };
    const auto hash_name = [](std::wstring_view name) {
        return (name.size() == 40 || name.size() == 64) &&
            name.find_first_not_of(L"0123456789abcdefABCDEF") == name.npos;
    };
    prune(options.root / L"downloads", [&](const std::wstring& name) {
        const auto dot = name.find(L'.');
        return hash_name(name.substr(0, dot)) && (dot == name.npos ||
            name.substr(dot) == L".partial" || name.substr(dot) == L".zst.partial" ||
            name.substr(dot) == L".bundle");
    });
    if (can_prune) {
        prune(versions, [&](const std::wstring& name) {
            if (name == L".staging") return true;
            return component(utf8(name)) && _wcsicmp(name.c_str(), wide(slot).c_str()) != 0 &&
                may_prune_retired_slot(options, versions / name, verification_key, progress);
        });
        prune(options.root / L"content", [&](const std::wstring& name) {
            return name.size() == 40 && hash_name(name) &&
                _wcsicmp(name.c_str(), wide(manifest.upstream_commit).c_str()) != 0;
        });
    }
    if (!restart && self) {
        std::error_code error;
        fs::remove(previous, error);
    }
    file_progress(progress, L"Update complete", 3, 3);
    update.verified_slot = slot;
    return restart;
}

VerifiedFileLock verify_installed_launcher(const Options& options, std::string_view verification_key) {
    const auto state = installed(options);
    if (state.channel != options.channel)
        throw std::runtime_error("Install the selected build before opening AimVal Launcher.");
    const auto manifest = installed_release_proof(options, state, verification_key);
    return lock_verified_file(options.root / L"AimValLauncher.exe", *manifest.launcher);
}

void play(const Options& options, std::string_view verification_key,
          const ConfirmUnverifiedDlls& confirm_extra_dlls) {
    InstalledFilesLock launch_guard(options);
    if (!launch_guard.acquire(250)) throw std::runtime_error(utf8(import_wait_message));
    const auto state = installed(options);
    if (state.slot.empty()) throw std::runtime_error("Install AimVal before pressing Play.");
    if (state.channel != options.channel)
        throw std::runtime_error("Install the selected build before pressing Play.");
    if (state.channel == "dev" && !has_dev_access(options, true)) deny_dev_access();
    std::wstring args;
    bool wait = options.test && options.headless;
    if (options.test) args = L"--smoke --monitor secondary --no-capture --frames 30";
#ifdef AIMVAL_DISTRIBUTION_TEST
    if (options.test && options.headless) {
        if (const auto* value = _wgetenv(L"AIMVAL_INSTALL_DUEL_ROLE"); value && *value) {
            const std::wstring_view role(value);
            const auto* lobby = _wgetenv(L"AIMVAL_LOBBY_URL");
            if ((role != L"host" && role != L"guest") || !lobby ||
                std::wstring_view(lobby).find_first_of(L" \\\"\t\r\n") != std::wstring_view::npos) {
                throw std::runtime_error("Invalid installed Duel smoke arguments.");
            }
            args = L"--monitor secondary --no-capture --fps-cap 60 --duel-smoke ";
            args += role;
            args += L" --lobby ";
            args += lobby;
            // The other launcher must acquire the same lock while this client runs.
            wait = false;
        }
    }
#endif
    if (!options.invite.empty()) {
        args += L" --join " + options.invite.substr(std::wstring_view(L"aimval://join/").size());
    }
    const auto content = options.root / L"content" / state.content;
    const auto directory = options.root / L"versions" / state.slot;
    const auto manifest = installed_release_proof(options, state, verification_key);
    const auto verified_runtime = [&] {
        try { return verify_runtime(directory, manifest, "aimval.exe"); }
        catch (const std::exception& error) {
            throw std::runtime_error("Installed game integrity check failed: " + std::string(error.what()) +
                "\nSelect Repair while online.");
        }
    }();
    if (!verified_runtime.extra_dlls.empty()) {
        std::vector<std::wstring> names;
        for (const auto& path : verified_runtime.extra_dlls) names.push_back(path.filename().wstring());
        const auto warning = unverified_dll_warning(names);
        if (confirm_extra_dlls) {
            if (!confirm_extra_dlls(warning)) {
                setup_log(options, "Play cancelled: unverified extra DLLs");
                return;
            }
        } else if (options.headless) {
            std::wcerr << L"WARNING: " << warning << L"Headless launch continuing with unverified extra DLLs.\n";
        } else {
            throw std::runtime_error("Unverified extra DLLs require a visible Play warning. Try Play from the launcher.");
        }
    }
    if (options.test && options.fixture_before_launch_layout_check) options.fixture_before_launch_layout_check();
    const auto current_layout = inspect_runtime_layout(directory, &manifest);
    if (!unchanged_runtime_layout(current_layout.valid(), verified_runtime.extra_dlls, current_layout.extra_dlls))
        throw std::runtime_error("Installed DLL list or runtime layout changed. Select Play again to review the warning.");
    const auto result = start(directory / L"aimval.exe", args, wait, content);
    if (!options.test) setup_log(options, "Started AimVal " + state.version +
        (verified_runtime.extra_dlls.empty() ? "" : " (not fully verified: unverified extra DLLs)"));
    if (wait && result != 0) {
        throw std::runtime_error("Game smoke run failed with exit " + std::to_string(result));
    }
    if (!options.test || !options.headless) {
        try {
            write(options.root / L"played.json", {{"version", state.version}, {"slot", state.slot},
                                                {"content", state.content}, {"channel", state.channel}});
        } catch (const std::exception&) {
            // Housekeeping must not turn a successful game launch into an error.
        }
    }
#ifdef AIMVAL_DISTRIBUTION_TEST
    if (options.headless) {
        Json played{{"version", state.version}, {"slot", state.slot}};
        if (!wait) played["pid"] = result;
        write(options.root / L"played.json", played);
    }
#endif
}

void save_pack_space(const Options& options, std::stop_token stop, const Progress& progress) {
    if (stop.stop_requested() || !SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)) return;
    struct RestorePriority {
        ~RestorePriority() { SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); }
    } restore;
    const auto state = installed(options);
    if (state.slot.empty()) return;
    const auto played_path = options.root / L"played.json";
    if (!fs::exists(played_path)) return;
    const auto played = Json::parse(read(played_path), nullptr, false);
    if (!played.is_object() || !played.contains("slot") || played["slot"] != state.slot ||
        !played.contains("content") || played["content"] != state.content ||
        !played.contains("channel") || played["channel"] != state.channel) return;
    const auto content = options.root / L"content" / state.content;
    if ((GetFileAttributesW(content.parent_path().c_str()) | GetFileAttributesW(content.c_str())) &
        FILE_ATTRIBUTE_REPARSE_POINT) return;
    InstalledFilesLock guard(options);
    const auto lock_when_idle = [&] {
        while (!stop.stop_requested()) {
            if (guard.acquire(250)) {
                const auto current = installed(options);
                if (current.slot != state.slot || current.content != state.content ||
                    current.channel != state.channel) return false;
                if (!installed_client_running(options) && !av::running_executable(
                        options.coexistence_watch.empty() ? av::valorant_executable_name() :
                                                           options.coexistence_watch.c_str()))
                    return !stop.stop_requested();
                guard.release();
            }
            Sleep(250);
        }
        return false;
    };
    if (!lock_when_idle()) return;
    guard.release();
    const auto packs = uncompressed_packs(content / L"packs");
    for (size_t i = 0; i < packs.size(); ++i) {
        if (!lock_when_idle()) return;
        const auto result = compress_pack(packs[i]);
        guard.release();
        if (result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)) return;
        if (progress) file_progress(progress, L"Saving disk space", i + 1, packs.size());
    }
}

std::string saved_notes(const Options& options, std::string_view version) {
    const auto state = installed(options);
    if (version.empty()) return state.notes;
    if (!component(std::string(version))) return {};
    const auto path = options.root / L"notes" / (std::string(version) + ".json");
    if (fs::exists(path)) {
        try {
            return Json::parse(read(path)).at("notes").get<std::string>();
        } catch (const std::exception&) {
            // Treat an unreadable cached note as missing, never as current notes.
        }
    }
    if (state.version == version) return state.notes;
    return {};
}

std::string launcher_request(const Options& options)
{
    return encode_launcher_request(utf8(options.invite), options.updates,
                                   options.notes_requested);
}

bool apply_launcher_request(std::string_view text, Options& options, bool* join)
{
    LauncherRequest request;
    if (!parse_launcher_request(text, request)) return false;
    if (request.join) {
        options.invite = std::wstring(request.invite.begin(), request.invite.end());
        if (join) *join = true;
    }
    if (request.notes) {
        options.updates = request.version;
        options.notes_requested = true;
    }
    return true;
}

std::wstring launcher_request_name(unsigned long long write_ticks, unsigned process_id,
                                   unsigned sequence)
{
    wchar_t ordered[32]{};
    std::swprintf(ordered, std::size(ordered), L"%020llu", write_ticks);
    return L".request-" + std::wstring(ordered) + L"-" + std::to_wstring(process_id) +
           L"-" + std::to_wstring(sequence) + L".txt";
}

bool notes_only_launch(const Options& options, bool setup)
{
    return !setup && options.notes_requested && options.capture.empty();
}

bool forward_launcher_request(const Options& options) {
    try {
        static std::atomic<unsigned> sequence{0};
        // An empty payload still forwards. The receiving window raises itself and changes no
        // state, so a second plain launch never opens a second window or runs apply_release.
        const auto text = launcher_request(options);
        FILETIME clock{};
        GetSystemTimeAsFileTime(&clock);
        const auto stamp = (static_cast<unsigned long long>(clock.dwHighDateTime) << 32) |
                           clock.dwLowDateTime;
        // A unique file per launch keeps two protocol requests from overwriting each other.
        const auto request = options.root /
            launcher_request_name(stamp, GetCurrentProcessId(), sequence.fetch_add(1));
        std::ofstream output(request, std::ios::binary | std::ios::trunc);
        output << text;
        output.close();
        if (!output) return false;
        const auto message = RegisterWindowMessageW(L"AimValLauncherRequest");
        for (int attempt = 0; attempt < 20; ++attempt) {
            const auto window = FindWindowW(L"AimValDistribution", nullptr);
            if (window && PostMessageW(window, message, 0, 0)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    } catch (const std::exception&) {
        // Fall through to a normal window rather than losing the request.
    }
    return false;
}

bool hand_off_launcher_request(const Options& options)
{
    // Headless channel work and uninstall keep running in their own process. Every other
    // duplicate launch, including a plain one with no invite or notes, hands off to the open
    // window instead of opening another window and checking for updates again.
    if (options.headless || options.uninstall) return false;
    return forward_launcher_request(options);
}
}
