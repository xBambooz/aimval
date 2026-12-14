#include "av/net/client.hpp"
#include "av/net/rewind.hpp"

#include <cmath>
#include <doctest/doctest.h>
#include <numbers>

using namespace av::net;

namespace {

Hitboxes box(std::uint64_t id, double x)
{
    Hitboxes frame{};
    frame[0].id = id;
    frame[0].count = 1;
    frame[0].bounds[0] = {{x, 0, 0}, {x + 4, 4, 4}};
    return frame;
}

std::pair<Client, std::string> connect_client(const std::string& secret, const Tag& room,
                                              std::uint64_t session, Tag& key,
                                              PredictMove predict = [](PlayerState p, const av::sim::PlayerInput&) {
                                                  return p;
                                              })
{
    const auto token = issue_token(secret, room, 1030);
    Client client(token, std::move(predict));
    const auto helloPacket = client.step(0, {});
    Reader helloReader(helloPacket);
    REQUIRE(read_kind(helloReader) == Kind::hello);
    Tag nonce{};
    REQUIRE(helloReader.get(nonce));
    Cookies cookies;
    const UdpEndpoint peer{10, 9000};
    const auto cookie = cookies.issue(peer, nonce, 0, Kind::hello);
    Writer challenge = message(Kind::challenge);
    challenge.put(nonce);
    challenge.put(cookie);
    client.receive(challenge.data, 0);
    const auto connectPacket = client.step(0, {});
    Reader connectReader(connectPacket);
    REQUIRE(read_kind(connectReader) == Kind::connect);
    Challenge proof{};
    REQUIRE(connectReader.get(proof.nonce));
    REQUIRE(connectReader.get(proof.cookie));
    key = session_key(proof, token);
    Writer welcomePayload;
    write_welcome(welcomePayload, 0, 0);
    client.receive(seal(Kind::welcome, {session, 1, 0}, welcomePayload.data, key), 0);
    REQUIRE(client.status() == Client::Status::connected);
    return {std::move(client), {}};
}

} // namespace

TEST_CASE("hitbox history limits age, samples fractions, logs rejection reasons and avoids a previous occupant")
{
    HitboxHistory history;
    constexpr Tick now = 100;
    for (Tick tick = now - rewindTicks - 1; tick < now; ++tick) {
        history.save(tick, box(1, double(tick)));
    }
    const auto current = box(1, 100);
    std::string reason;
    const auto x = [&](Tick tick, std::uint16_t fraction = 0) {
        reason.clear();
        const ViewSpan span{tick, tick + (fraction != 0)};
        return history.sample(now, {tick, fraction}, span, current, &reason)[0].bounds[0].min[0];
    };
    CHECK(x(now - rewindTicks) == 68);
    CHECK(reason.empty());
    CHECK(x(now - rewindTicks - 1) == 100);
    CHECK(reason == "Rewind rejected: snapshot pair older than rewind window");
    CHECK(x(now + 1) == 100);
    CHECK(reason == "Rewind rejected: snapshot pair in the future");
    CHECK(x(now - 2, 32768) == 98.5);
    CHECK(x(now - 1, 32768) == 99.5);
    CHECK(history.sample(now, {now - 1, 32768}, {now - 1, now}, box(2, 100))[0].count == 0);

    reason.clear();
    CHECK(history.sample(now, {95, 0}, {96, 98}, current, &reason)[0].bounds[0].min[0] == 100);
    CHECK(reason == "Rewind rejected: shot time outside snapshot pair");

    // The renderer received ticks 98 and 100, so its midpoint differs from tick 99.
    history.save(99, box(1, 90));
    const auto seen = history.sample(now, {99, 0}, {98, 100}, current);
    CHECK(seen[0].bounds[0].min[0] == 99);
}

