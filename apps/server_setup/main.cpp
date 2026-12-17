// AimVal Server: installs the Windows Duels server from the signed Live or Dev feed, runs its
// manager and installs newer builds of that channel when the server has no players.
// --channel live|dev switches an install; the choice is kept in channel.json.
#include "distribution.hpp"
#include "installer.hpp"

#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace av::installer;

namespace {
constexpr auto self_name = L"AimValServer.exe";
// main.mjs exits with these after an update request: 76 when the game was running.
constexpr DWORD update_idle = 75;
constexpr DWORD update_resume = 76;

struct Settings {
    fs::path root;
    std::wstring server = L"https://bambooz.dev/aimval/";
    std::chrono::seconds interval{120};
    bool once = false;
    bool after_update = false;
    bool resume = false;
    bool no_shortcuts = false;
    bool no_launch = false;
    bool no_browser = false;
    // "live" or "dev". Empty until --channel, channel.json or the setup prompt picks one.
    std::string channel;
    // Arguments a restarted launcher keeps: root, feed, channel and check interval.
    std::wstring keep;
};

std::string channel_label(const std::string& channel) { return channel == "dev" ? "Dev" : "Live"; }

std::optional<std::string> channel_name(std::wstring value) {
    for (auto& c : value) c = static_cast<wchar_t>(towlower(c));
    if (value == L"live" || value == L"1") return "live";
    if (value == L"dev" || value == L"2") return "dev";
    return std::nullopt;
}

std::mutex print_mutex;
void say(const std::string& line) {
    const std::scoped_lock lock(print_mutex);
    std::cout << "[AimVal Server] " << line << std::endl;
}

std::string read_all(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + utf8(path.wstring()));
    std::ostringstream out;
    out << input.rdbuf();
    return out.str();
}

void write_all(const fs::path& path, std::string_view bytes) {
    auto staged = path;
    staged += L".tmp";
    {
        std::ofstream output(staged, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output) throw std::runtime_error("Cannot write " + utf8(path.wstring()));
    }
    replace_file(staged, path);
}

fs::path local_app_data() {
    PWSTR raw{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw))) {
        throw std::runtime_error("Cannot locate the local app data folder.");
    }
    fs::path value = raw;
    CoTaskMemFree(raw);
    return value;
}

Settings parse(int argc, wchar_t** argv) {
    Settings settings;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg = argv[i];
        const auto next = [&] {
            if (i + 1 >= argc) throw std::runtime_error("Missing value for " + utf8(arg));
            return std::wstring(argv[++i]);
        };
        const auto keep = [&](const std::wstring& value) {
            settings.keep += L" " + std::wstring(arg) + L" \"" + value + L"\"";
            return value;
        };
        if (arg == L"--root") settings.root = keep(next());
        else if (arg == L"--server") settings.server = keep(next());
        else if (arg == L"--interval") settings.interval = std::chrono::seconds(std::stoi(keep(next())));
        else if (arg == L"--once") settings.once = true;
        else if (arg == L"--after-update") settings.after_update = true;
        else if (arg == L"--start") settings.resume = true;
        else if (arg == L"--no-shortcuts") settings.no_shortcuts = true;
        else if (arg == L"--no-launch") settings.no_launch = true;
        else if (arg == L"--no-browser") settings.no_browser = true;
        else if (arg == L"--channel") {
            const auto name = channel_name(keep(next()));
            if (!name) throw std::runtime_error("--channel takes live or dev");
            settings.channel = *name;
        }
        else throw std::runtime_error("Unknown argument " + utf8(arg));
    }
    if (!settings.server.ends_with(L'/')) settings.server += L'/';
    if (settings.root.empty()) {
        const auto self = executable();
        settings.root = fs::exists(self.parent_path() / L"current.json") ||
                fs::exists(self.parent_path() / L"dev-access.json")
            ? self.parent_path() : local_app_data() / L"AimVal Server";
    }
    return settings;
}

