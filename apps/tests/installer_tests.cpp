#include "installer.hpp"
#include "protocol.hpp"
#include "distribution.hpp"
#include "av/platform/valorant_running.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <fstream>
#include <cwchar>
#include <iostream>
#include <iterator>
#include <source_location>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;
using namespace av::installer;

LRESULT CALLBACK handoff_window(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<typename Function>
void rejects(Function operation, std::string_view reason = {},
             std::source_location where = std::source_location::current()) {
    try {
        operation();
    } catch (const std::exception& error) {
        if (std::string_view(error.what()).find(reason) != std::string_view::npos) return;
        throw;
    }
    throw std::runtime_error("Expected failure: " + std::string(reason) + " (line " +
                             std::to_string(where.line()) + ")");
}

std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    require(file.good(), "Cannot open fixture");
    return {std::istreambuf_iterator<char>(file), {}};
}

template<typename Predicate>
bool wait_until(Predicate predicate, DWORD timeout = 5000) {
    const auto deadline = GetTickCount64() + timeout;
    do {
        if (predicate()) return true;
        Sleep(20);
    } while (GetTickCount64() < deadline);
    return false;
}

using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

std::wstring stand_in_event_name(DWORD owner) {
    return L"Local\\AimValInstallerRepairFixture-" + std::to_wstring(owner);
}

Handle start_stand_in(const fs::path& exe) {
    std::wstring command = L"\"" + exe.wstring() + L"\" --repair-stand-in " +
        std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION child{};
    require(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, exe.parent_path().c_str(), &startup, &child),
            "Cannot start installer stand-in");
    CloseHandle(child.hThread);
    return Handle(child.hProcess, CloseHandle);
}

struct StandIn {
    Handle stop{CreateEventW(nullptr, TRUE, FALSE, stand_in_event_name(GetCurrentProcessId()).c_str()),
                CloseHandle};
    Handle process{nullptr, CloseHandle};
    ~StandIn() {
        if (process) {
            SetEvent(stop.get());
            WaitForSingleObject(process.get(), 3000);
        }
    }

    void start(const fs::path& exe) {
        require(stop && ResetEvent(stop.get()), "Cannot reset installer stand-in event");
        process = start_stand_in(exe);
    }

    void close() {
        SetEvent(stop.get());
        require(WaitForSingleObject(process.get(), 3000) == WAIT_OBJECT_0,
                "Installer stand-in did not exit");
        process.reset();
    }
};

// Process image names and the stop event are machine wide, so every test process gets its own.
// A second installer test (another checkout, the Dev sync or an agent) must never see this run's
// stand-ins as a running game, and this run must never see theirs.
inline const std::wstring coexistence_stand_in_name =
    L"aimval-coexistence-" + std::to_wstring(GetCurrentProcessId()) + L".exe";
inline const std::wstring client_stand_in_name =
    L"aimval-installer-test-client-" + std::to_wstring(GetCurrentProcessId()) + L".exe";

