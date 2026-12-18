#pragma once

#include "account_profile.hpp"
#include "../../game/services/workshop.hpp"

namespace aimval {

inline bool save_workshop_session(const std::filesystem::path& directory, const av::workshop::WorkshopSession& session,
                                  std::chrono::system_clock::time_point now = std::chrono::system_clock::now())
{
    if (directory.empty()) return false;
    try {
        nlohmann::json value = {{"token", session.token}, {"user", {{"name", session.name}}}, {"expiresUtc", session.expiresUtc}};
        av::workshop::parse_session(value, now);
        return TokenStore::save(directory / "workshop.token", value.dump());
    } catch (...) { return false; }
}

inline std::optional<av::workshop::WorkshopSession> load_workshop_session(
    const std::filesystem::path& directory, std::chrono::system_clock::time_point now = std::chrono::system_clock::now())
{
    if (directory.empty()) return std::nullopt;
    try {
        return av::workshop::parse_session(nlohmann::json::parse(TokenStore::load(directory / "workshop.token")), now);
    } catch (...) { return std::nullopt; }
}

inline bool remove_workshop_session(const std::filesystem::path& directory)
{
    return !directory.empty() && TokenStore::remove(directory / "workshop.token");
}

}
