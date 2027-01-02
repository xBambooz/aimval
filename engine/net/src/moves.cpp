#include "av/net/moves.hpp"
#include "av/sim/movement.hpp"
#include "av_net_codec.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace av::net {
namespace {

// A marked batch ends with packed shot angles and a mask of the occupied shot slots.
constexpr std::size_t moveCountOffset = sizeof(std::uint64_t) + sizeof(std::uint8_t);
constexpr unsigned char shotAimMarker = 0x80;
constexpr auto useButton = static_cast<std::uint32_t>(sim::MoveButton::use);

// Every server rejects unknown button bits, so the one meant action travels in combinations that
// otherwise mean nothing: second zoom without aim, and a burst view without a shot.
std::uint32_t wire_buttons(const sim::PlayerInput& move)
{
    auto buttons = move.buttons & ~(useButton | reloadButton);
    const bool use = move.buttons & useButton, reload = move.buttons & reloadButton;
    if (!use && !reload) return buttons;
    if (use && reload) return buttons | useReloadWireButton;
    if (!(buttons & aimButton)) {
        if (use) buttons |= secondZoomButton;
        else if (!move.shotCount) buttons |= secondZoomButton | burstViewButton;
    } else if (use) {
        // A shot while aiming leaves no room to say "use only", and it must not reload.
        if (move.shotCount) return buttons;
        buttons |= burstViewButton;
    }
    // shortcut: reload while aiming, or on a shot, still also uses. Needs its own bit in a new protocol.
    return buttons | useReloadWireButton;
}

constexpr std::uint16_t shot_aim_bit(std::size_t move, std::size_t shot)
{
    static_assert(moveRedundancy * sim::PlayerInput{}.shots.size() == 16);
    return static_cast<std::uint16_t>(1u << (move * sim::PlayerInput{}.shots.size() + shot));
}

template <typename AvStr>
void copy_to_av_str(std::string_view src, AvStr& dst)
{
    const auto n = std::min(src.size(), sizeof(dst.data));
    std::memcpy(dst.data, src.data(), n);
    dst.len = static_cast<std::uint8_t>(n);
}

template <typename AvStr>
std::string from_av_str(const AvStr& src)
{
    const auto n = std::min<std::size_t>(src.len, sizeof(src.data));
    return std::string(reinterpret_cast<const char*>(src.data), n);
}

} // namespace

void write_observed_input(Writer& out, const ObservedViewInput& input)
{
    out.put<std::uint8_t>(input.slot | (input.leftHanded ? 4 : 0) | (input.inspectTicks ? 8 : 0));
    if (input.inspectTicks) out.put(*input.inspectTicks);
}

bool read_observed_input(Reader& in, ObservedViewInput& input)
{
    std::uint8_t flags;
    if (!in.get(flags) || flags > 15 || ((flags & 8) && !(flags & 3))) return false;
    input.slot = flags & 3;
    input.leftHanded = (flags & 4) != 0;
    if (flags & 8) return in.get(input.inspectTicks.emplace());
    return true;
}

static constexpr std::string_view observedInputMarker = "AVOBSIN1";