void coexistence_test(const wchar_t* importer) {
    _wputenv_s(L"AIMVAL_COEXISTENCE_WATCH", L"");
    require(std::wstring_view(av::valorant_executable_name()) == L"VALORANT-Win64-Shipping.exe",
            "Default coexistence watch must remain VALORANT-Win64-Shipping.exe");
    require(_wputenv_s(L"AIMVAL_COEXISTENCE_WATCH", coexistence_stand_in_name.c_str()) == 0,
            "Cannot set AIMVAL_COEXISTENCE_WATCH");
    require(std::wstring_view(av::valorant_executable_name()) == coexistence_stand_in_name,
            "Test build must honor AIMVAL_COEXISTENCE_WATCH");

    const auto folder = fs::temp_directory_path() /
        (L"aimval-coexistence-" + std::to_wstring(GetCurrentProcessId()));
    fs::create_directory(folder);
    const auto stand_in = folder / coexistence_stand_in_name;
    const auto source = executable();
    try {
        fs::copy_file(source, stand_in);
        std::wstring command = L"\"" + stand_in.wstring() + L"\" --coexistence-stand-in --short";
        STARTUPINFOW startup{sizeof(STARTUPINFOW)};
        PROCESS_INFORMATION child{};
        require(CreateProcessW(stand_in.c_str(), command.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup, &child),
                "Cannot start the temporary coexistence test executable");
        CloseHandle(child.hThread);
        const std::unique_ptr<void, decltype(&CloseHandle)> process(child.hProcess, CloseHandle);

        Options options;
        options.root = folder / L"install";
        options.server = L"http://192.0.2.1/";
        options.coexistence_watch = coexistence_stand_in_name;
        options.client_watch = client_stand_in_name;
        UpdateControl check;
        check.coexistence_watch = coexistence_stand_in_name;
        rejects([&] { apply_release(options, [](std::wstring, int) {}, &check); },
                "Download requires HTTPS or loopback HTTP");
        require(!check.waiting && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT,
                "Manifest check must reach the HTTP client while the game is running");

        options.test = true;
        options.headless = true;
        const auto slot = options.root / L"versions" / L"fixture";
        fs::create_directory(slot);
        fs::copy_file(source, slot / L"aimval.exe");
        std::ofstream(options.root / L"current.json") <<
            R"({"version":"fixture","slot":"fixture","content":"fixture"})";
        play(options);
        require(WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT,
                "The installed game must start while the stand-in is running");

        UpdateControl automatic;
        automatic.coexistence_watch = coexistence_stand_in_name;
        require(automatic.pause_for_valorant() && automatic.waiting,
                "A pending download must wait");

        std::wostringstream messages;
        auto* previous = std::wcerr.rdbuf(messages.rdbuf());
        UpdateControl headless;
        headless.coexistence_watch = coexistence_stand_in_name;
        const auto headless_paused = headless.pause_for_valorant(true);
        std::wcerr.rdbuf(previous);
        require(headless_paused && messages.str() ==
                    std::wstring(update_wait_message) + L"\nWaiting up to 30 seconds.\n",
                "Headless mode must print the same wait message before the timeout note");

        UpdateControl manual;
        manual.coexistence_watch = coexistence_stand_in_name;
        require(manual.pause_for_valorant() && manual.waiting,
                "A pending download or import must offer the override");
        manual.override_wait = true;
        require(!manual.pause_for_valorant() && !manual.waiting,
                "Update now must bypass the wait");
        manual.cancelled = true;
        rejects([&] { manual.pause_for_valorant(); }, "Update cancelled");

        command = L"\"" + std::wstring(importer) + L"\" --all --defer-for-valorant";
        require(CreateProcessW(importer, command.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup, &child),
                "Cannot start the guarded importer");
        CloseHandle(child.hThread);
        const std::unique_ptr<void, decltype(&CloseHandle)> import_process(child.hProcess, CloseHandle);
        DWORD code{};
        require(WaitForSingleObject(import_process.get(), 3000) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(import_process.get(), &code) && code == 3,
                "The importer must defer before reading its inputs");

        command = L"\"" + std::wstring(importer) + L"\" --skins --defer-for-valorant";
        require(CreateProcessW(importer, command.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup, &child),
                "Cannot start the guarded skin importer");
        CloseHandle(child.hThread);
        const std::unique_ptr<void, decltype(&CloseHandle)> skin_import_process(child.hProcess, CloseHandle);
        code = 0;
        require(WaitForSingleObject(skin_import_process.get(), 3000) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(skin_import_process.get(), &code) && code == 3,
                "The skin importer must defer before reading its inputs");

        require(WaitForSingleObject(process.get(), 6000) == WAIT_OBJECT_0,
                "Temporary coexistence test executable did not exit");
        Sleep(250);
        require(!automatic.pause_for_valorant() && !automatic.waiting,
                "Automatic updates must resume after the game exits");
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(folder, ignored);
        throw;
    }
    fs::remove_all(folder);
}

