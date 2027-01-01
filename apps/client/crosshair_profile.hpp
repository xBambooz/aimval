#pragma once

#include <nlohmann/json.hpp>

#include <memory>

namespace aimval {

// Keep queued frames independent of subsequent settings edits.
inline void refresh_crosshair_profile(std::shared_ptr<const nlohmann::json>& snapshot,
                                      const nlohmann::json& settings)
{
    if (!snapshot || *snapshot != settings)
        snapshot = std::make_shared<const nlohmann::json>(settings);
}

}
