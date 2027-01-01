// Which first person hand clip an ability shows, and since when. Presentation only: nothing here
// feeds back into the round. Times that no gameplay rule holds come from the game's ability states.
#include "av/sim/abilities.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace av::sim {
namespace {

constexpr std::array<std::string_view, static_cast<std::size_t>(HandClip::count)> names{
    "", "jett.C.cast", "jett.C.outro", "jett.Q.cast", "jett.E.dashN", "jett.E.dashE", "jett.E.dashS",
    "jett.E.dashW", "neon.E.equip", "reyna.Q.cast", "reyna.E.activate", "reyna.E.end", "iso.E.cast",
    "raze.Q.throw", "raze.X.equip", "raze.X.quickEquip", "raze.X.fire", "raze.X.timeout", "hush.C.cast",
    "hush.Q.equip", "hush.Q.throw", "hush.Q.hold",
    "hush.Q.redirect.forward", "hush.Q.redirect.N", "hush.Q.redirect.NW", "hush.Q.redirect.W",
    "hush.Q.redirect.SW", "hush.Q.redirect.S", "hush.Q.redirect.SE", "hush.Q.redirect.E", "hush.Q.redirect.NE",
    "hush.E.equip", "hush.E.throw", "hush.E.hold",
    "hush.E.redirect.forward", "hush.E.redirect.N", "hush.E.redirect.NW", "hush.E.redirect.W",
    "hush.E.redirect.SW", "hush.E.redirect.S", "hush.E.redirect.SE", "hush.E.redirect.E", "hush.E.redirect.NE",
    "hush.X.equip", "hush.X.reequip", "hush.X.fire", "hush.X.pop", "hush.X.timeout"};

// Ability_Wushu_4_Smoke ReequipTime and Ability_Wushu_E_Dash UnequipDelay: the hands stay out this long
// after the smoke is let go and after the dash.
constexpr double smoke_reequip = 0.25, dash_unequip = 0.15;
// Ability_Vampire_Q_Heal UnequipDelay.
constexpr double heal_unequip = 0.5;

std::int64_t ticks(double seconds)
{
    return static_cast<std::int64_t>(std::llround(seconds / tick_seconds));
}

HandClip offset(HandClip first, int by)
{
    return static_cast<HandClip>(static_cast<int>(first) + by);
}

} // namespace

std::string_view hand_clip_name(HandClip clip)
{
    const auto index = static_cast<std::size_t>(clip);
    return index < names.size() ? names[index] : std::string_view{};
}

int dash_heading(double strafe, double forward)
{
    if (strafe == 0 && forward == 0) return 0;
    const int eighth = static_cast<int>(std::lround(std::atan2(strafe, forward) * 4 / std::numbers::pi));
    // FXC_Wushu_E_Dash: only straight right and left have their own clip, every diagonal uses N or S.
    switch ((eighth + 8) % 8) {
    case 2: return 1;
    case 3: case 4: case 5: return 2;
    case 6: return 3;
    default: return 0;
    }
}

int redirect_heading(Vec3 die, Vec3 target, ViewAngles view)
{
    // FXC_Paprika_Global_Ability_RedirectCast: forward when the way to the target points along the view,
    // otherwise the nearest eighth of a turn, counter clockwise from up.
    const Vec3 to = target - die;
    const double length = glm::length(to);
    if (length < 1e-6) return 0;
    const Vec3 way = to / length;
    const Vec3 right{std::cos(view.yaw), 0, -std::sin(view.yaw)};
    const double sine = std::sin(view.pitch);
    const Vec3 up{std::sin(view.yaw) * sine, std::cos(view.pitch), std::cos(view.yaw) * sine};
    const double x = glm::dot(way, right), y = glm::dot(way, up);
    if (std::hypot(x, y) < 0.1) return 0;
    const int eighth = static_cast<int>(std::lround(std::atan2(-x, y) * 4 / std::numbers::pi));
    return 1 + (eighth + 8) % 8;
}