void repair_test(const fs::path& fixture, std::wstring_view server) {
    Options options;
    options.root = fixture / L"repair-install";
    options.server = server;
    options.key = L"fixture-access-key";
    options.coexistence_watch = coexistence_stand_in_name;
    options.client_watch = client_stand_in_name;
    const auto versions = options.root / L"versions";
    const auto old = versions / L"repair-fixture";
    const auto active = versions / L"active-fixture";
    const auto content = options.root / L"content" / std::string(40, 'a');
    fs::create_directories(old);
    fs::create_directory(active);
    const auto stale = content.parent_path() / std::string(40, 'c');
    const auto partial = options.root / L"downloads" / (std::string(64, 'd') + ".zst.partial");
    fs::create_directories(stale);
    fs::create_directories(partial.parent_path());
    std::ofstream(partial) << "obsolete";
    fs::create_directories(content / L"packs");
    fs::copy_file(executable(), old / L"aimval.exe");
    fs::copy_file(executable(), active / L"aimval.exe");
    fs::create_directories(active / L"data");
    std::ofstream(active / L"data/alpha") << "alpha";
    std::ofstream(active / L"data/beta") << "beta";
    std::ofstream(options.root / L".aimval-install") << "AimVal";
    std::ofstream(active / L"aimval_import.exe") << "damaged";
    std::ofstream(old / L"data.txt") << "running version data";
    std::ofstream(content / L"packs" / L"fixture.pack") << "running content";
    std::ofstream(content / L"ready.json") << "{}";
    std::ofstream(options.root / L"current.json")
        << "{\"version\":\"repair-fixture\",\"slot\":\"active-fixture\",\"content\":\""
        << std::string(40, 'a') << "\"}";

    const auto client_fixture = old / client_stand_in_name;
    fs::copy_file(executable(), client_fixture, fs::copy_options::overwrite_existing);
    StandIn stand_in;
    stand_in.start(client_fixture);
    const auto key = read(fixture / L"public");
    const auto apply = [&] { apply_release(options, [](std::wstring, int) {}, nullptr, key); };
    options.repair = true;
    {
        UpdateControl waiting;
        bool saw_wait = false;
        std::jthread cancel([&] {
            saw_wait = wait_until([&] { return waiting.waiting_for_aimval != 0; });
            waiting.cancelled = true;
        });
        std::atomic<bool> downloaded_build{false};
        rejects([&] { apply_release(options, [&](std::wstring label, int) {
            if (label.starts_with(L"Downloading AimVal")) downloaded_build = true;
        }, &waiting, key); },
                "Update cancelled");
        cancel.join();
        require(!downloaded_build, "Repair should reuse the matching local hash for both files");
        require(fs::equivalent(active / L"aimval.exe", versions / L".staging" / L"aimval.exe"),
                "Unchanged version files should be linked on NTFS");
        require(saw_wait, "Repair must wait for the running AimVal");
        require(waiting.waiting_for_aimval == 0, "Cancelled repair left a stale wait state");
    }
    require(installed(options).slot == "active-fixture", "Deferred repair changed the active slot");
    require(read(old / L"data.txt") == "running version data",
            "Repair replaced files in a retained slot with the same version");
    require(read(content / L"packs" / L"fixture.pack") == "running content",
            "Deferred repair touched the running game's packs");

    options.repair = false;
    fs::copy_file(executable(), active / L"aimval_import.exe", fs::copy_options::overwrite_existing);
    std::ofstream(content / L"ready.json") << R"({"data/overrides/ui/hud/old.png":"old"})";
    apply();
    require(read(old / L"data.txt") == "running version data",
            "Cleanup removed files from a running version");

    stand_in.close();
    fs::remove(active / L"aimval_import.exe");
    std::ofstream(active / L"aimval_import.exe") << "damaged";
    options.repair = true;
    {
        UpdateControl importing;
        const auto pack = content / L"packs" / L"maps" / L"storage.pack";
        fs::create_directories(pack.parent_path());
        const std::string bytes(1024 * 1024, 'a');
        std::ofstream(pack, std::ios::binary) << bytes;
        std::ofstream(content / L"packs" / L"hold-import") << "fixture";
        bool explained = false;
        std::jthread click([&] {
            if (!wait_until([&] { return importing.shared_import.load(); })) return;
            try {
                play(options);
            } catch (const std::exception& error) {
                explained = error.what() == utf8(import_wait_message);
            }
        });
        apply_release(options, [](std::wstring, int) {}, &importing, key);
        click.join();
        require(read(pack) == bytes && GetCompressedFileSizeW(pack.c_str(), nullptr) < bytes.size(),
                "Repair must shrink compressible packs on NTFS without changing their contents");
        require(explained && !importing.shared_import,
                "Play must explain the shared import and become available when it finishes");
        fs::remove(content / L"packs" / L"hold-import");
    }
    require(!fs::exists(stale) && !fs::exists(partial) && !fs::exists(active),
            "Successful repair must retire inactive slots, content and partial downloads");
    require(!fs::exists(old) && read(content / L"packs" / L"fixture.pack") == "repaired",
            "Repair and cleanup must proceed after AimVal exits");

    options.repair = false;
    auto secondary = versions / installed(options).slot / L"aimval_import.exe";
    fs::remove(secondary);
    apply();
    secondary = versions / installed(options).slot / L"aimval_import.exe";
    require(read(secondary) == read(executable()), "Missing game file must be restored");
    fs::remove(secondary);
    std::ofstream(secondary, std::ios::binary) << "short";
    apply();
    secondary = versions / installed(options).slot / L"aimval_import.exe";
    require(read(secondary) == read(executable()), "Wrong-size game file must be restored");

    // Simulate a launcher self-update that left the active game version unchanged.
    options.repair = false;
    const auto legacy = content / L"packs" / L"legacy.pack";
    const std::string original(1024 * 1024, 'b');
    std::ofstream(legacy, std::ios::binary) << original;
    const auto current_client = versions / installed(options).slot / client_stand_in_name;
    fs::copy_file(executable(), current_client);
    stand_in.start(current_client);
    apply();
    require(GetCompressedFileSizeW(legacy.c_str(), nullptr) == original.size(),
            "An update must leave running game packs alone");
    stand_in.close();
    const auto external_client = fixture / client_stand_in_name;
    fs::copy_file(executable(), external_client, fs::copy_options::overwrite_existing);
    stand_in.start(external_client);
    apply_release(options, [](std::wstring label, int) {
        require(!label.starts_with(L"Downloading") && label != L"Importing content",
                "Existing packs should migrate in place");
    }, nullptr, key);
    require(read(legacy) == original && GetCompressedFileSizeW(legacy.c_str(), nullptr) < original.size(),
            "An unrelated copy of AimVal must not block pack compression");
    stand_in.close();
    apply_release(options, [](std::wstring label, int) {
        require(label != L"Compressing game files", "Do not recompress migrated packs");
    }, nullptr, key);
    options.repair = true;

    const auto coexistence_fixture = fixture / coexistence_stand_in_name;
    stand_in.start(coexistence_fixture);
    UpdateControl update;
    update.coexistence_watch = coexistence_stand_in_name;
    std::jthread click([&](std::stop_token done) {
        while (!done.stop_requested() && !update.waiting) Sleep(20);
        if (!done.stop_requested()) update.override_wait = true;
    });
    apply_release(options, [](std::wstring, int) {}, &update, key);
    require(update.override_wait &&
                read(content / L"packs" / L"fixture.pack") == "forced" &&
                WaitForSingleObject(stand_in.process.get(), 0) == WAIT_TIMEOUT,
            "Update now must start the import while the stand-in is still running");
    stand_in.close();
}

