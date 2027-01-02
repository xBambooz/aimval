#include "kit_state.hpp"
#include "av/net/client.hpp"
#include "av/core/player_name.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace av::net {

namespace {
std::string legacy_arena_name(std::string_view name)
{
    constexpr std::string_view ascii = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _.-";
    constexpr std::array latin{
        std::pair{U"ÀÁÂÃÄÅĀĂĄ", 'A'}, std::pair{U"àáâãäåāăą", 'a'},
        std::pair{U"ÇĆČ", 'C'}, std::pair{U"çćč", 'c'},
        std::pair{U"ÈÉÊËĒĖĘ", 'E'}, std::pair{U"èéêëēėę", 'e'},
        std::pair{U"ÌÍÎÏĪ", 'I'}, std::pair{U"ìíîïī", 'i'},
        std::pair{U"ÑŃŇ", 'N'}, std::pair{U"ñńň", 'n'},
        std::pair{U"ÒÓÔÕÖØŌ", 'O'}, std::pair{U"òóôõöøō", 'o'},
        std::pair{U"ÙÚÛÜŪ", 'U'}, std::pair{U"ùúûüū", 'u'},
        std::pair{U"ÝŸ", 'Y'}, std::pair{U"ýÿ", 'y'},
        std::pair{U"ŚŠ", 'S'}, std::pair{U"śš", 's'},
        std::pair{U"ŹŻŽ", 'Z'}, std::pair{U"źżž", 'z'}};
    std::string out;
    while (!name.empty() && out.size() < arenaNameSize) {
        char32_t c{};
        if (!av::read_player_name_scalar(name, c)) return {};
        if (c < 128 && ascii.find(static_cast<char>(c)) != ascii.npos) {
            out += static_cast<char>(c);
        } else if (c >= 128) {
            for (const auto& [letters, folded] : latin) {
                if (std::u32string_view(letters).find(c) == std::u32string_view::npos) continue;
                out += folded;
                break;
            }
        }
    }
    return valid_arena_name(out) ? out : std::string{};
}
} // namespace

