#include "arena_kits.hpp"
#include "av/net/client.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace av::net {

Client::Client(RoomToken token, PredictMove predict, std::function<Clock::time_point()> now)
    : token_(token), predict_(std::move(predict)), now_(std::move(now))
{
    if (!predict_) {
        throw std::invalid_argument("Client prediction requires a movement function");
    }
}

void Client::reconnect(RoomToken token)
{
    token_ = std::move(token);
    nonce_ = random_tag();
    proof_.reset();
    key_ = {};
    status_ = Status::joining;
    started_.reset();
    joinTimeout_ = rejoinTimeout;
    nextRetry_ = 0;
    firstConnect_ = 0;
    nextMove_ = 0;
    lastPacket_ = 0;
    session_ = 0;
    sequence_ = 0;
    leadAdjustedThrough_ = positionCorrections_ = 0;
    trimIdleLead_ = false;
    snapshotAck_ = 0;
    eventAck_ = 0;
    eventClock_ = localEventClock_ = 0;
    events_.clear();
    previousSequence_ = 0;
    snapshots_ = 0;
    previous_ = {};
    latest_ = {};
    rosterTick_ = 0;
    kits_ = {};
    kitSequence_ = 0;
    watching_ = 0;
    observedCrosshair_.clear();
    roster_.clear();
    pendingRoster_.clear();
    ring_.clear();
    history_ = {};
    batch_ = {};
    roomSkins_ = {};
    seat_ = 0;
    skinsSynced_ = false;
    skinsSeqMin_ = 0;
    duelControl_.reset();
    readyLoad_ = 0;
    mapLoadResult_ = DuelControl::none;
    pending_.clear();
    predicted_ = {};
    correction_ = {};
    correctionTau_ = correctionBaseSmoothingSeconds;
    spawned_ = false;
    corrections_ = 0;
    currentLocalTick_ = 0;
    lastSnapshotLocalTick_ = 0;
    reset_remote_smoothing();
    adaptiveBufferExtra_ = 0;
    stableSnapshotTicks_ = 0;
    // A new connection measures its own round trip and loss from welcome.
    inputSendTimes_ = {};
    newestMeasuredAck_ = 0;
    rttSamples_.clear();
    lossBaseline_ = 0;
    newestSnapshot_ = 0;
    snapshotHighs_.clear();
    receivedSnapshots_.clear();
    nextStatsUpdate_.reset();
    networkStats_ = {};
}

void Client::record_snapshot(const Header& header, Clock::time_point now)
{
    // A late snapshot can fill a gap even if it is too old for reconciliation.
    if (header.sequence <= lossBaseline_ || !receivedSnapshots_.insert(header.sequence).second) {
        return;
    }
    if (header.sequence > newestSnapshot_) {
        newestSnapshot_ = header.sequence;
        snapshotHighs_.push_back({header.sequence, now});
    }
    if (header.ack > newestMeasuredAck_ && header.ack <= sequence_) {
        newestMeasuredAck_ = header.ack;
        const auto& sent = inputSendTimes_[header.ack % inputSendTimes_.size()];
        if (sent.sequence == header.ack) {
            const auto elapsed = std::chrono::duration<double, std::milli>(now - sent.time);
            rttSamples_.push_back({now, elapsed.count()});
        }
    }
}

void Client::update_network_stats(Clock::time_point now)
{
    using namespace std::chrono_literals;
    if (nextStatsUpdate_ && now < *nextStatsUpdate_) {
        return;
    }
    nextStatsUpdate_ = now + 500ms;
    while (!rttSamples_.empty() && rttSamples_.front().time <= now - 1s) {
        rttSamples_.pop_front();
    }
    networkStats_.rttMs.reset();
    if (!rttSamples_.empty()) {
        std::vector<double> samples;
        samples.reserve(rttSamples_.size());
        for (const auto& sample : rttSamples_) {
            samples.push_back(sample.ms);
        }
        std::ranges::sort(samples);
        const auto mid = samples.size() / 2;
        networkStats_.rttMs = (samples[(samples.size() - 1) / 2] + samples[mid]) / 2;
    }

    while (!snapshotHighs_.empty() && snapshotHighs_.front().time <= now - 5s) {
        lossBaseline_ = snapshotHighs_.front().sequence;
        snapshotHighs_.pop_front();
    }
    receivedSnapshots_.erase(receivedSnapshots_.begin(), receivedSnapshots_.upper_bound(lossBaseline_));
    const auto expected = newestSnapshot_ - lossBaseline_;
    networkStats_.packetLossPercent.reset();
    if (expected > 0) {
        networkStats_.packetLossPercent = 100.0 * (expected - receivedSnapshots_.size()) / expected;
    }
}