void resume_test(const fs::path& fixture, std::wstring_view server) {
    Options options;
    options.root = fixture / L"resume-install";
    options.server = server;
    options.channel = "dev";
    options.key = L"fixture-resume-key";
    options.coexistence_watch = coexistence_stand_in_name;
    options.client_watch = client_stand_in_name;
    const auto version = "resume-fixture";
    const auto versions = options.root / L"versions";
    const auto active = versions / L"previous";
    const auto staging = versions / L".staging";
    const auto commit = std::string(40, 'b');
    const auto content = options.root / L"content" / commit;
    const auto packs = content / L"packs";
    const auto upstream = content / L"upstream" / L"app" / L"site";
    fs::create_directories(active);
    fs::create_directories(upstream);
    fs::create_directories(packs);
    fs::copy_file(fixture / L"content-fixture", upstream / L"test.txt");
    fs::copy_file(executable(), options.root / L"AimValLauncher.exe");
    fs::copy_file(executable(), active / L"aimval.exe");
    fs::create_directory(active / L"data");
    fs::copy_file(fixture / L"content-fixture", active / L"data/unchanged.bin");
    // A harmless PE overlay makes the current build differ from the signed upgrade.
    std::ofstream(active / L"aimval.exe", std::ios::binary | std::ios::app) << "old";
    fs::create_directory(staging);
    fs::create_hard_link(active / L"aimval.exe", staging / L"aimval.exe");
    std::ofstream(options.root / L".aimval-install") << "AimVal";
    std::ofstream(options.root / L"current.json")
        << R"({"version":"previous","slot":"previous","content":"previous"})";
    const auto coexistence = fixture / coexistence_stand_in_name;
    const auto client_fixture = active / client_stand_in_name;
    fs::copy_file(executable(), client_fixture, fs::copy_options::overwrite_existing);
    const auto key = read(fixture / L"public");
    StandIn stand_in;

    UpdateControl waiting;
    waiting.coexistence_watch = coexistence_stand_in_name;
    bool saw_wait = false;
    std::exception_ptr play_failure;
    std::atomic<bool> saw_download{false};
    wchar_t expected[80]{};
    const auto size = fs::file_size(executable());
    const bool small = size < (1ull << 20);
    std::swprintf(expected, std::size(expected), L"Downloading AimVal 0%%    0 B of %.2f %ls",
                  static_cast<double>(size) / (small ? 1024 : 1024 * 1024), small ? L"KiB" : L"MiB");
    std::jthread cancel([&] {
        saw_wait = wait_until([&] { return waiting.waiting.load(); }, 8000);
        if (saw_wait) {
            auto play_options = options;
            play_options.test = true;
            play_options.headless = true;
            try {
                play(play_options);
            } catch (...) {
                play_failure = std::current_exception();
            }
        }
        waiting.cancelled = true;
    });
    rejects([&] {
        apply_release(options, [&](std::wstring label, int percent) {
            if (label.starts_with(expected) && label.ends_with(L" to install")) saw_download = true;
            if (label == L"Verifying files" && percent == 100 && fs::exists(staging / L"aimval_import.exe") &&
                !stand_in.process) {
                stand_in.start(coexistence);
                // pause_for_valorant caches its process scan for 250 ms. Release builds can
                // finish the fixture content inside that window, so let the cache expire.
                Sleep(300);
            }
        }, &waiting, key);
    }, "Update cancelled");
    cancel.join();
    if (play_failure) std::rethrow_exception(play_failure);
    require(saw_download, "Only one copy of the changed blob should count toward the download");
    require(fs::equivalent(active / L"data/unchanged.bin", staging / L"data/unchanged.bin"),
            "Updates should link unchanged data into the new version");
    require(fs::file_size(active / L"aimval.exe") == fs::file_size(executable()) + 3,
            "Replacing stale staged links must leave the installed version intact");
    require(fs::remove(active / L"played-fixture"),
            "Manual Play must start the installed build during the import wait");
    require(saw_wait && fs::is_regular_file(staging / L"aimval.exe") &&
                fs::is_regular_file(staging / L"aimval_import.exe"),
            "Cancelling the import wait must keep the verified build");
    std::ofstream(fixture / L"deny-resume-blobs") << "fixture";
    std::ofstream(staging / L"stale.dll") << "fixture";

    const auto apply = [&] { apply_release(options, [](std::wstring, int) {}, nullptr, key); };
    const auto timeout_started = GetTickCount64();
    rejects(apply, "Update deferred. Close VALORANT and try again.");
    require(GetTickCount64() - timeout_started >= 30'000 &&
                !fs::exists(staging / L"stale.dll") && installed(options).slot == "previous",
            "Headless timeout must preserve the installed slot and discard unrelated staged files");
    stand_in.close();

    stand_in.start(client_fixture);
    std::ofstream(packs / L"fail-import") << "fixture";
    rejects(apply, "aimval_import: fixture error");
    require(WaitForSingleObject(stand_in.process.get(), 0) == WAIT_TIMEOUT &&
                installed(options).slot == "previous" && fs::exists(staging / L"aimval.exe") &&
                read(packs / L"resume.pack") == "completed" && !fs::exists(content / L"ready.json"),
            "An orphan content folder must allow import while the old game runs and keep completed work");
    fs::remove(packs / L"fail-import");
    stand_in.close();

    stand_in.start(coexistence);
    auto window_options = options;
    window_options.test = true;
    window_options.play = true;
    window_options.capture = L"hidden";
    const auto ui_thread = GetCurrentThreadId();
    std::exception_ptr failure;
    std::jthread drive([&] {
        constexpr int play_id = 102;
        constexpr int update_id = 103;
        HWND window{};
        try {
            require(wait_until([&] {
                EnumThreadWindows(ui_thread, [](HWND hwnd, LPARAM output) -> BOOL {
                    wchar_t name[32]{};
                    GetClassNameW(hwnd, name, static_cast<int>(std::size(name)));
                    if (std::wstring_view(name) != L"AimValDistribution") return TRUE;
                    *reinterpret_cast<HWND*>(output) = hwnd;
                    return FALSE;
                }, reinterpret_cast<LPARAM>(&window));
                return window && GetDlgItem(window, update_id);
            }), "Launcher fixture window did not open");
            require(wait_until([&] {
                wchar_t caption[32]{};
                SendMessageTimeoutW(GetDlgItem(window, update_id), WM_GETTEXT,
                    std::size(caption), reinterpret_cast<LPARAM>(caption),
                    SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, nullptr);
                return std::wstring_view(caption) == L"Update now";
            }), "Launcher did not offer Update now during the import wait");
            Sleep(350);
            const auto played = active / L"played-fixture";
            require(!fs::exists(played), "Queued Play started the old build during the import wait");
            require(IsWindowEnabled(GetDlgItem(window, play_id)),
                    "Manual Play must remain available during the import wait");
            PostMessageW(window, WM_COMMAND, MAKEWPARAM(update_id, BN_CLICKED), 0);
            require(wait_until([&] { return fs::exists(versions / version / L"played-fixture"); }),
                    "Update now must finish the preserved update before queued Play");
            require(installed(options).slot == version && !fs::exists(active) &&
                        read(packs / L"fixture.pack") == "forced" &&
                        read(packs / L"resume-hit") == "reused" &&
                        WaitForSingleObject(stand_in.process.get(), 0) == WAIT_TIMEOUT,
                    "Launcher must resume completed import work while the stand-in still runs");
        } catch (...) {
            failure = std::current_exception();
            SetEvent(stand_in.stop.get());
        }
        if (window) PostMessageW(window, WM_CLOSE, 0, 0);
        else PostThreadMessageW(ui_thread, WM_QUIT, 0, 0);
    });
    run_window(window_options, false, key);
    drive.join();
    if (failure) std::rethrow_exception(failure);
    stand_in.close();
}