std::string encode_moves(const MoveBatch& batch)
{
    if (batch.count == 0 || batch.count > moveRedundancy) {
        throw std::invalid_argument("Invalid move batch count");
    }
    AvMoveBatch avBatch{};
    Writer shotAims;
    std::uint16_t aimMask = 0;
    avBatch.count = batch.count;
    avBatch.event_ack = batch.eventAck;
    avBatch.control = static_cast<std::uint8_t>(batch.control);
    avBatch.has_skins = batch.skins.has_value();
    if (batch.skins) {
        for (std::size_t i = 0; i < batch.skins->size(); ++i) {
            copy_to_av_str((*batch.skins)[i], avBatch.skins[i]);
        }
    }
    if (batch.control == DuelControl::changeMap) {
        if (batch.map.empty() || batch.map.size() > maxDuelMapId) {
            throw std::invalid_argument("Invalid map change");
        }
        copy_to_av_str(batch.map, avBatch.map);
    }
    if (batch.control == DuelControl::buyWeapon
        || batch.control == DuelControl::buyArmor) {
        if (batch.weapon.empty() || batch.weapon.size() > maxDuelWeaponId) {
            throw std::invalid_argument("Invalid weapon choice");
        }
        copy_to_av_str(batch.weapon, avBatch.weapon);
    }
    for (std::size_t i = 0; i < batch.count; ++i) {
        const auto& m = batch.moves[i];
        if (m.shotCount > m.shots.size()) {
            throw std::invalid_argument("Invalid shot count");
        }
        auto& dst = avBatch.moves[i];
        dst.tick = m.tick;
        dst.buttons = wire_buttons(m);
        dst.move_axes[0] = m.moveAxes[0];
        dst.move_axes[1] = m.moveAxes[1];
        dst.yaw = m.yaw;
        dst.pitch = m.pitch;
        dst.shot_count = m.shotCount;
        for (std::size_t shot = 0; shot < m.shotCount; ++shot) {
            dst.shot_fractions[shot] = m.shots[shot].fraction;
            if (const auto& aim = m.shots[shot].aim) {
                aimMask |= shot_aim_bit(i, shot);
                shotAims.put(aim->yaw);
                shotAims.put(aim->pitch);
            }
            if (const auto& view = batch.views[i][shot]) {
                avBatch.views[i][shot] = {
                    view->tick, view->fraction, view->snapshotSequence,
                    view->previousSequence, true
                };
            }
        }
    }
    AvBytes encoded{};
    if (!av_net_encode_moves(&avBatch, &encoded)) {
        throw std::invalid_argument("Invalid move batch");
    }
    std::string out;
    if (encoded.data && encoded.len > 0) {
        out.assign(reinterpret_cast<const char*>(encoded.data), encoded.len);
    }
    av_net_bytes_free(encoded);
    if (aimMask) {
        shotAims.put(aimMask);
        out[moveCountOffset] = static_cast<char>(batch.count | shotAimMarker);
        out += shotAims.data;
    }
    if (batch.observedInput) {
        Writer input;
        input.data.append(observedInputMarker);
        write_observed_input(input, *batch.observedInput);
        out.insert(0, input.data);
    }
    return out;
}