void Client::reconcile(const Snapshot& snapshot)
{
    const auto authoritative = std::ranges::find(snapshot.players, session_, &PlayerState::id);
    if (authoritative == snapshot.players.end()) {
        return;
    }
    while (!pending_.empty() && pending_.front().input.tick < snapshot.tick) {
        pending_.pop_front();
    }
    if (!pending_.empty() && pending_.front().input.tick == snapshot.tick) {
        const bool matches = pending_.front().state.same_movement(*authoritative);
        pending_.pop_front();
        // pending_ is strictly ordered and unique within [snapshot.tick + 1, nextMove_),
        // so its size equals the span length iff every tick is present with no gaps.
        const Tick pendingCount = nextMove_ > snapshot.tick + 1 ? nextMove_ - (snapshot.tick + 1) : 0;
        if (spawned_ && matches && !rebaseWeapon_ && pending_.size() == pendingCount) {
            predicted_.weapon = authoritative->weapon;
            return;
        }
    }
    const auto before = local_pose();
    auto corrected = *authoritative;
    if (rebaseWeapon_) rebaseWeapon_(snapshot, *authoritative);
    // A Duel survivor keeps moving and firing through death and result, so the
    // client must keep predicting those phases too, not just fight and freeze.
    const bool simulate = !snapshot.duel || snapshot.duel->phase == DuelPhase::fight ||
        (rebaseWeapon_ && (snapshot.duel->phase == DuelPhase::freeze ||
                           snapshot.duel->phase == DuelPhase::death ||
                           snapshot.duel->phase == DuelPhase::result));
    nextMove_ = std::max(nextMove_, snapshot.tick + 1);
    // Welcome and lead adjustments can leave idle gaps before, within, or after
    // pending moves; step idle across every missing tick up to nextMove_.
    const auto stepIdle = [&](Tick from, Tick to) {
        for (auto tick = from; tick < to; ++tick) {
            sim::PlayerInput idle;
            idle.tick = tick;
            if (simulate) {
                corrected = predict_(corrected, idle);
            }
        }
    };
    auto cursor = snapshot.tick + 1;
    for (auto& move : pending_) {
        stepIdle(cursor, move.input.tick);
        if (simulate) {
            corrected = predict_(corrected, move.input);
        }
        move.state = corrected;
        cursor = move.input.tick + 1;
    }
    stepIdle(cursor, nextMove_);
    if (!spawned_) {
        predicted_ = corrected;
        correction_ = {};
        spawned_ = true;
    } else if (!corrected.same_movement(predicted_)) {
        ++corrections_;
        const auto delta = corrected.movement.position - predicted_.movement.position;
        if (delta.x * delta.x + delta.y * delta.y + delta.z * delta.z > 0.0001)
            ++positionCorrections_;
        predicted_ = corrected;
        if (correctionMode_ == CorrectionMode::blend) {
            // Keep the displayed pose continuous on the correction tick, then
            // decay the residual exponentially. Small corrections settle fast;
            // large ones ease back over more time. Real teleports snap.
            const auto offset = sim::Vec3(before.x, before.y, before.z) - corrected.movement.position;
            const double distance = std::hypot(offset.x, std::hypot(offset.y, offset.z));
            if (!std::isfinite(distance) || distance > correctionSnapDistance) {
                correction_ = {};
                correctionTau_ = correctionBaseSmoothingSeconds;
            } else {
                correction_ = offset;
                const double severity = std::clamp(
                    distance / correctionSnapDistance, 0.0, 1.0);
                correctionTau_ = correctionBaseSmoothingSeconds
                    + (correctionMaxSmoothingSeconds - correctionBaseSmoothingSeconds) * severity;
            }
        } else {
            correction_ = {};
            correctionTau_ = correctionBaseSmoothingSeconds;
        }
    } else {
        predicted_.weapon = corrected.weapon;
    }
}

void Client::decay_correction()
{
    if (correctionMode_ != CorrectionMode::blend) {
        correction_ = {};
        return;
    }
    const double distance = std::hypot(correction_.x, std::hypot(correction_.y, correction_.z));
    if (!(distance > correctionSettleEpsilon)) {
        correction_ = {};
        return;
    }
    const double dt = 1.0 / static_cast<double>(tickRate);
    const double decay = 1.0 - std::exp(-dt / std::max(1e-3, correctionTau_));
    double step = distance * decay;
    const double maxStep = correctionMaxSpeed * dt;
    if (step > maxStep) step = maxStep;
    if (step >= distance - correctionSettleEpsilon) {
        correction_ = {};
        return;
    }
    const double scale = (distance - step) / distance;
    correction_ = correction_ * scale;
}

void Client::reset_remote_smoothing()
{
    remoteClockValid_ = false;
    remoteClock_ = 0.0;
    remoteClockLastNow_ = 0.0;
    remoteSmoothValid_ = false;
    remoteSmoothId_ = 0;
    remoteSmoothPosition_ = {};
    remoteSmoothCrouch_ = 0.0;
    remoteSmoothLastNow_ = 0.0;
}

void Client::update_adaptive_buffer(Tick tickGap, std::uint64_t sequenceGap)
{
    if (!adaptiveBuffer_) return;
    const Tick sequenceMissing = static_cast<Tick>(
        std::min<std::uint64_t>(sequenceGap, maxAdaptiveBufferTicks));
    const Tick missing = std::max(tickGap, sequenceMissing);
    // Single lost snapshots are covered by interpolation and redundancy; grow
    // the buffer only for real gaps or delayed bursts.
    if (missing >= 2) {
        adaptiveBufferExtra_ = std::min<Tick>(
            maxAdaptiveBufferTicks, adaptiveBufferExtra_ + std::min(missing, maxAdaptiveBufferTicks));
        stableSnapshotTicks_ = 0;
        return;
    }
    if (missing == 1) {
        stableSnapshotTicks_ = 0;
        return;
    }
    if (stableSnapshotTicks_ < adaptiveBufferDecayTicks) {
        ++stableSnapshotTicks_;
    }
    if (stableSnapshotTicks_ >= adaptiveBufferDecayTicks && adaptiveBufferExtra_ > 0) {
        --adaptiveBufferExtra_;
        stableSnapshotTicks_ = 0;
    }
}

