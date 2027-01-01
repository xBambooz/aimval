#pragma once

#include "player_settings.hpp"

#include <functional>

namespace aimval {

// One supported value found in the files, ready to apply to the player's settings.
struct ValorantChange {
    std::string label;
    std::string value;
    std::function<void(PlayerSettings&)> apply;
};

struct ValorantProfile {
    std::string name;
    nlohmann::json crosshair;
    bool active{};
};

// One saved crosshair profile from a local VALORANT account folder. The account id keeps
// profiles from different accounts apart in the picker.
struct LocalValorantProfile {
    std::string account;
    ValorantProfile profile;
};

struct ValorantImport {
    std::vector<ValorantChange> changes;
    std::vector<ValorantProfile> profiles;
    std::vector<std::string> warnings;
    int unhandled{};

    [[nodiscard]] std::size_t active_profile() const;
    [[nodiscard]] PlayerSettings apply(PlayerSettings, std::size_t profile) const;
};

std::filesystem::path valorant_config_root();
bool valorant_running();
// Reads every saved crosshair profile under the local VALORANT config root, newest account
// first. Read only: it never checks for or touches a running game and never writes a file.
std::vector<LocalValorantProfile> read_local_crosshair_profiles(
    const std::filesystem::path& config_root);
std::string format_keybind_code(unsigned vk);
ValorantImport read_valorant(const std::vector<std::filesystem::path>&,
                             const std::filesystem::path& config_root = valorant_config_root());
bool import_valorant(const std::vector<std::filesystem::path>&, PlayerSettings&);

}
