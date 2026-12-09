#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <optional>
#include <mutex>
#include <condition_variable>
#include <thread>

namespace aimval {

bool needs_update(std::string_view running, std::string_view channel);
bool toast_visible(bool menu_screen, bool modal_open, std::string_view dismissed_version,
                   const std::optional<std::string>& available);
std::optional<std::string> read_pending_update(const std::filesystem::path& path);
void write_pending_update(const std::filesystem::path& path, std::string_view version);
std::wstring update_launcher_command(const std::filesystem::path& root);
bool update_and_restart(const std::filesystem::path& root);

class UpdateWatcher {
public:
    explicit UpdateWatcher(const std::filesystem::path& executable_folder);
    ~UpdateWatcher();
    UpdateWatcher(const UpdateWatcher&) = delete;
    UpdateWatcher& operator=(const UpdateWatcher&) = delete;
    std::optional<std::string> available() const;
private:
    void run();
    std::filesystem::path root_, pending_path_;
    std::string running_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stopped_ = false;
    std::optional<std::string> pending_;
    std::thread worker_;
};

// Value of the slot's version.json, or current.json for the same slot, when the executable
// folder is <install root>/versions/<slot>. The argument is the folder that contains
// aimval.exe, matching av::executable_folder(). Returns an empty string for a checkout build
// outside the launcher layout.
std::string running_build_version(const std::filesystem::path& executable_folder);

// aimval://updates or aimval://updates/<version>. An invalid version yields an empty
// string so the caller can leave the button inert instead of creating a bad protocol call.
std::wstring updates_uri(std::string_view version);

// Opens the launcher through the registered aimval:// protocol. The launcher owns updates;
// the game only asks it to show the notes for this build.
bool open_updates_notes(std::string_view version);

}  // namespace aimval