PlayerPose Client::local_pose() const
{
    const auto position = predicted_.movement.position + correction_;
    return {predicted_.id, position.x, position.y, position.z};
}

void Client::set_remote_buffer_ticks(Tick ticks)
{
    bufferTicks_ = std::clamp<Tick>(ticks, 1, remoteRingSize - 1);
}

std::optional<RemoteView> Client::remote_view(std::uint16_t fraction) const
{
    const auto remote = std::ranges::find_if(latest_.players, [&](const auto& state) {
        return state.id != 0 && state.id != session_;
    });
    if (remote == latest_.players.end() || ring_.empty()) {
        return std::nullopt;
    }
    const double fracTicks = std::ldexp(static_cast<double>(fraction), -16);
    const double elapsedTicks = currentLocalTick_ > lastSnapshotLocalTick_
        ? static_cast<double>(currentLocalTick_ - lastSnapshotLocalTick_)
        : 0.0;
    const Tick extraBuffer = adaptiveBuffer_ ? adaptiveBufferExtra_ : 0;
    const Tick effectiveBuffer = std::min<Tick>(
        static_cast<Tick>(remoteRingSize - 2), bufferTicks_ + extraBuffer);
    const double desiredTime = static_cast<double>(latest_.tick)
        - static_cast<double>(effectiveBuffer) + elapsedTicks + fracTicks;
    const bool enhanced = remoteSmoothing_ || adaptiveBuffer_;
    double targetTime = desiredTime;
    if (enhanced) {
        const double localNow = static_cast<double>(currentLocalTick_) + fracTicks;
        if (!remoteClockValid_) {
            remoteClock_ = desiredTime;
            remoteClockLastNow_ = localNow;
            remoteClockValid_ = true;
        } else {
            const double dtTicks = localNow - remoteClockLastNow_;
            remoteClockLastNow_ = localNow;
            if (dtTicks > 0) {
                const double dt = std::min(dtTicks, static_cast<double>(tickRate) / 4.0);
                const double tauTicks = static_cast<double>(tickRate) * 0.060;
                remoteClock_ += dt;
                const double correction = (desiredTime - remoteClock_)
                    * (1.0 - std::exp(-dt / tauTicks));
                remoteClock_ += std::clamp(correction, -0.75 * dt, 0.75 * dt);
            }
        }
        // Keep the playback clock aligned with what extrapolation can display so
        // a returning snapshot does not jump past the extrapolated pose.
        const double maxTarget = static_cast<double>(latest_.tick)
            + maxExtrapolationSeconds * static_cast<double>(tickRate);
        remoteClock_ = std::min(remoteClock_, maxTarget);
        targetTime = remoteClock_;
    }
    const auto sample = [&](double time) -> RemoteView {
        if (time > static_cast<double>(latest_.tick)) {
            const double extrapTicks = std::min(time - static_cast<double>(latest_.tick),
                                                maxExtrapolationSeconds * tickRate);
            const double dt = extrapTicks / static_cast<double>(tickRate);
            // At the extrapolation limit, damp the velocity instead of stopping
            // abruptly, so late snapshots resume motion smoothly.
            const double travel = enhanced
                ? remoteExtrapolationDampingSeconds
                    * (1.0 - std::exp(-dt / remoteExtrapolationDampingSeconds))
                : dt;
            const auto& b = remote->movement.position;
            const auto& v = remote->movement.velocity;
            return RemoteView{{latest_.tick, 0, snapshotAck_, snapshotAck_},
                              {remote->id, b.x + v.x * travel, b.y + v.y * travel,
                               b.z + v.z * travel},
                              remote->movement.crouchAmount,
                              v,
                              remote->movement.view.yaw,
                              remote->movement.view.pitch,
                              remote->movement.grounded,
                              remote->weapon};
        }
        if (time <= static_cast<double>(ring_.front().snapshot.tick)) {
            const auto& front = ring_.front();
            const auto p = std::ranges::find(front.snapshot.players, remote->id, &PlayerState::id);
            const auto& chosen = p != front.snapshot.players.end() ? *p : *remote;
            const auto chosenTick = p != front.snapshot.players.end() ? front.snapshot.tick : latest_.tick;
            const auto chosenSeq = p != front.snapshot.players.end() ? front.sequence : snapshotAck_;
            const auto& pos = chosen.movement.position;
            return RemoteView{{chosenTick, 0, chosenSeq, chosenSeq},
                              {chosen.id, pos.x, pos.y, pos.z},
                              chosen.movement.crouchAmount,
                              chosen.movement.velocity,
                              chosen.movement.view.yaw,
                              chosen.movement.view.pitch,
                              chosen.movement.grounded,
                              chosen.weapon};
        }
        auto newerIt = std::ranges::find_if(ring_, [&](const RingEntry& entry) {
            return static_cast<double>(entry.snapshot.tick) >= time;
        });
        if (newerIt == ring_.end() || newerIt == ring_.begin()) {
            const auto& b = remote->movement.position;
            return RemoteView{{latest_.tick, 0, snapshotAck_, snapshotAck_},
                              {remote->id, b.x, b.y, b.z},
                              remote->movement.crouchAmount,
                              remote->movement.velocity,
                              remote->movement.view.yaw,
                              remote->movement.view.pitch,
                              remote->movement.grounded,
                              remote->weapon};
        }
        const auto olderIt = std::prev(newerIt);
        const auto older = std::ranges::find(olderIt->snapshot.players, remote->id, &PlayerState::id);
        const auto newer = std::ranges::find(newerIt->snapshot.players, remote->id, &PlayerState::id);
        if (newer == newerIt->snapshot.players.end() || older == olderIt->snapshot.players.end()
            || olderIt->snapshot.tick >= newerIt->snapshot.tick) {
            const auto& target = newer != newerIt->snapshot.players.end() ? *newer : *remote;
            const auto targetTick = newer != newerIt->snapshot.players.end() ? newerIt->snapshot.tick : latest_.tick;
            const auto targetSeq = newer != newerIt->snapshot.players.end() ? newerIt->sequence : snapshotAck_;
            const auto& b = target.movement.position;
            return RemoteView{{targetTick, 0, targetSeq, targetSeq},
                              {target.id, b.x, b.y, b.z},
                              target.movement.crouchAmount,
                              target.movement.velocity,
                              target.movement.view.yaw,
                              target.movement.view.pitch,
                              target.movement.grounded,
                              target.weapon};
        }
        const auto gap = static_cast<double>(newerIt->snapshot.tick - olderIt->snapshot.tick);
        const double alpha = (time - static_cast<double>(olderIt->snapshot.tick)) / gap;
        const auto wholeTick = static_cast<Tick>(std::floor(time));
        const auto subFraction = static_cast<std::uint16_t>(std::clamp(
            std::lround((time - static_cast<double>(wholeTick)) * 65536.0), 0L, 65535L));
        const auto& a = older->movement.position;
        const auto& b = newer->movement.position;
        const auto& av = older->movement.velocity;
        const auto& bv = newer->movement.velocity;
        const double yaw = older->movement.view.yaw
            + std::remainder(newer->movement.view.yaw - older->movement.view.yaw, 2 * std::numbers::pi)
                * alpha;
        auto weapon = alpha < 0.5 ? older->weapon : newer->weapon;
        weapon.ads = static_cast<std::uint16_t>(std::clamp(
            std::lround(std::lerp(double(older->weapon.ads), double(newer->weapon.ads), alpha)),
            0L, 65535L));
        return RemoteView{{wholeTick, subFraction, newerIt->sequence, olderIt->sequence},
                          {newer->id, std::lerp(a.x, b.x, alpha), std::lerp(a.y, b.y, alpha),
                           std::lerp(a.z, b.z, alpha)},
                          std::lerp(older->movement.crouchAmount, newer->movement.crouchAmount, alpha),
                          {std::lerp(av.x, bv.x, alpha), std::lerp(av.y, bv.y, alpha),
                           std::lerp(av.z, bv.z, alpha)},
                          yaw,
                          std::lerp(older->movement.view.pitch, newer->movement.view.pitch, alpha),
                          alpha < 0.5 ? older->movement.grounded : newer->movement.grounded,
                          weapon};
    };
    auto result = sample(targetTime);
    if (remoteSmoothing_) {
        const double now = static_cast<double>(currentLocalTick_) + fracTicks;
        if (!remoteSmoothValid_ || remoteSmoothId_ != result.player.id) {
            remoteSmoothValid_ = true;
            remoteSmoothId_ = result.player.id;
            remoteSmoothPosition_ = {result.player.x, result.player.y, result.player.z};
            remoteSmoothCrouch_ = result.crouch;
            remoteSmoothLastNow_ = now;
        } else {
            const double dtTicks = now - remoteSmoothLastNow_;
            if (dtTicks > 0) {
                const double dt = std::min(dtTicks, static_cast<double>(tickRate) / 4.0)
                    / static_cast<double>(tickRate);
                remoteSmoothLastNow_ = now;
                const sim::Vec3 target{result.player.x, result.player.y, result.player.z};
                const sim::Vec3 offset = target - remoteSmoothPosition_;
                const double error = std::hypot(offset.x, std::hypot(offset.y, offset.z));
                const double response = 1.0 - std::exp(-dt / remoteSmoothingSeconds);
                if (!std::isfinite(error) || error > remoteSnapDistance) {
                    remoteSmoothPosition_ = target;
                } else if (error > 1e-9) {
                    double step = error * response;
                    const double maxStep = remoteMaxCorrectionSpeed * dt;
                    if (step > maxStep) step = maxStep;
                    if (step >= error - 1e-9) remoteSmoothPosition_ = target;
                    else remoteSmoothPosition_ = remoteSmoothPosition_ + offset * (step / error);
                } else {
                    remoteSmoothPosition_ = target;
                }
                const double crouchDelta = result.crouch - remoteSmoothCrouch_;
                if (std::abs(crouchDelta) <= 1.0) remoteSmoothCrouch_ += crouchDelta * response;
                else remoteSmoothCrouch_ = result.crouch;
            }
        }
        result.player.x = remoteSmoothPosition_.x;
        result.player.y = remoteSmoothPosition_.y;
        result.player.z = remoteSmoothPosition_.z;
        result.crouch = remoteSmoothCrouch_;
    }
    return result;
}

