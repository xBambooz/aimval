#pragma once

#include "av/net/client_types.hpp"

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

} // namespace av::net
