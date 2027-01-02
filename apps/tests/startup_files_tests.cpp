#include "startup_files.hpp"

#include <doctest/doctest.h>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>

namespace fs = std::filesystem;

namespace {

struct StartupFiles {
    fs::path root = fs::temp_directory_path() /
        ("aimval-startup-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));

    StartupFiles() { fs::create_directory(root); }

    ~StartupFiles()
    {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

struct RestoreAppData {
    std::wstring previous;

    RestoreAppData()
    {
        if (const auto value = _wgetenv(L"APPDATA")) {
            previous = value;
        }
    }

    ~RestoreAppData() { _wputenv_s(L"APPDATA", previous.c_str()); }
};

std::string contents(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file.good());
    return {std::istreambuf_iterator<char>(file), {}};
}

}

#ifdef _WIN32
TEST_CASE("client startup uses APPDATA or the Windows roaming folder for settings")
{
    const RestoreAppData restore;
    const fs::path override_path = LR"(C:\aimval-startup-test)";
    REQUIRE(_wputenv_s(L"APPDATA", override_path.c_str()) == 0);
    CHECK(aimval::player_settings_path() == override_path / "AimVal" / "settings.json");

    REQUIRE(_wputenv_s(L"APPDATA", L"") == 0);
    PWSTR known = nullptr;
    const auto result = SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(known, CoTaskMemFree);
    REQUIRE(SUCCEEDED(result));
    REQUIRE(folder.get() != nullptr);
    CHECK(aimval::player_settings_path() == fs::path(folder.get()) / "AimVal" / "settings.json");
}
#endif

TEST_CASE_FIXTURE(StartupFiles, "client startup preserves malformed settings and keeps earlier copies")
{
    auto path = root / "settings.json";
    aimval::PlayerSettings defaults;
    defaults.cap = 144;
    std::ofstream(path) << "{";
    CHECK(aimval::load_startup_settings(path, defaults).cap == 144);
    REQUIRE(path == root / "settings.json");
    CHECK(contents(root / "settings.json.damaged-1") == "{");
    CHECK(contents(path) == "{");

    std::ofstream(path) << "[]";
    CHECK(aimval::load_startup_settings(path, defaults).cap == 144);
    REQUIRE(path == root / "settings.json");
    CHECK(contents(root / "settings.json.damaged-1") == "{");
    CHECK(contents(root / "settings.json.damaged-2") == "[]");
}

TEST_CASE_FIXTURE(StartupFiles, "client startup keeps existing behavior for missing and valid settings")
{
    auto path = root / "settings.json";
    aimval::PlayerSettings defaults;
    defaults.cap = 144;
    CHECK(aimval::load_startup_settings(path, defaults).cap == 144);
    CHECK(path == root / "settings.json");
    CHECK_FALSE(fs::exists(path));

    std::ofstream(path) << R"({"cap":240,"borderless":"wrong type"})";
    CHECK(aimval::load_startup_settings(path, defaults).cap == 240);
    CHECK(path == root / "settings.json");
    CHECK_FALSE(fs::exists(root / "settings.json.damaged-1"));
}

TEST_CASE_FIXTURE(StartupFiles, "client startup persists the skip death animation setting")
{
    const auto path = root / "settings.json";
    aimval::PlayerSettings settings;
    CHECK_FALSE(settings.skip_death_cam);
    std::ofstream(path) << "{}";
    CHECK_FALSE(aimval::load_player_settings(path, {}).skip_death_cam);

    settings.skip_death_cam = true;
    aimval::save_player_settings(path, settings);
    CHECK(aimval::load_player_settings(path, {}).skip_death_cam);

    settings.skip_death_cam = false;
    aimval::save_player_settings(path, settings);
    aimval::PlayerSettings defaults;
    defaults.skip_death_cam = true;
    CHECK_FALSE(aimval::load_player_settings(path, defaults).skip_death_cam);
}

#ifdef _WIN32
TEST_CASE_FIXTURE(StartupFiles, "client startup disables saves if an unreadable settings file cannot be copied")
{
    const auto original = root / "settings.json";
    auto path = original;
    std::ofstream(path) << "{";
    aimval::PlayerSettings defaults;
    defaults.cap = 144;
    {
        const auto handle = CreateFileW(original.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(handle != INVALID_HANDLE_VALUE);
        const std::unique_ptr<void, decltype(&CloseHandle)> locked(handle, CloseHandle);
        CHECK(aimval::load_startup_settings(path, defaults).cap == 144);
        CHECK(path.empty());
    }
    CHECK(contents(original) == "{");
}
#endif

TEST_CASE_FIXTURE(StartupFiles, "client startup chooses a log folder by opening both files")
{
    const auto install = root / "install";
    const auto fallback = root / "local" / "AimVal" / "logs";
    fs::create_directory(install);
    CHECK(aimval::open_startup_log(install, fallback) == install);
    CHECK(fs::is_regular_file(install / "aimval.log"));
    CHECK(fs::is_regular_file(install / "client-error.txt"));
    CHECK_FALSE(fs::exists(fallback));

    REQUIRE(av::set_log_file(L"NUL"));
    fs::remove(install / "client-error.txt");
    fs::create_directory(install / "client-error.txt");
    CHECK(aimval::open_startup_log(install, fallback) == fallback);
    CHECK(fs::is_regular_file(fallback / "aimval.log"));
    CHECK(fs::is_regular_file(fallback / "client-error.txt"));

    REQUIRE(av::set_log_file(L"NUL"));
    fs::remove(fallback / "aimval.log");
    fs::create_directory(fallback / "aimval.log");
    CHECK(aimval::open_startup_log(install, fallback).empty());
}