std::optional<RemoteView> Client::remote_view(std::uint16_t fraction,
    const sim::CollisionWorld& world, const sim::Capsule& capsule) const
{
    auto view = remote_view(fraction);
    if (!view) return view;
    auto& p = view->player;
    const auto confirmed = std::ranges::find(latest_.players, p.id, &PlayerState::id);
    if (confirmed == latest_.players.end()) return view;

    // Smoothing can cut a corner and extrapolation can run past a thin wall.
    const auto feet = confirmed->movement.position;
    const sim::Vec3 delta = sim::Vec3{p.x, p.y, p.z} - feet;
    const double distance = std::hypot(delta.x, delta.y, delta.z);
    const auto center = feet + sim::Vec3{0, capsule.halfHeight, 0};
    if (distance > 1e-5 && (world.ray_blocked(center, delta / distance, distance) ||
        world.overlaps_capsule(center + delta, capsule.radius - 0.01, 0))) {
        p = {p.id, feet.x, feet.y, feet.z};
        if (remoteSmoothing_) remoteSmoothPosition_ = feet;
    }
    return view;
}

void Client::duel_control(DuelControl command)
{
    if (!latest_.duel || command == DuelControl::none || command == DuelControl::mapReady
        || command == DuelControl::mapFailed) {
        return;
    }
    duelControl_ = PendingControl{latest_.duel->round, latest_.duel->mapGeneration, command, {}, 0};
}