TEST_CASE("Client remote_view interpolates ring snapshots, wraps yaw, buffers and clamps extrapolation")
{
    const auto secret = random_secret();
    const auto room = random_tag();
    Tag key{};
    auto [client, _] = connect_client(secret, room, 1, key);

    SnapshotHistory serverHistory;
    auto push_snapshot = [&](std::uint64_t seq, Tick tick, Tick localTick, const PlayerState& remote) {
        Snapshot snap{tick, {PlayerState{1, 0, 0}, remote}};
        snap.generation = 1;
        const auto body = encode_snapshot(snap, 0, serverHistory);
        serverHistory.save(seq, snap);
        client.receive(seal(Kind::snapshot, {1, seq, 0}, body, key), localTick);
    };

    constexpr double pi = std::numbers::pi;
    PlayerState p10(2, {{0, 0, 0}, {2.0, 0.0, -4.0}, {pi - 0.1, -0.2}, 0.0, true});
    p10.weapon.ads = 10000;
    PlayerState p11(2, {{2, 4, 6}, {6.0, 4.0, 0.0}, {-pi + 0.1, 0.2}, 0.5, false});
    p11.weapon.ads = 30000;
    PlayerState p12(2, {{4, 8, 12}, {10.0, 8.0, 4.0}, {-pi + 0.3, 0.4}, 1.0, false});
    p12.weapon.ads = 50000;

    push_snapshot(2, 10, 10, p10);
    push_snapshot(3, 11, 11, p11);
    push_snapshot(4, 12, 12, p12);

    // Default buffer (1 tick): fraction 0.25 -> tick 11.25 between p11 and p12.
    const auto v1 = client.remote_view(16384);
    REQUIRE(v1);
    CHECK(v1->time.tick == 11);
    CHECK(v1->time.fraction == 16384);
    CHECK(v1->player.x == doctest::Approx(2.5));
    CHECK(v1->velocity.x == doctest::Approx(7.0));
    CHECK(v1->velocity.y == doctest::Approx(5.0));
    CHECK(v1->velocity.z == doctest::Approx(1.0));
    CHECK(v1->yaw == doctest::Approx(-pi + 0.15));
    CHECK(v1->pitch == doctest::Approx(0.25));
    CHECK_FALSE(v1->grounded);
    CHECK(v1->weapon.ads == 35000);

    // Wrap-aware yaw across +-pi and grounded transition at alpha < 0.5 vs >= 0.5.
    client.set_remote_buffer_ticks(2);
    const auto vLow = client.remote_view(16384); // tick 10.25 between p10 and p11
    REQUIRE(vLow);
    CHECK(vLow->time.tick == 10);
    CHECK(std::remainder(vLow->yaw - (pi - 0.05), 2 * pi) == doctest::Approx(0.0).epsilon(1e-6));
    CHECK(vLow->pitch == doctest::Approx(-0.1));
    CHECK(vLow->grounded);
    CHECK(vLow->weapon.ads == 15000);

    const auto vHigh = client.remote_view(49152); // tick 10.75 between p10 and p11
    REQUIRE(vHigh);
    CHECK(std::remainder(vHigh->yaw - (-pi + 0.05), 2 * pi) == doctest::Approx(0.0).epsilon(1e-6));
    CHECK_FALSE(vHigh->grounded);
    CHECK(vHigh->weapon.ads == 25000);

    // Maximum buffer (4 ticks) with 32-snapshot ring.
    for (Tick t = 13; t <= 45; ++t) {
        PlayerState pt(2, {{double(t), 0, 0}, {128.0, 0, 0}, {0, 0}, 0, true});
        push_snapshot(t - 8, t, t, pt);
    }
    client.set_remote_buffer_ticks(4);
    const auto vMax = client.remote_view(0);
    REQUIRE(vMax);
    CHECK(vMax->time.tick == 41);
    CHECK(vMax->player.x == doctest::Approx(41.0));

    // Late packets extrapolate at most 50 ms (6.4 ticks at 128 Hz).
    client.set_remote_buffer_ticks(1);
    for (Tick local = 46; local <= 60; ++local) {
        static_cast<void>(client.step(local, {}));
    }
    const auto extrap = client.remote_view(0);
    REQUIRE(extrap);
    CHECK(extrap->time.tick == 45);
    CHECK(extrap->player.x == doctest::Approx(45.0 + 128.0 * maxExtrapolationSeconds));
}