// The saved channel. Installs from before the channel choice only had Dev.
std::string saved_channel(const fs::path& root) {
    const auto path = root / L"channel.json";
    if (fs::exists(path)) {
        std::ifstream input(path, std::ios::binary);
        const auto json = Json::parse(input, nullptr, false);
        if (json.is_object() && json.contains("channel") && json["channel"].is_string()) {
            if (const auto name = channel_name(wide(json["channel"].get<std::string>()))) return *name;
        }
    }
    return fs::exists(root / L"dev-access.json") ? "dev" : "";
}

void save_channel(const fs::path& root, const std::string& channel) {
    if (saved_channel(root) == channel && fs::exists(root / L"channel.json")) return;
    write_all(root / L"channel.json", Json{{"channel", channel}}.dump());
}

std::optional<std::string> current_version(const fs::path& root) {
    const auto path = root / L"current.json";
    if (!fs::exists(path)) return std::nullopt;
    const auto json = Json::parse(read_all(path));
    auto version = json.at("version").get<std::string>();
    if (version.empty() || version.find_first_of("/\\") != version.npos || version.find("..") != version.npos) {
        throw std::runtime_error("Invalid current.json");
    }
    return version;
}

class Feed {
public:
    explicit Feed(const Settings& settings) : settings_(settings) {}

    std::wstring access() const { return load_dev_access_code(settings_.root); }

    Manifest fetch() {
        const auto partial = settings_.root / L"manifest.partial";
        const auto get = [&](std::wstring_view name, bool gated) {
            fs::remove(partial);
            session_.download(settings_.server + std::wstring(name), {}, partial, {}, nullptr, {},
                              gated ? std::wstring_view(code_) : std::wstring_view{});
            auto bytes = read_all(partial);
            fs::remove(partial);
            return bytes;
        };
        const auto& channel = settings_.channel;
        const bool gated = channel == "dev";
        code_ = gated ? access() : std::wstring{};
        const auto label = channel_label(channel);
        for (int attempt = 0; attempt != 3; ++attempt) {
            const auto channels = read_channels(get(L"channels.json", false));
            const auto published = channels.find(channel);
            if (published == channels.end()) throw std::runtime_error(label + " has no published build.");
            std::string bytes;
            try {
                bytes = get(wide(channel) + L"/server.json", gated);
            } catch (const HttpAccessDenied&) {
                throw;
            } catch (const std::runtime_error& error) {
                // Live releases from before the server package have no live/server.json.
                if (std::string_view(error.what()) == "Download HTTP status 404") {
                    throw std::runtime_error(label + " has no Windows server yet. Try the Dev channel.");
                }
                throw;
            }
            auto manifest = read_server_manifest(bytes);
            if (manifest.version == published->second) return manifest;
            Sleep(2000);
        }
        throw std::runtime_error(label + " is being published. Retrying later.");
    }

    // Downloads one verified file to target, copying it from reuse when the hash matches.
    void obtain(const File& file, const fs::path& target, const fs::path& reuse) {
        fs::create_directories(target.parent_path());
        if (!reuse.empty() && fs::is_regular_file(reuse) && fs::file_size(reuse) == file.size &&
            sha256(reuse) == file.hash) {
            fs::copy_file(reuse, target, fs::copy_options::overwrite_existing);
            return;
        }
        const auto downloads = settings_.root / L"downloads";
        fs::create_directories(downloads);
        const auto partial = downloads / wide(file.hash + ".partial");
        fs::remove(partial);
        if (file.packed_size) {
            try {
                session_.download(settings_.server + L"blobs/" + wide(file.hash) + L".zst", {},
                                  partial, {});
                if (fs::file_size(partial) != file.packed_size) throw std::runtime_error("Packed size mismatch");
                unpack_zstd(partial, target, file.size);
                fs::remove(partial);
                verify_file(target, file);
                return;
            } catch (const std::exception&) {
                std::error_code ignored;
                fs::remove(partial, ignored);
                fs::remove(target, ignored);
            }
        }
        session_.download(settings_.server + L"blobs/" + wide(file.hash), {}, partial, {});
        verify_file(partial, file);
        fs::rename(partial, target);
    }

private:
    const Settings& settings_;
    DownloadSession session_;
    std::wstring code_;
};