void Client::request_map(std::string_view map)
{
    if (!latest_.duel || map.empty() || map.size() > maxDuelMapId || map == latest_.duel->map)
        return;
    duelControl_ = PendingControl{latest_.duel->round, latest_.duel->mapGeneration, DuelControl::changeMap,
                                  std::string(map), 0};
}

void Client::buy_weapon(std::string_view weapon)
{
    if (!latest_.duel || !duel_buy_phase(latest_.duel->phase)
        || weapon.empty() || weapon.size() > maxDuelWeaponId) {
        return;
    }
    duelControl_ = PendingControl{latest_.duel->round, latest_.duel->mapGeneration, DuelControl::buyWeapon,
                                  std::string(weapon), 0};
}

void Client::buy_armor(std::string_view kind)
{
    if (!latest_.duel || !duel_buy_phase(latest_.duel->phase)
        || kind.empty() || kind.size() > maxDuelWeaponId) {
        return;
    }
    duelControl_ = PendingControl{latest_.duel->round, latest_.duel->mapGeneration,
                                  DuelControl::buyArmor, std::string(kind), 0};
}

std::string Client::step(Tick localTick, sim::PlayerInput input, const ShotViews* shotViews)
{
    constexpr Tick retryTicks = tickRate / 8;
    switch (status_) {
    case Status::joining: {
        if (!started_) {
            started_ = localTick;
        }
        if (localTick - *started_ >= joinTimeout_) {
            status_ = Status::timedOut;
            return {};
        }
        if (localTick < nextRetry_) {
            return {};
        }
        nextRetry_ = localTick + retryTicks;
        if (!proof_) {
            return hello(Kind::hello, nonce_);
        }
        auto packet = message(Kind::connect);
        packet.put(proof_->nonce);
        packet.put(proof_->cookie);
        write_token(packet, token_);
        write_slot_skins(packet, skins_);
        return packet.data;
    }
    case Status::connected:
        if (localTick - lastPacket_ >= peerTimeout) {
            currentLocalTick_ = std::max(currentLocalTick_, localTick);
            status_ = Status::timedOut;
            return {};
        }
        break;
    case Status::timedOut:
        return {};
    }

    // Let the server consume one surplus tick without renumbering queued moves.
    // Never skip a press, a release, a turn, or a tick of a held spray.
    if (std::exchange(trimIdleLead_, false) && batch_.count && !duelControl_) {
        const auto& last = batch_.moves.front();
        if (!input.buttons && !last.buttons && !input.shotCount && !last.shotCount &&
            !input.moveAxes[0] && !input.moveAxes[1] && input.moveAxes == last.moveAxes &&
            input.yaw == last.yaw && input.pitch == last.pitch) {
            leadAdjustedThrough_ = sequence_;
            currentLocalTick_ = std::max(currentLocalTick_, localTick);
            return {};
        }
    }
    input.tick = nextMove_++;
    if (!watching_ && spawned_ && (!latest_.duel || latest_.duel->phase == DuelPhase::fight ||
                     (rebaseWeapon_ && (latest_.duel->phase == DuelPhase::freeze ||
                                        latest_.duel->phase == DuelPhase::death ||
                                        latest_.duel->phase == DuelPhase::result)))) {
        predicted_ = predict_(predicted_, input);
    }
    if (pending_.size() == peerTimeout + maxMoveLead) {
        pending_.pop_front();
    }
    pending_.push_back({input, predicted_});
    decay_correction();
    std::shift_right(batch_.moves.begin(), batch_.moves.end(), 1);
    std::shift_right(batch_.views.begin(), batch_.views.end(), 1);
    auto& views = batch_.views.front();
    views = shotViews ? *shotViews : ShotViews{};
    if (!shotViews) {
        for (std::size_t i = 0; i < std::min<std::size_t>(input.shotCount, views.size()); ++i) {
            if (const auto view = remote_view(input.shots[i].fraction)) {
                views[i] = view->time;
            }
        }
    }
    currentLocalTick_ = std::max(currentLocalTick_, localTick);
    batch_.moves.front() = input;
    if (batch_.count < moveRedundancy) {
        ++batch_.count;
    }
    batch_.eventAck = eventAck_;
    if (skinsSynced_) batch_.skins.reset();
    else batch_.skins = skins_;
    batch_.control = DuelControl::none;
    batch_.map.clear();
    batch_.weapon.clear();
    if (const auto& duel = latest_.duel) {
        if (duel->phase == DuelPhase::loading && readyLoad_ && readyLoad_ == duel->loadId) {
            batch_.control = mapLoadResult_;
        } else if (duelControl_) {
            auto& pending = *duelControl_;
            if (pending.since == 0) pending.since = localTick;
            const auto bit = 1u << duel->slot;
            const bool accepted = (pending.command == DuelControl::skip && (duel->votes & bit))
                || (is_flag_control(pending.command) && ((duel->flags | duel->flagFailures) & bit))
                || (pending.command == DuelControl::pause && duel->paused)
                || (pending.command == DuelControl::resume && (!duel->paused || duel->deadline))
                || (pending.command == DuelControl::changeMap
                    && duel->phase == DuelPhase::loading &&
                    (duel->loadingMap == pending.map || pending.map == "random"))
                || (pending.command == DuelControl::buyWeapon
                    && (!duel_buy_phase(duel->phase)
                        || duel->weapon == pending.map))
                || (pending.command == DuelControl::buyArmor
                    && !duel_buy_phase(duel->phase))
                || (pending.command == DuelControl::endSession
                    && duel->phase == DuelPhase::complete);
            const bool expired = localTick >= pending.since
                && localTick - pending.since > 2 * tickRate;
            if (pending.round != duel->round || pending.mapGeneration != duel->mapGeneration ||
                accepted || expired) {
                duelControl_.reset();
            } else {
                batch_.control = pending.command;
                if (pending.command == DuelControl::changeMap) batch_.map = pending.map;
                if (pending.command == DuelControl::buyWeapon
                    || pending.command == DuelControl::buyArmor) {
                    batch_.weapon = pending.map;
                }
            }
        }
    }
    auto packet = seal(Kind::input, {session_, ++sequence_, snapshotAck_}, encode_moves(batch_), key_);
    const auto now = now_();
    inputSendTimes_[sequence_ % inputSendTimes_.size()] = {sequence_, now, input.tick};
    update_network_stats(now);
    return packet;
}