TEST_CASE("Client remote_view in OnlineSession call order interpolates Minimum, Moderate, Maximum and avoids backward jumps")
{
    const auto secret = random_secret();
    const auto room = random_tag();
    Tag key{};
    auto [client, _] = connect_client(secret, room, 1, key);

    SnapshotHistory serverHistory;
    auto push_snapshot = [&](std::uint64_t seq, Tick serverTick, Tick localTick, double remoteX) {
        PlayerState remote(2, {{remoteX, 0, 0}, {128.0, 0, 0}, {0, 0}, 0, true});
        Snapshot snap{serverTick, {PlayerState{1, 0, 0}, remote}};
        snap.generation = 1;
        const auto body = encode_snapshot(snap, 0, serverHistory);
        serverHistory.save(seq, snap);
        client.receive(seal(Kind::snapshot, {1, seq, 0}, body, key), localTick);
    };

    Tick localTick = 0;
    for (Tick s = 1; s <= 12; ++s) {
        push_snapshot(s + 1, s, localTick + 1, static_cast<double>(s));
        static_cast<void>(client.step(++localTick, {}));
    }

    constexpr std::uint16_t fraction = 16384; // 0.25 tick
    for (const Tick buffer : {Tick{1}, Tick{2}, Tick{4}}) {
        client.set_remote_buffer_ticks(buffer);
        const auto view = client.remote_view(fraction);
        REQUIRE(view);
        CHECK(view->time.tick == 12 - buffer);
        CHECK(view->time.fraction == fraction);
        CHECK(view->time.snapshotSequence != view->time.previousSequence);
        CHECK(view->time.snapshotSequence == 13 - buffer + 1);
        CHECK(view->time.previousSequence == 13 - buffer);
        CHECK(view->player.x == doctest::Approx(static_cast<double>(12 - buffer) + 0.25));
    }

    // Missed snapshot on tick 13, then late arrival on tick 14 must not jump backwards.
    client.set_remote_buffer_ticks(1);
    const auto beforeDrop = client.remote_view(fraction);
    REQUIRE(beforeDrop);
    static_cast<void>(client.step(++localTick, {}));
    const auto duringDrop = client.remote_view(fraction);
    REQUIRE(duringDrop);
    CHECK(duringDrop->player.x >= beforeDrop->player.x);

    push_snapshot(14, 13, localTick + 1, 13.0);
    const auto afterLate = client.remote_view(fraction);
    REQUIRE(afterLate);
    CHECK(afterLate->player.x >= duringDrop->player.x - 1e-9);
    CHECK(afterLate->time.tick == 12);
    CHECK(afterLate->time.fraction == fraction);

    push_snapshot(15, 14, localTick + 1, 14.0);
    static_cast<void>(client.step(++localTick, {}));
    const auto recovered = client.remote_view(fraction);
    REQUIRE(recovered);
    CHECK(recovered->player.x >= afterLate->player.x);
    CHECK(recovered->time.tick == 13);
    CHECK(recovered->time.fraction == fraction);
}

TEST_CASE("Client correction mode defaults to snap and supports 8-tick blend A/B switch")
{
    const auto secret = random_secret();
    const auto room = random_tag();
    auto predict = [](PlayerState p, const av::sim::PlayerInput& in) {
        p.movement.position.x += in.moveAxes[0] > 0 ? 1.0 : 0.0;
        return p;
    };
    auto check_mode = [&](CorrectionMode mode) {
        Tag key{};
        auto [client, _] = connect_client(secret, room, 1, key, predict);
        client.set_correction_mode(mode);
        SnapshotHistory history;
        auto send_snap = [&](std::uint64_t seq, Tick tick, double x) {
            Snapshot s{tick, {PlayerState{1, x, 0}}};
            const auto body = encode_snapshot(s, 0, history);
            history.save(seq, s);
            client.receive(seal(Kind::snapshot, {1, seq, 0}, body, key), tick);
        };
        send_snap(2, 1, 0.0);
        av::sim::PlayerInput move;
        move.moveAxes[0] = 127;
        static_cast<void>(client.step(2, move));
        send_snap(3, 2, 10.0); // Force a 9m correction.
        CHECK(client.correction_count() == 1);
        return client.local_pose().x;
    };
    CHECK(check_mode(CorrectionMode::snap) == doctest::Approx(11.0));
    CHECK(check_mode(CorrectionMode::blend) == doctest::Approx(1.0));
}

TEST_CASE("shot view survives redundant encoding and cannot repeat with held input")
{
    MoveBatch batch;
    batch.count = 1;
    batch.moves[0].tick = 50;
    batch.moves[0].shotCount = 2;
    batch.moves[0].shots[0].fraction = 16000;
    batch.views[0][0] = ShotView{42, 32000, 70, 68};
    const auto encoded = encode_moves(batch);
    Reader reader(encoded);
    const auto decoded = decode_moves(reader);
    REQUIRE(decoded);
    CHECK(decoded->views == batch.views);
    MoveQueue queue;
    queue.insert(49, *decoded);
    ShotViews views;
    CHECK(queue.take(50, &views).shots[0].fraction == 16000);
    CHECK(views == batch.views[0]);
    CHECK(queue.take(51, &views).shotCount == 0);
    CHECK(views == ShotViews{});
    Reader truncated(std::string_view(encoded).substr(0, encoded.size() - 1));
    CHECK_FALSE(decode_moves(truncated));
}