// Stages manifest into versions/<version> and AimValServer.new.exe. Returns true when the
// launcher changed. Leaves current.json alone.
bool stage(Feed& feed, const Settings& settings, const Manifest& manifest,
           const std::optional<std::string>& old) {
    const auto versions = settings.root / L"versions";
    const auto target = versions / wide(manifest.version);
    const auto old_dir = old ? versions / wide(*old) : fs::path{};
    const auto complete = [&] {
        for (const auto& file : manifest.files) {
            const auto path = target / file.path;
            if (!fs::is_regular_file(path) || fs::file_size(path) != file.size) return false;
        }
        return fs::exists(target / L"version.json");
    };
    if (!complete()) {
        const auto staging = versions / L".staging";
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        fs::create_directories(staging);
        std::uint64_t total = 0, done = 0;
        for (const auto& file : manifest.files) total += file.size;
        int last = -1;
        for (const auto& file : manifest.files) {
            feed.obtain(file, staging / file.path, old_dir.empty() ? fs::path{} : old_dir / file.path);
            done += file.size;
            const int percent = total ? static_cast<int>(done * 100 / total) : 100;
            if (percent / 10 != last / 10) {
                last = percent;
                say("Downloading " + manifest.version + ": " + std::to_string(percent) + "%");
            }
        }
        write_all(staging / L"version.json", Json{{"version", manifest.version}}.dump());
        fs::remove_all(target, ignored);
        install_directory(staging, target);
    }
    const auto launcher = settings.root / self_name;
    if (fs::exists(launcher) && fs::file_size(launcher) == manifest.launcher->size &&
        sha256(launcher) == manifest.launcher->hash) {
        return false;
    }
    feed.obtain(*manifest.launcher, settings.root / L"AimValServer.new.exe", {});
    return true;
}

void commit(const Settings& settings, const std::string& version) {
    write_all(settings.root / L"current.json", Json{{"version", version}}.dump());
    std::error_code scan;
    for (fs::directory_iterator it(settings.root / L"versions", scan), end; !scan && it != end;
         it.increment(scan)) {
        if (it->path().filename() != wide(version)) {
            std::error_code ignored;
            fs::remove_all(it->path(), ignored);
        }
    }
}

// Swaps in AimValServer.new.exe. Returns false when there is nothing to swap.
bool swap_launcher(const Settings& settings) {
    const auto launcher = settings.root / self_name;
    const auto next = settings.root / L"AimValServer.new.exe";
    const auto old = settings.root / L"AimValServer.old.exe";
    if (!fs::exists(next)) return false;
    std::error_code ignored;
    fs::remove(old, ignored);
    if (fs::exists(launcher)) fs::rename(launcher, old);
    try {
        fs::rename(next, launcher);
    } catch (...) {
        if (fs::exists(old)) fs::rename(old, launcher);
        throw;
    }
    return true;
}

DWORD run(const fs::path& exe, std::wstring args, const fs::path& cwd, bool wait,
          DWORD flags = 0) {
    auto command = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, flags, nullptr,
                        cwd.c_str(), &startup, &process)) {
        throw std::system_error(GetLastError(), std::system_category(),
                                "Could not start " + utf8(exe.filename().wstring()));
    }
    CloseHandle(process.hThread);
    DWORD code = 0;
    if (wait) {
        WaitForSingleObject(process.hProcess, INFINITE);
        GetExitCodeProcess(process.hProcess, &code);
    }
    CloseHandle(process.hProcess);
    return code;
}