std::string Client::movement_report() const
{
    if (status_ != Status::connected || !sequence_) return {};
    Writer body;
    body.put(positionCorrections_);
    // Out of band. This must never advance the input acknowledgement.
    return seal(Kind::movementReport, {session_, sequence_, snapshotAck_}, body.data, key_);
}

std::string Client::arena_name(std::string_view name)
{
    if (status_ != Status::connected || token_.room != arenaRoomId || !valid_arena_name(name)) return {};
    const auto row = std::ranges::find(roster_, session_, &ArenaRow::session);
    if (row != roster_.end() && !row->name.empty()) return {};
    return seal(Kind::arenaName, {session_, ++sequence_, snapshotAck_}, name, key_);
}

std::string Client::select_agent(sim::AgentId agent)
{
    const auto id = static_cast<std::uint8_t>(agent);
    if (status_ != Status::connected || !in_arena() || id >= 8 || !(kits_.mask & (1u << id))) return {};
    Writer body;
    body.put(id);
    return seal(Kind::arenaAgent, {session_, ++sequence_, snapshotAck_}, body.data, key_);
}

std::string Client::arena_crosshair(std::string_view profile)
{
    if (status_ != Status::connected || !in_arena() || profile.empty() || profile.size() > 768) return {};
    return seal(Kind::arenaCrosshair, {session_, ++sequence_, snapshotAck_}, profile, key_);
}

std::string Client::arena_choice(ArenaChoice choice, std::uint64_t target)
{
    if (status_ != Status::connected || !in_arena() ||
        (!latest_.arenaWaiting && choice != ArenaChoice::watch)) return {};
    Writer body;
    body.put(static_cast<std::uint8_t>(choice));
    body.put(target);
    return seal(Kind::arenaChoice, {session_, ++sequence_, snapshotAck_}, body.data, key_);
}

