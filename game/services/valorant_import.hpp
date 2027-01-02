#pragma once

#include "player_settings.hpp"

#include <functional>
#include <optional>
#include <utility>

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

enum class LocalCrosshairStatus { ready, missing_config, no_profiles, unreadable };

struct LocalCrosshairProfiles {
    LocalCrosshairStatus status{LocalCrosshairStatus::unreadable};
    std::vector<ValorantProfile> profiles;
};

class CrosshairUndo {
public:
    bool apply(nlohmann::json& current, nlohmann::json next)
    {
        if (current == next) return false;
        previous_ = std::exchange(current, std::move(next));
        return true;
    }

    bool restore(nlohmann::json& current)
    {
        if (!previous_) return false;
        current = std::move(*previous_);
        previous_.reset();
        return true;
    }

    explicit operator bool() const { return previous_.has_value(); }

private:
    std::optional<nlohmann::json> previous_;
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
// Reads only the last-used local account. The account ID stays inside this function.
LocalCrosshairProfiles read_local_crosshair_profiles(const std::filesystem::path& config_root);
std::string format_keybind_code(unsigned vk);
ValorantImport read_valorant(const std::vector<std::filesystem::path>&,
                             const std::filesystem::path& config_root = valorant_config_root());
bool import_valorant(const std::vector<std::filesystem::path>&, PlayerSettings&);

}