HandPose ability_hands(const AbilityState& s, const AbilityRules& rules, std::int64_t tick)
{
    HandPose best;
    std::int64_t from = 0;
    // The newest clip whose window is open wins, like the ability that was activated last in the game.
    const auto show = [&](bool open, HandClip clip, std::int64_t start) {
        if (!open || start > tick || start < s.handsYieldAt || (best.clip != HandClip::none && start < from)) return;
        best.clip = clip;
        from = start;
    };
    const auto within = [&](std::int64_t start, std::int64_t length) {
        return start >= 0 && tick >= start && tick - start < length;
    };
    if (!s.enabled) return best;
    switch (s.agent) {
    case AgentId::jett: {
        const auto& cloud = s.cloudburst;
        show(cloud.castAt >= 0 && cloud.outroAt < 0, HandClip::jettCCast, cloud.castAt);
        show(within(cloud.outroAt, ticks(smoke_reequip)), HandClip::jettCOutro, cloud.outroAt);
        show(within(s.updraftAt, ticks(rules.jett.updraft.recoverySeconds)), HandClip::jettQ, s.updraftAt);
        show(within(s.dashAt, rules.jett.tailwind.dashStateTicks + ticks(dash_unequip)),
             offset(HandClip::jettEN, s.dashHeading), s.dashAt);
        break;
    }
    case AgentId::neon:
        show(s.highGear || s.highGearOff >= 0, HandClip::neonE, s.highGearAt);
        break;
    case AgentId::reyna: {
        const auto& r = s.reyna;
        const auto end = r.recoveryUntil - ticks(rules.reyna.dismissRecoverySeconds);
        show(within(r.devourAt, ticks(heal_unequip)), HandClip::reynaQ, r.devourAt);
        show(r.dismissUntil > tick, HandClip::reynaEActivate, r.dismissAt);
        show(r.recoveryUntil > tick, HandClip::reynaEEnd, end);
        break;
    }
    case AgentId::iso:
        show(s.iso.castUntil > tick, HandClip::isoE, s.iso.castUntil - ticks(rules.iso.castSeconds));
        break;
    case AgentId::raze: {
        const auto& z = s.raze;
        show(within(z.throwAt, ticks(rules.raze.unequipDelay)), HandClip::razeQ, z.throwAt);
        show(z.equipAt >= 0 && z.fireAt < 0, z.quick ? HandClip::razeXQuick : HandClip::razeXEquip, z.equipAt);
        show(z.fireAt >= 0, HandClip::razeXFire, z.fireAt);
        show(z.awayAt > tick, HandClip::razeXTimeout, z.awayAt - ticks(rules.raze.timeoutSeconds));
        break;
    }
    case AgentId::hush: {
        using Act = AbilityState::HushAct;
        const auto& r = rules.hush;
        const int die = s.huActDie == 1 ? static_cast<int>(HandClip::hushEEquip) - static_cast<int>(HandClip::hushQEquip) : 0;
        show(tick < s.huFlowHandsUntil, HandClip::hushC, s.huFlowHandsUntil - ticks(r.flowHandsSeconds));
        show(s.huEquip == 1, HandClip::hushQEquip, s.huEquipAt);
        show(s.huEquip == 2, HandClip::hushEEquip, s.huEquipAt);
        show(s.huEquip == 3 && !s.huReequip, HandClip::hushXEquip, s.huEquipAt);
        // A second equip is counted as if it had begun earlier (step_suspension).
        show(s.huEquip == 3 && s.huReequip, HandClip::hushXReequip,
             s.huEquipAt + ticks(r.ultEquipSeconds) - ticks(r.ultReequipSeconds));
        show(s.huAct == Act::toss && within(s.huActAt, ticks(r.diceThrowUnequipSeconds)),
             offset(HandClip::hushQThrow, die), s.huActAt);
        show(s.huAct == Act::hold && within(s.huActAt, ticks(r.diceThrowUnequipSeconds)),
             offset(HandClip::hushQHold, die), s.huActAt);
        show(s.huAct == Act::redirect && within(s.huActAt, ticks(r.diceRedirectUnequipSeconds)),
             offset(HandClip::hushQRedirect, die + s.huActHeading), s.huActAt);
        if (s.huOrb) show(true, HandClip::hushXFire, s.huOrb->born);
        show(s.huAct == Act::pop && within(s.huActAt, ticks(r.ultUnequipSeconds)), HandClip::hushXPop, s.huActAt);
        show(within(s.huUltAwayAt, ticks(r.ultTimeoutUnequipSeconds)), HandClip::hushXTimeout, s.huUltAwayAt);
        break;
    }
    case AgentId::none:
    case AgentId::chamber: // Headhunter and Tour de Force are guns with their own clips.
        break;
    }
    if (best.clip != HandClip::none) best.ticks = tick - from;
    return best;
}

} // namespace av::sim