void Client::receive(std::string_view packet, Tick localTick)
{
    Reader body(packet);
    const auto kind = read_kind(body);
    Header header;
    if (status_ == Status::joining && kind == Kind::challenge && !proof_) {
        const auto proof = read_challenge(body);
        if (proof && proof->nonce == nonce_) {
            proof_ = proof;
            key_ = session_key(*proof_, token_);
            firstConnect_ = nextRetry_ = localTick;
        }
    } else if (status_ == Status::joining && kind == Kind::welcome && proof_
               && open(*kind, packet, key_, header, body)) {
        Tick tick = 0;
        std::uint8_t seat = 0;
        std::array<SlotSkins, roomCapacity> welcomeSkins{};
        if (!body.get(tick) || !body.get(seat) || seat >= roomCapacity) {
            return;
        }
        for (auto& slotSkins : welcomeSkins) {
            if (!read_slot_skins(body, slotSkins)) return;
        }
        if (!body.rest.empty()) {
            return;
        }
        status_ = Status::connected;
        session_ = header.session;
        seat_ = seat;
        roomSkins_ = std::move(welcomeSkins);
        skinsSynced_ = (roomSkins_[seat_] == skins_);
        skinsSeqMin_ = skinsSynced_ ? 0 : sequence_ + 1;
        lossBaseline_ = newestSnapshot_ = header.sequence;
        predicted_.id = session_;
        lastPacket_ = localTick;
        eventClock_ = tick;
        localEventClock_ = localTick;
        // The welcome tick predates one inbound leg. Budget one RTT plus four
        // redundant commands so loss can be repaired before a move is due.
        nextMove_ = tick + std::min(maxMoveLead - 1, localTick - firstConnect_ + moveRedundancy);
    } else if (status_ == Status::connected && kind == Kind::arenaCrosshair && watching_
               && open(*kind, packet, key_, header, body) && header.session == session_
               && header.ack == watching_ && header.sequence == snapshotAck_ && body.rest.size() <= 768) {
        observedCrosshair_ = body.rest;
    } else if (status_ == Status::connected && kind == Kind::arenaKit && in_arena()
               && open(*kind, packet, key_, header, body) && header.session == session_
               && header.sequence == snapshotAck_ && header.sequence > kitSequence_) {
        ArenaKits kits;
        if (!decode_kits(body, kits)) return;
        kits_ = std::move(kits);
        kitSequence_ = header.sequence;
    } else if (status_ == Status::connected && kind == Kind::arenaRoster
               && token_.room == arenaRoomId && open(*kind, packet, key_, header, body)
               && header.session == session_ && header.sequence >= rosterTick_) {
        std::uint8_t start = 0, total = 0;
        if (!body.get(start) || !body.get(total) || total > maxArenaCapacity || start >= total
            || start % arenaPageSize) return;
        std::array<ArenaRow, arenaPageSize> rows{};
        const auto count = std::min<std::size_t>(arenaPageSize, total - start);
        for (std::size_t i = 0; i < count; ++i) {
            auto& row = rows[i];
            if (!body.get(row.session) || !row.session || !body.get(row.opponent) || !body.get(row.watching)
                || !body.get(row.kills) || !body.get(row.deaths) || !body.get(row.streak)
                || !body.get(row.headshots) || !body.get(row.hits) || !body.get(row.wins)
                || !body.get(row.losses) || !body.get(row.draws) || !body.get(row.ping)) return;
            std::uint8_t length = 0;
            if (!body.get(length) || length > body.rest.size()) return;
            row.name = body.rest.substr(0, length);
            if (length && !valid_arena_name(row.name)) return;
            body.rest.remove_prefix(length);
        }
        if (!body.rest.empty()) return;
        if (header.sequence > rosterTick_) {
            pendingRoster_.assign(total, {});
            rosterTick_ = header.sequence;
        }
        if (pendingRoster_.size() != total) return;
        std::copy_n(rows.begin(), count, pendingRoster_.begin() + start);
        if (std::ranges::all_of(pendingRoster_, &ArenaRow::session)) {
            roster_ = pendingRoster_;
            const auto waiting = std::stable_partition(roster_.begin(), roster_.end(),
                [](const ArenaRow& row) { return row.opponent != 0; });
            std::stable_partition(waiting, roster_.end(), [](const ArenaRow& row) { return !row.watching; });
        }
    } else if (status_ == Status::connected && (kind == Kind::snapshot
               || (kind == Kind::arenaView && token_.room == arenaRoomId))
               && open(*kind, packet, key_, header, body)
               && header.session == session_) {
        const auto target = kind == Kind::arenaView ? header.ack : 0;
        if (kind == Kind::arenaView) header.ack = 0;
        record_snapshot(header, now_());
        if (header.sequence <= snapshotAck_) {
            return;
        }
        if (!skinsSynced_ && header.ack >= skinsSeqMin_) {
            roomSkins_[seat_] = skins_;
            skinsSynced_ = true;
        }
        EventBatch batch;
        const auto snapshot = decode_snapshot(body, history_, &batch);
        if (!snapshot || (snapshots_ != 0 && snapshot->tick <= latest_.tick)) {
            return;
        }
        if (kind == Kind::arenaView && (!target || !snapshot->arenaWaiting || !snapshot->duel
            || std::ranges::find(snapshot->players, target, &PlayerState::id) == snapshot->players.end())) return;
        const Tick tickGap = snapshots_ != 0 && snapshot->tick > latest_.tick
            ? snapshot->tick - latest_.tick - 1 : 0;
        const std::uint64_t sequenceGap = snapshotAck_ != 0 && header.sequence > snapshotAck_ + 1
            ? header.sequence - snapshotAck_ - 1 : 0;
        update_adaptive_buffer(tickGap, sequenceGap);
        history_.save(header.sequence, *snapshot);
        previousSequence_ = snapshotAck_;
        snapshotAck_ = header.sequence;
        previous_ = latest_;
        latest_ = *snapshot;
        // The server clears queued moves at round changes. Only then is it safe
        // to reuse future ticks after a temporary delay inflated the input lead.
        const bool newRound = latest_.duel && previous_.duel &&
            latest_.duel->round != previous_.duel->round;
        const auto& sent = inputSendTimes_[header.ack % inputSendTimes_.size()];
        const bool fresh = header.ack > leadAdjustedThrough_ && sent.sequence == header.ack;
        // Wait for an acknowledgement of each adjustment and keep two ticks of jitter margin.
        trimIdleLead_ = fresh && !target && !newRound && latest_.duel &&
            latest_.duel->phase == DuelPhase::fight &&
            sent.moveTick > latest_.tick + moveRedundancy + 2;
        if (fresh && (newRound || sent.moveTick < latest_.tick)) {
            // Count steps since send, not ticks missed while the client was stalled.
            const auto lead = std::min(maxMoveLead - 1, sequence_ - header.ack + 1 + moveRedundancy);
            nextMove_ = newRound ? latest_.tick + lead : std::max(nextMove_, latest_.tick + lead);
            leadAdjustedThrough_ = sequence_;
            batch_.count = 0; // The codec infers consecutive ticks from the newest move.
        }
        leadAdjustedThrough_ = std::max(leadAdjustedThrough_, header.ack);
        if (watching_ != target || latest_.generation != previous_.generation
            || (latest_.duel && (!previous_.duel || latest_.duel->round != previous_.duel->round))) {
            kits_.seats = {};
            kits_.buttons = {};
        }
        if (watching_ != target) {
            observedCrosshair_.clear();
            roomSkins_ = {};
            reset_remote_smoothing();
        }
        watching_ = target;
        // Use the local camera path only in the presentation copy. The signed baseline stays intact.
        if (watching_) std::ranges::find(latest_.players, watching_, &PlayerState::id)->id = session_;
        // The arena moves a session between pods, so its seat can change mid-connection.
        for (std::size_t i = 0; i < latest_.players.size(); ++i) {
            if (latest_.players[i].id == session_) seat_ = static_cast<std::uint8_t>(i);
        }
        lastSnapshotLocalTick_ = localTick;
        currentLocalTick_ = std::max(currentLocalTick_, localTick);
        eventClock_ = std::max(eventClock_ + (localTick - localEventClock_), latest_.tick);
        localEventClock_ = localTick;
        eventAck_ = std::max(eventAck_, batch.through);
        for (auto& event : batch.events) {
            if (event.id <= eventAck_) continue;
            eventAck_ = event.id;
            if (const auto* skins = std::get_if<SkinsEvent>(&event.payload)) {
                roomSkins_[skins->seat] = skins->skins;
            }
            if (event.expiry && (event.expiry <= eventClock_ || event.generation != latest_.generation))
                continue;
            if (events_.size() == eventHistory) events_.pop_front();
            events_.push_back(std::move(event));
        }
        if (latest_.generation != previous_.generation
            || (latest_.duel && (!previous_.duel || latest_.duel->round != previous_.duel->round))) {
            pending_.clear();
            batch_ = {};
            spawned_ = false;
            correction_ = {};
            correctionTau_ = correctionBaseSmoothingSeconds;
            ring_.clear();
            reset_remote_smoothing();
        }
        if (ring_.size() == remoteRingSize) {
            ring_.pop_front();
        }
        ring_.push_back({header.sequence, latest_});
        if (watching_) {
            predicted_ = latest_.players[seat_];
            if (rebaseWeapon_) rebaseWeapon_(latest_, predicted_);
            pending_.clear();
            nextMove_ = std::max(nextMove_, latest_.tick + 1);
        } else reconcile(latest_);
        lastPacket_ = localTick;
        ++snapshots_;
    }
}

std::vector<RoomEvent> Client::take_events(Tick localTick)
{
    const auto now = eventClock_ + (localTick - localEventClock_);
    std::vector<RoomEvent> result;
    for (auto& event : events_) {
        // Hits have no expiry. A replay from an earlier scene must never count again.
        const bool wrongScene = event.generation != latest_.generation &&
            (event.expiry || std::holds_alternative<HitEvent>(event.payload));
        if (!wrongScene && (!event.expiry || event.expiry > now))
            result.push_back(std::move(event));
    }
    events_.clear();
    return result;
}

std::string Client::leave()
{
    if (status_ != Status::connected) {
        return {};
    }
    return seal(Kind::leave, {session_, ++sequence_, snapshotAck_}, {}, key_);
}

} // namespace av::net