Client::Client(RoomToken token, PredictMove predict, std::function<Clock::time_point()> now,
               GameProtocol protocol)
    : token_(token), protocol_(protocol), predict_(std::move(predict)), now_(std::move(now))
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
    advertiseRoundClock_ = true;
    bodyConnectAttempts_ = 0;
    eventWeaponAttempts_ = 0;
    parityConnectAttempts_ = 0;
    observedConnectAttempts_ = 0;
    neonSlideAccuracyConnectAttempts_ = 0;
    deathmatchBoundaryConnectAttempts_ = 0;
    wallGeometryGeneration_ = wallGeometryParts_ = 0;
    wallGeometry_.clear();
    completeWallGeometry_.reset();
    dmReportConnectAttempts_ = 0;
    dmKillActorsConnectAttempts_ = 0;
    dmKillActorsSupported_ = false;
    doorDamageConnectAttempts_ = 0;
    doorDamageSupported_ = false;
    staticDoorBreakageConnectAttempts_ = 0;
    staticDoorBreakageSupported_ = false;
    dmReportSupported_ = false;
    dmReportSequence_ = 0;
    dmReport_ = {};
    neonSlideAccuracySupported_ = false;
    dmNamesConnectAttempts_ = 0;
    dmAssistsConnectAttempts_ = 0;
    dmAssistsSupported_ = false;
    dmNamesSupported_ = false;
    dmPresentationConnectAttempts_ = 0;
    dmPresentationSupported_ = false;
    observedViewSupported_ = false;
    parityStateSupported_ = false;
    nextMove_ = 0;
    lastPacket_ = 0;
    session_ = 0;
    sequence_ = 0;
    leadAdjustedThrough_ = positionCorrections_ = 0;
    drainMoveLeadUntil_ = 0;
    moveLeadRecovery_.reset();
    lastLeadFeedbackTick_ = 0;
    lastLeadFeedbackAt_.reset();
    snapshotAck_ = 0;
    eventAck_ = 0;
    eventClock_ = localEventClock_ = 0;
    events_.clear();
    snapshots_ = 0;
    latest_ = {};
    rosterTick_ = rosterStateTick_ = rosterLookTick_ = arenaAfkTick_ = 0;
    arenaAfkPlayers_.clear();
    arenaAfkKicked_ = false;
    rosterState_.clear();
    rosterLooks_.clear();
    publishedName_.clear();
    nameAttempts_ = 0;
    duelPingsSequence_ = 0;
    extensionSequence_ = 0;
    duelPings_ = {};
    kits_ = {};
    appearanceAgents_ = {};
    ++kitsRevision_;
    kitSequence_ = 0;
    watching_ = 0;
    observedCrosshair_.clear();
    observedInput_.reset();
    observedSkins_ = {};
    observedSkinsValid_ = false;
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
    readyLoad_.reset();
    mapLoadResult_ = DuelControl::none;
    pending_.clear();
    replayHeld_ = {};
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
    experimentalJitterBuffer_.reset();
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
    networkDiagnostics_ = {};
    snapshotArrivalDiagnostics_.reset();
    lastDecodedSnapshotReceivedAt_.reset();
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
    std::optional<sim::PlayerState> predictedAtSnap;
    bool matches = false, eligiblePrediction = false;
    while (!pending_.empty() && pending_.front().input.tick <= snapshot.tick) {
        const auto& move = pending_.front();
        replayHeld_ = held_move(move.input);
        if (move.input.tick == snapshot.tick) {
            predictedAtSnap = move.state.movement;
            matches = move.state.same_movement(*authoritative);
            eligiblePrediction = move.simulated && move.state.id == authoritative->id;
        }
        pending_.pop_front();
    }
    // Compare only exact-tick movement prediction, using the canonical fields already
    // used by reconciliation. Do not compare weapons, padded structs or full worlds.
    const bool compared = spawned_ && eligiblePrediction && !snapshot.arenaWaiting
        && (!snapshot.duel || snapshot.duel->phase == DuelPhase::fight);
    if (compared) {
        ++networkDiagnostics_.comparedMovementTicks;
        if (!matches) {
            ++networkDiagnostics_.mismatchedMovementTicks;
            networkDiagnostics_.lastMovementMismatchTick = snapshot.tick;
        }
    }
    // A matching snapshot still needs replay when the local move range has gaps.
    const Tick pendingCount = nextMove_ > snapshot.tick + 1 ? nextMove_ - (snapshot.tick + 1) : 0;
    if (spawned_ && matches && !rebaseWeapon_ && pending_.size() == pendingCount) {
        predicted_.weapon = authoritative->weapon;
        return;
    }
    const auto before = local_pose();
    auto corrected = *authoritative;
    if (!corrected.movement.grounded && corrected.movement.hitTagType >= 0
        && predictedAtSnap && !predictedAtSnap->grounded
        && predictedAtSnap->hitTagType == corrected.movement.hitTagType) {
        corrected.movement.hitTagPostJump = predictedAtSnap->hitTagPostJump;
    }
    if (rebaseWeapon_) rebaseWeapon_(snapshot, *authoritative);
    // A Duel survivor keeps moving and firing through death and result, so the
    // client must keep predicting those phases too, not just fight and freeze.
    const bool simulate = !snapshot.duel || snapshot.duel->phase == DuelPhase::fight ||
        (rebaseWeapon_ && (snapshot.duel->phase == DuelPhase::freeze ||
                           snapshot.duel->phase == DuelPhase::death ||
                           snapshot.duel->phase == DuelPhase::result));
    nextMove_ = std::max(nextMove_, snapshot.tick + 1);
    // Lead adjustments can skip ticks. Replay gaps with the same held controls as MoveQueue.
    auto held = replayHeld_;
    const auto stepHeld = [&](Tick from, Tick to) {
        for (auto tick = from; simulate && tick < to; ++tick) {
            corrected = predict_(corrected, move_for_gap(held, tick));
        }
    };
    auto cursor = snapshot.tick + 1;
    for (auto& move : pending_) {
        stepHeld(cursor, move.input.tick);
        if (simulate) {
            corrected = predict_(corrected, move.input);
        }
        move.state = corrected;
        move.simulated = simulate;
        held = held_move(move.input);
        cursor = move.input.tick + 1;
    }
    stepHeld(cursor, nextMove_);
    if (!spawned_) {
        predicted_ = corrected;
        correction_ = {};
        spawned_ = true;
    } else if (!corrected.same_movement(predicted_)) {
        ++corrections_;
        if (compared && !matches) ++networkDiagnostics_.mismatchReplayCorrections;
        const auto delta = corrected.movement.position - predicted_.movement.position;
        if (delta.x * delta.x + delta.y * delta.y + delta.z * delta.z > 0.0001)
            ++positionCorrections_;
        predicted_ = corrected;
        if (correctionMode_ == CorrectionMode::blend || (snapshot.deathmatchWalls && snapshot.deathmatchWalls->count)) {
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
    if (correctionMode_ != CorrectionMode::blend && (!latest_.deathmatchWalls || !latest_.deathmatchWalls->count)) {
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

void Client::set_turn_locomotion(const agents::Locomotion* locomotion)
{
    if (turnLocomotion_ == locomotion) return;
    turnLocomotion_ = locomotion;
    turnTuning_ = TurnTuning::from(locomotion);
    const RingEntry* previous = nullptr;
    for (auto& entry : ring_) {
        advance_remote_turns(entry, previous);
        previous = &entry;
    }
}

void Client::advance_remote_turns(RingEntry& entry, const RingEntry* previous)
{
    entry.turns.clear();
    if (!entry.snapshot.turns && !turnTuning_) return;
    const auto advance = [&](const PlayerState& p, std::uint32_t life) {
        if (!p.id || p.id == session_ || !p.weapon.health) return;
        RingEntry::Turn turn{p.id, life, p.movement, {}};
        if (entry.snapshot.turns) {
            if (const auto* state = entry.snapshot.turn_for(p.id)) {
                turn.state = *state;
                entry.turns.push_back(turn);
            }
            return;
        }
        turn.state.reset(static_cast<float>(p.movement.view.yaw + std::numbers::pi));
        if (previous) {
            const auto before = std::ranges::find(previous->turns, p.id, &RingEntry::Turn::id);
            const auto gap = entry.snapshot.tick - previous->snapshot.tick;
            if (before != previous->turns.end() && before->life == life && gap <= rewindHistoryTicks) {
                turn.state = before->state;
                turnTuning_->advance_gap(turn.state, before->movement, p.movement, gap);
            }
        }
        entry.turns.push_back(turn);
    };
    if (entry.snapshot.deathmatchActive) {
        for (const auto& row : entry.snapshot.deathmatch) advance(row.player, row.life);
    } else if (!entry.snapshot.duel || entry.snapshot.duel->phase == DuelPhase::fight ||
               entry.snapshot.duel->phase == DuelPhase::freeze) {
        const auto life = entry.snapshot.duel ? entry.snapshot.duel->round : 0;
        for (const auto& player : entry.snapshot.players) advance(player, life);
    }
}

std::optional<agents::PlantedTurn> Client::remote_turn(std::uint64_t id, ShotView time) const
{
    const auto previous = std::ranges::lower_bound(ring_, time.previousSequence, {}, &RingEntry::sequence);
    const auto next = std::ranges::lower_bound(ring_, time.snapshotSequence, {}, &RingEntry::sequence);
    if (next == ring_.end() || next->sequence != time.snapshotSequence) return std::nullopt;
    const auto b = std::ranges::find(next->turns, id, &RingEntry::Turn::id);
    if (b == next->turns.end()) return std::nullopt;
    if (previous == next || previous == ring_.end() || previous->sequence != time.previousSequence ||
        time.tick >= next->snapshot.tick) return b->state;
    const auto a = std::ranges::find(previous->turns, id, &RingEntry::Turn::id);
    if (a == previous->turns.end() || a->life != b->life || time.tick < previous->snapshot.tick)
        return b->state;

    const auto gap = next->snapshot.tick - previous->snapshot.tick;
    const auto offset = time.tick - previous->snapshot.tick;
    if (next->snapshot.turns) {
        return sample_snapshot_pose(a->state, b->state, a->movement, b->movement, gap,
            double(offset) + std::ldexp(double(time.fraction), -16)).turn;
    }
    if (!turnTuning_ || gap > rewindHistoryTicks) return b->state;
    auto left = a->state;
    auto right = b->state;
    if (gap > 1) {
        const auto at = [&](Tick tick) {
            if (tick == gap) return b->movement;
            return interpolate_movement(a->movement, b->movement, double(tick) / double(gap));
        };
        turnTuning_->advance_gap(left, a->movement, at(offset), offset);
        right = left;
        turnTuning_->advance(right, at(offset + 1));
    }
    return agents::PlantedTurn::sample(left, right, std::ldexp(float(time.fraction), -16));
}

SnapshotBodyView Client::remote_body(std::uint64_t id, ShotView time) const
{
    const auto previous = std::ranges::lower_bound(ring_, time.previousSequence, {}, &RingEntry::sequence);
    const auto next = std::ranges::lower_bound(ring_, time.snapshotSequence, {}, &RingEntry::sequence);
    if (next == ring_.end() || next->sequence != time.snapshotSequence) return {};
    const auto pose_source = [id](const Snapshot& snapshot) -> const Snapshot* {
        // The surviving player can still move during death presentation and
        // elimination results. A held pose is valid for a corpse or planted
        // idle, but not for live movement (including the post-kill survivor).
        if (snapshot.bodyPose && snapshot.bodyPose->packed.empty() && snapshot.duel) {
            const auto player = std::ranges::find(snapshot.players, id, &PlayerState::id);
            if (player == snapshot.players.end()) return nullptr;
            const auto& duel = *snapshot.duel;
            const bool movementPhase = duel.phase == DuelPhase::fight || duel.phase == DuelPhase::freeze ||
                duel.phase == DuelPhase::death ||
                (duel.phase == DuelPhase::result && duel.result.reason == DuelEnd::elimination);
            const auto& movement = player->movement;
            if (movementPhase && player->weapon.health > 0 &&
                !agents::plant_feet(movement.grounded, {float(movement.velocity.x), float(movement.velocity.z)}))
                return nullptr;
        }
        return &snapshot;
    };
    const auto sample = [&](const Snapshot* a, const Snapshot* b, double fraction) {
        auto result = sample_snapshot_body(id, a, b, fraction);
        const auto live = [](const Snapshot* snapshot) {
            return snapshot && snapshot->duel &&
                (snapshot->duel->phase == DuelPhase::fight ||
                 snapshot->duel->phase == DuelPhase::freeze);
        };
        const auto carried = [](const Snapshot* snapshot) {
            return snapshot && snapshot->bodyPose && snapshot->bodyPose->packed.empty();
        };
        if (result.newer) {
            if (fraction <= 0.) result.carriedLive = live(a) && carried(a);
            else if (fraction >= 1.) result.carriedLive = live(b) && carried(b);
            else result.carriedLive = live(a) && live(b) && (carried(a) || carried(b));
        }
        return result;
    };
    if (time.tick >= next->snapshot.tick)
        return sample(nullptr, pose_source(next->snapshot), 1.);
    if (previous == ring_.end() || previous == next || previous->sequence != time.previousSequence
        || previous->snapshot.generation != next->snapshot.generation
        || time.tick < previous->snapshot.tick) return {};
    const double offset = double(time.tick - previous->snapshot.tick)
        + std::ldexp(double(time.fraction), -16);
    return sample(pose_source(previous->snapshot), pose_source(next->snapshot),
        offset / double(next->snapshot.tick - previous->snapshot.tick));
}

static RemoteView interpolate_remote(const PlayerState* older, const PlayerState* newer, double alpha,
                                     ShotView time, double gap)
{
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
    // Sample the shot on the same clock as movement. A new shot belongs to
    // its firing tick, even if the nearest snapshot already contains it.
    double fireAge = weapon.fireAge;
    const auto before = older->weapon.fireAge;
    const auto after = newer->weapon.fireAge;
    if (gap > 0 && weapon.slot && older->weapon.slot == newer->weapon.slot &&
        before >= fireAgeBias && after >= fireAgeBias && after < 65535 &&
        (after - before == gap || after - fireAgeBias < gap)) {
        const double shotTick = gap - (after - fireAgeBias);
        const double elapsed = alpha * gap;
        fireAge = elapsed >= shotTick ? fireAgeBias + elapsed - shotTick : before + elapsed;
        weapon.fireAge = static_cast<std::uint16_t>(std::min(fireAge, 65535.0));
    }
    auto view = RemoteView{time,
                      {newer->id, std::lerp(a.x, b.x, alpha), std::lerp(a.y, b.y, alpha),
                       std::lerp(a.z, b.z, alpha)},
                      std::lerp(older->movement.crouchAmount, newer->movement.crouchAmount, alpha),
                      {std::lerp(av.x, bv.x, alpha), std::lerp(av.y, bv.y, alpha),
                       std::lerp(av.z, bv.z, alpha)},
                      yaw,
                      std::lerp(older->movement.view.pitch, newer->movement.view.pitch, alpha),
                      alpha < 0.5 ? older->movement.grounded : newer->movement.grounded,
                      weapon};
    if (view.fireSeconds >= 0) view.fireSeconds = (fireAge - fireAgeBias) / tickRate;
    return view;
}

ShotView Client::deathmatch_playback(std::uint16_t fraction) const
{
    const double time = std::min(remote_playback_tick(fraction), double(latest_.tick));
    const auto newer = std::ranges::find_if(ring_, [&](const RingEntry& entry) {
        return double(entry.snapshot.tick) >= time;
    });
    if (newer == ring_.end()) return {latest_.tick, 0, snapshotAck_, snapshotAck_};
    if (newer == ring_.begin()) return {newer->snapshot.tick, 0, newer->sequence, newer->sequence};
    const auto older = std::prev(newer);
    const auto tick = static_cast<Tick>(std::floor(time));
    const auto sub = static_cast<std::uint16_t>(std::clamp(
        std::lround((time - double(tick)) * 65536.0), 0L, 65535L));
    return {tick, sub, newer->sequence, older->sequence};
}

RemoteView Client::deathmatch_view(const DeathmatchPlayer& target, ShotView time) const
{
    const auto find = [&](const Snapshot& snapshot) -> const DeathmatchPlayer* {
        if (snapshot.generation != latest_.generation) return nullptr;
        for (const auto& row : snapshot.deathmatch)
            if (row.player.id == target.player.id && row.life == target.life) return &row;
        return nullptr;
    };
    const auto sample = [&](const DeathmatchPlayer& a, const DeathmatchPlayer& b, double alpha, double gap) {
        auto view = interpolate_remote(&a.player, &b.player, alpha, time, gap);
        const auto& selected = alpha < 0.5 ? a : b;
        if (a.player.weapon.slot != b.player.weapon.slot) view.weapon.ads = selected.player.weapon.ads;
        if (selected.presentation) view.dm_presentation = &*selected.presentation;
        return view;
    };
    const auto newer = std::ranges::lower_bound(ring_, time.snapshotSequence, {}, &RingEntry::sequence);
    const auto older = std::ranges::lower_bound(ring_, time.previousSequence, {}, &RingEntry::sequence);
    if (newer != ring_.end() && newer->sequence == time.snapshotSequence
        && older != ring_.end() && older->sequence == time.previousSequence) {
        const auto* a = find(older->snapshot);
        const auto* b = find(newer->snapshot);
        if (a && b && newer->snapshot.tick > older->snapshot.tick) {
            const auto elapsed = double(time.tick) + time.fraction / 65536.0 - double(older->snapshot.tick);
            const auto gap = double(newer->snapshot.tick - older->snapshot.tick);
            return sample(*a, *b, std::clamp(elapsed / gap, 0.0, 1.0), gap);
        }
        if (b) return sample(*b, *b, 1, 0);
    }
    return sample(target, target, 1, 0);
}

const DeathmatchPlayer* Client::deathmatch_actor_at(
    Tick tick, std::uint64_t actor, std::uint32_t life, std::uint8_t slot) const
{
    if (!actor || !life || !slot || slot > 3) return nullptr;
    const Snapshot* before = nullptr;
    const Snapshot* after = nullptr;
    for (const auto& entry : ring_) {
        const auto& snapshot = entry.snapshot;
        if (!snapshot.deathmatchActive || snapshot.generation != latest_.generation) continue;
        if (snapshot.tick <= tick && tick - snapshot.tick <= effectLifetime) {
            if (!before || snapshot.tick > before->tick) before = &snapshot;
        } else if (snapshot.tick > tick && snapshot.tick - tick <= effectLifetime) {
            if (!after || snapshot.tick < after->tick) after = &snapshot;
        }
    }
    const auto find = [&](const Snapshot* snapshot) -> const DeathmatchPlayer* {
        if (!snapshot) return nullptr;
        const auto row = std::ranges::find(snapshot->deathmatch, actor,
            [](const auto& player) { return player.player.id; });
        if (row == snapshot->deathmatch.end() || row->life != life ||
            row->player.weapon.slot != slot || !row->presentation) return nullptr;
        return &*row;
    };
    // The event's actor/life/slot is authoritative, but a later change to the same
    // held slot can make the skin at an unsampled tick ambiguous. Use stock then.
    const auto* old = find(before);
    if (!old || before->tick == tick) return old;
    const auto* newer = find(after);
    if (newer && newer->presentation != old->presentation) return nullptr;
    return old;
}

std::optional<RemoteSampleTiming> Client::remote_sample_timing(ShotView sampled) const
{
    if (status_ != Status::connected || !lastDecodedSnapshotReceivedAt_ || !sampled.snapshotSequence
        || sampled.snapshotSequence > snapshotAck_ || !sampled.previousSequence
        || sampled.previousSequence > sampled.snapshotSequence) return std::nullopt;
    const auto newer = std::ranges::lower_bound(ring_, sampled.snapshotSequence, {}, &RingEntry::sequence);
    const auto older = std::ranges::lower_bound(ring_, sampled.previousSequence, {}, &RingEntry::sequence);
    if (newer == ring_.end() || newer->sequence != sampled.snapshotSequence ||
        older == ring_.end() || older->sequence != sampled.previousSequence || sampled.tick < older->snapshot.tick
        || sampled.tick > newer->snapshot.tick || (sampled.tick == newer->snapshot.tick && sampled.fraction))
        return std::nullopt;
    const auto now = now_();
    if (now < *lastDecodedSnapshotReceivedAt_) return std::nullopt;
    const auto receiveAge = std::chrono::duration<double, std::milli>(now - *lastDecodedSnapshotReceivedAt_).count();
    return remote_sample_age(latest_.tick, sampled.tick, sampled.fraction, receiveAge);
}

double Client::remote_playback_tick(std::uint16_t fraction) const
{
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
            if (dtTicks > 0) {
                remoteClockLastNow_ = localNow;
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
            + (latest_.duel ? 0.0 : maxExtrapolationSeconds * tickRate);
        remoteClock_ = std::min(remoteClock_, maxTarget);
        targetTime = remoteClock_;
    }
    // Duel shots can only rewind to confirmed snapshot pairs.
    return latest_.duel ? std::min(targetTime, double(latest_.tick)) : targetTime;
}

std::optional<ObservedView> Client::observed_view(std::uint16_t fraction) const
{
    if (status_ != Status::connected || !watching_ || ring_.empty()) return std::nullopt;
    const auto sample = [&](const RingEntry& entry) {
        const auto& snapshot = entry.snapshot;
        auto player = snapshot.players[snapshot.duel->slot];
        player.id = watching_;
        return ObservedSample{player, snapshot.tick, entry.sequence, *snapshot.duel, snapshot.observedPose};
    };
    const double time = remote_playback_tick(fraction);
    const auto newer = std::ranges::lower_bound(ring_, time, {}, [](const RingEntry& entry) {
        return static_cast<double>(entry.snapshot.tick);
    });
    if (newer == ring_.begin() || newer == ring_.end()) {
        auto edge = sample(newer == ring_.end() ? ring_.back() : *newer);
        return ObservedView{edge, edge};
    }
    const auto older = std::prev(newer);
    return ObservedView{sample(*older), sample(*newer),
        (time - older->snapshot.tick) / (newer->snapshot.tick - older->snapshot.tick)};
}

std::optional<RemoteView> Client::remote_view(std::uint16_t fraction) const
{
    const auto remote = std::ranges::find_if(latest_.players, [&](const auto& state) {
        return state.id != 0 && state.id != session_;
    });
    if (remote == latest_.players.end() || ring_.empty()) return std::nullopt;
    const double targetTime = remote_playback_tick(fraction);
    const double fracTicks = std::ldexp(static_cast<double>(fraction), -16);
    const bool enhanced = remoteSmoothing_ || adaptiveBuffer_;
    const auto with_loadout = [](RemoteView view, const Snapshot& snapshot) {
        if (snapshot.duel) view.duel_loadout = snapshot.duel->otherWeapon;
        return view;
    };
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
            return with_loadout(RemoteView{{latest_.tick, 0, snapshotAck_, snapshotAck_},
                              {remote->id, b.x + v.x * travel, b.y + v.y * travel,
                               b.z + v.z * travel},
                              remote->movement.crouchAmount,
                              v,
                              remote->movement.view.yaw,
                              remote->movement.view.pitch,
                              remote->movement.grounded,
                              remote->weapon,
                              travel}, latest_);
        }
        if (time <= static_cast<double>(ring_.front().snapshot.tick)) {
            const auto& front = ring_.front();
            const auto p = std::ranges::find(front.snapshot.players, remote->id, &PlayerState::id);
            const auto& chosen = p != front.snapshot.players.end() ? *p : *remote;
            const auto chosenTick = p != front.snapshot.players.end() ? front.snapshot.tick : latest_.tick;
            const auto chosenSeq = p != front.snapshot.players.end() ? front.sequence : snapshotAck_;
            const auto& pos = chosen.movement.position;
            return with_loadout(RemoteView{{chosenTick, 0, chosenSeq, chosenSeq},
                              {chosen.id, pos.x, pos.y, pos.z},
                              chosen.movement.crouchAmount,
                              chosen.movement.velocity,
                              chosen.movement.view.yaw,
                              chosen.movement.view.pitch,
                              chosen.movement.grounded,
                              chosen.weapon}, p != front.snapshot.players.end() ? front.snapshot : latest_);
        }
        const auto newerIt = std::ranges::lower_bound(ring_, time, {}, [](const RingEntry& entry) {
            return static_cast<double>(entry.snapshot.tick);
        });
        if (newerIt == ring_.end() || newerIt == ring_.begin()) {
            const auto& b = remote->movement.position;
            return with_loadout(RemoteView{{latest_.tick, 0, snapshotAck_, snapshotAck_},
                              {remote->id, b.x, b.y, b.z},
                              remote->movement.crouchAmount,
                              remote->movement.velocity,
                              remote->movement.view.yaw,
                              remote->movement.view.pitch,
                              remote->movement.grounded,
                              remote->weapon}, latest_);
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
            return with_loadout(RemoteView{{targetTick, 0, targetSeq, targetSeq},
                              {target.id, b.x, b.y, b.z},
                              target.movement.crouchAmount,
                              target.movement.velocity,
                              target.movement.view.yaw,
                              target.movement.view.pitch,
                              target.movement.grounded,
                              target.weapon}, newer != newerIt->snapshot.players.end() ? newerIt->snapshot : latest_);
        }
        const auto gap = static_cast<double>(newerIt->snapshot.tick - olderIt->snapshot.tick);
        const double alpha = (time - static_cast<double>(olderIt->snapshot.tick)) / gap;
        const auto wholeTick = static_cast<Tick>(std::floor(time));
        const auto subFraction = static_cast<std::uint16_t>(std::clamp(
            std::lround((time - static_cast<double>(wholeTick)) * 65536.0), 0L, 65535L));
        return with_loadout(interpolate_remote(&*older, &*newer, alpha,
            {wholeTick, subFraction, newerIt->sequence, olderIt->sequence}, gap),
            alpha < 0.5 ? olderIt->snapshot : newerIt->snapshot);
    };
    auto result = sample(targetTime);
    if (remoteSmoothing_ && !latest_.duel) {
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
    if (!view || latest_.duel) return view;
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
    if (map.empty() || map.size() > maxDuelMapId) return;
    if (latest_.duel) {
        if (map == latest_.duel->map) return;
        duelControl_ = PendingControl{latest_.duel->round, latest_.duel->mapGeneration,
                                      DuelControl::changeMap, std::string(map), 0};
        return;
    }
    if (public_arena())
        duelControl_ = PendingControl{0, 0, DuelControl::changeMap, std::string(map), 0};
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
            return hello(Kind::hello, nonce_, protocol_);
        }
        auto packet = message(Kind::connect, protocol_);
        packet.put(proof_->nonce);
        packet.put(proof_->cookie);
        write_token(packet, token_);
        write_slot_skins(packet, skins_);
        if (requestStaticDoorBreakage_ && protocol_ == GameProtocol::current &&
            staticDoorBreakageConnectAttempts_++ < 2) {
            packet.put(staticDoorBreakageConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (requestDeathmatchBoundary_ && protocol_ == GameProtocol::current &&
            dmAssistsConnectAttempts_ < 2) {
            ++dmAssistsConnectAttempts_;
            packet.put(deathmatchAssistsConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (requestDeathmatchBoundary_ && protocol_ == GameProtocol::current &&
            dmNamesConnectAttempts_ < 4) {
            packet.put(dmNamesConnectAttempts_++ < 2 ? deathmatchDoorsConnect : dmNamesConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (requestDeathmatchBoundary_ && protocol_ == GameProtocol::current &&
            deathmatchBoundaryConnectAttempts_ < 2) {
            ++deathmatchBoundaryConnectAttempts_;
            packet.put(deathmatchBoundaryConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && doorDamageConnectAttempts_ < 2) {
            ++doorDamageConnectAttempts_;
            packet.put(doorDamageConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && dmKillActorsConnectAttempts_ < 2) {
            ++dmKillActorsConnectAttempts_;
            packet.put(dmKillActorsConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && dmReportConnectAttempts_ < 2) {
            ++dmReportConnectAttempts_;
            packet.put(dmReportConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && neonSlideAccuracyConnectAttempts_ < 2) {
            ++neonSlideAccuracyConnectAttempts_;
            packet.put(neonSlideAccuracyConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && dmPresentationConnectAttempts_ < 2) {
            ++dmPresentationConnectAttempts_;
            packet.put(dmPresentationConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && observedConnectAttempts_ < 2) {
            ++observedConnectAttempts_;
            packet.put(observedViewConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && parityConnectAttempts_ < 4) {
            packet.put(parityConnectAttempts_++ < 2 ? foleyConnect : parityConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (protocol_ == GameProtocol::current && eventWeaponAttempts_ < 2) {
            ++eventWeaponAttempts_;
            packet.put(eventWeaponConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        if (bodyRig_ && protocol_ == GameProtocol::current && bodyConnectAttempts_ < 2) {
            ++bodyConnectAttempts_;
            packet.put(bodyPoseConnect);
            packet.put(bodyRig_);
            return packet.data;
        }
        // Alternate with a legacy retry so the client can still join older servers.
        if (advertiseRoundClock_) packet.put(roundClockConnect);
        advertiseRoundClock_ = !advertiseRoundClock_;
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

    if (!shotAimSupported_ && input.shotCount && input.shots.front().aim) {
        input.yaw = input.shots.front().aim->yaw;
        input.pitch = input.shots.front().aim->pitch;
        input.shots.front().aim.reset();
    }
    input.tick = nextMove_++;
    const bool simulated = !watching_ && spawned_ && (!latest_.duel || latest_.duel->phase == DuelPhase::fight ||
                     (rebaseWeapon_ && (latest_.duel->phase == DuelPhase::freeze ||
                                        latest_.duel->phase == DuelPhase::death ||
                                        latest_.duel->phase == DuelPhase::result)));
    if (simulated) {
        predicted_ = predict_(predicted_, input);
    }
    if (pending_.size() == peerTimeout + maxMoveLead) {
        pending_.pop_front();
    }
    pending_.push_back({input, predicted_, simulated});
    decay_correction();
    std::shift_right(batch_.moves.begin(), batch_.moves.end(), 1);
    std::shift_right(batch_.views.begin(), batch_.views.end(), 1);
    auto& views = batch_.views.front();
    views = shotViews ? *shotViews : ShotViews{};
    if (!shotViews) {
        for (std::size_t i = 0; i < std::min<std::size_t>(input.shotCount, views.size()); ++i) {
            if (latest_.deathmatchActive) views[i] = deathmatch_playback(input.shots[i].fraction);
            else if (const auto view = remote_view(input.shots[i].fraction)) views[i] = view->time;
        }
    }
    currentLocalTick_ = std::max(currentLocalTick_, localTick);
    batch_.moves.front() = input;
    if (batch_.count < moveRedundancy) {
        ++batch_.count;
    }
    batch_.eventAck = eventAck_;
    batch_.observedInput = observedViewSupported_ && in_arena() && !watching_ ? observedInput_ : std::nullopt;
    if (skinsSynced_) batch_.skins.reset();
    else batch_.skins = skins_;
    batch_.control = DuelControl::none;
    batch_.map.clear();
    batch_.weapon.clear();
    const DuelState idleArena{};
    const auto* duel = latest_.duel ? &*latest_.duel : public_arena() ? &idleArena : nullptr;
    if (duel) {
        // Load ids restart in every arena pod, so an old confirmation must not answer a new load.
        if (readyLoad_ && (duel->phase != DuelPhase::loading || !readyLoad_->acknowledges(
                duel->loadId, duel->mapGeneration, latest_.generation, duel->loadingMap, duel->map))) {
            readyLoad_.reset();
        }
        if (duel->phase == DuelPhase::loading && readyLoad_) {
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
    auto packet = seal(Kind::input, {session_, ++sequence_, snapshotAck_}, encode_moves(batch_), key_, protocol_);
    const auto now = now_();
    inputSendTimes_[sequence_ % inputSendTimes_.size()] = {sequence_, now, input.tick};
    ++networkDiagnostics_.inputPacketsProduced;
    networkDiagnostics_.inputBytesProduced += packet.size();
    update_network_stats(now);
    return packet;
}

std::string Client::movement_report() const
{
    if (status_ != Status::connected || !sequence_) return {};
    Writer body;
    body.put(positionCorrections_);
    // Out of band. This must never advance the input acknowledgement.
    return seal(Kind::movementReport, {session_, sequence_, snapshotAck_}, body.data, key_, protocol_);
}

std::string_view Client::player_name(std::uint64_t session) const
{
    if (const auto it = rosterLooks_.find(session); it != rosterLooks_.end() && !it->second.name.empty())
        return it->second.name;
    const auto row = std::ranges::find(roster_, session, &ArenaRow::session);
    return row == roster_.end() ? std::string_view{} : std::string_view(row->name);
}

std::string_view Client::deathmatch_held_weapon(std::uint64_t session) const
{
    if (!latest_.deathmatchActive) return {};
    // The signed baseline does not include cached looks from previous snapshots.
    if (const auto* snapshot = history_.find(snapshotAck_)) {
        const auto row = std::ranges::find(snapshot->deathmatch, session,
            [](const auto& player) { return player.player.id; });
        if (row != snapshot->deathmatch.end() && row->presentation) return row->presentation->weapon;
    }
    const auto found = rosterLooks_.find(session);
    return found != rosterLooks_.end() && found->second.sequence == snapshotAck_
        ? std::string_view(found->second.weapon) : std::string_view{};
}

std::string Client::arena_name(std::string_view name)
{
    if (status_ != Status::connected || (!in_arena() && !latest_.deathmatchActive)) return {};
    const auto clean = av::player_name_for_wire(name);
    if (clean.empty()) return {};
    if (publishedName_ != clean) {
        publishedName_ = clean;
        nameAttempts_ = 0;
    }
    if (player_name(session_) == clean || nameAttempts_ >= 4) return {};
    const auto fallback = legacy_arena_name(clean);
    if (nameAttempts_ >= 2 && (fallback.empty() || player_name(session_) == fallback)) return {};
    const auto body = nameAttempts_++ < 2 ? arenaFullNameMessage + clean : fallback;
    return seal(Kind::arenaName, {session_, ++sequence_, snapshotAck_}, body, key_, protocol_);
}

std::string Client::select_agent(sim::AgentId agent, bool practice)
{
    const auto id = static_cast<std::uint8_t>(agent);
    if (status_ != Status::connected || (!in_arena() && !practice) || id >= 8
        || !((kits_.mask | (practice && kits_.mask ? 1u : 0u)) & (1u << id)))
        return {};
    Writer body;
    body.put(id);
    return seal(Kind::arenaAgent, {session_, ++sequence_, snapshotAck_}, body.data, key_, protocol_);
}


std::string Client::arena_crosshair(std::string_view profile)
{
    if (status_ != Status::connected || !in_arena() || profile.empty() || profile.size() > 768) return {};
    return seal(Kind::arenaCrosshair, {session_, ++sequence_, snapshotAck_}, profile, key_, protocol_);
}

bool Client::arena_afk(std::uint64_t session) const
{
    return std::ranges::find(arenaAfkPlayers_, session) != arenaAfkPlayers_.end();
}

std::string Client::arena_choice(ArenaChoice choice, std::uint64_t target)
{
    if (status_ != Status::connected || !in_arena() ||
        (!latest_.arenaWaiting && (choice == ArenaChoice::roam || choice == ArenaChoice::practice))) return {};
    Writer body;
    body.put(static_cast<std::uint8_t>(choice));
    body.put(target);
    return seal(Kind::arenaChoice, {session_, ++sequence_, snapshotAck_}, body.data, key_, protocol_);
}

void Client::receive(std::string_view packet, Tick localTick)
{
    Reader body(packet);
    const auto kind = read_kind(body, protocol_);
    Header header;
    if (status_ == Status::joining && kind == Kind::challenge && !proof_) {
        const auto proof = read_challenge(body);
        if (proof && proof->nonce == nonce_) {
            proof_ = proof;
            key_ = session_key(*proof_, token_);
            firstConnect_ = nextRetry_ = localTick;
        }
    } else if (status_ == Status::joining && kind == Kind::welcome && proof_
               && open(*kind, packet, key_, header, body, protocol_)) {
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
        shotAimSupported_ = (header.ack & shotAimCapability) != 0;
        parityStateSupported_ = protocol_ == GameProtocol::current &&
            (header.ack & parityStateCapability) != 0;
        observedViewSupported_ = protocol_ == GameProtocol::current &&
            (header.ack & observedViewCapability) != 0;
        dmPresentationSupported_ = protocol_ == GameProtocol::current &&
            (header.ack & dmPresentationCapability) != 0;
        neonSlideAccuracySupported_ = neon_slide_accuracy_welcome(header.ack, protocol_);
        dmNamesSupported_ = protocol_ == GameProtocol::current &&
            (header.ack & dmNamesCapability) != 0;
        dmReportSupported_ = protocol_ == GameProtocol::current && (header.ack & dmReportCapability) != 0;
        dmKillActorsSupported_ = dmReportSupported_ && (header.ack & dmKillActorsCapability) != 0;
        dmAssistsSupported_ = dmKillActorsSupported_ && (header.ack & deathmatchAssistsCapability) != 0;
        doorDamageSupported_ = protocol_ == GameProtocol::current && (header.ack & doorDamageCapability) != 0;
        staticDoorBreakageSupported_ = doorDamageSupported_ && (header.ack & staticDoorBreakageCapability) != 0;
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
    } else if (status_ == Status::connected && requestDeathmatchBoundary_ && kind == Kind::deathmatchWalls
               && protocol_ == GameProtocol::current && open(*kind, packet, key_, header, body, protocol_)
               && header.session == session_) {
        const auto part = decode_deathmatch_walls(body);
        if (!part || part->generation < wallGeometryGeneration_ ||
            (latest_.duel && part->generation < latest_.duel->mapGeneration)) return;
        if (part->generation != wallGeometryGeneration_) {
            wallGeometryGeneration_ = part->generation;
            wallGeometryParts_ = 0;
            wallGeometry_.assign(part->count, {});
            completeWallGeometry_.reset();
        }
        const auto bit = 1u << (part->first / deathmatchWallsPerPacket);
        if (part->count != wallGeometry_.size() || (wallGeometryParts_ & bit)) return;
        std::ranges::copy(part->walls, wallGeometry_.begin() + part->first);
        wallGeometryParts_ |= bit;
        const auto parts = (part->count + deathmatchWallsPerPacket - 1) / deathmatchWallsPerPacket;
        if (wallGeometryParts_ == (1u << parts) - 1)
            completeWallGeometry_ = std::make_shared<const std::vector<DeathmatchWall>>(std::move(wallGeometry_));
    } else if (status_ == Status::connected && kind == Kind::deathmatchReport && dmReportSupported_
               && open(*kind, packet, key_, header, body, protocol_) && header.session == session_
               && header.sequence > dmReportSequence_) {
        DeathmatchReport report;
        std::uint32_t generation{};
        Tick death{};
        if (!decode_deathmatch_report(body, report, generation, death)) return;
        dmReport_ = std::move(report);
        dmReportGeneration_ = generation;
        dmReportDeath_ = death;
        dmReportSequence_ = header.sequence;
    } else if (status_ == Status::connected && kind == Kind::duelPings
               && open(*kind, packet, key_, header, body, protocol_) && header.session == session_
               && header.sequence > duelPingsSequence_) {
        std::array<std::optional<double>, roomCapacity> pings{};
        for (auto& ping : pings) {
            std::uint16_t value = 0;
            if (!body.get(value)) return;
            if (value != 65535) ping = value;
        }
        if (!body.rest.empty()) return;
        duelPings_ = pings;
        duelPingsSequence_ = header.sequence;
    } else if (status_ == Status::connected && kind == Kind::arenaCrosshair && watching_
               && open(*kind, packet, key_, header, body, protocol_) && header.session == session_
               && header.ack == watching_ && header.sequence == snapshotAck_ && body.rest.size() <= 768) {
        observedCrosshair_ = body.rest;
    } else if (status_ == Status::connected && kind == Kind::arenaKit
               && open(*kind, packet, key_, header, body, protocol_) && header.session == session_
               && header.sequence == snapshotAck_ && header.sequence > kitSequence_
               && (!watching_ || header.ack == watching_)) {
        ArenaKits kits;
        if (!decode_kits(body, kits)) return;
        kits_ = std::move(kits);
        if (!watching_) {
            for (std::size_t i = 0; i < roomCapacity; ++i) {
                const auto agent = latest_.arenaWaiting && i == seat_
                    ? kits_.selected : kits_.seats[i].agent;
                appearanceAgents_[i] = {latest_.players[i].id, agent};
            }
        }
        ++kitsRevision_;
        kitSequence_ = header.sequence;
    } else if (status_ == Status::connected && kind == Kind::arenaRoster
               && open(*kind, packet, key_, header, body, protocol_)
               && header.session == session_ && header.sequence >= rosterTick_) {
        std::uint8_t start = 0, total = 0;
        if (!body.get(start)) return;
        if (start == arenaAfkPageMarker) {
            if (!in_arena() || header.sequence < arenaAfkTick_ || !body.get(total)) return;
            if (total == arenaAfkKick && body.rest.empty()) {
                arenaAfkKicked_ = true;
                status_ = Status::timedOut;
                return;
            }
            if (total > maxArenaCapacity) return;
            std::vector<std::uint64_t> afk(total);
            for (auto& session : afk)
                if (!body.get(session) || !session) return;
            if (!body.rest.empty()) return;
            arenaAfkTick_ = header.sequence;
            arenaAfkPlayers_ = std::move(afk);
            return;
        }
        if (start == arenaStatePageMarker) {
            if (header.sequence < rosterStateTick_ || !body.get(start) || !body.get(total)
                || total > maxArenaCapacity || start >= total || start % arenaPageSize) return;
            std::array<ArenaRow, arenaPageSize> updates{};
            const auto count = std::min<std::size_t>(arenaPageSize, total - start);
            for (std::size_t i = 0; i < count; ++i) {
                auto& row = updates[i];
                std::uint8_t spectator = 0;
                if (!body.get(row.session) || !row.session || !body.get(row.challenge)
                    || !body.get(row.partner) || !body.get(spectator) || spectator > 1) return;
                row.spectator = spectator;
            }
            if (!body.rest.empty()) return;
            if (header.sequence > rosterStateTick_) {
                rosterStateTick_ = header.sequence;
                rosterState_.assign(total, {});
            }
            if (rosterState_.size() != total) return;
            std::copy_n(updates.begin(), count, rosterState_.begin() + start);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& update = updates[i];
                const auto row = std::ranges::find(roster_, update.session, &ArenaRow::session);
                if (row == roster_.end()) continue;
                row->challenge = update.challenge;
                row->partner = update.partner;
                row->spectator = update.spectator;
            }
            return;
        }
        if (start == arenaLookPageMarker) {
            if (header.sequence < rosterLookTick_ || !body.get(start) || !body.get(total)) return;
            const bool fullNames = (total & arenaFullNamePageFlag) != 0;
            total &= ~arenaFullNamePageFlag;
            if (total > maxArenaCapacity || start >= total || (!fullNames && start % arenaPageSize)) return;
            std::uint8_t count = static_cast<std::uint8_t>(std::min<std::size_t>(arenaPageSize, total - start));
            if (fullNames && (!body.get(count) || !count || count > arenaPageSize || count > total - start))
                return;
            std::array<std::pair<std::uint64_t, RosterLook>, arenaPageSize> looks;
            for (std::size_t i = 0; i < count; ++i) {
                auto& [session, appearance] = looks[i];
                auto& look = appearance.look;
                std::uint8_t length = 0;
                if (!body.get(session) || !session || !body.get(length) || length > body.rest.size()) return;
                look = body.rest.substr(0, length);
                if (length && !is_player_model(look) && !parse_duel_look(look)) return;
                body.rest.remove_prefix(length);
            }
            if (fullNames || !body.rest.empty()) {
                for (std::size_t i = 0; i < count; ++i) {
                    std::uint8_t length = 0;
                    if (!body.get(length) || length > maxDuelWeaponId || length > body.rest.size()) return;
                    auto& weapon = looks[i].second.weapon;
                    weapon = body.rest.substr(0, length);
                    if (weapon.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != weapon.npos)
                        return;
                    body.rest.remove_prefix(length);
                }
            }
            if (fullNames) {
                for (std::size_t i = 0; i < count; ++i) {
                    std::uint8_t length = 0;
                    if (!body.get(length) || length > body.rest.size()) return;
                    auto& name = looks[i].second.name;
                    name = body.rest.substr(0, length);
                    if (length && !av::valid_player_name(name)) return;
                    body.rest.remove_prefix(length);
                }
            }
            if (!body.rest.empty()) return;
            if (header.sequence > rosterLookTick_) {
                rosterLookTick_ = header.sequence;
                std::erase_if(rosterLooks_, [&](const auto& entry) {
                    if (latest_.deathmatchActive) return entry.first != session_ &&
                        std::ranges::none_of(latest_.deathmatch, [&](const auto& player) {
                            return player.player.id == entry.first;
                        });
                    return std::ranges::find(roster_, entry.first, &ArenaRow::session) == roster_.end();
                });
            }
            for (std::size_t i = 0; i < count; ++i) {
                const auto row = std::ranges::find(roster_, looks[i].first, &ArenaRow::session);
                if (row != roster_.end()) {
                    row->look = looks[i].second.look;
                    row->weapon = looks[i].second.weapon;
                    if (!looks[i].second.name.empty()) row->name = looks[i].second.name;
                }
                looks[i].second.sequence = header.sequence;
                rosterLooks_[looks[i].first] = std::move(looks[i].second);
            }
            return;
        }
        if (!body.get(total) || total > maxArenaCapacity || start >= total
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
            if (rosterTick_ >= rosterLookTick_) {
                std::erase_if(rosterLooks_, [&](const auto& entry) {
                    return std::ranges::find(roster_, entry.first, &ArenaRow::session) == roster_.end();
                });
            }
            for (auto& row : roster_)
                if (const auto look = rosterLooks_.find(row.session); look != rosterLooks_.end()) {
                    row.look = look->second.look;
                    row.weapon = look->second.weapon;
                    if (!look->second.name.empty()) row.name = look->second.name;
                }
            for (const auto& update : rosterState_) {
                const auto row = std::ranges::find(roster_, update.session, &ArenaRow::session);
                if (row == roster_.end()) continue;
                row->challenge = update.challenge;
                row->partner = update.partner;
                row->spectator = update.spectator;
            }
            std::ranges::sort(roster_, [](const ArenaRow& a, const ArenaRow& b) {
                if (a.kills != b.kills) return a.kills > b.kills;
                if (a.deaths != b.deaths) return a.deaths < b.deaths;
                if (a.name != b.name) return a.name < b.name;
                return a.session < b.session;
            });
        }
    } else if (status_ == Status::connected && (kind == Kind::snapshot
               || (kind == Kind::arenaView && in_arena()))
               && open(*kind, packet, key_, header, body, protocol_)
               && header.session == session_) {
        const auto target = kind == Kind::arenaView ? header.ack : 0;
        if (kind == Kind::arenaView) header.ack = 0;
        const auto arrival = now_();
        ++networkDiagnostics_.authenticatedSnapshotPackets;
        networkDiagnostics_.authenticatedSnapshotBytes += packet.size();
        record_snapshot(header, arrival);
        if (header.sequence <= snapshotAck_) {
            ++networkDiagnostics_.staleSnapshotPackets;
            return;
        }
        EventBatch batch;
        auto snapshot = decode_snapshot(body, history_, &batch);
        if (!snapshot || !body.rest.empty() || (snapshots_ != 0 && snapshot->tick <= latest_.tick)) {
            ++networkDiagnostics_.rejectedSnapshotPackets;
            return;
        }
        if (snapshot->deathmatchWalls && !requestDeathmatchBoundary_) return;
        if (auto& walls = snapshot->deathmatchWalls; walls && walls->count) {
            // A snapshot acknowledgement confirms that its map geometry is assembled.
            if (walls->generation != wallGeometryGeneration_ ||
                !completeWallGeometry_ || completeWallGeometry_->size() != walls->count) return;
            walls->walls = completeWallGeometry_;
        }
        if ((!dmAssistsSupported_ && (snapshot->deathmatchAssists ||
            std::ranges::any_of(snapshot->deathmatch, [](const auto& row) { return row.assists != 0; }) ||
            std::ranges::any_of(batch.events, [](const auto& event) {
                const auto* kill = std::get_if<KillEvent>(&event.payload);
                return kill && kill->deathmatch && kill->deathmatch->assisters.front();
            }))) || (!doorDamageSupported_ && (!snapshot->doorDamage.empty() || !snapshot->extraMapDoors.empty())) ||
            (!dmKillActorsSupported_ && std::ranges::any_of(batch.events, [](const auto& event) {
                const auto* kill = std::get_if<KillEvent>(&event.payload);
                return kill && kill->deathmatch.has_value();
            })) || (!dmPresentationSupported_ && std::ranges::any_of(snapshot->deathmatch,
                [](const auto& row) { return row.presentation.has_value(); })) ||
            (kind == Kind::arenaView && (!target || target == session_ || !snapshot->arenaWaiting ||
             !snapshot->duel || snapshot->duel->slot >= roomCapacity ||
             snapshot->players[snapshot->duel->slot].id != target)) ||
            ((snapshot->observedPose || snapshot->observedSkins) && (!target || !observedViewSupported_)) ||
            (snapshot->observedPose && snapshot->observedPose->input &&
             snapshot->observedPose->input->slot != snapshot->players[snapshot->duel->slot].weapon.slot)) {
            ++networkDiagnostics_.rejectedSnapshotPackets;
            return;
        }
        ++networkDiagnostics_.decodedSnapshots;
        lastDecodedSnapshotReceivedAt_ = arrival;
        const Tick tickGap = snapshots_ != 0 && snapshot->tick > latest_.tick
            ? snapshot->tick - latest_.tick - 1 : 0;
        const std::uint64_t sequenceGap = snapshotAck_ != 0 && header.sequence > snapshotAck_ + 1
            ? header.sequence - snapshotAck_ - 1 : 0;
        if (!experimentalJitterBufferEnabled_) update_adaptive_buffer(tickGap, sequenceGap);
        history_.save(header.sequence, *snapshot);
        // Crowded snapshots omit optional looks. Keep the last one, but only after saving the signed baseline.
        keep_deathmatch_looks(*snapshot, latest_);
        snapshotAck_ = header.sequence;
        // The server clears queued moves at round changes. Only then is it safe
        // to reuse future ticks after a temporary delay inflated the input lead.
        const bool newRound = snapshot->duel && latest_.duel &&
            snapshot->duel->round != latest_.duel->round;
        const bool resetHistory = snapshot->generation != latest_.generation ||
            (snapshot->duel && (!latest_.duel || newRound ||
             snapshot->duel->mapGeneration != latest_.duel->mapGeneration));
        const bool changedView = watching_ != target;
        const bool observedEpochChanged = target && (changedView || resetHistory ||
            snapshot->duel->map != latest_.duel->map || snapshot->duel->loadId != latest_.duel->loadId ||
            snapshot->duel->slot != latest_.duel->slot ||
            snapshot->players[1 - snapshot->duel->slot].id != latest_.players[1 - seat_].id);
        // A different room, generation or spectator stream is a new timing baseline.
        if (resetHistory || changedView || observedEpochChanged) {
            snapshotArrivalDiagnostics_.reset();
            networkDiagnostics_.arrivalJitterMs.reset();
            networkDiagnostics_.lastArrivalIntervalMs.reset();
        }
        const auto previousArrivalSamples = networkDiagnostics_.contiguousArrivalSamples;
        snapshotArrivalDiagnostics_.observe(networkDiagnostics_, header.sequence, snapshot->tick,
                                            arrival, tickRate);
        if (adaptiveBuffer_ && experimentalJitterBufferEnabled_) {
            if (resetHistory || changedView || observedEpochChanged) {
                experimentalJitterBuffer_.reset();
            } else {
                std::optional<double> intervalTicks;
                if (networkDiagnostics_.contiguousArrivalSamples != previousArrivalSamples
                    && networkDiagnostics_.lastArrivalIntervalMs)
                    intervalTicks = *networkDiagnostics_.lastArrivalIntervalMs * tickRate / 1000.0;
                experimentalJitterBuffer_.observe(std::max<std::uint64_t>(tickGap, sequenceGap), intervalTicks);
            }
            adaptiveBufferExtra_ = experimentalJitterBuffer_.extra();
        }
        const auto previousOpponent = latest_.players[1 - seat_].id;
        latest_ = *snapshot;
        for (auto& entry : appearanceAgents_) {
            if (changedView || std::ranges::find(latest_.players, entry.id, &PlayerState::id)
                    == latest_.players.end())
                entry = {};
        }
        const auto& sent = inputSendTimes_[header.ack % inputSendTimes_.size()];
        if (!target && !skinsSynced_ && header.ack && header.ack >= skinsSeqMin_ &&
            sent.sequence == header.ack) skinsSynced_ = true;
        const bool fresh = header.ack > leadAdjustedThrough_ && sent.sequence == header.ack;
        networkDiagnostics_.acknowledgedMoveLeadTicks.reset();
        if (!target && !resetHistory && !changedView && header.ack && sent.sequence == header.ack) {
            const auto gap = sent.moveTick >= latest_.tick ? sent.moveTick - latest_.tick : latest_.tick - sent.moveTick;
            networkDiagnostics_.acknowledgedMoveLeadTicks = (sent.moveTick >= latest_.tick ? 1.0 : -1.0)
                * static_cast<double>(gap);
        }
        // An acknowledged move ahead of the snapshot measures server queue lead,
        // independent of the remote playback buffer and the input's flight time.
        // Limit each sample to about two ticks of drain if feedback stops.
        if (target || newRound || !latest_.duel || latest_.duel->phase != DuelPhase::fight) {
            drainMoveLeadUntil_ = 0;
        } else if (fresh) {
            drainMoveLeadUntil_ = sent.moveTick > latest_.tick + moveRedundancy + 2
                ? localTick + 5 : 0;
        }
        // Observe only fresh acknowledged input lead, never RTT or remote
        // interpolation delay. Epoch/phase/observer changes invalidate evidence.
        const bool leadEligible = !target && !resetHistory && !changedView &&
            latest_.duel && latest_.duel->phase == DuelPhase::fight && !latest_.duel->paused;
        if (!leadEligible) {
            moveLeadRecovery_.reset();
            lastLeadFeedbackTick_ = 0;
            lastLeadFeedbackAt_.reset();
        } else if (experimentalMoveLeadRecoveryEnabled_ && fresh &&
                   networkDiagnostics_.acknowledgedMoveLeadTicks) {
            if (lastLeadFeedbackAt_ && (localTick < lastLeadFeedbackTick_ || arrival < *lastLeadFeedbackAt_ ||
                arrival - *lastLeadFeedbackAt_ >= std::chrono::milliseconds(100)))
                moveLeadRecovery_.reset();
            moveLeadRecovery_.observe(localTick, header.ack,
                                      *networkDiagnostics_.acknowledgedMoveLeadTicks, true);
            lastLeadFeedbackTick_ = localTick;
            lastLeadFeedbackAt_ = arrival;
        }
        if (fresh && (newRound || sent.moveTick < latest_.tick)) {
            // Count steps since send, not ticks missed while the client was stalled.
            const auto lead = std::min(maxMoveLead - 1, sequence_ - header.ack + 1 + moveRedundancy);
            nextMove_ = newRound ? latest_.tick + lead : std::max(nextMove_, latest_.tick + lead);
            leadAdjustedThrough_ = sequence_;
            batch_.count = 0; // The codec infers consecutive ticks from the newest move.
        }
        leadAdjustedThrough_ = std::max(leadAdjustedThrough_, header.ack);
        if (changedView || resetHistory || observedEpochChanged) {
            kits_.seats = {};
            kits_.buttons = {};
            ++kitsRevision_;
        }
        if (changedView) {
            observedCrosshair_.clear();
            if (!target) roomSkins_ = {};
        }
        if (changedView || observedEpochChanged) {
            observedSkins_ = {};
            observedSkinsValid_ = false;
            // A kill already received can still populate the feed after switching views.
            std::erase_if(events_, [](const RoomEvent& event) {
                return !std::holds_alternative<KillEvent>(event.payload);
            });
        }
        watching_ = target;
        // Use the local camera path only in the presentation copy. The signed baseline stays intact.
        if (watching_) std::ranges::find(latest_.players, watching_, &PlayerState::id)->id = session_;
        // The arena moves a session between pods, so its seat can change mid-connection.
        for (std::size_t i = 0; i < latest_.players.size(); ++i) {
            if (latest_.players[i].id == session_) seat_ = static_cast<std::uint8_t>(i);
        }
        if (target && snapshot->observedSkins) {
            observedSkins_ = *snapshot->observedSkins;
            observedSkinsValid_ = true;
        }
        if (!target && in_arena() && latest_.players[1 - seat_].id != previousOpponent)
            roomSkins_[1 - seat_][playerModelSlot].clear();
        lastSnapshotLocalTick_ = localTick;
        // Receive can be stamped with the upcoming step even on a render-only frame.
        // Only step() advances the tick paired with the renderer's fractional time.
        eventClock_ = std::max(eventClock_ + (localTick - localEventClock_), latest_.tick);
        localEventClock_ = localTick;
        eventAck_ = std::max(eventAck_, batch.through);
        for (auto& event : batch.events) {
            if (event.id <= eventAck_) continue;
            eventAck_ = event.id;
            if (target && event.generation != latest_.generation) continue;
            if (const auto* skins = std::get_if<SkinsEvent>(&event.payload)) {
                if (target || skins->seat >= roomCapacity) continue;
                roomSkins_[skins->seat] = skins->skins;
            }
            if (event.expiry && (event.expiry <= eventClock_ || event.generation != latest_.generation))
                continue;
            if (events_.size() == eventHistory) events_.pop_front();
            events_.push_back(std::move(event));
        }
        if (resetHistory) {
            pending_.clear();
            replayHeld_ = {};
            batch_ = {};
            spawned_ = false;
            correction_ = {};
            correctionTau_ = correctionBaseSmoothingSeconds;
        }
        if (resetHistory || changedView || observedEpochChanged) {
            ring_.clear();
            reset_remote_smoothing();
        }
        // Reuse the old slot's storage for roster and duel data.
        RingEntry entry;
        if (ring_.size() == remoteRingSize) {
            entry = std::move(ring_.front());
            ring_.pop_front();
        }
        entry.sequence = header.sequence;
        entry.snapshot = latest_;
        // Only the playback copy holds the pose through omissions. The delta baseline stays intact.
        if (!entry.snapshot.bodyPose && latest_.duel && !latest_.deathmatchActive &&
            !changedView && !ring_.empty()) {
            const auto& previous = ring_.back().snapshot;
            if (previous.duel && previous.bodyPose &&
                std::ranges::find(latest_.players, previous.bodyPose->id, &PlayerState::id) != latest_.players.end()) {
                entry.snapshot.bodyPose = SnapshotBody{previous.bodyPose->id, {}, previous.bodyPose->key};
            }
        }
        advance_remote_turns(entry, ring_.empty() ? nullptr : &ring_.back());
        ring_.push_back(std::move(entry));
        if (watching_) {
            predicted_ = latest_.players[seat_];
            if (rebaseWeapon_) rebaseWeapon_(latest_, predicted_);
            pending_.clear();
            replayHeld_ = {};
            nextMove_ = std::max(nextMove_, latest_.tick + 1);
        } else reconcile(latest_);
        lastPacket_ = localTick;
        ++snapshots_;
    }
}

std::string Client::shot_weapon(const RoomEvent& event, const PlayerLoadoutRules& rules) const
{
    const auto* shot = std::get_if<ShotEvent>(&event.payload);
    if (!shot || !shot->slot || shot->shooter >= roomCapacity) return {};
    if (!shot->fireSound.empty()) return shot->fireSound;
    const auto after = std::ranges::find_if(ring_, [&](const RingEntry& entry) {
        return entry.snapshot.tick >= event.tick;
    });
    if (after == ring_.end() || !after->snapshot.duel) return {};
    const auto& duel = *after->snapshot.duel;
    const auto& start = shot->shooter == seat_ ? duel.weapon : duel.otherWeapon;
    const auto& gun = after->snapshot.players[shot->shooter].weapon;
    std::string weapon = watching_ ? (gun.slot == shot->slot ? start : std::string{})
                                   : std::string(rules.weapon_in_slot(start, shot->slot - 1));
    if (after->snapshot.deathmatchActive && shot->shooter != seat_) return weapon;
    if (gun.slot != shot->slot) return weapon;
    if (weapon == "bulldog" && gun.zoom > 0 && gun.burst < 3)
        return weapon + ".burst" + std::to_string(3 - gun.burst);
    if ((weapon == "classic" || weapon == "bucky") && (gun.burst & 0x80u)) return weapon + ".alt";
    if (weapon == "outlaw" && gun.magazine == 0) return weapon + ".second";
    if (weapon == "stinger" && gun.magazine == 0) return weapon + ".last";
    if (after == ring_.begin()) return weapon;
    const auto& before = std::prev(after)->snapshot.players[shot->shooter].weapon;
    const int used = before.slot == gun.slot ? before.magazine - gun.magazine : 0;
    // The last bullet or dagger costs one either way, so the held alternate button decides.
    constexpr std::uint8_t alternateHeld = 1u << 4;
    const bool last = used == 1 && gun.magazine == 0 && (kits_.buttons[shot->shooter] & alternateHeld);
    if (weapon == "classic" && (last || used > 1)) return weapon + ".alt";
    if (weapon == "bladestorm") {
        if (last || (used > 1 && used <= 5)) return weapon + ".alt" + std::to_string(used);
    }
    return weapon;
}

std::vector<RoomEvent> Client::take_events(Tick localTick)
{
    std::vector<RoomEvent> result;
    take_events(localTick, result);
    return result;
}

void Client::take_events(Tick localTick, std::vector<RoomEvent>& result)
{
    result.clear();
    const auto now = eventClock_ + (localTick - localEventClock_);
    const auto playback = watching_ ? remote_playback_tick(0) : static_cast<double>(now);
    for (auto remaining = events_.size(); remaining > 0; --remaining) {
        auto event = std::move(events_.front());
        events_.pop_front();
        // Hits have no expiry. A replay from an earlier scene must never count again.
        const bool oldScene = event.generation != latest_.generation;
        const bool wrongScene = oldScene && (event.expiry ||
            (watching_ && !std::holds_alternative<KillEvent>(event.payload)) ||
            std::holds_alternative<HitEvent>(event.payload));
        if (wrongScene || (event.expiry && event.expiry <= now)) continue;
        if (watching_ && !oldScene && static_cast<double>(event.tick) > playback)
            events_.push_back(std::move(event));
        else
            result.push_back(std::move(event));
    }
}

std::string Client::leave()
{
    if (status_ != Status::connected) {
        return {};
    }
    return seal(Kind::leave, {session_, ++sequence_, snapshotAck_}, {}, key_, protocol_);
}

} // namespace av::net
