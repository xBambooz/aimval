#include "../spectator_hud.hpp"

#include <array>

namespace {
using namespace aimval;
struct Row { std::uint64_t session, opponent; };
constexpr std::array roster{Row{1,0}, Row{2,3}, Row{3,2}, Row{4,0}, Row{5,6}, Row{6,5}};
static_assert(spectator_switch_target(roster, 1, 3, spectator_switch_direction(true, false, 0)) == 5);
static_assert(spectator_switch_target(roster, 1, 3, spectator_switch_direction(false, true, 0)) == 2);
static_assert(spectator_switch_direction(false, false, -2) == -2);
static_assert(spectator_switch_direction(true, true, 0) == 0);
static_assert(spectator_switch_target(roster, 1, 3, -1) == 5);
static_assert(spectator_switch_target(roster, 1, 3, 1) == 2);
static_assert(spectator_switch_target(roster, 1, 6, -3) == 2);
static_assert(spectator_switch_target(roster, 1, 2, 4) == 6);
static_assert(spectator_switch_target(roster, 1, 0, -1) == 0);
static_assert(spectator_switch_target(roster, 1, 2, 0) == 0);
static_assert(spectator_switch_target(roster, 1, 99, 1) == 0);
static_assert(spectator_identity("jett", "phoenix", 3).agent == "jett");
static_assert(spectator_identity("jett", "phoenix", 3).color == -1);
static_assert(spectator_identity("vulcan", "vulcan", 5).color == 5);
static_assert(spectator_identity("", "hush", -1).agent == "hush");
static_assert(spectator_identity("", "", 5).agent.empty());
static_assert(spectator_identity("", "", 5).color == -1);
static_assert(spectator_switch_target(roster, 2, 5, 1) == 6);
constexpr std::array solo{Row{1,0}, Row{2,3}, Row{3,0}};
static_assert(spectator_switch_target(solo, 1, 2, -1) == 0);

constexpr bool above_chat(float height, float chat_top)
{
    const auto scale = height / 1080.f;
    const auto card = spectator_card_layout(height, scale, chat_top);
    return card.left == 24.f * scale && card.top >= 0 &&
        card.top + card.portrait + spectator_chat_gap(scale) <= chat_top + .001f;
}
static_assert(above_chat(480.f, 148.f));    // narrow window, open chat
static_assert(above_chat(720.f, 495.f));    // chat history with wrapped rows
static_assert(above_chat(1080.f, 1010.f)); // no chat
static_assert(above_chat(1440.f, 795.f));  // larger window, open chat
} // namespace
