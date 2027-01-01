#pragma once

#include "av/net/client_types.hpp"
#include "av/net/snapshots.hpp"

namespace av::net {

// The spectator snapshot rewrites the observed actor to the client's session
// id and selects that seat; its matching kit packet is separately authenticated
// against the observed actor id. Without that packet the status is unknown.
[[nodiscard]] inline bool viewed_hush_concussed(const ArenaKits& kits, std::size_t viewed_seat,
                                                bool observing, const std::optional<DuelState>& duel,
                                                bool exact_observed_kit)
{
    if (viewed_seat >= kits.seats.size()) return false;
    if (observing && (!exact_observed_kit || !duel || duel->slot != viewed_seat)) return false;
    return kits.seats[viewed_seat].hushConcussed;
}

}
