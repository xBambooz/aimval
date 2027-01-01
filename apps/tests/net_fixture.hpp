#pragma once

#include "av/net/client_types.hpp"
#include "av/net/deathmatch_report.hpp"

#include <array>
#include <string_view>

// Packets a server would send, so client tests run without one.
namespace av::net {

inline RoomToken issue_token(std::string_view, const Tag& room, std::uint64_t expires)
{
    return {room, random_tag(), expires, random_tag()};
}

inline void write_welcome(Writer& writer, Tick tick, std::uint8_t seat)
{
    writer.put(tick);
    writer.put(seat);
    for (std::size_t i = 0; i < roomCapacity; ++i) write_slot_skins(writer, {});
}

inline std::string encode_deathmatch_report(const DeathmatchReport& report, std::uint32_t generation, Tick death)
{
    static_assert(4 + 8 + 8 + 4 + 2 + maxEventIdentity + DeathmatchReport::maxCombatants * 29 <= maxSealedBody);
    if (report.killerWeapon.size() > maxEventIdentity || report.opponents.size() > DeathmatchReport::maxCombatants)
        return {};
    Writer out;
    out.put(generation);
    out.put(death);
    out.put(report.killer);
    out.put(report.killerHealth);
    out.put(report.killerArmor);
    out.put(static_cast<std::uint8_t>(report.killerWeapon.size()));
    out.data += report.killerWeapon;
    out.put(static_cast<std::uint8_t>(report.opponents.size()));
    for (const auto& row : report.opponents) {
        out.put(row.id);
        out.put(static_cast<std::uint8_t>((row.bot ? 1 : 0) | (row.eliminated ? 2 : 0)));
        for (const auto* totals : {&row.dealt, &row.taken}) {
            out.put(totals->damage);
            for (const auto hits : totals->hits) out.put(hits);
        }
    }
    return std::move(out.data);
}

} // namespace av::net
