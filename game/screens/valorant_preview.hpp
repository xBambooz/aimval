#pragma once

#include "player_settings.hpp"
#include "valorant_import.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace aimval {

struct ImportDiffEntry {
    std::string label;
    std::string before;
    std::string after;
};

struct ImportPreview {
    bool changed{};
    ValorantImport imported;
    std::vector<ImportDiffEntry> diffs;
    std::vector<std::filesystem::path> files;
    std::size_t profile{};
};

struct ValorantAccountFiles {
    std::string account_id;
    std::vector<std::filesystem::path> files;
};

std::filesystem::path import_backup_path(const std::filesystem::path& settings_path);
bool has_import_backup(const std::filesystem::path& settings_path);

std::vector<ValorantAccountFiles> discover_valorant_accounts(
    const std::filesystem::path& config_root, bool check_running = true);

ImportPreview preview_valorant_import(const std::vector<std::filesystem::path>& files,
                                      bool check_running = true,
                                      std::optional<std::size_t> profile = std::nullopt);

void apply_valorant_import(const std::filesystem::path& settings_path,
                           const PlayerSettings& current, const PlayerSettings& next);

PlayerSettings undo_valorant_import(const std::filesystem::path& settings_path,
                                    const PlayerSettings& defaults);

}