std::optional<MoveBatch> decode_moves(Reader& body)
{
    MoveBatch batch;
    if (body.rest.starts_with(observedInputMarker)) {
        body.rest.remove_prefix(observedInputMarker.size());
        if (!read_observed_input(body, batch.observedInput.emplace())) return std::nullopt;
    }
    AvMoveBatch avBatch{};
    std::size_t consumed = 0;
    std::string legacy;
    Reader shotAims("");
    std::uint16_t aimMask = 0;
    auto payload = body.rest;
    const bool hasShotAim = payload.size() > moveCountOffset &&
        (static_cast<unsigned char>(payload[moveCountOffset]) & shotAimMarker);
    if (hasShotAim) {
        const auto maskOffset = payload.size() - sizeof(aimMask);
        Reader mask(payload.substr(maskOffset));
        if (!mask.get(aimMask) || !aimMask) return std::nullopt;
        const auto length = std::popcount(aimMask) *
            (sizeof(sim::ShotAim::yaw) + sizeof(sim::ShotAim::pitch));
        if (maskOffset <= moveCountOffset || length >= maskOffset - moveCountOffset) return std::nullopt;
        const auto end = maskOffset - length;
        shotAims.rest = payload.substr(end, length);
        legacy = payload.substr(0, end);
        legacy[moveCountOffset] = static_cast<char>(
            static_cast<unsigned char>(legacy[moveCountOffset]) & ~shotAimMarker);
        payload = legacy;
    }
    const AvSlice slice{reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()};
    if (!av_net_decode_moves(slice, &avBatch, &consumed)) {
        return std::nullopt;
    }
    batch.eventAck = avBatch.event_ack;
    batch.control = static_cast<DuelControl>(avBatch.control);
    batch.count = avBatch.count;
    if (avBatch.has_skins) {
        auto& skins = batch.skins.emplace();
        for (std::size_t i = 0; i < skins.size(); ++i) {
            skins[i] = from_av_str(avBatch.skins[i]);
        }
    }
    if (batch.control == DuelControl::changeMap) {
        batch.map = from_av_str(avBatch.map);
    }
    if (batch.control == DuelControl::buyWeapon
        || batch.control == DuelControl::buyArmor) {
        batch.weapon = from_av_str(avBatch.weapon);
    }
    for (std::size_t i = 0; i < batch.count; ++i) {
        const auto& src = avBatch.moves[i];
        auto& dst = batch.moves[i];
        dst.tick = src.tick;
        dst.buttons = src.buttons;
        dst.moveAxes = {src.move_axes[0], src.move_axes[1]};
        dst.yaw = src.yaw;
        dst.pitch = src.pitch;
        dst.shotCount = src.shot_count;
        for (std::size_t shot = 0; shot < dst.shotCount; ++shot) {
            dst.shots[shot].fraction = src.shot_fractions[shot];
            if (aimMask & shot_aim_bit(i, shot)) {
                auto& aim = dst.shots[shot].aim.emplace();
                if (!shotAims.get(aim.yaw) || !shotAims.get(aim.pitch)) return std::nullopt;
            }
            const auto& v = avBatch.views[i][shot];
            if (v.present) {
                batch.views[i][shot] = ShotView{
                    v.tick, v.fraction, v.snapshot_sequence, v.previous_sequence
                };
            }
        }
    }
    if (!shotAims.rest.empty()) return std::nullopt;
    body.rest.remove_prefix(hasShotAim ? body.rest.size() : consumed);
    return batch;
}

void MoveQueue::insert(Tick now, const MoveBatch& batch, MoveQueueTiming* timing)
{
    for (std::size_t i = 0; i < batch.count; ++i) {
        const auto& move = batch.moves[i];
        if (move.tick >= now && move.tick - now < maxMoveLead) {
            auto& slot = future_[move.tick % future_.size()];
            if (!slot || slot->input.tick != move.tick) {
                slot = QueuedMove{move, batch.views[i], now};
                if (timing) timing->accepted(now, move.tick);
            } else if (timing) {
                ++timing->duplicateCommands;
            }
        } else if (timing) {
            if (move.tick < now) ++timing->lateCommands;
            else ++timing->tooEarlyCommands;
        }
    }
}

sim::PlayerInput held_move(sim::PlayerInput input)
{
    // Keep held controls, but don't replay one-tick requests.
    constexpr auto abilityKeys = 0x0fu << 16;
    input.buttons &= ~(static_cast<std::uint32_t>(sim::MoveButton::jump) | reloadButton |
                       alternateButton | (kitButtons & ~abilityKeys));
    if (primary_held(input)) input.shots.front().fraction = primaryHeldFraction;
    else if (primary_pressed(input)) input.shots.front().fraction = 0;
    input.shotCount = 0;
    return input;
}

sim::PlayerInput move_for_gap(sim::PlayerInput held, Tick now)
{
    // Bridge brief gaps without continuing to run on indefinitely stale input.
    if (now - held.tick >= moveRedundancy) held.moveAxes = {};
    held.tick = now;
    return held;
}

sim::PlayerInput MoveQueue::take(Tick now, ShotViews* views, bool* fresh, MoveQueueTiming* timing)
{
    auto& slot = future_[now % future_.size()];
    if (fresh) *fresh = slot && slot->input.tick == now;
    if (slot && slot->input.tick == now) {
        const auto input = slot->input;
        held_ = held_move(input);
        if (views) *views = slot->views;
        if (timing) timing->applied(slot->acceptedAt, now);
        slot.reset();
        return input;
    }
    if (timing) ++timing->heldTicks;
    if (views) *views = {};
    return move_for_gap(held_, now);
}

} // namespace av::net
