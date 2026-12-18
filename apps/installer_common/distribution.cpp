#include "distribution.hpp"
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
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <iostream>
#include <vector>

namespace av::installer {
namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {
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
            throw std::runtime_error("Install folder is busy or read-only. Close other AimVal windows and retry.");
        }
    }
    ~InstallLock() { CloseHandle(handle); }
};

class InstalledFilesLock {
public:
    InstalledFilesLock()
        : handle(CreateMutexW(nullptr, FALSE, L"Local\\AimValInstalledFiles"), CloseHandle) {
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

void prepare_staging(const fs::path& staging, const std::vector<File>& files) {
    // Keep reusable files from an interrupted attempt without carrying files from a different build.
    std::map<fs::path, bool> expected;
    for (const auto& file : files) {
        const auto path = staging / file.path;
        expected.emplace(path, false);
        for (auto parent = path.parent_path(); parent != staging; parent = parent.parent_path()) {
            expected.emplace(parent, true);
        }
    }
    fs::create_directory(staging);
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

bool matches(const fs::path& path, const File& file, bool blob = false) {
    try {
        verify_file(path, file, blob);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

struct BatchProgress {
    const Progress& callback;
    std::atomic<std::uint64_t> expected{0};
    std::atomic<std::uint64_t> network_bytes{0};
    std::mutex mutex;
    std::uint64_t install_bytes{};
    std::chrono::steady_clock::time_point last_ui{};
    std::chrono::steady_clock::time_point speed_at{std::chrono::steady_clock::now()};
    std::uint64_t speed_bytes{0};
    double mb_per_sec{0.0};

    void emit(bool force = false) {
        std::wstring text;
        int percent = 100;
        {
            std::lock_guard lock(mutex);
            const auto now = std::chrono::steady_clock::now();
            if (!force && last_ui != std::chrono::steady_clock::time_point{} &&
                now - last_ui < std::chrono::milliseconds(120)) {
                return;
            }
            last_ui = now;
            const auto total_bytes = expected.load();
            const auto net = network_bytes.load(std::memory_order_relaxed);
            const auto done = std::min(net, total_bytes);
            const double elapsed = std::chrono::duration<double>(now - speed_at).count();
            if (elapsed >= 0.4) {
                const double instant = static_cast<double>(net - speed_bytes) / (1024.0 * 1024.0) / elapsed;
                mb_per_sec = instant;
                speed_at = now;
                speed_bytes = net;
            }
            percent = total_bytes ? static_cast<int>(std::min<std::uint64_t>(100, (done * 100) / total_bytes)) : 100;
            wchar_t buffer[200]{};
            if (done >= total_bytes) {
                text = L"Verifying files";
            } else {
                const auto size = [](std::uint64_t bytes) {
                    wchar_t value[48]{};
                    if (bytes < 1024) std::swprintf(value, std::size(value), L"%llu B", bytes);
                    else {
                        const bool large = bytes >= (1ull << 30);
                        const bool small = bytes < (1ull << 20);
                        const double unit = large ? 1073741824.0 : small ? 1024.0 : 1048576.0;
                        std::swprintf(value, std::size(value), L"%.2f %ls", bytes / unit,
                                      large ? L"GiB" : small ? L"KiB" : L"MiB");
                    }
                    return std::wstring(value);
                };
                std::swprintf(buffer, std::size(buffer),
                    L"Downloading AimVal %d%%    %ls of %ls\n%ls/s    %ls to install",
                    percent, size(done).c_str(), size(total_bytes).c_str(),
                    size(static_cast<std::uint64_t>(mb_per_sec * 1048576.0)).c_str(),
                    size(install_bytes).c_str());
                text = buffer;
            }
            callback(text, percent);
        }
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
};

void obtain_one(const Options& options, DownloadSession& session, const DownloadItem& item,
                BatchProgress& batch, const std::atomic<bool>& cancel, const UpdatePause& pause,
                UpdateControl& update, bool headless) {
    const auto& file = *item.file;
    const bool blob = !item.commit.empty();
    // A cancelled update can leave a hard link into the active slot. Never overwrite it.
    if (!blob) fs::remove(item.target);
    // A rename or hard link preserves the verified bytes. Copies need a new hash check.
    const auto install_copy = [&](const fs::path& source, bool move = false) {
        std::optional<InstalledFilesLock> lock;
        if (item.shared_content) {
            lock.emplace();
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
            if (!matches(partial, file, blob)) {
                fs::remove(partial);
                throw std::runtime_error("Hash mismatch for " + file.path + ". Retry the download.");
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
                session.download(address, blob ? L"" : options.key, into,
                                 [&](std::uint64_t written, std::uint64_t delta) {
                                     // A server may ignore Range, or a failed packed request may fall back to raw.
                                     const auto left = wire_size - std::min(wire_size, written);
                                     if (left + delta != remaining) {
                                         batch.expected.fetch_add(left + delta - remaining);
                                     }
                                     remaining = left;
                                     batch.network_bytes.fetch_add(delta, std::memory_order_relaxed);
                                     batch.emit();
                                 },
                                 &cancel, pause);
            };
            bool unpacked = false;
            if (!blob && file.packed_size != 0) {
                // The signed manifest says the server also hosts a zstd copy. Any trouble with it
                // falls back to the raw blob, which every launcher can read.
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
                    unpack_zstd(packed, partial, file.size);
                    fs::remove(packed);
                    unpacked = matches(partial, file, blob);
                } catch (const HttpAccessDenied&) {
                    throw;
                } catch (const std::exception&) {
                    if (cancel.load(std::memory_order_relaxed) || update.cancelled) throw;
                }
                if (!unpacked) {
                    std::error_code ignored;
                    fs::remove(packed, ignored);
                    fs::remove(partial, ignored);
                }
            }
            if (!unpacked) fetch(url, partial, file.size);
            // An unpacked copy was hashed right after unpacking; hashing it again only stalls.
            if (!unpacked && !matches(partial, file, blob)) {
                fs::remove(partial);
                throw std::runtime_error("Hash mismatch for " + file.path + ". Retry the download.");
            }
        }
        replace_file(partial, complete);
    }
    if (!install_copy(complete, item.take_cache)) verify_file(item.target, file, blob);
    batch.emit();
}

// A bundle is optional. Older servers and interrupted transfers can use the individual files.
bool obtain_bundle(const Options& options, DownloadSession& session,
                   const std::vector<DownloadItem*>& group, BatchProgress& batch,
                   const std::atomic<bool>& cancel, const UpdatePause& pause, UpdateControl& update) {
    const auto& digest = group.front()->file->bundle;
    const auto path = options.root / L"downloads" / (digest + ".bundle");
    fs::remove(path);
    std::uint64_t received = 0;
    try {
        session.download(options.server + L"blobs/" + wide(digest), options.key, path,
            [&](std::uint64_t, std::uint64_t delta) {
                received += delta;
                batch.network_bytes += delta;
                batch.emit();
            }, &cancel, pause);
        std::uint64_t size = 0;
        for (const auto* item : group) size += item->file->size;
        if (received != size || sha256(path) != digest) throw std::runtime_error("Invalid bundle");
    } catch (const HttpAccessDenied&) {
        throw;
    } catch (const std::exception&) {
        if (cancel || update.cancelled) throw;
        batch.expected += received;
        std::error_code ignored;
        fs::remove(path, ignored);
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    std::vector<char> buffer;
    for (const auto* item : group) {
        if (cancel || update.cancelled) throw std::runtime_error("Update cancelled.");
        buffer.resize(static_cast<std::size_t>(item->file->size));
        if (!input.read(buffer.data(), buffer.size())) throw std::runtime_error("Incomplete bundle");
        // Staging may still be hard linked to the currently playable slot.
        fs::remove(item->target);
        std::ofstream output(item->target, std::ios::binary);
        output.write(buffer.data(), buffer.size());
        output.close();
        if (!output) throw std::runtime_error("Cannot install " + item->file->path);
        verify_file(item->target, *item->file);
    }
    input.close();
    fs::remove(path);
    return true;
}

void obtain_batch(const Options& options, std::vector<DownloadItem>& items,
                  const Progress& progress, const UpdatePause& pause,
                  UpdateControl& update, bool headless) {
    if (items.empty()) return;
    progress(L"Verifying files", -1);
    const auto cache = options.root / L"downloads";
    fs::create_directories(cache);
    std::map<std::string_view, std::vector<DownloadItem*>> by_hash;
    std::map<std::string_view, std::vector<DownloadItem*>> bundles;
    for (auto& item : items) {
        fs::create_directories(item.target.parent_path());
        by_hash[item.file->hash].push_back(&item);
        if (!item.file->bundle.empty()) bundles[item.file->bundle].push_back(&item);
    }
    std::vector<const std::vector<DownloadItem*>*> groups;
    groups.reserve(by_hash.size());
    std::uint64_t total = 0, install_bytes = 0;
    for (auto& [hash, group] : by_hash) {
        if (update.cancelled) throw std::runtime_error("Update cancelled.");
        const auto& file = *group.front()->file;
        const bool blob = !group.front()->commit.empty();
        fs::path source;
        std::erase_if(group, [&](const DownloadItem* item) {
            if (matches(item->target, file, blob)) {
                source = item->target;
                return true;
            }
            if (source.empty() && !item->reuse.empty() && item->reuse != item->target &&
                matches(item->reuse, file, blob)) source = item->reuse;
            return false;
        });
        if (group.empty()) {
            std::error_code ignored;
            fs::remove(cache / hash, ignored);
            continue;
        }
        groups.push_back(&group);
        for (auto* item : group) item->reuse = source;
        if (!source.empty()) continue;

        install_bytes += file.size;
        const auto complete = cache / file.hash;
        const auto partial = cache / (file.hash + ".partial");
        if (matches(complete, file, blob)) continue;
        if (matches(partial, file, blob)) {
            replace_file(partial, complete);
            continue;
        }
        if (blob && !options.mirror.empty()) continue;
        const bool packed = !blob && file.packed_size != 0;
        const auto size = packed ? file.packed_size : file.size;
        std::error_code error;
        const auto offset = fs::file_size(packed ? cache / (file.hash + ".zst.partial") : partial, error);
        const auto remaining = !error && (offset < size || (packed && offset == size)) ? size - offset : size;
        group.front()->remaining = remaining;
        total += remaining;
    }
    // Keep delta updates small. One cached, duplicated or partially downloaded member
    // makes the whole bundle ineligible.
    for (auto& [digest, members] : bundles) {
        if (members.size() < 2 || !std::ranges::all_of(members, [&](const auto* item) {
            return item->remaining && item->remaining == item->file->size &&
                item->remaining <= 262144 && by_hash.at(item->file->hash).size() == 1;
        })) continue;
        for (const auto* member : members) by_hash.at(member->file->hash).clear();
        groups.push_back(&members);
    }
    std::erase_if(groups, [](const auto* group) { return group->empty(); });
    std::ranges::sort(groups, std::greater{}, [](const auto* group) {
        std::uint64_t bytes = 0;
        for (const auto* item : *group) bytes += item->remaining;
        return bytes;
    });
    BatchProgress batch{progress, total};
    batch.install_bytes = install_bytes;
    batch.emit(true);
    const std::size_t workers = std::min<std::size_t>(8, groups.size());
    std::atomic<std::size_t> next{0};
    std::atomic<bool> cancel{false};
    std::mutex error_mutex;
    std::exception_ptr first_error;

    std::atomic<std::size_t> active{workers};
    auto run = [&] {
        struct Leave {
            std::atomic<std::size_t>& count;
            ~Leave() { count.fetch_sub(1, std::memory_order_release); }
        } leave{active};
        try {
            DownloadSession session;
            for (;;) {
                if (cancel.load(std::memory_order_relaxed)) break;
                const auto index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= groups.size()) break;
                const auto& group = *groups[index];
                const bool bundled = group.size() > 1 && group[0]->file->hash != group[1]->file->hash;
                session.background = update.override_wait.load();
                if (bundled && obtain_bundle(options, session, group, batch, cancel, pause, update)) continue;
                for (const auto* item : group) {
                    if (cancel.load(std::memory_order_relaxed)) return;
                    try {
                        if (update.cancelled) throw std::runtime_error("Update cancelled.");
                        session.background = update.override_wait.load();
                        auto current = *item;
                        current.take_cache = bundled || item == group.back();
                        obtain_one(options, session, current, batch, cancel, pause, update, headless);
                    } catch (const HttpAccessDenied&) {
                        throw;
                    } catch (const std::exception& error) {
                        throw std::runtime_error(item->file->path + ": " + error.what());
                    }
                }
                std::error_code ignored;
                fs::remove(options.root / L"downloads" / group.front()->file->hash, ignored);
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
    // Workers report only when bytes arrive. Unpacking and hashing a large file is silent, so
    // this thread refreshes the line and lets the speed fall instead of freezing, then jumping.
    while (active.load(std::memory_order_acquire) > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        batch.emit();
    }
    for (auto& thread : threads) thread.join();
    batch.emit(true);
    if (first_error) std::rethrow_exception(first_error);
}

Manifest fetch(const Options& options, const UpdatePause& pause, std::string_view key) {
    const auto partial = options.root / L"manifest.partial";
    const auto get = [&](std::wstring_view name) {
        fs::remove(partial);
        DownloadSession session;
        session.download(options.server + std::wstring(name), options.key, partial, {}, nullptr,
                         pause);
        auto bytes = read(partial);
        fs::remove(partial);
        return bytes;
    };
    for (int attempt = 0; attempt != 3; ++attempt) {
        const auto channels = read_channels(get(L"channels.json"), key);
        const auto version = channels.find(options.channel);
        if (version == channels.end()) {
            throw std::runtime_error("This channel has no published build. Select another channel.");
        }
        auto manifest = read_manifest(get(wide(options.channel) + L"/manifest.json"), key);
        if (manifest.version == version->second) return manifest;
    }
    throw std::runtime_error("The channel is being published. Retry in a moment.");
}

DWORD start(const fs::path& exe, const std::wstring& args, bool wait,
            const fs::path& content, const fs::path& log = {}) {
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
        created = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, !!output,
                                 CREATE_NO_WINDOW, nullptr, exe.parent_path().c_str(),
                                 &startup, &process);
        if (!created) launch_error = GetLastError();
    }
    if (!created) {
        throw std::system_error(launch_error, std::system_category(),
                                "Could not start " + utf8(exe.filename().wstring()));
    }
    CloseHandle(process.hThread);
    DWORD result = process.dwProcessId;
    if (wait) {
        WaitForSingleObject(process.hProcess, INFINITE);
        GetExitCodeProcess(process.hProcess, &result);
    }
    CloseHandle(process.hProcess);
    return result;
}

// Windows reads LZX packs transparently. Locked files and unsupported volumes stay playable.
void compress_packs(const fs::path& root, const Progress& progress, const UpdatePause& pause) {
    if (GetFileAttributesW(root.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return;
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
            if (SUCCEEDED(WofIsExternalFile(it->path().c_str(), &external, nullptr, nullptr, nullptr)) &&
                !external) packs.push_back(it->path());
        }
    }
    WOF_FILE_COMPRESSION_INFO info{FILE_PROVIDER_COMPRESSION_LZX, 0};
    for (size_t i = 0; i < packs.size(); ++i) {
        while (pause()) Sleep(250);
        progress(L"Compressing game files", static_cast<int>(100 * i / packs.size()));
        const auto file = CreateFileW(packs[i].c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) continue;
        const auto result = WofSetFileDataLocation(file, WOF_PROVIDER_FILE, &info, sizeof(info));
        CloseHandle(file);
        if (result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)) break;
    }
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
}

Installed installed(const Options& options) {
    const auto path = options.root / L"current.json";
    if (!fs::exists(path)) return {};
    const auto json = Json::parse(read(path));
    Installed state{json.at("version"), json.at("slot"), json.at("content"),
                    json.value("notes", std::string{})};
    if (!component(state.version) || !component(state.slot) || !component(state.content)) {
        throw std::runtime_error("Invalid current.json. Run AimVal Setup to repair the install.");
    }
    return state;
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

bool apply_release(const Options& options, const Progress& progress, UpdateControl* control,
                   std::string_view verification_key) {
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
    check_install_root(options.root);
    fs::create_directories(options.root);
    InstallLock lock(options.root);
    prepare_root(options.root);
    const auto old = installed(options);
    const auto versions = options.root / L"versions";
    fs::create_directories(versions);
    const auto old_dir = versions / old.slot;
    progress(L"Checking for updates", -1);
    const auto manifest = fetch(options, cancel_only, verification_key);
    if (!component(manifest.version) || !manifest.launcher || !std::ranges::any_of(manifest.files,
        [](const File& file) { return file.path == "aimval.exe"; })) {
        throw std::runtime_error("The signed release is missing the launcher or game.");
    }

    auto slot = manifest.version;
    auto target = versions / slot;
    if (old.version == manifest.version && !old.slot.empty()) {
        slot = old.slot;
        target = old_dir;
    }
    const auto valid = [&] {
        if (!fs::is_regular_file(target / L"aimval.exe")) return false;
        return std::ranges::all_of(manifest.files, [&](const File& file) {
            return matches(target / file.path, file);
        });
    };
    const bool incomplete = std::ranges::any_of(manifest.files, [&](const File& file) {
        std::error_code error;
        const auto path = target / file.path;
        return !fs::is_regular_file(path, error) || error ||
               fs::file_size(path, error) != file.size || error;
    });
    const bool need_build = (options.repair || old.version != manifest.version || incomplete) && !valid();
    const auto content = options.root / L"content" / manifest.upstream_commit;
    const auto ready = content / L"ready.json";
    // A previous attempt can leave files in this folder without making the content playable.
    const bool shared_content = old.content == manifest.upstream_commit || fs::exists(ready);
    Json inputs = Json::object();
    for (const auto& file : manifest.content) {
        inputs[file.path] = file.hash;
    }
    for (const auto& file : manifest.files) {
        if (file.path.starts_with("data/overrides/") ||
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

    const auto staging = versions / L".staging";
    std::vector<DownloadItem> items;
    items.reserve((need_build ? manifest.files.size() : 0) + (need_content ? manifest.content.size() : 0) + 1);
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

    if (need_content) {
        for (const auto& file : manifest.content) {
            items.push_back(DownloadItem{
                &file,
                content / L"upstream" / file.path,
                old.content.empty() ? fs::path{} :
                    options.root / L"content" / old.content / L"upstream" / file.path,
                manifest.upstream_commit,
                shared_content,
            });
        }
    }

    const auto launcher = options.root / L"AimValLauncher.exe";
    const auto next = options.root / L"AimValLauncher.new.exe";
    const auto previous = options.root / L"AimValLauncher.old.exe";
    const bool self = executable() == launcher;
    const bool replace_launcher = !matches(launcher, *manifest.launcher);
    if (replace_launcher) {
        items.push_back({&*manifest.launcher, next, {}, {}});
    }
    obtain_batch(options, items, progress, pause, update, unattended);
    update.waiting = false;
    cancel_only();

    if (need_content) {
        fs::create_directories(content / L"packs");
        const auto& import_dir = need_build ? staging : target;
        const auto importer = import_dir / L"aimval_import.exe";
        if (!fs::is_regular_file(importer)) {
            throw std::runtime_error("The signed release is missing aimval_import.exe.");
        }
        if (!options.test || !manifest.content.empty()) {
            const auto log = options.root / L"logs" / L"content-import.log";
            fs::create_directories(log.parent_path());
            // The importer exits between files and reuses the packs it already completed.
            for (;;) {
                std::optional<InstalledFilesLock> import_guard;
                if (shared_content || !need_build) {
                    import_guard.emplace();
                    lock_content(options, *import_guard, update, unattended, pause);
                } else {
                    while (pause()) Sleep(250);
                }
                update.shared_import = import_guard.has_value();
                progress(L"Importing content", -1);
                const bool defer = !update.override_wait;
                const auto code = start(importer,
                    defer ? L"--all --defer-for-valorant" : L"--all",
                    true, content, log);
                cancel_only();
                if (defer && code == av::valorant_import_deferred) {
                    update.shared_import = false;
                    continue;
                }
                if (code == 0) {
                    collect_packs(import_dir, content / L"packs");
                    compress_packs(content / L"packs", progress, pause);
                    write(ready, inputs);
                    update.shared_import = false;
                    break;
                }
                std::istringstream output(read(log));
                std::string line;
                while (std::getline(output, line)) {
                    if (line.starts_with("aimval_import: ")) {
                        throw std::runtime_error(line);
                    }
                }
                throw std::runtime_error("Content import exited with code " +
                    std::to_string(code) + ". See logs/content-import.log.");
            }
        } else {
            write(ready, inputs);
        }
    } else {
        // A self-update can restart into an already current slot with uncompressed packs.
        InstalledFilesLock guard;
        guard.acquire();
        if (!installed_client_running(options)) {
            update.shared_import = true;
            compress_packs(content / L"packs", progress, pause);
            update.shared_import = false;
        }
    }
    cancel_only();
    progress(L"Installing update", -1);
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

    Json settings{{"channel", options.channel}, {"key", utf8(options.key)}};
#ifdef AIMVAL_DISTRIBUTION_TEST
    settings["testBuild"] = AIMVAL_LOCAL_REVISION;
#endif
    write(options.root / L"launcher.json", settings);
    const auto current = options.root / L"current.json";
    if (need_build || !fs::exists(target / L"version.json")) {
        write(target / L"version.json", {{"version", manifest.version}});
    }
    bool can_prune;
    {
        InstalledFilesLock launch_guard;
        launch_guard.acquire();
        write(current, {{"version", manifest.version}, {"slot", slot},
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
            return name == L".staging" || (component(utf8(name)) && _wcsicmp(name.c_str(), wide(slot).c_str()) != 0);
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
    return restart;
}

void play(const Options& options) {
    InstalledFilesLock launch_guard;
    if (!launch_guard.acquire(250)) throw std::runtime_error(utf8(import_wait_message));
    const auto state = installed(options);
    if (state.slot.empty()) throw std::runtime_error("Install AimVal before pressing Play.");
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
    const auto result = start(options.root / L"versions" / state.slot / L"aimval.exe",
                              args, wait, content);
    if (wait && result != 0) {
        throw std::runtime_error("Game smoke run failed with exit " + std::to_string(result));
    }
#ifdef AIMVAL_DISTRIBUTION_TEST
    if (options.headless) {
        Json played{{"version", state.version}, {"slot", state.slot}};
        if (!wait) played["pid"] = result;
        write(options.root / L"played.json", played);
    }
#endif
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