TEST_CASE("hitbox history interpolates velocity, pitch, ads and selects discrete weapon and grounded at half")
{
    HitboxHistory history;
    auto make_frame = [](Tick tick, av::sim::Vec3 pos, av::sim::Vec3 vel, double yaw, double pitch,
                         double crouch, bool grounded, std::string weapon, std::uint16_t ads,
                         std::uint8_t zoom) {
        Hitboxes frame{};
        frame[0].id = 2;
        frame[0].tick = tick;
        frame[0].pose = av::sim::PlayerState{pos, vel, {yaw, pitch}, crouch, grounded};
        frame[0].weapon = std::move(weapon);
        frame[0].ads = ads;
        frame[0].zoomLevel = zoom;
        return frame;
    };

    constexpr double pi = std::numbers::pi;
    history.save(10, make_frame(10, {0, 0, 0}, {2, 0, -4}, pi - 0.1, -0.2, 0.0, true, "vandal", 10000, 0));
    history.save(12, make_frame(12, {4, 8, 12}, {10, 8, 4}, -pi + 0.3, 0.4, 1.0, false, "melee", 50000, 1));
    const auto current = make_frame(20, {99, 0, 0}, {0, 0, 0}, 0, 0, 0, true, "classic", 0, 0);

    const auto atZero = history.sample(20, {10, 0}, {10, 12}, current)[0];
    REQUIRE(atZero.pose.has_value());
    CHECK(atZero.tick == 10);
    CHECK(atZero.weapon == "vandal");
    CHECK(atZero.ads == 10000);
    CHECK(atZero.zoomLevel == 0);
    CHECK(atZero.pose->grounded);
    CHECK(atZero.pose->velocity.x == doctest::Approx(2.0));
    CHECK(atZero.pose->view.pitch == doctest::Approx(-0.2));

    // 10.5 on [10, 12] -> fraction = 0.25 (< 0.5): keeps older discrete fields, lerps continuous.
    const auto low = history.sample(20, {10, 32768}, {10, 12}, current)[0];
    REQUIRE(low.pose.has_value());
    CHECK(low.tick == 10);
    CHECK(low.weapon == "vandal");
    CHECK(low.zoomLevel == 0);
    CHECK(low.ads == 20000);
    CHECK(low.pose->grounded);
    CHECK(low.pose->position.x == doctest::Approx(1.0));
    CHECK(low.pose->velocity.x == doctest::Approx(4.0));
    CHECK(low.pose->velocity.y == doctest::Approx(2.0));
    CHECK(low.pose->velocity.z == doctest::Approx(-2.0));
    CHECK(low.pose->view.pitch == doctest::Approx(-0.05));
    CHECK(std::remainder(low.pose->view.yaw - (pi + 0.0), 2 * pi) == doctest::Approx(0.0).epsilon(1e-6));

    // 11.0 on [10, 12] -> fraction = 0.5 (>= 0.5): switches discrete fields to newer, tick stays view.tick.
    const auto mid = history.sample(20, {11, 0}, {10, 12}, current)[0];
    REQUIRE(mid.pose.has_value());
    CHECK(mid.tick == 11);
    CHECK(mid.weapon == "melee");
    CHECK(mid.zoomLevel == 1);
    CHECK(mid.ads == 30000);
    CHECK_FALSE(mid.pose->grounded);
    CHECK(mid.pose->velocity.x == doctest::Approx(6.0));
    CHECK(mid.pose->view.pitch == doctest::Approx(0.1));

    // 11.5 on [10, 12] -> fraction = 0.75 (> 0.5).
    const auto high = history.sample(20, {11, 32768}, {10, 12}, current)[0];
    REQUIRE(high.pose.has_value());
    CHECK(high.tick == 11);
    CHECK(high.weapon == "melee");
    CHECK(high.zoomLevel == 1);
    CHECK(high.ads == 40000);
    CHECK_FALSE(high.pose->grounded);
    CHECK(high.pose->velocity.x == doctest::Approx(8.0));
    CHECK(high.pose->view.pitch == doctest::Approx(0.25));

    // Quantized uint16 ADS rounding at exact half (32767.5 -> 32768) and adjacent endpoints.
    history.save(22, make_frame(22, {0, 0, 0}, {}, 0, 0, 0, true, "vandal", 0, 0));
    history.save(24, make_frame(24, {0, 0, 0}, {}, 0, 0, 0, true, "vandal", 65535, 0));
    CHECK(history.sample(25, {23, 0}, {22, 24}, current)[0].ads == 32768);

    history.save(26, make_frame(26, {0, 0, 0}, {}, 0, 0, 0, true, "vandal", 32767, 0));
    history.save(28, make_frame(28, {0, 0, 0}, {}, 0, 0, 0, true, "vandal", 32768, 0));
    CHECK(history.sample(29, {27, 0}, {26, 28}, current)[0].ads == 32768);

    history.save(26, make_frame(26, {0, 0, 0}, {}, 0, 0, 0, true, "vandal", 32766, 0));
    history.save(28, make_frame(28, {0, 0, 0}, {}, 0, 0, 0, true, "vandal", 32768, 0));
    CHECK(history.sample(29, {27, 0}, {26, 28}, current)[0].ads == 32767);
}
