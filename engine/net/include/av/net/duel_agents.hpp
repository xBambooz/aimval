#pragma once

#include <array>

namespace av::net {

struct DuelAgentInfo {
    const char* id;
    const char* name;
};

// Vulcan (KAY/O Glitched with 8 team colors) plus all 30 VALORANT agents (including standard KAY/O).
inline constexpr std::array<DuelAgentInfo, 31> duel_agents{{
    {"vulcan", "Vulcan"},
    {"astra", "Astra"},
    {"breach", "Breach"},
    {"brimstone", "Brimstone"},
    {"chamber", "Chamber"},
    {"clove", "Clove"},
    {"cypher", "Cypher"},
    {"deadlock", "Deadlock"},
    {"fade", "Fade"},
    {"gekko", "Gekko"},
    {"harbor", "Harbor"},
    {"hush", "Hush"},
    {"iso", "Iso"},
    {"jett", "Jett"},
    {"kayo", "KAY/O"},
    {"killjoy", "Killjoy"},
    {"miks", "Miks"},
    {"neon", "Neon"},
    {"omen", "Omen"},
    {"phoenix", "Phoenix"},
    {"raze", "Raze"},
    {"reyna", "Reyna"},
    {"sage", "Sage"},
    {"skye", "Skye"},
    {"sova", "Sova"},
    {"tejo", "Tejo"},
    {"veto", "Veto"},
    {"viper", "Viper"},
    {"vyse", "Vyse"},
    {"waylay", "Waylay"},
    {"yoru", "Yoru"},
}};

} // namespace av::net