void shortcut(const fs::path& path, const fs::path& target) {
    IShellLinkW* link{};
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return;
    IPersistFile* file{};
    if (SUCCEEDED(link->SetPath(target.c_str())) &&
        SUCCEEDED(link->SetWorkingDirectory(target.parent_path().c_str())) &&
        SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        file->Save(path.c_str(), TRUE);
        file->Release();
    }
    link->Release();
}

void add_shortcuts(const fs::path& launcher) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (const auto id : {FOLDERID_Desktop, FOLDERID_Programs}) {
        PWSTR raw{};
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw))) {
            shortcut(fs::path(raw) / L"AimVal Server.lnk", launcher);
            CoTaskMemFree(raw);
        }
    }
    CoUninitialize();
}

std::wstring prompt_code() {
    std::wcout << L"Enter the AimVal Dev access code: " << std::flush;
    std::wstring code;
    std::getline(std::wcin, code);
    while (!code.empty() && iswspace(code.back())) code.pop_back();
    while (!code.empty() && iswspace(code.front())) code.erase(code.begin());
    return code;
}

std::string prompt_channel() {
    for (;;) {
        std::wcout << L"Server channel: 1 Live, 2 Dev (Enter for Live): " << std::flush;
        std::wstring line;
        if (!std::getline(std::wcin, line)) return "live";
        while (!line.empty() && iswspace(line.back())) line.pop_back();
        while (!line.empty() && iswspace(line.front())) line.erase(line.begin());
        if (line.empty()) return "live";
        if (const auto name = channel_name(line)) return *name;
    }
}

// Fetches the channel's server build. Dev asks for the access code again while the server rejects it.
Manifest fetch_with_code(Feed& feed, const Settings& settings, bool interactive) {
    if (settings.channel != "dev") return feed.fetch();
    for (;;) {
        if (feed.access().empty()) {
            if (!interactive) throw std::runtime_error("Missing Dev access code.");
            save_dev_access_code(settings.root, prompt_code());
        }
        try {
            return feed.fetch();
        } catch (const HttpAccessDenied& denied) {
            if (denied.status != 403 || !interactive) throw;
            clear_dev_access_code(settings.root);
            say("That access code was rejected.");
        }
    }
}

int setup(Settings& settings) {
    say("Installing to " + utf8(settings.root.wstring()));
    check_install_root(settings.root);
    if (settings.channel.empty()) settings.channel = prompt_channel();
    say("Channel: " + channel_label(settings.channel));
    fs::create_directories(settings.root);
    save_channel(settings.root, settings.channel);
    Feed feed(settings);
    const auto manifest = fetch_with_code(feed, settings, true);
    const auto old = current_version(settings.root);
    stage(feed, settings, manifest, old);
    commit(settings, manifest.version);
    swap_launcher(settings);
    const auto launcher = settings.root / self_name;
    if (!settings.no_shortcuts) add_shortcuts(launcher);
    say("Installed " + manifest.version + ".");
    if (settings.no_launch) return 0;
    run(launcher, L"", settings.root, false, CREATE_NEW_CONSOLE);
    return 0;
}

struct Updater {
    const Settings& settings;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::optional<std::string> staged;
    std::thread thread;

    void loop(std::string current) {
        Feed feed(settings);
        for (;;) {
            {
                std::unique_lock lock(mutex);
                if (wake.wait_for(lock, settings.interval, [&] { return stopping; })) return;
            }
            try {
                const auto manifest = fetch_with_code(feed, settings, false);
                if (manifest.version == current || manifest.version == staged.value_or("")) continue;
                say(channel_label(settings.channel) + " build " + manifest.version + " found. Downloading.");
                stage(feed, settings, manifest, current);
                {
                    const std::scoped_lock lock(mutex);
                    if (stopping) return;
                    staged = manifest.version;
                }
                write_all(settings.root / L"update-pending", manifest.version);
                say("Update " + manifest.version + " is ready. It installs when no players are connected.");
            } catch (const std::exception& error) {
                say(std::string("Update check failed: ") + error.what());
            }
        }
    }
    void start(const std::string& current) { thread = std::thread([this, current] { loop(current); }); }
    void stop() {
        {
            const std::scoped_lock lock(mutex);
            stopping = true;
        }
        wake.notify_all();
        if (thread.joinable()) thread.join();
    }
};

