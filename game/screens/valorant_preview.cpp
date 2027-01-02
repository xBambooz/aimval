#include "valorant_preview.hpp"
#include "valorant_import.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <stdexcept>
#include <system_error>

namespace aimval {
namespace fs = std::filesystem;
fs::path import_backup_path(const fs::path& settings_path)
{
    if (settings_path.empty()) {
        return {};
    }
    return settings_path.parent_path() / (settings_path.stem().wstring() + L".import-backup.json");
}

bool has_import_backup(const fs::path& settings_path)
{
    const auto backup = import_backup_path(settings_path);
    std::error_code ignored;
    return !backup.empty() && fs::is_regular_file(backup, ignored);
}

std::vector<ValorantAccountFiles> discover_valorant_accounts(const fs::path& config_root,
                                                             bool check_running)
{
    if (check_running && valorant_running()) {
        throw std::runtime_error("Close VALORANT before importing.");
    }
    std::vector<std::pair<fs::file_time_type, ValorantAccountFiles>> found;
    std::error_code ec;
    if (config_root.empty() || !fs::is_directory(config_root, ec)) {
        return {};
    }
    for (const auto& entry : fs::directory_iterator(config_root, ec)) {
        if (!entry.is_directory(ec)) {
            continue;
        }
        ValorantAccountFiles account;
        account.account_id = entry.path().filename().string();
        fs::file_time_type newest{};
        const std::array<fs::path, 3> candidates{
            entry.path() / "Windows" / "RiotUserSettings.ini",
            entry.path() / "WindowsClient" / "BackupKeybinds.json",
            entry.path() / "WindowsClient" / "GameUserSettings.ini",
        };
        for (const auto& candidate : candidates) {
            if (fs::is_regular_file(candidate, ec)) {
                account.files.push_back(candidate);
                const auto mtime = fs::last_write_time(candidate, ec);
                if (!ec && mtime > newest) {
                    newest = mtime;
                }
            }
        }
        if (!account.files.empty()) {
            found.emplace_back(newest, std::move(account));
        }
    }
    std::ranges::sort(found, [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<ValorantAccountFiles> result;
    result.reserve(found.size());
    for (auto& [time, account] : found) {
        result.push_back(std::move(account));
    }
    return result;
}

ImportPreview preview_valorant_import(const std::vector<fs::path>& files,
                                      bool check_running,
                                      std::optional<std::size_t> profile)
{
    if (check_running && valorant_running()) {
        throw std::runtime_error("Close VALORANT before importing.");
    }
    ImportPreview preview;
    preview.files = files;
    preview.imported = read_valorant(files);
    preview.profile = profile.value_or(preview.imported.active_profile());
    preview.changed = !preview.imported.changes.empty() || !preview.imported.profiles.empty();
    for (const auto& change : preview.imported.changes) {
        preview.diffs.push_back({change.label, {}, change.value});
    }
    return preview;
}

void apply_valorant_import(const fs::path& settings_path, const PlayerSettings& current,
                           const PlayerSettings& next)
{
    if (!settings_path.empty()) {
        const auto backup = import_backup_path(settings_path);
        save_player_settings(backup, current);
        save_player_settings(settings_path, next);
    }
}

PlayerSettings undo_valorant_import(const fs::path& settings_path, const PlayerSettings& defaults)
{
    const auto backup = import_backup_path(settings_path);
    std::error_code ec;
    if (backup.empty() || !fs::is_regular_file(backup, ec)) {
        throw std::runtime_error("No import backup is available to undo.");
    }
    auto restored = load_player_settings(backup, defaults);
    // An import backup predates any guide shown since that import.
    try {
        const auto current = load_player_settings(settings_path, defaults);
        restored.welcome_seen = current.welcome_seen;
        restored.welcome_news_version = current.welcome_news_version;
    } catch (const std::exception&) {
        // Undo can also recover an unreadable current settings file.
    }
    save_player_settings(settings_path, restored);
    fs::remove(backup, ec);
    return restored;
}

}
