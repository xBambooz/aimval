#pragma once

#include "av/sim/weapons.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {

// Every Duel opponent uses the KAY/O rig. The renderer and the combat report share this id.
inline constexpr std::string_view duel_agent_id = "kayo";

struct CombatHitBreakdown {
    int head{0};
    int body{0};
    int legs{0};

    [[nodiscard]] int total_hits() const noexcept { return head + body + legs; }
    bool operator==(const CombatHitBreakdown&) const = default;
};

struct CombatParticipantReport {
    std::string player_name;
    std::string agent_id;
    std::string agent_name;
    // 0..7 Vulcan KAY/O portrait, -1 for the stock portrait.
    int agent_color{-1};
    std::string weapon_id;
    std::string weapon_name;
    bool is_killer{false};
    double damage_dealt{0};
    double damage_taken{0};
    CombatHitBreakdown hits_dealt;
    CombatHitBreakdown hits_taken;

    void record(bool dealt, av::sim::HitZone zone, double damage)
    {
        if (damage <= 0) return;
        (dealt ? damage_dealt : damage_taken) += damage;
        auto& hits = dealt ? hits_dealt : hits_taken;
        switch (zone) {
        case av::sim::HitZone::head: ++hits.head; break;
        case av::sim::HitZone::body: ++hits.body; break;
        case av::sim::HitZone::legs: ++hits.legs; break;
        }
    }

    bool operator==(const CombatParticipantReport&) const = default;
};

struct CombatReport {
    bool active{false};
    std::string killer_player_name;
    std::string killer_agent_id;
    std::string killer_agent_name;
    int killer_agent_color{-1};
    std::string killer_weapon_id;
    std::string killer_weapon_name;
    int killer_health{0};
    int killer_armor{0};
    std::vector<CombatParticipantReport> opponents;

    void set_killer(const CombatParticipantReport& opponent, double health, double armor)
    {
        killer_player_name = opponent.player_name;
        killer_agent_id = opponent.agent_id;
        killer_agent_name = opponent.agent_name;
        killer_agent_color = opponent.agent_color;
        killer_weapon_id = opponent.weapon_id;
        killer_weapon_name = opponent.weapon_name;
        // A simultaneous kill reports zero health. Keep the killer block readable.
        killer_health = static_cast<int>(std::max(1L, std::lround(health)));
        killer_armor = static_cast<int>(std::max(0L, std::lround(armor)));
    }

    bool operator==(const CombatReport&) const = default;
};

[[nodiscard]] inline std::string combat_killer_status(const CombatReport& report)
{
    if (!report.active) return {};
    const bool killer = std::ranges::any_of(report.opponents,
                                            &CombatParticipantReport::is_killer);
    if (!killer) return report.killer_player_name;
    return std::to_string(report.killer_health) + " HP / " +
        std::to_string(report.killer_armor) + " Armor left";
}

[[nodiscard]] inline std::string combat_display_name(std::string_view id)
{
    if (id == "kayo" || id == "grenadier") return "KAY/O";
    std::string name(id);
    if (!name.empty()) name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    return name;
}

[[nodiscard]] inline std::string combat_report_agent_texture(std::string_view agent_id,
                                                            int agent_color = -1)
{
    if (agent_id == "kayo" || agent_id == "grenadier") {
        if (agent_color >= 0 && agent_color < 8) {
            return "/ui/kayo_colors/kayo_" + std::to_string(agent_color) + ".png";
        }
        return "/ui/hud/combat_report/agent_kayo.png";
    }
    constexpr std::array agents{"astra", "bot", "breach", "brimstone", "chamber", "clove",
        "cypher", "deadlock", "fade", "gekko", "harbor", "iso", "jett", "killjoy", "miks",
        "neon", "omen", "phoenix", "raze", "reyna", "sage", "skye", "sova", "tejo", "veto",
        "viper", "vyse", "waylay", "yoru"};
    if (std::ranges::find(agents, agent_id) == agents.end()) return {};
    return "/ui/hud/portraits/" + std::string(agent_id) + ".png";
}

[[nodiscard]] inline std::string combat_report_weapon_texture(std::string_view weapon_id)
{
    if (weapon_id == "vandal") {
        return "/ui/hud/combat_report/weapon_vandal.png";
    }
    if (weapon_id == "phantom") {
        return "/ui/hud/combat_report/weapon_phantom.png";
    }
    constexpr std::array weapons{"ares", "bandit", "bladestorm", "bucky", "bulldog", "classic",
        "frenzy", "ghost", "guardian", "headhunter", "judge", "marshal", "melee", "odin",
        "operator", "outlaw", "sheriff", "shorty", "spectre", "stinger", "tourdeforce", "warden"};
    if (std::ranges::find(weapons, weapon_id) == weapons.end()) return {};
    if (weapon_id == "bladestorm") return "/ui/hud/abilities/jett_x.png";
    if (weapon_id == "headhunter") return "/ui/hud/abilities/chamber_q.png";
    if (weapon_id == "tourdeforce") return "/ui/hud/abilities/chamber_x.png";
    return "/ui/hud/weapons/" + std::string(weapon_id) + ".png";
}

[[nodiscard]] inline CombatReport combat_report_fixture()
{
    CombatReport report;
    report.active = true;
    report.killer_player_name = "AcePlayer";
    report.killer_agent_id = "kayo";
    report.killer_agent_name = "KAY/O";
    report.killer_agent_color = 0;
    report.killer_weapon_id = "vandal";
    report.killer_weapon_name = "Vandal";
    report.killer_health = 64;
    report.killer_armor = 25;

    CombatParticipantReport opponent;
    opponent.player_name = "AcePlayer";
    opponent.agent_id = "kayo";
    opponent.agent_name = "KAY/O";
    opponent.agent_color = 0;
    opponent.weapon_id = "vandal";
    opponent.weapon_name = "Vandal";
    opponent.is_killer = true;
    opponent.damage_dealt = 120;
    opponent.damage_taken = 160;
    opponent.hits_dealt = {0, 3, 0};
    opponent.hits_taken = {1, 0, 0};
    report.opponents.push_back(std::move(opponent));
    return report;
}

} // namespace aimval
