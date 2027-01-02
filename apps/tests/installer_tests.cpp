#include "installer.hpp"
#include "protocol.hpp"
#include "distribution.hpp"
#include "release_integrity.hpp"
#include "av/platform/valorant_running.hpp"
#include <monocypher-ed25519.h>
#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include "diagnostics.hpp"
#include "channel_style.hpp"
#include "progress_display.hpp"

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

// These manually seeded test installs use a deterministic test-only key. Production
// launchers keep using their compiled public key and never generate signing material.
std::string fixture_release_proof(const fs::path& slot, const std::string& version,
                                  const std::string& channel, const std::string& content) {
    using Json = nlohmann::json;
    std::uint8_t seed[32]{17}, secret[64], public_bytes[32];
    crypto_ed25519_key_pair(secret, public_bytes, seed);
    const auto hex = [](const std::uint8_t* bytes, std::size_t count) {
        std::string text;
        for (std::size_t i = 0; i < count; ++i) {
            text += "0123456789abcdef"[bytes[i] >> 4];
            text += "0123456789abcdef"[bytes[i] & 15];
        }
        return text;
    };
    const auto seal = [&](const Json& document) {
        const auto body = document.dump();
        std::uint8_t signature[64];
        crypto_ed25519_sign(signature, secret, reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
        return hex(signature, 64) + "\n" + body;
    };
    const auto exe = slot / L"aimval.exe";
    const auto entry = [&](const char* path) {
        return Json{{"path", path}, {"size", fs::file_size(exe)}, {"sha256", sha256(exe)}};
    };
    const auto manifest = seal({{"version", version}, {"launcher", entry("AimValLauncher.exe")},
        {"files", Json::array({entry("aimval.exe")})},
        {"content", {{"upstreamCommit", content}, {"files", Json::array()}}}, {"notes", ""}});
    const auto channels = seal(Json::object({{channel, version}}));
    std::ofstream(slot / release_proof_name, std::ios::binary) << Json{
        {"channels", channels}, {"manifest", manifest}}.dump();
    return hex(public_bytes, 32);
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
        std::wstring command = L"\"" + stand_in.wstring() + L"\" --coexistence-stand-in";
        STARTUPINFOW startup{sizeof(STARTUPINFOW)};
        PROCESS_INFORMATION child{};
        require(CreateProcessW(stand_in.c_str(), command.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup, &child),
                "Cannot start the temporary coexistence test executable");
        CloseHandle(child.hThread);
        const auto close_stand_in = [](HANDLE handle) {
            if (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT) {
                TerminateProcess(handle, 0);
                WaitForSingleObject(handle, 6000);
            }
            CloseHandle(handle);
        };
        std::unique_ptr<void, decltype(close_stand_in)> process(child.hProcess, close_stand_in);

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
        const auto content = std::string(40, 'a');
        std::ofstream(options.root / L"current.json") << nlohmann::json{
            {"version", "fixture"}, {"slot", "fixture"}, {"content", content}, {"channel", "live"}}.dump();
        const auto fixture_key = fixture_release_proof(slot, "fixture", "live", content);
        play(options, fixture_key);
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
        require(WaitForSingleObject(import_process.get(), 10000) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(import_process.get(), &code) && code == 3,
                "The importer must defer before reading its inputs");

        command = L"\"" + std::wstring(importer) + L"\" --skins --defer-for-valorant";
        require(CreateProcessW(importer, command.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup, &child),
                "Cannot start the guarded skin importer");
        CloseHandle(child.hThread);
        const std::unique_ptr<void, decltype(&CloseHandle)> skin_import_process(child.hProcess, CloseHandle);
        code = 0;
        require(WaitForSingleObject(skin_import_process.get(), 10000) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(skin_import_process.get(), &code) && code == 3,
                "The skin importer must defer before reading its inputs");

        require(TerminateProcess(process.get(), 0) &&
                WaitForSingleObject(process.get(), 6000) == WAIT_OBJECT_0,
                "Cannot stop the temporary coexistence test executable");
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
    std::ofstream(content / L"ready.json") << nlohmann::json{
        {"aimval_import.exe", sha256(executable())}, {"data/overrides/ui/hud/old.png", "old"}};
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
                play(options, key);
            } catch (const std::exception& error) {
                explained = error.what() == utf8(import_wait_message);
            }
        });
        bool saw_preparation = false;
        apply_release(options, [&](std::wstring label, int percent) {
            if (percent == 83 && label.starts_with(L"Preparing maps    Step 6 of 6") &&
                label.find(L"2 files ready    Working on ascent") != label.npos) saw_preparation = true;
        }, &importing, key);
        click.join();
        require(saw_preparation, "Show the current pack and completed work during import");
        require(read(pack) == bytes, "Repair must preserve existing pack bytes");
        require(explained && !importing.shared_import,
                "Play must explain the shared import and become available when it finishes");
        fs::remove(content / L"packs" / L"hold-import");
        fs::remove(pack);
    }
    require(!fs::exists(stale) && !fs::exists(partial) && !fs::exists(active),
            "Successful repair must retire inactive slots, content and partial downloads");
    require(!fs::exists(old) && read(content / L"packs" / L"fixture.pack") == "repaired",
            "Repair and cleanup must proceed after AimVal exits");

    options.repair = false;
    {
        const auto ready = content / L"ready.json";
        auto inputs = nlohmann::json::parse(read(ready));
        const auto current_importer = inputs.at("aimval_import.exe");
        inputs["aimval_import.exe"] = std::string(64, '0');
        std::ofstream(ready) << inputs.dump();
        const auto fixture_pack = content / L"packs" / L"fixture.pack";
        std::ofstream(fixture_pack) << "from the old importer";
        apply();
        require(read(fixture_pack) == "repaired" &&
                    nlohmann::json::parse(read(ready)).at("aimval_import.exe") == current_importer,
                "An importer-only update must prepare content again");
        std::ofstream(fixture_pack) << "from the current importer";
        apply();
        require(read(fixture_pack) == "from the current importer",
                "A matching importer should reuse prepared content");
    }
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

    // Runtime integrity is checked on ordinary Play, including same-size modifications
    // and the path that deliberately skips checking for updates.
    auto offline = options;
    offline.test = true;
    offline.headless = true;
    offline.server = L"https://example.invalid/";
    auto active_dir = versions / installed(options).slot;
    auto proof_path = active_dir / release_proof_name;
    require(fs::exists(proof_path), "A verified release must retain its exact signed proof");
    const auto original_proof = read(proof_path);
    {
        auto parsed = nlohmann::json::parse(original_proof);
        auto envelope = parsed.at("manifest").get<std::string>();
        envelope[0] = envelope[0] == '0' ? '1' : '0';
        parsed["manifest"] = envelope;
        std::ofstream(proof_path, std::ios::binary) << parsed.dump();
        rejects([&] { play(offline, key); }, "Installed release signature missing or invalid");
        std::ofstream(proof_path, std::ios::binary) << original_proof;
    }
    {
        const auto current = options.root / L"current.json";
        const auto original = read(current);
        auto parsed = nlohmann::json::parse(original);
        parsed["version"] = "unsigned-version";
        std::ofstream(current, std::ios::binary) << parsed.dump();
        rejects([&] { play(offline, key); }, "Installed release signature missing or invalid");
        std::ofstream(current, std::ios::binary) << original;
        auto other_channel = offline;
        other_channel.channel = "dev";
        other_channel.server = options.server;
        other_channel.fixture_dev_access = [] { return true; };
        parsed = nlohmann::json::parse(original);
        parsed["channel"] = "dev";
        std::ofstream(current, std::ios::binary) << parsed.dump();
        rejects([&] { play(other_channel, key); }, "Installed release signature missing or invalid");
        std::ofstream(current, std::ios::binary) << original;
    }
    for (const auto* name : {"aimval.exe", "aimval_import.exe"}) {
        const auto binary = active_dir / name;
        auto corrupted = read(binary);
        corrupted.back() ^= 1;
        fs::remove(binary); // Do not mutate another signed hard link in place.
        std::ofstream(binary, std::ios::binary) << corrupted;
        require(fs::file_size(binary) == fs::file_size(executable()), "Fixture must retain the signed size");
        rejects([&] { play(offline, key); }, std::string("File hash or size mismatch: ") + name);
        apply();
        active_dir = versions / installed(options).slot;
        require(read(active_dir / name) == read(executable()),
                "Ordinary same-version check must repair mismatched executable bytes");
        fs::remove(active_dir / name);
        rejects([&] { play(offline, key); }, std::string("Cannot verify ") + name);
        apply();
        active_dir = versions / installed(options).slot;
        require(read(active_dir / name) == read(executable()), "Repair must bring back a missing required file");
    }
    {
        const auto launcher = options.root / L"AimValLauncher.exe";
        auto corrupted = read(launcher);
        corrupted.back() ^= 1;
        fs::remove(launcher);
        std::ofstream(launcher, std::ios::binary) << corrupted;
        rejects([&] { (void)verify_installed_launcher(offline, key); }, "File hash or size mismatch: AimValLauncher.exe");
        apply();
        auto verified = verify_installed_launcher(offline, key);
        require(read(launcher) == read(executable()), "The replacement launcher must also match the signed release");
        for (DWORD access : {GENERIC_WRITE, DELETE}) {
            const auto blocked = CreateFileW(launcher.c_str(), access,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            const auto error = GetLastError();
            if (blocked != INVALID_HANDLE_VALUE) CloseHandle(blocked);
            require(blocked == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION,
                    "Verified launcher lock must deny writes and deletion until process handoff");
        }
        verified.reset();
        const auto writable = CreateFileW(launcher.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        require(writable != INVALID_HANDLE_VALUE, "Launcher lock must be released after handoff");
        CloseHandle(writable);
    }
    {
        // Simulate a DLL arriving after the first layout scan, including an initially clean launch.
        std::error_code ignored;
        fs::remove(active_dir / L"played-fixture", ignored);
        auto changed_layout = offline;
        changed_layout.fixture_before_launch_layout_check = [&] {
            std::ofstream(active_dir / L"unsigned.dll") << "user extra bytes";
        };
        rejects([&] { play(changed_layout, key); }, "Installed DLL list or runtime layout changed");
        require(!fs::exists(active_dir / L"played-fixture"),
                "A DLL added after an initially empty scan must not launch without a warning");
        {
            const auto binary = active_dir / L"aimval.exe";
            const auto original = read(binary);
            auto changed = original;
            changed.back() ^= 1;
            fs::remove(binary);
            std::ofstream(binary, std::ios::binary) << changed;
            bool asked = false;
            rejects([&] { play(offline, key, [&](const std::wstring&) {
                asked = true; return true;
            }); }, "File hash or size mismatch: aimval.exe");
            require(!asked, "An extra DLL confirmation must not excuse a modified official game file");
            std::ofstream(binary, std::ios::binary | std::ios::trunc) << original;
        }
        fs::remove(active_dir / L"played-fixture", ignored);
        bool warned = false;
        play(offline, key, [&](const std::wstring& warning) {
            warned = warning.find(L"unsigned.dll") != warning.npos &&
                     warning.find(L"not fully verified") != warning.npos;
            return false;
        });
        require(warned && !fs::exists(active_dir / L"played-fixture"),
                "Cancelling the visible extra DLL warning must not launch");
        rejects([&] { play(offline, key, [&](const std::wstring&) {
            std::ofstream(active_dir / L"later.dll") << "later user bytes";
            return true;
        }); }, "Installed DLL list or runtime layout changed");
        require(!fs::exists(active_dir / L"played-fixture"),
                "A changed DLL list after user consent must require a new warning");
        fs::remove(active_dir / L"later.dll");
        warned = false;
        play(offline, key, [&](const std::wstring& warning) {
            warned = warning.find(L"unsigned.dll") != warning.npos;
            return true;
        });
        require(warned && fs::remove(active_dir / L"played-fixture"),
                "Explicitly confirming the warning may launch with an unverified extra DLL");
        std::wostringstream messages;
        auto* previous = std::wcerr.rdbuf(messages.rdbuf());
        try { play(offline, key); } catch (...) { std::wcerr.rdbuf(previous); throw; }
        std::wcerr.rdbuf(previous);
        require(messages.str().find(L"WARNING") != std::wstring::npos &&
                messages.str().find(L"not fully verified") != std::wstring::npos &&
                messages.str().find(L"unsigned.dll") != std::wstring::npos &&
                fs::remove(active_dir / L"played-fixture"),
                "Headless Play must visibly warn before continuing with unverified extras");
        const auto old_slot = installed(options).slot;
        apply();
        require(installed(options).slot == old_slot && read(active_dir / L"unsigned.dll") == "user extra bytes",
                "Ordinary check must neither rebuild nor remove a user DLL solely due to the warning");

        // Explicit repair prepares content in a clean signed slot, not alongside third-party DLLs.
        options.repair = true;
        apply();
        options.repair = false;
        active_dir = versions / installed(options).slot;
        require(installed(options).slot != old_slot && !fs::exists(active_dir / L"unsigned.dll"),
                "Repair must prepare content without silently loading extra DLLs");
        const auto retained = versions / old_slot / L"unsigned.dll";
        require(read(retained) == "user extra bytes",
                "Repair must retain the old slot and original user DLL, not copy or delete it");
        std::ofstream(retained, std::ios::binary | std::ios::trunc) << "changed user bytes";
        require(SetFileAttributesW(retained.c_str(), FILE_ATTRIBUTE_READONLY) != 0,
                "Fixture must make retained user DLL read-only");

        // A legacy slot with no authenticated inventory must conservatively remain.
        const auto legacy = versions / L"legacy-extra-fixture";
        fs::create_directories(legacy);
        std::ofstream(legacy / L"legacy-user.dll") << "legacy extra bytes";
        apply();
        require(read(retained) == "changed user bytes" &&
                (GetFileAttributesW(retained.c_str()) & FILE_ATTRIBUTE_READONLY) &&
                read(legacy / L"legacy-user.dll") == "legacy extra bytes",
                "Repeated pruning must preserve changed/read-only and legacy DLLs in place");
        require(!fs::exists(active_dir / L"unsigned.dll") && !fs::exists(active_dir / L"legacy-user.dll"),
                "Retained DLLs must not leak into the repaired slot");
        require(SetFileAttributesW(retained.c_str(), FILE_ATTRIBUTE_NORMAL) != 0,
                "Fixture must restore attributes for test cleanup");
    }
    {
        fs::remove(active_dir / release_proof_name);
        rejects([&] { play(offline, key); }, "Installed release signature missing or invalid");
        apply(); // A valid installed legacy slot can acquire its proof on the next online check.
        active_dir = versions / installed(options).slot;
        require(fs::exists(active_dir / release_proof_name), "Online check must backfill a signed release proof");
        play(offline, key);
        require(fs::remove(active_dir / L"played-fixture"), "Verified Live must run without any feed access");
    }

    // A launcher self-update leaves playable packs alone until the player starts this slot.
    options.repair = false;
    const auto legacy = content / L"packs" / L"legacy.pack";
    const auto other_pack = content / L"packs" / L"another.pack";
    const std::string original(1024 * 1024, 'b');
    std::ofstream(legacy, std::ios::binary) << original;
    std::ofstream(other_pack, std::ios::binary) << original;
    const auto compressed = [&](const fs::path& pack) {
        return GetCompressedFileSizeW(pack.c_str(), nullptr) < original.size();
    };
    apply();
    save_pack_space(options, {});
    require(!compressed(legacy) && !compressed(other_pack), "Compression must wait for first Play");

    auto play_options = options;
    play_options.test = true;
    play(play_options, key);
    const auto current_client = versions / installed(options).slot / client_stand_in_name;
    fs::copy_file(executable(), current_client);
    stand_in.start(current_client);
    std::jthread paused([&](std::stop_token stop) { save_pack_space(options, stop); });
    Sleep(650);
    paused.request_stop();
    paused.join();
    require(!compressed(legacy) && !compressed(other_pack), "Maintenance must pause while AimVal runs");
    stand_in.close();

    const auto external_client = fixture / client_stand_in_name;
    fs::copy_file(executable(), external_client, fs::copy_options::overwrite_existing);
    stand_in.start(external_client);
    std::stop_source interrupted;
    save_pack_space(options, interrupted.get_token(), [&](std::wstring, int) { interrupted.request_stop(); });
    require(compressed(legacy) != compressed(other_pack),
            "Stopping maintenance must leave exactly one of two packs compressed");
    require(read(legacy) == original && read(other_pack) == original,
            "Both packs must remain readable and byte identical after interruption");
    save_pack_space(options, {});
    require(compressed(legacy) && compressed(other_pack) &&
                read(legacy) == original && read(other_pack) == original,
            "A restarted maintenance pass must resume even with an unrelated AimVal running");
    stand_in.close();
    UpdateControl checked;
    apply_release(options, [](std::wstring label, int) {
        require(label != L"Saving disk space", "No-change checks must not wait on compression");
    }, &checked, key);
    const auto state = installed(options);
    require(can_reuse_install(options, state, checked.verified_slot, key), "Reuse the completed launcher handoff");
    require(!can_reuse_install(options, state, "obsolete", key), "Reject a superseded launcher handoff");
    options.play = true;
    bool checked_channel = false;
    apply_release(options, [&](std::wstring label, int) {
        require(label.starts_with(L"Checking for updates"), "Play must not repeat a completed install");
        checked_channel = true;
    }, &checked, key);
    require(checked_channel, "Play must still check the signed channel");
    options.play = false;
    options.repair = true;
    require(!can_reuse_install(options, state, checked.verified_slot, key), "Repair must recheck the install");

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

    // Setup closed mid import once left this process running, and every later install failed on it.
    const auto abandoned = versions / L".staging" / L"aimval_import.exe";
    fs::create_directories(abandoned.parent_path());
    fs::copy_file(executable(), abandoned, fs::copy_options::overwrite_existing);
    stand_in.start(abandoned);
    fs::remove(versions / installed(options).slot / L"aimval_import.exe");
    apply();
    require(WaitForSingleObject(stand_in.process.get(), 0) == WAIT_OBJECT_0,
            "An abandoned importer must be stopped before its file is replaced");
    require(fs::is_regular_file(versions / installed(options).slot / L"aimval_import.exe"),
            "The install must finish after an abandoned importer");
}

void resume_test(const fs::path& fixture, std::wstring_view server) {
    Options options;
    options.root = fixture / L"resume-install";
    options.server = server;
    options.channel = "dev";
    options.key = L"fixture-resume-key";
    options.test = true;
    options.fixture_dev_access = [] { return true; };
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
    const auto previous_content = std::string(40, 'c');
    std::ofstream(options.root / L"current.json") << nlohmann::json{
        {"version", "previous"}, {"slot", "previous"}, {"content", previous_content}, {"channel", "dev"}}.dump();
    // Signed with the feed key, because the launcher window checks every build with one key.
    fs::copy_file(fixture / L"previous-proof", active / release_proof_name);
    const auto previous_key = read(fixture / L"public");
    std::ofstream(active / L"aimval.log") << "Game startup at 192.0.2.20\n";
    std::ofstream(active / L"client-error.txt") << "Fixture crash token=private-client-token\n";
    const auto diagnostic = launcher_diagnostics(options, L"Preparing game files", L"Disk full");
    require(diagnostic.find(L"Game startup") != diagnostic.npos && diagnostic.find(L"Fixture crash") != diagnostic.npos &&
                diagnostic.find(L"private-client-token") == diagnostic.npos && diagnostic.find(L"192.0.2.20") == diagnostic.npos,
            "Copy logs includes the game log and client error with sensitive data removed");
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
                play(play_options, previous_key);
            } catch (...) {
                play_failure = std::current_exception();
            }
        }
        waiting.cancelled = true;
    });
    rejects([&] {
        apply_release(options, [&](std::wstring label, int percent) {
            if (label.starts_with(expected)) saw_download = true;
            if (label == L"Downloaded files ready 100%" && percent == 100 && fs::exists(staging / L"aimval_import.exe") &&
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

    std::ofstream(packs / L"disk-full-import") << "fixture";
    std::ofstream(packs / L"fixture.pack.tmp-1-4294967295-3") << "old partial";
    std::ofstream(packs / L"player.tmp-1-2-3") << "unrelated";
    rejects(apply, "Need 2.00 MiB, with 512 B free");
    require(installed(options).slot == "previous" && fs::exists(staging / L"aimval.exe") &&
                !fs::exists(packs / L"fixture.pack.tmp-1-4294967295-3") && fs::exists(packs / L"player.tmp-1-2-3"),
            "A full drive must preserve the old game, reusable staging and unrelated files");
    auto disk_window = options;
    disk_window.test = true;
    disk_window.capture = _wgetenv(L"AIMVAL_CAPTURE_PREPARATION") ? L"preparing" : L"hidden";
    std::ofstream(packs / L"hold-import") << "fixture";
    const auto disk_ui_thread = GetCurrentThreadId();
    std::exception_ptr disk_failure;
    std::jthread verify_disk_window([&] {
        HWND window{};
        std::wstring message;
        bool saw_map = false;
        try {
            require(wait_until([&] {
                EnumThreadWindows(disk_ui_thread, [](HWND hwnd, LPARAM result) -> BOOL {
                    if (!GetDlgItem(hwnd, 109)) return TRUE;
                    *reinterpret_cast<HWND*>(result) = hwnd;
                    return FALSE;
                }, reinterpret_cast<LPARAM>(&window));
                if (!window) return false;
                wchar_t text[512]{};
                SendMessageTimeoutW(GetDlgItem(window, 109), WM_GETTEXT, std::size(text),
                    reinterpret_cast<LPARAM>(text), SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, nullptr);
                message = text;
                if (message.starts_with(L"Preparing maps") && message.find(L"Working on ascent") != message.npos)
                    saw_map = true;
                return message.find(L"Not enough space on ") != message.npos;
            }), "A full drive must show an error in the launcher window");
            require(saw_map, "Show the active map in the launcher before a failed import");
            wchar_t repair_label[16]{};
            SendMessageTimeoutW(GetDlgItem(window, 103), WM_GETTEXT, std::size(repair_label),
                reinterpret_cast<LPARAM>(repair_label), SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, nullptr);
            require(message.find(L"2.00 MiB") != message.npos && message.find(L"512 B free") != message.npos &&
                        message.find(L"Play opens your installed version.") != message.npos &&
                        std::wstring_view(repair_label) == L"Retry" &&
                        (GetWindowLongW(GetDlgItem(window, 115), GWL_STYLE) & WS_VISIBLE) &&
                        IsWindowEnabled(GetDlgItem(window, 115)),
                    "Explain disk space, Retry, installed Play and Copy logs together");
            PostMessageW(window, WM_COMMAND, MAKEWPARAM(102, BN_CLICKED), 0);
            require(wait_until([&] { return fs::exists(active / L"played-fixture"); }),
                    "Play must bypass the failed update and start the installed game");
            fs::remove(active / L"played-fixture");
        } catch (...) {
            disk_failure = std::current_exception();
        }
        if (window) PostMessageW(window, WM_CLOSE, 0, 0);
        else PostThreadMessageW(disk_ui_thread, WM_QUIT, 1, 0);
    });
    run_window(disk_window, false, key);
    verify_disk_window.join();
    fs::remove(packs / L"hold-import");
    if (disk_failure) std::rethrow_exception(disk_failure);
    fs::remove(packs / L"disk-full-import");
    const std::string reclaimed(1024 * 1024, 'r');
    std::ofstream(packs / L"reclaim.pack", std::ios::binary) << reclaimed;
    std::ofstream(packs / L"disk-full-until-compressed") << "fixture";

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
                        GetCompressedFileSizeW((packs / L"reclaim.pack").c_str(), nullptr) < reclaimed.size() &&
                        read(packs / L"reclaim.pack") == reclaimed &&
                        WaitForSingleObject(stand_in.process.get(), 0) == WAIT_TIMEOUT,
                    "Launcher must reclaim space and resume completed import work while the stand-in still runs");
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

// Loopback server for manifests signed by the test itself. Records every path requested.
class FixtureServer {
public:
    std::map<std::string, std::string> files;
    std::vector<std::string> requests;
    std::wstring url;

    explicit FixtureServer(std::function<std::string(std::string_view)> respond = {})
        : respond(std::move(respond)) {
        WSADATA data{};
        require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Cannot start Winsock");
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof(address);
        require(listener != INVALID_SOCKET &&
                    bind(listener, reinterpret_cast<sockaddr*>(&address), size) == 0 &&
                    listen(listener, 16) == 0 &&
                    getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0,
                "Cannot start the fixture server");
        url = L"http://127.0.0.1:" + std::to_wstring(ntohs(address.sin_port)) + L"/";
        worker = std::jthread([this] { serve(); });
    }
    ~FixtureServer() {
        closesocket(listener);
        worker.join();
        WSACleanup();
    }

private:
    std::function<std::string(std::string_view)> respond;
    SOCKET listener{};
    std::jthread worker;

    void serve() {
        for (;;) {
            const auto client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) return;
            std::string request;
            char buffer[2048];
            while (request.find("\r\n\r\n") == request.npos) {
                const int count = recv(client, buffer, sizeof(buffer), 0);
                if (count <= 0) break;
                request.append(buffer, count);
            }
            const auto start = request.find('/');
            const auto path = start == request.npos ? std::string{} :
                request.substr(start, request.find(' ', start) - start);
            requests.push_back(path);
            const auto found = files.find(path);
            const auto body = found == files.end() ? std::string{} : found->second;
            const auto response = respond ? respond(request) :
                std::string(found == files.end() ? "HTTP/1.1 404 Missing" : "HTTP/1.1 200 OK") +
                "\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            for (std::size_t sent = 0; sent < response.size();) {
                const int count = send(client, response.data() + sent,
                    static_cast<int>(std::min<std::size_t>(response.size() - sent, 65536)), 0);
                if (count <= 0) break;
                sent += count;
            }
            shutdown(client, SD_SEND);
            while (recv(client, buffer, sizeof(buffer), 0) > 0) {}
            closesocket(client);
        }
    }
};

// zstd frame of 100 bytes of 'A', with a checksum.
constexpr unsigned char fixture_zstd_frame[] = {0x28, 0xb5, 0x2f, 0xfd, 0x24, 0x64, 0x45, 0x0, 0x0,
    0x10, 0x41, 0x41, 0x1, 0x0, 0x3f, 0x1, 0x2c, 0xd3, 0x72, 0x47, 0x5e};

void put(const fs::path& path, std::string_view bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << bytes;
    require(output.good(), "Cannot write fixture");
}

void gateway_retry_test(const fs::path& root) {
    FixtureServer server([attempt = 0](std::string_view request) mutable -> std::string {
        if (request.find("\r\nRange: bytes=3-\r\n") == request.npos ||
            request.find("\r\nX-AimVal-Key: fixture-access-key\r\n") == request.npos) {
            return "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        }
        if (++attempt == 1) {
            return "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        }
        return "HTTP/1.1 206 Partial Content\r\nConnection: close\r\n"
               "Content-Range: bytes 3-5/6\r\nContent-Length: 3\r\n\r\ndef";
    });
    const auto partial = root / L"gateway.partial";
    put(partial, "abc");
    DownloadSession session;
    std::atomic<std::uint64_t> retry_at{};
    session.retry_at = &retry_at;
    int retries = 0;
    session.notice = [&](std::string, std::string detail) {
        require(detail == "HTTP 502 offset=3 wait_ms=500", "Keep the gateway error and resume offset");
        require(retry_at.load() == 0, "A gateway error must leave the shared cooldown alone");
        ++retries;
    };
    session.download(server.url + L"gateway", L"fixture-access-key", partial);
    require(retries == 1 && read(partial) == "abcdef", "Resume the partial file after a gateway error");
}

void openvaim_test(const fs::path& fixture) {
    using Json = nlohmann::json;
    const auto base = fixture / L"openvaim-test";
    const auto openvaim = base / L"openVaim";
    const auto mirror = base / L"mirror";
    const std::map<std::string, std::string> content{
        {"app/site/a.txt", std::string(5000, 'a')}, {"app/site/sub/b.txt", std::string(6000, 'b')},
        {"base/c.bin", std::string(7000, 'c')}, {"app/site/wrong.txt", std::string(800, 'w')},
        {"app/site/own.txt", std::string(900, 'o')},
    };
    const auto theirs = [&](const std::string& path) {
        return openvaim / L"resources" / (path.starts_with("app/") ? path.substr(4) : path);
    };
    put(openvaim / L"resources" / L"app.asar", "asar");
    for (const auto& path : {"app/site/a.txt", "app/site/sub/b.txt", "base/c.bin"}) {
        put(theirs(path), content.at(path));
    }
    put(theirs("app/site/wrong.txt"), std::string(800, 'x'));
    // Only these may be fetched: asking the mirror for any other file fails the update.
    const auto fill_mirror = [&](std::initializer_list<const char*> paths) {
        fs::remove_all(mirror);
        fs::create_directories(mirror);
        for (const auto* path : paths) put(mirror / path, content.at(path));
    };
    const auto rest = {"app/site/wrong.txt", "app/site/own.txt"};
    const auto all = {"app/site/a.txt", "app/site/sub/b.txt", "base/c.bin",
                      "app/site/wrong.txt", "app/site/own.txt"};

    std::uint8_t seed[32]{7}, secret[64], public_bytes[32];
    crypto_ed25519_key_pair(secret, public_bytes, seed);
    const auto hex = [](const std::uint8_t* bytes, std::size_t count) {
        std::string text;
        for (std::size_t i = 0; i < count; ++i) {
            text += "0123456789abcdef"[bytes[i] >> 4];
            text += "0123456789abcdef"[bytes[i] & 15];
        }
        return text;
    };
    const auto key = hex(public_bytes, 32);
    const auto seal = [&](const Json& document) {
        const auto body = document.dump();
        std::uint8_t signature[64];
        crypto_ed25519_sign(signature, secret, reinterpret_cast<const std::uint8_t*>(body.data()), body.size());
        return hex(signature, 64) + "\n" + body;
    };

    FixtureServer server;
    const auto binary = read(executable());
    const auto binary_hash = sha256(executable());
    server.files["/blobs/" + binary_hash] = binary;
    Json entries = Json::array();
    for (const auto& [path, bytes] : content) {
        const auto scratch = base / L"hash";
        put(scratch, bytes);
        entries.push_back({{"path", path}, {"size", bytes.size()}, {"gitBlob", git_blob_sha1(scratch)}});
    }
    const auto publish = [&](const std::string& version, char commit) {
        const auto entry = [&](const char* path) {
            return Json{{"path", path}, {"size", binary.size()}, {"sha256", binary_hash}};
        };
        server.files["/channels.json"] = seal({{"live", version}});
        server.files["/live/manifest.json"] = seal({{"version", version},
            {"launcher", entry("AimValLauncher.exe")},
            {"files", {entry("aimval.exe"), entry("aimval_import.exe")}},
            {"content", {{"upstreamCommit", std::string(40, commit)}, {"files", entries}}},
            {"notes", ""}});
    };
    publish("shared-1", '1');
    {
        auto document = Json::parse(server.files.at("/live/manifest.json").substr(129));
        auto& files = document.at("files");
        require(read_manifest(seal(document), key).files.size() == 2,
                "Identical files at different paths may share a download");
        files[0]["path"] = "Data";
        files[1]["path"] = "data/sub/file.bin";
        rejects([&] { read_manifest(seal(document), key); }, "Manifest file used as directory");
        std::swap(files[0], files[1]);
        rejects([&] { read_manifest(seal(document), key); }, "Manifest file used as directory");
        files[1]["path"] = "data.txt";
        files[1]["size"] = binary.size() + 1;
        rejects([&] { read_manifest(seal(document), key); }, "Conflicting manifest file sizes");
    }

    const auto options_for = [&](const wchar_t* name) {
        Options options;
        options.root = base / name;
        options.server = server.url;
        options.mirror = mirror;
        options.openvaim = openvaim;
        options.test = true;
        options.coexistence_watch = coexistence_stand_in_name;
        options.client_watch = client_stand_in_name;
        return options;
    };
    const auto apply = [&](const Options& options) {
        std::wstring shown;
        apply_release(options, [&](std::wstring label, int) { shown += label + L"\n"; }, nullptr, key);
        return shown;
    };
    const auto upstream = [](const Options& options, char commit) {
        return options.root / L"content" / std::string(40, commit) / L"upstream";
    };
    const auto intact = [&](const fs::path& folder) {
        for (const auto& [path, bytes] : content) {
            require(read(folder / path) == bytes, ("Wrong content: " + path).c_str());
        }
    };
    const auto linked = [&](const fs::path& folder, const std::string& path) {
        return fs::equivalent(folder / path, theirs(path));
    };
    const auto all_linked = [&](const fs::path& folder) {
        return linked(folder, "app/site/a.txt") && linked(folder, "app/site/sub/b.txt") &&
               linked(folder, "base/c.bin");
    };

    // Fresh install.
    auto options = options_for(L"fresh");
    fill_mirror(rest);
    require(apply(options).find(L"Checking files already on this PC") != std::wstring::npos,
            "Say what is being checked");
    auto folder = upstream(options, '1');
    intact(folder);
    require(all_linked(folder) && !linked(folder, "app/site/wrong.txt") &&
                fs::hard_link_count(folder / "app/site/own.txt") == 1 &&
                read(theirs("app/site/wrong.txt")) == std::string(800, 'x'),
            "Fresh install must link matches and ignore same size wrong bytes");
    require(read(options.root / L"logs/setup.log").find("Shared files: linked 3 (18000 bytes)") != std::string::npos,
            "Log what was shared");
    const auto record = folder.parent_path() / L"shared.json";
    require(Json::parse(read(record)).size() == 3, "Record the linked files");
    const auto ready = folder.parent_path() / L"packs" / L"fixture.pack";
    fs::remove(ready);

    // An in-place rewrite changes our bytes too. Repair must leave openVaim its new bytes.
    put(theirs("app/site/a.txt"), std::string(5000, 'A'));
    fill_mirror(all);
    apply(options);
    intact(folder);
    require(read(theirs("app/site/a.txt")) == std::string(5000, 'A') && !linked(folder, "app/site/a.txt") &&
                !fs::exists(ready),
            "Rewritten file must be repaired without the importer");
    put(theirs("app/site/sub/b.txt"), std::string(6000, 'B'));
    options.repair = true;
    apply(options);
    options.repair = false;
    intact(folder);
    require(read(theirs("app/site/sub/b.txt")) == std::string(6000, 'B'), "Repair wrote through a link");
    fs::remove(ready);

    // Identical bytes in a new openVaim file are shared again. Corrupt records only cost a hash.
    put(theirs("app/site/a.txt.part"), content.at("app/site/a.txt"));
    replace_file(theirs("app/site/a.txt.part"), theirs("app/site/a.txt"));
    put(record, "{broken");
    fill_mirror({});
    apply(options);
    require(linked(folder, "app/site/a.txt") && Json::parse(read(record)).size() == 2 && !fs::exists(ready),
            "Re-share and rebuild the record");

    // Deleted or replaced by rename: our names keep the old bytes.
    put(theirs("app/site/a.txt.part"), std::string(5000, 'n'));
    replace_file(theirs("app/site/a.txt.part"), theirs("app/site/a.txt"));
    fs::remove(theirs("base/c.bin"));
    apply(options);
    intact(folder);
    require(read(theirs("app/site/a.txt")) == std::string(5000, 'n'), "openVaim file changed");
    put(theirs("app/site/a.txt"), content.at("app/site/a.txt"));
    put(theirs("app/site/sub/b.txt"), content.at("app/site/sub/b.txt"));
    put(theirs("base/c.bin"), content.at("base/c.bin"));

    // An existing private install converts without the importer or a download.
    options = options_for(L"private");
    options.openvaim.clear();
    fill_mirror(all);
    apply(options);
    folder = upstream(options, '1');
    require(!all_linked(folder) && !fs::exists(folder.parent_path() / L"shared.json"),
            "No openVaim means no sharing and no record");
    options.openvaim = openvaim;
    fill_mirror({});
    fs::remove(folder.parent_path() / L"packs" / L"fixture.pack");
    {
        const auto client = options.root / L"versions" / installed(options).slot / client_stand_in_name;
        fs::copy_file(executable(), client);
        StandIn running;
        running.start(client);
        apply(options);
        require(fs::hard_link_count(folder / "app/site/a.txt") == 1, "A running client defers sharing");
        running.close();
    }
    server.requests.clear();
    apply(options);
    intact(folder);
    require(all_linked(folder) && !fs::exists(folder.parent_path() / L"packs" / L"fixture.pack") &&
                std::ranges::none_of(server.requests, [](const auto& path) { return path.starts_with("/blobs/"); }),
            "Convert without importer or download");

    // A new upstream commit keeps sharing, even from the previous content alone. Pruning the old
    // content leaves openVaim's files.
    publish("shared-2", '2');
    options.openvaim.clear();
    apply(options);
    folder = upstream(options, '2');
    intact(folder);
    require(all_linked(folder) && !fs::exists(upstream(options, '1')), "Keep sharing across commits");
    for (const auto& path : {"app/site/a.txt", "app/site/sub/b.txt", "base/c.bin"}) {
        require(read(theirs(path)) == content.at(path), "Prune damaged openVaim");
    }

    // NTFS allows 1024 names per file: a full file cannot take another link, so it is copied.
    const auto crowd = base / L"crowd";
    fs::create_directory(crowd);
    for (int i = 0; fs::hard_link_count(theirs("app/site/a.txt")) < 1024; ++i) {
        fs::create_hard_link(theirs("app/site/a.txt"), crowd / std::to_wstring(i));
    }
    options = options_for(L"full-links");
    fill_mirror(rest);
    apply(options);
    folder = upstream(options, '2');
    intact(folder);
    require(!linked(folder, "app/site/a.txt") && linked(folder, "base/c.bin") &&
                read(options.root / L"logs/setup.log").find("copied 1 (5000 bytes)") != std::string::npos,
            "A failed hard link must fall back to a verified copy");

    // Files that passed once are not read again until their size or write time changes.
    options = options_for(L"verified");
    options.openvaim.clear();
    fill_mirror(all);
    apply(options);
    folder = upstream(options, '2');
    const auto recheck = [&] {
        fs::remove(folder.parent_path() / L"ready.json");
        apply(options);
    };
    const auto age = [](const fs::path& path) {
        const auto file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        const FILETIME old{0, 31'000'000};
        require(SetFileTime(file, &old, nullptr, &old), "Cannot age fixture");
        CloseHandle(file);
    };
    const auto own = folder / "app/site/own.txt";
    const auto is_recorded = [&] {
        return read(options.root / L"verified.json").find(git_blob_sha1(own)) != std::string::npos;
    };
    recheck();
    require(!is_recorded(), "A file written moments ago must be read once more");
    age(own);
    recheck();
    require(is_recorded(), "Remember a checked file");
    put(own, std::string(900, 'z'));
    age(own);
    recheck();
    require(read(own) == std::string(900, 'z'), "An unchanged stamp must not be read again");
    options.repair = true;
    apply(options);
    options.repair = false;
    intact(folder);
    put(own, std::string(900, 'z'));
    recheck();
    intact(folder);
    put(options.root / L"verified.json", "{broken");
    recheck();
    intact(folder);

    options = options_for(L"locked-download");
    options.openvaim.clear();
    const std::string payload(100, 'A');
    const auto scratch = base / L"hash";
    put(scratch, payload);
    const auto hash = sha256(scratch);
    const auto path = "data/locked.bin";
    const auto entry = [&](const char* name) {
        return Json{{"path", name}, {"size", binary.size()}, {"sha256", binary_hash}};
    };
    server.files["/channels.json"] = seal({{"live", "locked-download"}});
    server.files["/live/manifest.json"] = seal({{"version", "locked-download"},
        {"launcher", entry("AimValLauncher.exe")},
        {"files", {entry("aimval.exe"), entry("aimval_import.exe"),
            Json{{"path", path}, {"size", payload.size()}, {"sha256", hash},
                 {"encoding", "zstd"}, {"packedSize", sizeof fixture_zstd_frame}}}},
        {"content", {{"upstreamCommit", std::string(40, '3')}, {"files", Json::array()}}},
        {"notes", ""}});
    const auto packed_url = "/blobs/" + hash + ".zst";
    server.files[packed_url] = std::string(reinterpret_cast<const char*>(fixture_zstd_frame),
                                          sizeof fixture_zstd_frame);
    const auto cache = options.root / L"downloads";
    const auto partial = cache / (hash + ".partial");
    put(options.root / L".aimval-install", "AimVal");
    put(partial, "");
    const auto lock_partial = [&](DWORD access) {
        const auto handle = CreateFileW(partial.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        require(handle != INVALID_HANDLE_VALUE, "Cannot lock download fixture");
        return Handle(handle, CloseHandle);
    };
    {
        // Unpacking can write alongside this handle. Verification rejects concurrent writers.
        const auto lock = lock_partial(GENERIC_WRITE);
        rejects([&] { apply(options); }, "Cannot verify data/locked.bin. Windows error");
    }
    require(read(partial) == payload, "Local verification failure must preserve the unpacked bytes");
    require(read(options.root / L"logs/setup.log").find("Trying original file.") == std::string::npos,
            "Local verification failure must suppress the raw fallback");

    options.repair = true;
    {
        const auto lock = lock_partial(GENERIC_READ);
        const auto start = GetTickCount64();
        try {
            apply(options);
            require(false, "Locked partial must fail promotion");
        } catch (const DownloadVerificationError& error) {
            const auto detail = wide(error.what());
            require(detail.starts_with(L"Cannot save verified download for data/locked.bin. Windows error ") &&
                    player_error(detail) == detail + L"\nSelect Retry. If it fails again, select Copy logs.",
                    "Report the failed promotion, filename and Windows cause to the player");
        }
        require(GetTickCount64() - start >= 450 && read(partial) == payload && !fs::exists(cache / hash),
                "A persistent rename lock must be retried and leave the verified partial intact");
    }
    // The server offers no raw copy and the compressed copy is invalid on subsequent attempts.
    server.files[packed_url] = "unavailable";
    {
        auto lock = lock_partial(GENERIC_READ);
        std::jthread release;
        apply_release(options, [&](std::wstring label, int) {
            if (lock && label.starts_with(L"Checking existing files")) {
                release = std::jthread([held = std::move(lock)]() mutable {
                    Sleep(200);
                    held.reset();
                });
            }
        }, nullptr, key);
        require(release.joinable(), "The repair must encounter the promotion lock");
    }
    require(!fs::exists(partial) &&
            read(options.root / L"versions" / installed(options).slot / path) == payload,
            "Repair must promote and install the cached partial after the transient lock");
}

void channel_switch_test(Options options, const fs::path& fixture, std::string_view key) {
    constexpr int channel_id = 101;
    constexpr int repair_id = 103;
    std::atomic<bool> granted{true};
    options.fixture_dev_access = [&] { return granted.load(); };
    options.capture = L"hidden";
    options.repair = false;
    const auto live = installed(options);
    const auto current = options.root / L"current.json";
    const auto before_check = fs::last_write_time(current);
    const auto versions = options.root / L"versions";
    const auto backup = fixture / L"channel-live-slot";
    fs::copy(versions / live.slot, backup, fs::copy_options::recursive);

    const auto ui_thread = GetCurrentThreadId();
    std::exception_ptr failure;
    std::jthread drive([&] {
        HWND window{};
        try {
            require(wait_until([&] {
                EnumThreadWindows(ui_thread, [](HWND hwnd, LPARAM output) -> BOOL {
                    if (!GetDlgItem(hwnd, channel_id)) return TRUE;
                    *reinterpret_cast<HWND*>(output) = hwnd;
                    return FALSE;
                }, reinterpret_cast<LPARAM>(&window));
                std::error_code error;
                return window && IsWindowEnabled(GetDlgItem(window, repair_id)) &&
                       fs::last_write_time(current, error) != before_check && !error;
            }, 15000), "Approved launcher did not open with the channel selector");
            const auto dev_upstream =
                options.root / L"content" / std::string(40, 'b') / L"upstream" / L"app" / L"site";
            fs::create_directories(dev_upstream);
            fs::copy_file(fixture / L"content-fixture", dev_upstream / L"test.txt");
            const auto combo = GetDlgItem(window, channel_id);
            require(SendMessageW(combo, CB_GETCURSEL, 0, 0) == 0, "Approved launcher should start on Live");
            require(SendMessageW(combo, CB_SETCURSEL, 1, 0) == 1, "Could not select Dev in the channel control");
            PostMessageW(window, WM_COMMAND, MAKEWPARAM(channel_id, CBN_SELCHANGE), LPARAM(combo));
            if (!wait_until([&] {
                return IsWindowEnabled(GetDlgItem(window, repair_id)) && installed(options).channel == "dev";
            }, 15000)) {
                throw std::runtime_error("Selecting Dev did not install the approved build\n" +
                                         read(options.root / L"logs/setup.log"));
            }
            require(preferred_channel(options.root) == "dev", "Channel selection did not remember Dev");

            // Model an intact cached Live slot so fallback exercises the channel change without another bundle download.
            const auto live_slot = versions / live.version;
            if (!fs::exists(live_slot)) fs::copy(backup, live_slot, fs::copy_options::recursive);
            granted = false;
            PostMessageW(window, WM_COMMAND, MAKEWPARAM(repair_id, BN_CLICKED), 0);
            require(wait_until([&] {
                return (GetWindowLongPtrW(combo, GWL_STYLE) & WS_VISIBLE) == 0 &&
                       IsWindowEnabled(GetDlgItem(window, repair_id)) && installed(options).channel == "live";
            }, 15000), "Revoked access did not hide the selector and reinstall Live");
            require(preferred_channel(options.root) == "live", "Revoked access did not persist the Live fallback");
        } catch (...) {
            failure = std::current_exception();
        }
        if (window) PostMessageW(window, WM_CLOSE, 0, 0);
        else PostThreadMessageW(ui_thread, WM_QUIT, 0, 0);
    });
    auto window_options = options;
    (void)run_window(window_options, false, key);
    drive.join();
    if (failure) std::rethrow_exception(failure);
}

void launcher_control_test() {
    Options player;
    require(player.channel == "live", "Player startup defaults to Live");
    for (bool discord : {false, true}) {
        const auto player_header = launcher_header_layout(false, discord);
        require(!player_header.show_channel && player_header.logs_left + 96 == 506,
                "Without Dev access the channel picker is hidden and Copy logs is aligned to the right");
    }
    const auto live_version = launcher_header_layout(false, true, true);
    const auto dev_version = launcher_header_layout(true, true, true);
    require(live_version.account_top > 55 && live_version.logs_top == 20,
            "The Live title version has room beside the wordmark and Copy logs stays at the top");
    require(dev_version.account_top == dev_version.logs_top && dev_version.logs_top > 55 &&
            dev_version.account_left + dev_version.account_width < dev_version.logs_left,
            "The Dev title version has room beside the wordmark and its lower buttons do not overlap");
    Options fixture{.server = L"http://127.0.0.1:1/", .test = true};
    require(!has_dev_access(fixture), "A loopback server alone cannot grant Dev access");
    fixture.fixture_dev_access = [] { return true; };
    require(launcher_header_layout(has_dev_access(fixture), true).show_channel,
            "Granted access exposes the channel picker");
    fixture.server = live_feed_url;
    require(!has_dev_access(fixture), "The access fixture requires a loopback server");

    PreparationProgress legacy;
    legacy.read("Imported 77 audio files");
    legacy.read("Cached blackmarket-butterfly.pack\r");
    legacy.read("AIMVAL_PREPARE 7 6");
    require(legacy.percent < 0 && legacy.text(68) ==
        L"Preparing game files    1:08 elapsed\n1 file ready    Finished blackmarket butterfly",
        "Older releases report finished files without inventing a percentage");
    legacy.read("Imported ascent.pack in 76940 ms");
    require(legacy.text(130).find(L"2 files ready    Finished ascent") != std::wstring::npos,
            "Count both reused and rebuilt files");

    for (const double frame : {1.0 / 30, 1.0 / 240}) {
        Glide glide;
        glide.target = 1;
        double last = 0;
        for (double time = 0; time < .1; time += frame) {
            glide.step(frame, .35, .004);
            require(glide.value >= last && glide.value < 1, "Glide opens without overshoot");
            last = glide.value;
        }
        const double speed = glide.speed;
        glide.target = 0;
        glide.step(.0001, .35, .004);
        require(std::abs(glide.value - last) < .01 && glide.speed > speed * .9,
                "A reversed glide keeps its position and speed");
        for (double time = 0; time < 1; time += frame) glide.step(frame, .35, .004);
        require(!glide.moving() && glide.value == 0, "Glide settles exactly on its target");
    }
    ProgressDisplay progress;
    require(progress.sample(1) < 0, "Progress starts indeterminate");
    progress.update(40, 1000, true);
    const int interrupted = progress.sample(1080);
    require(interrupted == 2000, "Progress interpolates toward the reported amount");
    progress.update(70, 1080, true);
    require(progress.sample(1080) == interrupted, "Retarget from the displayed value");
    progress.update(35, 1120, true);
    progress.update(-1, 1150, true);
    int previous = interrupted;
    for (std::uint64_t now = 1081; now <= 1280; ++now) {
        const int value = progress.sample(now);
        require(value >= previous && value <= 7000, "Progress stays monotonic through retry updates");
        previous = value;
    }
    require(previous == 7000, "Progress reaches the latest target");
    progress.update(88, 1281, false);
    require(progress.sample(1281) == 8800, "Reduced motion shows progress immediately");
    progress.update(80, 1282, false);
    require(progress.sample(1282) == 8800, "Reduced motion preserves the progress high-water mark");

    const auto owner = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 320, 320,
                                       nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(owner != nullptr, "Create hidden launcher layout fixture");
    const auto combo = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED,
                                       0, 0, 96, 144, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto button = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | BS_OWNERDRAW,
                                         0, 0, 96, 36, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(combo && button, "Create standard launcher controls");
    for (const UINT dpi : {96u, 120u, 144u, 192u}) {
        const int height = MulDiv(theme::launcher_control, dpi, 96);
        SendMessageW(combo, CB_SETITEMHEIGHT, -1, MulDiv(30, dpi, 96));
        MoveWindow(combo, 0, 0, MulDiv(96, dpi, 96), MulDiv(144, dpi, 96), FALSE);
        MoveWindow(button, MulDiv(96, dpi, 96), 0, MulDiv(96, dpi, 96), height, FALSE);
        size_launcher_combo(combo, height);
        RECT combo_bounds{}, button_bounds{};
        require(GetWindowRect(combo, &combo_bounds) && GetWindowRect(button, &button_bounds) &&
                combo_bounds.bottom - combo_bounds.top == height &&
                button_bounds.bottom - button_bounds.top == height,
                "Closed channel and adjacent button use the same height at each DPI");
    }
    DestroyWindow(owner);

    for (const auto& palette : theme::launcher_palettes) {
        for (const UINT dpi : {96u, 144u}) {
            const RECT bounds{0, 0, MulDiv(96, dpi, 96), MulDiv(44, dpi, 96)};
            const auto rest = channel_row_style(palette, bounds, dpi, false, false, false);
            const auto hover = channel_row_style(palette, bounds, dpi, false, true, false);
            const auto chosen = channel_row_style(palette, bounds, dpi, true, false, false);
            const auto highlight = channel_row_style(palette, bounds, dpi, true, true, false);
            const auto disabled = channel_row_style(palette, bounds, dpi, true, false, true);
            require(rest.bounds.left > 0 && bounds.right - rest.bounds.right == rest.bounds.left,
                    "Channel row paint has equal horizontal insets at each DPI");
            require(rest.bounds.top > 0 && bounds.bottom - rest.bounds.bottom == rest.bounds.top,
                    "Channel row paint has breathing room above and below");
            require(rest.fill == palette.panel && hover.fill == palette.hover &&
                    chosen.fill != hover.fill && chosen.text == palette.active_text && highlight.stroke &&
                    disabled.text == palette.muted, "Channel popup distinguishes rest, hover and selection");
        }
    }
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && std::wstring_view(argv[1]) == L"--capture-channel-picker") {
        Options fixture{.root = argv[2], .server = L"http://127.0.0.1:1/",
            .capture = L"player", .test = true};
        const std::wstring_view state = argv[3];
        const std::wstring_view dpi = argv[4];
        if (dpi != L"96" && dpi != L"144") return 2;
        fixture.capture_dpi = dpi == L"96" ? 96 : 144;
        const bool allowed = state == L"visible" || state == L"owner";
        const bool outage = state == L"outage";
        if (!allowed && !outage && state != L"hidden" && state != L"installed" && state != L"signed-out")
            return 2;
        fixture.channel = installed(fixture).channel;
        if (state != L"signed-out") fixture.capture = outage ? L"access-outage" : L"player-signed-in";
        fixture.fixture_dev_access = [allowed, outage, checked = false]() mutable {
            if (outage && checked) throw std::runtime_error(dev_access_unavailable_message);
            checked = true;
            return allowed;
        };
        (void)run_window(fixture, false);
        return 0;
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--smoke") {
        // The parent may remove the marker as soon as it appears.
        const auto dir = executable().parent_path();
        std::ofstream(dir / L"playing-fixture") << "played";
        fs::rename(dir / L"playing-fixture", dir / L"played-fixture");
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
        if (fs::exists(packs / L"hold-import")) {
            std::cout << "Cached jett.pack\nImported sheriff.pack in 20 ms\n"
                         "AIMVAL_PREPARE 5 6\nAIMVAL_FILE ascent.pack" << std::endl;
            Sleep(1000);
        }
        if (fs::exists(packs / L"resume.pack")) {
            std::ofstream(packs / L"resume-hit") << "reused";
        } else {
            std::ofstream(packs / L"resume.pack") << "completed";
        }
        if (fs::exists(packs / L"fail-import")) {
            std::cerr << "aimval_import: fixture error\n";
            return 1;
        }
        if (fs::exists(packs / L"disk-full-import") ||
            (fs::exists(packs / L"disk-full-until-compressed") &&
             GetCompressedFileSizeW((packs / L"reclaim.pack").c_str(), nullptr) >= 1024 * 1024)) {
            std::cerr << "aimval_import: fixture.pack: pack write failed: AIMVAL_DISK_SPACE 2097152 512\n";
            return 1;
        }
        std::ofstream pack(packs / L"fixture.pack");
        pack << (argc == 2 ? "forced" : "repaired");
        return pack ? 0 : 1;
    }
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--coexistence-stand-in") {
        Sleep(60'000);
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
        if (std::wstring_view(argv[1]) == L"--test-client-diagnostics") {
            const fs::path fixture(argv[2]);
            const auto local = fixture / L"local";
            const auto logs = local / L"AimVal/logs";
            Options options;
            options.root = fixture / L"install";
            fs::create_directories(logs);
            fs::create_directories(options.root);
            require(_wputenv_s(L"LOCALAPPDATA", local.c_str()) == 0, "Set fixture local data folder");
            std::ofstream(options.root / L".aimval-install") << "AimVal";
            std::ofstream(logs / L"aimval.log") << "Fallback startup\n";
            std::ofstream(logs / L"client-error.txt") << "Fallback crash token=private-client-token\n";
            const auto report = launcher_diagnostics(options, L"Launching", L"Client failed");
            require(report.find(L"Fallback startup") != report.npos && report.find(L"Fallback crash") != report.npos &&
                    report.find(L"private-client-token") == report.npos,
                    "Copy logs includes local client logs with sensitive data removed");
            return 0;
        }
        launcher_control_test();
        {
            const auto safe = redact_diagnostics(
                LR"(token="private-token" session: session-secret password='private-pass'
Authorization: Bearer private-auth
auth=private-auth-value invite_code=private-invite
user@example.net 192.0.2.10 [2001:db8::99] ::1 ::ffff:192.0.2.10
C:\Users\private-user\AimVal D:\PRIVATE-USER\Games
aimval://join/private-code https://example.net/?key=private-key
Keep this line.)", L"private-user");
            require(safe.find(L"private-") == safe.npos && safe.find(L"PRIVATE-USER") == safe.npos &&
                    safe.find(L"192.0.2.10") == safe.npos && safe.find(L"2001:db8::99") == safe.npos &&
                    safe.find(L"::1") == safe.npos && safe.find(L"::ffff") == safe.npos &&
                    safe.find(L"user@example.net") == safe.npos && safe.find(L"Keep this line.") != safe.npos,
                    "Redact private data without removing the rest of the report");
            Options diagnostic_options;
            diagnostic_options.root = fs::path(argv[1]);
            const auto report = launcher_diagnostics(diagnostic_options, L"Fixture step", L"Fixture error");
            require(report.find(L"Fixture step") != report.npos && report.find(L"Fixture error") != report.npos &&
                    report.find(L"Free disk space:") != report.npos, "Diagnostic report contains step, error and disk space");
        }
        {
            const auto& frame = fixture_zstd_frame;
            const auto base = fs::temp_directory_path() /
                ("aimval-unpack-" + std::to_string(GetCurrentProcessId()));
            fs::create_directories(base);
            const auto write_bytes = [&](const fs::path& path, std::size_t count) {
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(frame), static_cast<std::streamsize>(count));
            };
            write_bytes(base / "ok.zst", sizeof frame);
            std::uint64_t unpacked = 0;
            unpack_zstd(base / "ok.zst", base / "ok.bin", 100, [&](std::uint64_t bytes) { unpacked = bytes; });
            require(read(base / "ok.bin") == std::string(100, 'A') && unpacked == 100, "Unpack output and progress");
            const auto partial = base / "fixture.partial";
            fs::copy_file(base / "ok.bin", partial, fs::copy_options::overwrite_existing);
            const File expected{"aimval_import.exe", 100, sha256(base / "ok.bin")};
            {
                const auto lock = CreateFileW(partial.c_str(), GENERIC_READ, 0, nullptr,
                                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                require(lock != INVALID_HANDLE_VALUE, "Cannot lock partial verification fixture");
                const Handle guard(lock, CloseHandle);
                const auto start = GetTickCount64();
                try {
                    verify_download(partial, expected);
                    require(false, "Locked partial must fail verification");
                } catch (const DownloadVerificationError& error) {
                    require(GetTickCount64() - start >= 450, "Verification must retry sharing violations");
                    const auto message = player_error(wide(error.what()));
                    require(message.find(L"aimval_import.exe") != message.npos &&
                            message.find(L"Windows error " + std::to_wstring(ERROR_SHARING_VIOLATION)) != message.npos &&
                            message.find(L"Select Retry") != message.npos,
                            "Report the locked file and Windows cause to the player");
                }
            }
            require(verify_download(partial, expected), "Verify the preserved partial after releasing the lock");
            std::ofstream(partial, std::ios::binary | std::ios::trunc) << std::string(100, 'B');
            require(!verify_download(partial, expected), "Reject readable corruption with the correct size");
            fs::remove(partial);
            rejects([&] { verify_download(partial, expected); }, "file missing");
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
        gateway_retry_test(root);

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
            DownloadSession busy;
            std::atomic<std::uint64_t> retry_at{};
            busy.retry_at = &retry_at;
            int retries = 0;
            busy.notice = [&](std::string, std::string detail) {
                require(detail.starts_with("HTTP 503"), "Keep the server response in diagnostics");
                require(detail.ends_with("wait_ms=1000") && retry_at.load() > GetTickCount64(),
                        "A zero Retry-After must still give all workers a cooldown");
                ++retries;
            };
            rejects([&] { busy.download(std::wstring(base_url) + L"busy", L"fixture-access-key",
                                        root / L"busy.partial"); }, "HTTP status 503");
            require(retries == 8, "A busy server must not cause an endless retry loop");
        }
        {
            Options invalid;
            invalid.root = pointer / L"game";
            rejects([&] { apply_release(invalid, [](std::wstring, int) {}, nullptr, key); },
                    "path contains a file");
            const auto saved = root / L"cancel.partial";
            const auto address = std::wstring(base_url) + L"blobs/" + wide(manifest.files.front().hash);
            std::atomic<bool> cancel{};
            rejects([&] {
                session.download(address, L"fixture-access-key", saved,
                    [&](std::uint64_t, std::uint64_t) { cancel = true; }, &cancel);
            }, "cancelled");
            const auto offset = fs::file_size(saved);
            require(offset && offset < manifest.files.front().size, "Cancel must preserve a partial file");
            DownloadSession restart;
            bool resumed = false;
            restart.notice = [&](std::string, std::string detail) {
                resumed |= detail == "HTTP 200 ignored Range at " + std::to_string(offset);
            };
            restart.download(address, L"fixture-access-key", saved);
            require(resumed, "A new session must request the saved offset before restarting");
            verify_file(saved, manifest.files.front());
        }
        {
            Options live_opts;
            live_opts.root = root / L"live install \u4e2d";
            live_opts.server = base_url;
            live_opts.channel = "live";
            live_opts.key = L"fixture-access-key";
            live_opts.test = true;
            live_opts.client_watch = client_stand_in_name;
            std::ofstream(root / L"restart-download") << "fixture";
            int last = -1;
            bool decreased = false, stalled = false, throttled = false, zero = false, midway = false;
            apply_release(live_opts, [&](std::wstring label, int percent) {
                if (!label.starts_with(L"Downloading AimVal")) return;
                decreased |= percent < last;
                midway |= percent > 0 && percent < 100;
                last = percent;
                stalled |= label.find(L"Download interrupted") != label.npos;
                throttled |= label.find(L"Server busy") != label.npos;
                zero |= label.find(L" 0 B/s") != label.npos;
            }, nullptr, key);
            fs::remove(root / L"restart-download");
            require(midway && !decreased && last > 0, "An ignored Range must not reverse download progress");
            require(stalled && throttled && !zero, "Show retry and throttling instead of zero speed");
            const auto error = setup_error(live_opts, L"data/alpha: Download HTTP status 503");
            require(error.find(L"Wait a few minutes") != error.npos && error.find(L"setup.log") != error.npos,
                    "A persistent server failure must point to the log and suggest a retry");
            const auto log = read(live_opts.root / L"logs/setup.log");
            require(log.find("data/alpha: Download HTTP status 503") != log.npos, "Log the final error");
            require(log.find("HTTP 429") != log.npos && log.find("HTTP 200 ignored Range") != log.npos &&
                    log.find("fixture-access-key") == log.npos, "Keep retry evidence without credentials");
            require(fs::is_empty(live_opts.root / L"downloads"), "Clear partials after recovery");
            const auto data = live_opts.root / L"versions" / installed(live_opts).slot / L"data";
            require(fs::equivalent(data.parent_path() / L"aimval.exe", data.parent_path() / L"aimval_import.exe"),
                    "Fresh installs should share identical files on NTFS");
            require(read(data / L"alpha") == "alpha" && read(data / L"beta") == "beta",
                    "Bundled files must be installed in manifest order");
            require(fs::equivalent(data / L"alpha", data / L"alpha-alias"),
                    "Install every alias from one verified bundle member");
            live_opts.root = root / L"bundle-fallback";
            apply_release(live_opts, [](std::wstring, int) {}, nullptr, key);
            const auto fallback = live_opts.root / L"versions" / installed(live_opts).slot / L"data";
            require(read(fallback / L"alpha") == "alpha" && read(fallback / L"beta") == "beta",
                    "A corrupt bundle must fall back to verified individual downloads");
            fs::remove(fallback / L"alpha-alias");
            fs::remove(fallback / L"alpha");
            live_opts.repair = true;
            const auto coordinator = std::this_thread::get_id();
            int ready_count = 0;
            apply_release(live_opts, [&](std::wstring label, int percent) {
                require(std::this_thread::get_id() == coordinator, "Only the coordinator reports repair progress");
                if (label == L"Downloaded files ready 100%" && percent == 100) ++ready_count;
            }, nullptr, key);
            require(ready_count == 1, "A short repair must announce completion once");
            require(read(live_opts.root / L"versions" / installed(live_opts).slot / L"data/alpha") == "alpha",
                    "A sparse repair must download only the missing file");

            live_opts.repair = false;
            const auto bundle_name = read(root / L"bundle-digest") + ".bundle";
            for (bool extracted : {false, true}) {
                live_opts.root = root / (extracted ? L"bundle-extracted" : L"bundle-interrupted");
                const auto downloads = live_opts.root / L"downloads";
                fs::create_directories(downloads);
                std::ofstream(live_opts.root / L".aimval-install") << "AimVal";
                std::ofstream(downloads / bundle_name) << (extracted ? "alphabeta" : "alp");
                if (extracted) {
                    const auto staging = live_opts.root / L"versions/.staging/data";
                    fs::create_directories(staging);
                    std::ofstream(staging / L"alpha") << "alpha";
                    std::ofstream(staging / L"alpha-alias") << "alpha";
                }
                apply_release(live_opts, [](std::wstring, int) {}, nullptr, key);
                const auto resumed = live_opts.root / L"versions" / installed(live_opts).slot / L"data";
                require(read(resumed / L"alpha") == "alpha" && read(resumed / L"beta") == "beta",
                        "Resume a partial transfer and reuse a complete bundle after interrupted extraction");
                require(fs::is_empty(downloads), "Clear the bundle after resuming");
            }

            Options dev_opts;
            dev_opts.root = root / L"dev-install";
            dev_opts.server = base_url;
            dev_opts.channel = "dev";
            dev_opts.key = L"fixture-dev-key";
            dev_opts.test = true;
            dev_opts.client_watch = client_stand_in_name;
            const auto apply_dev = [&] { apply_release(dev_opts, [](std::wstring, int) {}, nullptr, key); };
            rejects(apply_dev, "Dev access is unavailable");
            require(!fs::exists(dev_opts.root), "Denied Dev request cannot create or switch an install");
            bool dev_granted = true;
            dev_opts.fixture_dev_access = [&] { return dev_granted; };
            const auto dev_upstream = dev_opts.root / L"content" / std::string(40, 'b') / L"upstream" / L"app" / L"site";
            fs::create_directories(dev_upstream);
            fs::copy_file(root / L"content-fixture", dev_upstream / L"test.txt");
            std::ofstream(dev_opts.root / L".aimval-install") << "AimVal";
            apply_dev();
            require(fs::exists(dev_opts.root / L"versions" / L"resume-fixture" / L"aimval.exe") &&
                    installed(dev_opts).channel == "dev" && preferred_channel(dev_opts.root) == "dev",
                    "Granted Dev update installs and remembers the Dev channel");
            dev_granted = false;
            rejects([&] { play(dev_opts); }, "Dev access is unavailable");
            rejects(apply_dev, "Dev access is unavailable");
            std::ofstream(dev_opts.root / L"launcher.json") << R"({"channel":"dev","key":"legacy"})";
            require(preferred_channel(dev_opts.root) == "live", "Legacy Dev preference resolves to Live");
            channel_switch_test(live_opts, root, key);
        }
        repair_test(root, base_url);
        resume_test(root, base_url);
        openvaim_test(root);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
