#include "av/net/rewind.hpp"
#include "av/core/log.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace av::net {

void HitboxHistory::save(Tick tick, const Hitboxes& hitboxes)
{
    frames_[tick % rewindTicks] = Frame{tick, hitboxes};
}

const Hitboxes* HitboxHistory::find(Tick tick) const
{
    const auto& frame = frames_[tick % rewindTicks];
    return frame && frame->tick == tick ? &frame->hitboxes : nullptr;
}

Hitboxes HitboxHistory::sample(Tick now, ShotView view, ViewSpan span,
                              const Hitboxes& current, std::string* reason) const
{
    const auto reject = [&](std::string_view message) {
        if (reason) *reason = message;
        av::log(av::LogLevel::warning, message);
        return current;
    };
    if (span.first > view.tick || view.tick > span.last
        || (view.tick == span.last && view.fraction != 0)) {
        return reject("Rewind rejected: shot time outside snapshot pair");
    }
    if (span.last > now) {
        return reject("Rewind rejected: snapshot pair in the future");
    }
    if (now - span.first > rewindTicks) {
        return reject("Rewind rejected: snapshot pair older than rewind window");
    }
    const auto* first = span.first == now ? &current : find(span.first);
    const auto* second = span.last == now ? &current : find(span.last);
    if (!first || !second) {
        return reject("Rewind rejected: snapshot pair missing from hitbox history");
    }

    const double fraction = span.first == span.last ? 0.0
        : (double(view.tick - span.first) + std::ldexp(double(view.fraction), -16))
              / double(span.last - span.first);
    auto result = current;
    for (auto& player : result) {
        if (player.id == 0) continue;
        const auto a = std::ranges::find(*first, player.id, &PlayerHitboxes::id);
        if (a == first->end()) {
            player.count = 0;
            player.pose.reset();
            continue;
        }
        if (fraction == 0) {
            player = *a;
            continue;
        }
        const auto b = std::ranges::find(*second, player.id, &PlayerHitboxes::id);
        if (b == second->end() || a->count != b->count) {
            player.count = 0;
            player.pose.reset();
            continue;
        }
        player = fraction < 0.5 ? *a : *b;
        player.tick = view.tick;
        if (a->pose && b->pose) {
            auto& pose = *player.pose;
            pose.position = a->pose->position + (b->pose->position - a->pose->position) * fraction;
            pose.velocity = a->pose->velocity + (b->pose->velocity - a->pose->velocity) * fraction;
            pose.crouchAmount = std::lerp(a->pose->crouchAmount, b->pose->crouchAmount, fraction);
            pose.view.yaw = a->pose->view.yaw
                + std::remainder(b->pose->view.yaw - a->pose->view.yaw, 2 * std::numbers::pi) * fraction;
            pose.view.pitch = std::lerp(a->pose->view.pitch, b->pose->view.pitch, fraction);
            pose.grounded = fraction < 0.5 ? a->pose->grounded : b->pose->grounded;
        }
        player.ads = static_cast<std::uint16_t>(std::clamp(
            std::lround(std::lerp(double(a->ads), double(b->ads), fraction)),
            0L, 65535L));
        for (std::size_t i = 0; i < player.count; ++i) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                player.bounds[i].min[axis] = std::lerp(a->bounds[i].min[axis],
                                                       b->bounds[i].min[axis], fraction);
                player.bounds[i].max[axis] = std::lerp(a->bounds[i].max[axis],
                                                       b->bounds[i].max[axis], fraction);
            }
        }
    }
    return result;
}

} // namespace av::net
