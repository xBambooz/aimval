#pragma once
#include "installer.hpp"
#include <mutex>
#include <stop_token>

namespace av::installer {
struct Options {
    std::filesystem::path root;
    std::filesystem::path mirror;
    // An openVaim install whose identical files are shared instead of downloaded. Empty: none.
    std::filesystem::path openvaim;
    std::wstring server{live_feed_url};
    std::string channel = "live";
    // Legacy HTTP fixture header. Production releases never read or send it.
    std::wstring key;
    // In-process tests can exercise changes to access without touching the account file.
    std::function<bool()> fixture_dev_access;
    // Deterministic launch-layout mutation in the native distribution test harness only.
    std::function<void()> fixture_before_launch_layout_check;
    std::wstring invite;
    std::string updates;
    // True for aimval://updates and aimval://updates/<version>. A bare updates link has an
    // empty version but still asks for notes only.
    bool notes_requested = false;
    std::wstring capture;
    unsigned capture_dpi{};
    bool test = false;
    bool headless = false;
    bool play = false;
    bool repair = false;
    bool uninstall = false;
    bool uninstall_complete = false;
    bool desktop = true;
    std::wstring coexistence_watch;
    std::wstring client_watch;
};

struct Installed {
    std::string version;
    std::string slot;
    std::string content;
    std::string notes;
    std::string channel;
};

struct UpdateControl {
    std::string verified_slot;
    std::atomic<bool> override_wait{};
    std::atomic<bool> cancelled{};
    std::atomic<bool> waiting{};
    std::atomic<unsigned> waiting_for_aimval{};
    std::atomic<bool> shared_import{};
    std::wstring coexistence_watch;

    bool pause_for_valorant(bool headless = false);

private:
    std::mutex scan_mutex;
    unsigned long long next_scan{};
    unsigned long long wait_started{};
    bool game_running{};
};

inline constexpr auto update_wait_message = L"Close VALORANT to continue, or select Update now.";
inline constexpr auto aimval_wait_message = L"Close the AimVal game to continue the update.";
inline constexpr auto import_wait_message = L"Preparing game files. You can play when this finishes.";
using Progress = std::function<void(std::wstring, int)>;
std::wstring disk_space_message(const std::filesystem::path& path, std::uint64_t required, std::uint64_t available);
std::wstring wide(std::string_view value);
std::string utf8(std::wstring_view value);
std::filesystem::path executable();
Options arguments(bool setup);
std::string preferred_channel(const std::filesystem::path& root);
bool has_dev_access(const Options& options, bool require_available = false);
void check_install_root(const std::filesystem::path& root);
std::wstring setup_log(const Options& options, std::string_view message);
std::wstring setup_error(const Options& options, std::wstring message);
std::wstring player_error(std::wstring message);
Installed installed(const Options& options);
// Signed notes saved for an installed version, or the current notes when version is empty.
// Returns an empty string when no notes were saved for that exact version.
std::string saved_notes(const Options& options, std::string_view version);
// Encodes the join invite and notes request a second protocol launch hands to the launcher
// window already open for this install folder. Returns an empty string when there is neither.
std::string launcher_request(const Options& options);
// Applies one encoded request. Returns false for an empty or unrecognized payload. When
// join is not null it is set to true for a join invite so the caller can start the game.
bool apply_launcher_request(std::string_view text, Options& options, bool* join = nullptr);
// Request file name from a fixed-width write time, so lexicographic sorting is arrival order.
std::wstring launcher_request_name(unsigned long long write_ticks, unsigned process_id,
                                   unsigned sequence);
// True for a notes-only launch: an updates request with no capture harness. Such a launch
// must not run the update check.
bool notes_only_launch(const Options& options, bool setup);
bool can_reuse_install(const Options& options, const Installed& state, std::string_view verified_slot,
                       std::string_view verification_key = public_key());
// Hands a notes or join request to the launcher window already open for this install folder.
// An empty payload is still forwarded: the receiving window raises itself and changes nothing.
bool forward_launcher_request(const Options& options);
// True when a duplicate launcher process must exit and let the open window handle the launch.
// False for headless channel work and uninstall, which keep their own process.
bool hand_off_launcher_request(const Options& options);

bool apply_release(const Options& options, const Progress& progress,
                   UpdateControl* control = nullptr,
                   std::string_view verification_key = public_key());
using VerifiedFileLock = std::unique_ptr<void, void(*)(void*)>;
[[nodiscard]] VerifiedFileLock verify_installed_launcher(
    const Options& options, std::string_view verification_key = public_key());
using ConfirmUnverifiedDlls = std::function<bool(const std::wstring&)>;
void play(const Options& options, std::string_view verification_key = public_key(),
          const ConfirmUnverifiedDlls& confirm_extra_dlls = {});
void save_pack_space(const Options& options, std::stop_token stop, const Progress& progress = {});
void finish_setup(const Options& options, const Progress& progress);
void open_launcher(const Options& options);
void uninstall(const Options& options);
bool run_window(Options& options, bool setup, std::string_view verification_key = public_key(),
                std::wstring_view startup_error = {});
int distribution_main(bool setup);
}