fs::path state_directory() {
    if (const auto* value = _wgetenv(L"AIMVAL_STATE"); value && *value) return value;
    return local_app_data() / L"AimVal" / L"Server";
}

int serve(const Settings& settings) {
    std::error_code ignored;
    fs::remove(settings.root / L"AimValServer.old.exe", ignored);
    fs::remove(settings.root / L"update-pending", ignored);
    SetConsoleTitleW(L"AimVal Server");
    bool resume = settings.resume;
    bool quiet = settings.after_update || settings.no_browser;
    std::optional<std::string> current = current_version(settings.root);
    {
        Feed feed(settings);
        try {
            const auto manifest = fetch_with_code(feed, settings, true);
            if (manifest.version != current.value_or("")) {
                stage(feed, settings, manifest, current);
                commit(settings, manifest.version);
                current = manifest.version;
            }
            if (swap_launcher(settings)) {
                say("Restarting the updated AimVal Server.");
                run(settings.root / self_name, L"--after-update" + settings.keep, settings.root, false);
                return 0;
            }
        } catch (const std::exception& error) {
            if (!current) throw;
            say(std::string("Update check failed, starting the installed build: ") + error.what());
        }
    }
    // The manager owns Ctrl+C. This process waits for it to exit.
    SetConsoleCtrlHandler(nullptr, TRUE);
    SetEnvironmentVariableW(L"AIMVAL_STATE", state_directory().c_str());
    SetEnvironmentVariableW(L"AIMVAL_UPDATE_FLAG", (settings.root / L"update-pending").c_str());
    for (;;) {
        const auto dir = settings.root / L"versions" / wide(*current);
        say("Running " + *current + ". Type quit to stop.");
        Updater updater{settings};
        updater.start(*current);
        std::wstring args = L"services\\hosting\\main.mjs --gui";
        if (quiet) args += L" --no-browser";
        if (resume) args += L" --start";
        const auto code = run(dir / L"node.exe", args, dir, true);
        updater.stop();
        if (code != update_idle && code != update_resume) return static_cast<int>(code);
        const auto next = updater.staged;
        fs::remove(settings.root / L"update-pending", ignored);
        if (!next) continue;
        commit(settings, *next);
        current = next;
        resume = code == update_resume;
        quiet = true;
        if (swap_launcher(settings)) {
            say("Restarting the updated AimVal Server.");
            run(settings.root / self_name,
                (resume ? L"--after-update --start" : L"--after-update") + settings.keep, settings.root, false);
            return 0;
        }
        say("Installed " + *current + ".");
    }
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        auto settings = parse(argc, argv);
        std::error_code same;
        const bool installed = executable().filename() == self_name &&
                               fs::equivalent(executable().parent_path(), settings.root, same);
        if (settings.channel.empty()) settings.channel = saved_channel(settings.root);
        if (settings.channel.empty() && (installed || settings.once)) settings.channel = "live";
        if (installed || settings.once) {
            fs::create_directories(settings.root);
            save_channel(settings.root, settings.channel);
        }
        if (settings.once) {
            Feed feed(settings);
            fs::create_directories(settings.root);
            const auto manifest = fetch_with_code(feed, settings, false);
            stage(feed, settings, manifest, current_version(settings.root));
            commit(settings, manifest.version);
            swap_launcher(settings);
            say("Installed " + manifest.version + ".");
            return 0;
        }
        return installed ? serve(settings) : setup(settings);
    } catch (const std::exception& error) {
        say(std::string("Error: ") + error.what());
        std::cout << "Press Enter to close." << std::endl;
        std::string line;
        std::getline(std::cin, line);
        return 1;
    }
}