int wmain(int argc, wchar_t** argv) {
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--smoke") {
        std::ofstream(executable().parent_path() / L"played-fixture") << "played";
        return 0;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--repair-stand-in") {
        const auto event = OpenEventW(SYNCHRONIZE, FALSE,
            stand_in_event_name(static_cast<DWORD>(_wtoi(argv[2]))).c_str());
        if (!event) return 1;
        const auto result = WaitForSingleObject(event, 50'000);
        CloseHandle(event);
        return result == WAIT_OBJECT_0 ? 0 : 1;
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--all") {
        const auto root = _wgetenv(L"AIMVAL_PACK_ROOT");
        if (!root) return 1;
        const fs::path packs(root);
        if (fs::exists(packs / L"hold-import")) Sleep(1000);
        if (fs::exists(packs / L"resume.pack")) {
            std::ofstream(packs / L"resume-hit") << "reused";
        } else {
            std::ofstream(packs / L"resume.pack") << "completed";
        }
        if (fs::exists(packs / L"fail-import")) {
            std::cerr << "aimval_import: fixture error\n";
            return 1;
        }
        std::ofstream pack(packs / L"fixture.pack");
        pack << (argc == 2 ? "forced" : "repaired");
        return pack ? 0 : 1;
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--coexistence-stand-in") {
        Sleep(argc == 3 && std::wstring_view(argv[2]) == L"--short" ? 4000 : 60'000);
        return 0;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--test-coexistence") {
        try {
            coexistence_test(argv[2]);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc != 3) return 2;
    try {
        {
            // zstd frame (checksum on) of 100 bytes of 'A', made with Node's zlib.zstdCompressSync.
            constexpr unsigned char frame[] = {0x28, 0xb5, 0x2f, 0xfd, 0x24, 0x64, 0x45, 0x0, 0x0,
                0x10, 0x41, 0x41, 0x1, 0x0, 0x3f, 0x1, 0x2c, 0xd3, 0x72, 0x47, 0x5e};
            const auto base = fs::temp_directory_path() /
                ("aimval-unpack-" + std::to_string(GetCurrentProcessId()));
            fs::create_directories(base);
            const auto write_bytes = [&](const fs::path& path, std::size_t count) {
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(frame), static_cast<std::streamsize>(count));
            };
            write_bytes(base / "ok.zst", sizeof frame);
            unpack_zstd(base / "ok.zst", base / "ok.bin", 100);
            require(read(base / "ok.bin") == std::string(100, 'A'), "Unpack output");
            rejects([&] { unpack_zstd(base / "ok.zst", base / "size.bin", 99); }, "too large");
            rejects([&] { unpack_zstd(base / "ok.zst", base / "size.bin", 101); }, "incomplete");
            write_bytes(base / "cut.zst", sizeof frame - 6);
            rejects([&] { unpack_zstd(base / "cut.zst", base / "cut.bin", 100); }, "incomplete");
            write_bytes(base / "bad.zst", sizeof frame);
            {
                std::fstream flip(base / "bad.zst", std::ios::binary | std::ios::in | std::ios::out);
                flip.seekp(11);
                flip.put('B');
            }
            rejects([&] { unpack_zstd(base / "bad.zst", base / "bad.bin", 100); }, "");
            fs::remove_all(base);
        }
        {
            const auto join = parse_aimval_uri(L"aimval://join/ABC123");
            require(join.kind == ProtocolRequest::Kind::join && join.value == "ABC123",
                    "Protocol join");
            require(parse_aimval_uri(L"aimval://join/abc123").kind ==
                        ProtocolRequest::Kind::none, "Protocol join case");
            require(parse_aimval_uri(L"aimval://join/ABC1234").kind ==
                        ProtocolRequest::Kind::none, "Protocol join length");
            const auto updates = parse_aimval_uri(L"aimval://updates/0.1.0-dev.abc123");
            require(updates.kind == ProtocolRequest::Kind::updates &&
                        updates.value == "0.1.0-dev.abc123", "Protocol updates");
            require(parse_aimval_uri(L"AIMVAL://UPDATES").kind ==
                        ProtocolRequest::Kind::updates, "Protocol updates scheme case");
            require(parse_aimval_uri(L"aimval://updates").value.empty(),
                    "Protocol updates without version");
            for (const auto* bad : {L"aimval://updates/", L"aimval://updates/../x",
                     L"aimval://updates/0.1.0?x=1", L"aimval://updates/a/b",
                     L"aimval://other/1", L"https://updates/1", L"aimval://"}) {
                require(parse_aimval_uri(bad).kind == ProtocolRequest::Kind::none,
                        "Protocol rejected link");
            }
            require(valid_version_token("0.1.0+abc") && !valid_version_token("..") &&
                        !valid_version_token("a b"), "Protocol version token");

            LauncherRequest forwarded;
            require(parse_launcher_request(
                        encode_launcher_request("aimval://join/ABC123", "", false),
                        forwarded), "Launcher request join");
            require(forwarded.join && !forwarded.notes &&
                        forwarded.invite == "aimval://join/ABC123",
                    "Launcher request join value");
            LauncherRequest notes;
            require(parse_launcher_request(
                        encode_launcher_request("", "0.1.0-dev.abc123", true), notes),
                    "Launcher request notes");
            require(notes.notes && !notes.join && notes.version == "0.1.0-dev.abc123",
                    "Launcher request notes value");
            LauncherRequest bare;
            require(parse_launcher_request("updates\n", bare) && bare.notes &&
                        bare.version.empty(), "Launcher request bare notes");
            LauncherRequest both;
            require(parse_launcher_request(
                        encode_launcher_request("aimval://join/ABC123", "", true), both) &&
                        both.join && both.notes, "Launcher request both");
            LauncherRequest invalid;
            require(!parse_launcher_request("join aimval://join/abc\n", invalid),
                    "Launcher request invalid join");
            require(!parse_launcher_request("updates ../escape\n", invalid),
                    "Launcher request invalid version");

            Options joined;
            joined.invite = L"aimval://join/ABC123";
            Options applied;
            bool start_game = false;
            require(apply_launcher_request(launcher_request(joined), applied, &start_game),
                    "Forwarded join is applied");
            require(start_game && applied.invite == L"aimval://join/ABC123",
                    "Forwarded join value");
            Options notes_options;
            notes_options.notes_requested = true;
            notes_options.updates = "0.1.0-dev.abc123";
            Options notes_applied;
            require(apply_launcher_request(launcher_request(notes_options), notes_applied),
                    "Forwarded notes is applied");
            require(notes_applied.notes_requested &&
                        notes_applied.updates == "0.1.0-dev.abc123",
                    "Forwarded notes value");
            Options bare_notes;
            bare_notes.notes_requested = true;
            Options bare_applied;
            require(apply_launcher_request(launcher_request(bare_notes), bare_applied) &&
                        bare_applied.notes_requested && bare_applied.updates.empty(),
                    "Forwarded bare notes");

            require(notes_only_launch(notes_options, false), "Notes-only launch");
            notes_options.capture = L"notes";
            require(!notes_only_launch(notes_options, false), "Notes capture is not notes-only");
            require(!notes_only_launch(notes_options, true), "Setup is not notes-only");
            require(!notes_only_launch(Options{}, false), "Play launch is not notes-only");

            require(launcher_request_name(10, 99, 0) < launcher_request_name(11, 1, 0),
                    "Request order uses write time");
            require(launcher_request_name(11, 1, 0) < launcher_request_name(11, 1, 1),
                    "Request order uses sequence");
        }
        // A second plain launch has no payload and must still hand off to the open window,
        // instead of opening another window and running the update check again.
        {
            const auto root = fs::path(argv[1]) / "handoff";
            std::error_code ignored;
            fs::remove_all(root, ignored);
            fs::create_directories(root);
            const auto instance = GetModuleHandleW(nullptr);
            WNDCLASSW style{};
            style.hInstance = instance;
            style.lpszClassName = L"AimValDistribution";
            style.lpfnWndProc = handoff_window;
            require(RegisterClassW(&style) != 0, "Cannot register launcher handoff fixture");
            const auto window = CreateWindowExW(0, style.lpszClassName, L"AimVal test",
                WS_OVERLAPPED, 0, 0, 100, 100, nullptr, nullptr, instance, nullptr);
            require(window != nullptr, "Cannot create the launcher handoff window");
            Options plain;
            plain.root = root;
            require(launcher_request(plain).empty(), "Plain launch has no payload");
            require(hand_off_launcher_request(plain),
                    "A second plain launch hands off to the open window");
            std::size_t requests = 0;
            for (fs::directory_iterator it(root), end; it != end; ++it) {
                if (!it->path().filename().wstring().starts_with(L".request-")) continue;
                ++requests;
                require(read(it->path()).empty(), "Forwarded plain launch is empty");
            }
            require(requests == 1, "Plain launch queued one request");
            // The receiving window raises itself; an empty request changes no state.
            Options receiver;
            receiver.invite = L"aimval://join/ABC123";
            receiver.notes_requested = true;
            require(!apply_launcher_request("", receiver) &&
                        receiver.invite == L"aimval://join/ABC123" &&
                        receiver.notes_requested,
                    "An empty request changes no launcher state");
            Options headless;
            headless.headless = true;
            require(!hand_off_launcher_request(headless), "Headless keeps its own process");
            Options remover;
            remover.uninstall = true;
            require(!hand_off_launcher_request(remover), "Uninstall keeps its own process");
            DestroyWindow(window);
            require(UnregisterClassW(style.lpszClassName, instance),
                    "Cannot unregister launcher handoff fixture");
        }
        if (std::wstring_view(argv[1]) == L"--verify-release") {
            const fs::path site(argv[2]);
            const auto index = read_channels(read(site / "channels.json"));
            for (const auto& [channel, version] : index) {
                const auto manifest = read_manifest(read(site / channel / "manifest.json"));
                require(manifest.version == version, "Channel version mismatch");
                for (const auto& file : manifest.files) {
                    verify_file(site / "blobs" / file.hash, file);
                }
                if (manifest.launcher) {
                    verify_file(site / "blobs" / manifest.launcher->hash, *manifest.launcher);
                }
                std::cout << channel << ' ' << version << ": " << manifest.files.size()
                          << " game files and " << manifest.content.size() << " upstream entries\n";
            }
            return 0;
        }
        const fs::path root(argv[1]);
        const auto key = read(root / "public");
        const auto envelope = read(root / "manifest");
        const auto manifest = read_manifest(envelope, key);
        require(manifest.version == "0.1.0" && manifest.files.size() == 1, "Invalid manifest");
        require(read_channels(read(root / "channels"), key).at("dev") == manifest.version,
            "Invalid channels");
        if (!public_key().empty() && public_key() == key) {
            require(read_manifest(envelope).version == manifest.version, "Invalid default key");
        }
        rejects([&] { read_manifest(envelope + "!", key); }, "signature rejected");
        rejects([&] { read_server_manifest(envelope, key); }, "Not a server manifest");
        rejects([&] { read_manifest(envelope, std::string(64, '0')); }, "signature rejected");
        for (const auto* name :
             {"traversal", "doubleDot", "absolute", "drive", "backslash", "reserved"}) {
            rejects([&] { read_manifest(read(root / name), key); }, "manifest path");
        }

        for (const auto* name : {"driver", "extractor", "tools"}) {
            rejects([&] { read_manifest(read(root / name), key); }, "Disallowed release file");
        }

        const auto partial = root / "payload.part";
        DownloadSession session;
        std::uint64_t chunk_sum = 0;
        std::uint64_t last_total = 0;
        session.download(argv[2], L"fixture-access-key", partial,
                         [&](std::uint64_t total, std::uint64_t delta) {
                             chunk_sum += delta;
                             require(total == chunk_sum && total > last_total, "Invalid download progress");
                             last_total = total;
                         });
        require(chunk_sum == 131072, "DownloadSession resumed chunk delta sum mismatch");
        verify_file(partial, manifest.files.front());
        const auto& content = manifest.content.front();
        verify_file(partial, content, true);

        {
            const auto paused = root / "paused.part";
            const auto coexistence = root / coexistence_stand_in_name;
            fs::copy_file(executable(), coexistence);
            StandIn stand_in;
            UpdateControl update;
            update.coexistence_watch = coexistence_stand_in_name;
            bool saw_wait = false;
            std::jthread click([&] {
                saw_wait = wait_until([&] { return update.waiting.load(); });
                if (saw_wait) update.override_wait = true;
                else update.cancelled = true;
            });
            session.download(argv[2], L"fixture-access-key", paused,
                [&](std::uint64_t written, std::uint64_t) {
                    if (!stand_in.process && written == 65536) stand_in.start(coexistence);
                }, nullptr, [&] { return stand_in.process && update.pause_for_valorant(); });
            click.join();
            require(saw_wait && update.override_wait &&
                        WaitForSingleObject(stand_in.process.get(), 0) == WAIT_TIMEOUT,
                    "Update now must resume the partial download while the stand-in still runs");
            verify_file(paused, manifest.files.front());
            stand_in.close();
        }

        auto wrong = manifest.files.front();
        wrong.hash.assign(64, '0');
        rejects([&] { verify_file(partial, wrong); }, "mismatch");

        const auto active = root / "active";
        const auto staging = root / "staged";
        fs::create_directory(active);
        fs::create_directory(staging);
        std::ofstream(active / "old") << "old";
        std::ofstream(staging / "new") << "new";
        rejects([&] { install_directory(staging, active); }, "Rename failed");
        require(read(active / "old") == "old" && read(staging / "new") == "new",
            "Failed version rename changed an existing version");
        install_directory(staging, root / "next");
        const auto pointer = root / "active.json";
        std::ofstream(pointer) << "active";
        rejects([&] { replace_file(staging, pointer); }, "Rename failed");
        require(read(pointer) == "active", "Failed pointer swap changed the old version");
        std::ofstream(staging) << "next";
        replace_file(staging, pointer);
        require(read(pointer) == "next" && read(root / "next" / "new") == "new",
            "Version activation failed");
        std::cout << "Installer signature, path, download, hash and swap checks passed\n";
        const std::wstring_view url = argv[2];
        const auto base_url = url.substr(0, url.find_last_of(L'/') + 1);
        {
            Options live_opts;
            live_opts.root = root / L"live-install";
            live_opts.server = base_url;
            live_opts.channel = "live";
            live_opts.key = L"fixture-access-key";
            live_opts.test = true;
            apply_release(live_opts, [](std::wstring, int) {}, nullptr, key);
            const auto data = live_opts.root / L"versions" / installed(live_opts).slot / L"data";
            require(fs::equivalent(data.parent_path() / L"aimval.exe", data.parent_path() / L"aimval_import.exe"),
                    "Fresh installs should share identical files on NTFS");
            require(read(data / L"alpha") == "alpha" && read(data / L"beta") == "beta",
                    "Bundled files must be installed in manifest order");
            live_opts.root = root / L"bundle-fallback";
            apply_release(live_opts, [](std::wstring, int) {}, nullptr, key);
            const auto fallback = live_opts.root / L"versions" / installed(live_opts).slot / L"data";
            require(read(fallback / L"alpha") == "alpha" && read(fallback / L"beta") == "beta",
                    "A corrupt bundle must fall back to verified individual downloads");
            fs::remove(fallback / L"alpha");
            live_opts.repair = true;
            apply_release(live_opts, [](std::wstring, int) {}, nullptr, key);
            require(read(live_opts.root / L"versions" / installed(live_opts).slot / L"data/alpha") == "alpha",
                    "A sparse repair must download only the missing file");

            Options dev_opts;
            dev_opts.root = root / L"dev-install";
            dev_opts.server = base_url;
            dev_opts.channel = "dev";
            dev_opts.key = L"fixture-dev-key";
            dev_opts.test = true;
            const auto dev_upstream = dev_opts.root / L"content" / std::string(40, 'b') / L"upstream" / L"app" / L"site";
            fs::create_directories(dev_upstream);
            fs::copy_file(root / L"content-fixture", dev_upstream / L"test.txt");
            std::ofstream(dev_opts.root / L".aimval-install") << "AimVal";
            apply_release(dev_opts, [](std::wstring, int) {}, nullptr, key);
            require(fs::exists(dev_opts.root / L"versions" / L"resume-fixture" / L"aimval.exe"),
                    "Dev apply_release must install the Dev build");
        }
        repair_test(root, base_url);
        resume_test(root, base_url);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
