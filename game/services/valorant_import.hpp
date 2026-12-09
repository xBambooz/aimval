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
std::string format_keybind_code(unsigned vk);
ValorantImport read_valorant(const std::vector<std::filesystem::path>&);
bool import_valorant(const std::vector<std::filesystem::path>&, PlayerSettings&);

}
