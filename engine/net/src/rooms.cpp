#include "arena_kits.hpp"
#include "av/net/rooms.hpp"
#include "av/core/log.hpp"
#include "av/net/duels.hpp"
#include "av/net/duel_bot.hpp"
#include "av/net/moves.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <exception>
#include <fstream>
#include <map>
#include <mutex>
#include <numbers>
#include <random>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <vector>
#include <utility>

namespace av::net {
namespace {

constexpr std::size_t maxRedemptions = 4096;
constexpr std::size_t maxAdminRequests = 4096;
constexpr Tick adminRetention = 8 * tickRate;
constexpr UdpEndpoint soloEndpoint{};
constexpr std::size_t credentialSaltSize = Tag{}.size() / 2;
struct SeatResults {
    std::uint32_t wins = 0;
    std::uint32_t losses = 0;
    std::uint32_t draws = 0;
};

struct SessionReport {
    std::uint32_t mapGeneration = 0;
    std::array<SeatResults, roomCapacity> results{};
};

Tag seat_nonce(const Tag& seat, Tag nonce)
{
    // Preserve the token size while giving each seat credential a fresh nonce.
    const auto proof = mac(bytes(seat), bytes(nonce).substr(0, credentialSaltSize));
    std::copy_n(proof.begin(), credentialSaltSize, nonce.begin() + credentialSaltSize);
    return nonce;
}

Tag token_signature(std::string_view secret, const RoomToken& token)
{
    Writer claim{"AimVal room token v1"};
    claim.put(token.room);
    claim.put(token.nonce);
    claim.put(token.expires);
    return mac(secret, claim.data);
}

struct MovementStats {
    Tick lastFresh = 0, lastLog = 0, still = 0, maxGap = 0, lastAck = 0;
    std::uint64_t packets = 0, gaps = 0, late = 0, early = 0, missingAck = 0, wrongRound = 0;
    std::uint64_t held = 0, rewinds = 0, reportSequence = 0, corrections = 0;
    int ping = -1;
    sim::Vec3 position{};
    std::array<std::int8_t, 2> received{}, applied{};
    std::string_view rejection, issue;
};

struct Peer {
    MovementStats motion;
    UdpEndpoint endpoint{};
    std::uint64_t session = 0;
    Tag joinNonce{};
    Tag handshakeNonce{};
    Tag key{};
    GameProtocol protocol = GameProtocol::current;
    Tick lastPacket = 0;
    Tick joined = 0;
    // The player model is cosmetic. Only a player the server allows may use a custom one; the
    // requested id is kept so it applies as soon as the player becomes allowed.
    sim::AgentId agent{};
    bool modelAllowed = false;
    std::string requestedModel;
    std::string crosshair;
    ReceiveWindow received;
    MoveQueue moves;
    SnapshotHistory snapshots;
    std::uint64_t nextSnapshot = 2; // Welcome uses 1.
    std::uint64_t snapshotAck = 0;
    std::uint64_t eventAck = 0, lastEventSent = 0;
};

// Keeps the player model only for a player the server allows to use a custom one.
void apply_model_rule(SlotSkins& skins, Peer& peer)
{
    peer.requestedModel = skins[playerModelSlot];
    if (!peer.modelAllowed || !is_player_model(skins[playerModelSlot])) skins[playerModelSlot].clear();
}

struct Room {
    Tag id{};
    Tick createdAt = 0;
    Tick emptySince = 0;
    std::optional<Tick> initialJoinUntil;
    bool everJoined = false;
    std::optional<Tick> noHumanSince;
    std::optional<Tick> reconnectUntil;
    std::optional<Tick> endedAt;
    std::array<Tag, roomCapacity> seats{};
    SessionReport report;
    std::array<Peer, roomCapacity> players{};
    std::unique_ptr<RoomSimulation> simulation;
    std::unique_ptr<DuelBot> bot;
    std::unique_ptr<Client> botClient;
    std::string map;
    std::string mode;
    std::vector<DuelResult> results;
    HitboxHistory hitboxes;
    DuelState lastState;
    std::uint32_t generation = 0;
    std::uint64_t lastEvent = 0;
    std::deque<RoomEvent> events;
    std::array<SlotSkins, roomCapacity> skins{};
    bool arenaPod = false; // Owned by the arena, never listed or ended by the lobby.
    bool arenaSolo = false; // A pod holding one human who runs around alone.
    std::uint64_t watching = 0;
    bool pausedQueue = false;
    std::uint64_t observedThrough = 0;

    [[nodiscard]] std::optional<Tick> admission_deadline() const
    {
        return reconnectUntil ? reconnectUntil : initialJoinUntil;
    }

    void record_result(const Tag& id, const DuelHistory& history)
    {
        const auto* duel = simulation->duel_state();
        if (!duel || !duel->result.round ||
            (!results.empty() && results.back().round >= duel->result.round)) return;
        results.push_back(duel->result);
        const auto& result = results.back();
        if (result.reason != DuelEnd::skipped && result.reason != DuelEnd::abandoned) {
            for (std::size_t i = 0; i < report.results.size(); ++i) {
                auto& seat = report.results[i];
                if (!result.winner) ++seat.draws;
                else if (result.winner == i + 1) ++seat.wins;
                else ++seat.losses;
            }
        }
        if (history && !arenaSolo) history(id, result.map.empty() ? map : result.map, result.scene, *duel);
    }

    void add_event(Tick now, const EventPayload& payload)
    {
        const bool transient = std::holds_alternative<ShotEvent>(payload)
                            || std::holds_alternative<FoleyEvent>(payload);
        if (events.size() == eventHistory) events.pop_front();
        events.push_back({++lastEvent, now, transient ? now + effectLifetime : 0,
                          generation, payload});
    }

    void record_controls(Tick now)
    {
        const auto* duel = simulation->duel_state();
        if (!duel) return;
        if (duel->round != lastState.round || (lastState.mapGeneration != 0
            && duel->mapGeneration != lastState.mapGeneration)) ++generation;
        if (duel->mapGeneration != 0) report.mapGeneration = duel->mapGeneration;
        if (!duel->map.empty()) map = duel->map;
        if (duel->phase != lastState.phase || duel->round != lastState.round)
            add_event(now, PhaseEvent{duel->phase});
        if (duel->paused != lastState.paused) add_event(now, PauseEvent{duel->paused});
        if (duel->votes != lastState.votes) add_event(now, VoteEvent{duel->votes});
        if (duel->flags != lastState.flags)
            add_event(now, FlagEvent{duel->flags, std::string(simulation->setup_id())});
        lastState = *duel;
    }

    void load(std::unique_ptr<RoomSimulation> next)
    {
        if (simulation) ++generation;
        simulation = std::move(next);
        lastState = {};
        ++report.mapGeneration;
        results.clear();
        hitboxes = {};
    }

    void end(Tick now)
    {
        if (endedAt) return;
        endedAt = now;
        initialJoinUntil.reset();
        reconnectUntil.reset();
        simulation->end_session(now);
    }
};

bool has_human(const Room& room)
{
    if (room.bot) {
        return room.players[0].session != 0;
    }
    return std::ranges::any_of(room.players, [](const Peer& p) { return p.session != 0; });
}

std::string hex_tag(const Tag& tag)
{
    constexpr std::string_view hex = "0123456789abcdef";
    std::string out;
    out.reserve(tag.size() * 2);
    for (const unsigned char b : tag) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 15]);
    }
    return out;
}

struct ArenaSeat {
    Tick since = 0; // When this session last became unpaired.
    std::uint64_t last = 0; // The previous opponent's session.
    ArenaRow score;
};

struct Arena {
    ArenaConfig config;
    std::uint8_t mask = 0;
    std::mt19937 random;
    Tick nextPair = 0;
    Tick lastFailureLog = 0;
    std::uint32_t generation = 0;
    std::uint64_t eventBase = 0;
    std::map<std::uint64_t, ArenaSeat> seats;
};

struct AdminResult {
    Tick expires;
    Tag room;
    RoomError error = RoomError::none;
};

struct ClosedSession {
    Tag id;
    Tick expires;
    SessionReport report;
    std::vector<DuelResult> results;
};

bool read_label(Reader& reader, std::string_view& label)
{
    std::uint8_t length = 0;
    if (!reader.get(length) || length == 0 || length > 32 || length > reader.rest.size()) {
        return false;
    }
    label = reader.rest.substr(0, length);
    reader.rest.remove_prefix(length);
    return std::ranges::all_of(label, [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

bool read_room_options(Reader& reader, std::string_view mode, std::string_view& bot,
                       std::array<Tag, roomCapacity>& seats)
{
    if (reader.rest.size() == Tag{}.size()) return true;
    if (reader.rest.empty()) return false;
    if (reader.rest.front() != 0) {
        if (!read_label(reader, bot) || (mode != "duels" && !mode.starts_with("duels-"))
            || !duel_bot_rank(bot)) return false;
    }
    if (reader.rest.size() == Tag{}.size()) return true;
    std::uint8_t marker = 0;
    return reader.get(marker) && marker == 0 && reader.get(seats[0]) && reader.get(seats[1])
        && seats[0] != Tag{} && seats[0] != seats[1]
        && (bot.empty() ? seats[1] != Tag{} : seats[1] == Tag{});
}

constexpr std::uint32_t authoredTiming = 0xffffffff;

bool read_timing(Reader& reader, DuelTiming& timing)
{
    std::uint32_t freeze, limit;
    if (!reader.get(freeze) || !reader.get(limit)
        || (freeze != authoredTiming && freeze > 60 * tickRate)
        || (limit != authoredTiming && limit > 600 * tickRate)) return false;
    if (freeze != authoredTiming) timing.freeze = freeze;
    if (limit != authoredTiming) timing.limit = limit;
    return true;
}

void send_challenge(const Cookies& cookies, UdpEndpoint from, Kind kind, Reader& body,
                    Tick now, const SendPacket& send, GameProtocol protocol = GameProtocol::current)
{
    const auto hello = read_challenge(body);
    if (!hello || hello->cookie != Tag{}) {
        return;
    }
    auto reply = message(kind == Kind::hello ? Kind::challenge : Kind::adminChallenge, protocol);
    reply.put(hello->nonce);
    reply.put(cookies.issue(from, hello->nonce, now, kind, protocol));
    send(from, reply.data);
}

void welcome(const Room& room, const Peer& peer, std::size_t seat, const SendPacket& send)
{
    Writer payload;
    write_welcome(payload, peer.joined, static_cast<std::uint8_t>(seat), room.skins);
    send(peer.endpoint, seal(Kind::welcome, {peer.session, 1, 0}, payload.data, peer.key, peer.protocol));
}

// Threads for room simulation steps: AIMVAL_ROOM_THREADS, else the CPU quota, at most 8.
unsigned room_step_threads()
{
    if (const char* value = std::getenv("AIMVAL_ROOM_THREADS"); value && *value)
        return static_cast<unsigned>(std::clamp(std::atoi(value), 1, 8));
    unsigned count = std::max(1u, std::thread::hardware_concurrency());
    // Docker --cpus sets a cgroup quota that hardware_concurrency ignores.
    if (std::ifstream file("/sys/fs/cgroup/cpu.max"); file) {
        std::string quota;
        double period = 0;
        if (file >> quota >> period && quota != "max" && period > 0)
            count = std::min(count, std::max(1u, static_cast<unsigned>(std::ceil(std::stod(quota) / period))));
    }
    return std::min(count, 8u);
}

// Runs job(0..count) on the calling thread plus workers that start on first use.
class StepPool {
public:
    explicit StepPool(unsigned threads) : threads_(threads) {}
    StepPool(const StepPool&) = delete;
    StepPool& operator=(const StepPool&) = delete;
    ~StepPool()
    {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        for (auto& worker : workers_) worker.join();
    }

    void run(std::size_t count, const std::function<void(std::size_t)>& job)
    {
        if (threads_ < 2 || count < 2) {
            for (std::size_t i = 0; i < count; ++i) job(i);
            return;
        }
        while (workers_.size() + 1 < threads_) workers_.emplace_back([this] { work(); });
        {
            std::lock_guard lock(mutex_);
            job_ = &job;
            count_ = count;
            next_ = 0;
            busy_ = workers_.size();
            error_ = nullptr;
            ++generation_;
        }
        wake_.notify_all();
        drain();
        std::unique_lock lock(mutex_);
        done_.wait(lock, [this] { return busy_ == 0; });
        job_ = nullptr;
        if (error_) std::rethrow_exception(std::exchange(error_, nullptr));
    }

private:
    void drain()
    {
        for (std::size_t i; (i = next_.fetch_add(1)) < count_;) {
            try {
                (*job_)(i);
            } catch (...) {
                std::lock_guard lock(mutex_);
                if (!error_) error_ = std::current_exception();
            }
        }
    }

    void work()
    {
        std::uint64_t seen = 0;
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return stop_ || generation_ != seen; });
            if (stop_) return;
            seen = generation_;
            lock.unlock();
            drain();
            lock.lock();
            if (--busy_ == 0) done_.notify_one();
        }
    }

    unsigned threads_;
    std::vector<std::thread> workers_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    const std::function<void(std::size_t)>* job_ = nullptr;
    std::size_t count_ = 0, busy_ = 0;
    std::atomic<std::size_t> next_{0};
    std::uint64_t generation_ = 0;
    std::exception_ptr error_;
    bool stop_ = false;
};

} // namespace

void write_welcome(Writer& writer, Tick tick, std::uint8_t seat,
                   const std::array<SlotSkins, roomCapacity>& skins)
{
    writer.put(tick);
    writer.put(seat);
    for (const auto& slots : skins) write_slot_skins(writer, slots);
}

struct Rooms::State {
    std::size_t limit;
    std::string secret;
    SimulationFactory simulation;
    RewindMode rewind;
    SoloBotFactory soloBot;
    DuelHistory history;
    DuelFlagSink flags;
    std::function<bool(std::string_view)> refreshScenes;
    Cookies cookies;
    std::map<Tag, Room> rooms;
    std::map<std::uint64_t, std::pair<Room*, Peer*>> sessions;
    std::map<Tag, std::uint64_t> redeemed;
    std::map<Tag, AdminResult> adminResults;
    std::deque<ClosedSession> closedSessions;
    std::uint64_t unixSeconds = 0;
    std::uint64_t nextSession = 1;
    std::uint64_t hits = 0;
    std::optional<Arena> arena;
    std::function<void(std::string)> movementLog;
    StepPool pool{room_step_threads()};

    void report(const Room& room, Peer& peer, Tick now, std::string_view event)
    {
        if (!movementLog || peer.endpoint == soloEndpoint) return;
        const auto seat = static_cast<std::size_t>(&peer - room.players.data());
        auto& m = peer.motion;
        constexpr std::array phases{"waiting", "loading", "freeze", "fight", "death", "result",
                                    "paused", "complete"};
        const auto& duel = room.lastState;
        const auto& pos = m.position;
        nlohmann::json row{{"event", event}, {"room", hex_tag(room.id)}, {"peer", peer.session},
            {"session", hex_tag(room.seats[seat]).substr(0, 8)}, {"seat", seat}, {"tick", now},
            {"map", room.map}, {"scene", room.simulation->setup_id()}, {"round", duel.round},
            {"phase", phases[static_cast<unsigned>(duel.phase)]}, {"pingMs", m.ping},
            {"packetAge", now - peer.lastPacket}, {"ackAge", now - std::max(m.lastAck, peer.joined)},
            {"maxGap", std::max(m.maxGap, now - peer.lastPacket)}, {"packets", m.packets},
            {"sequenceGaps", m.gaps}, {"heldTicks", m.held}, {"late", m.late}, {"early", m.early},
            {"missingAck", m.missingAck}, {"wrongRound", m.wrongRound}, {"rewinds", m.rewinds},
            {"received", m.received}, {"applied", m.applied}, {"position", {pos.x, pos.y, pos.z}},
            {"stillTicks", m.still}, {"issue", m.issue}};
        if (m.reportSequence) row["positionCorrections"] = m.corrections;
        movementLog(row.dump());
        m.lastLog = now;
        m.maxGap = m.packets = m.gaps = m.late = m.early = m.missingAck = m.wrongRound = 0;
        m.held = m.rewinds = 0;
    }

    void observe(const Room& room, Peer& peer, Tick now, const sim::Vec3& pos)
    {
        auto& m = peer.motion;
        const bool intent = m.applied[0] || m.applied[1];
        const auto dx = pos.x - m.position.x, dz = pos.z - m.position.z;
        m.still = intent && room.lastState.phase == DuelPhase::fight && dx*dx + dz*dz < 1e-10
            ? m.still + 1 : 0;
        m.position = pos;
        std::string_view issue;
        if (now - peer.lastPacket >= tickRate / 4) issue = "packet_gap";
        else if (now - std::max(m.lastFresh, peer.joined) >= tickRate / 4)
            issue = m.rejection.empty() ? "no_fresh_move" : m.rejection;
        else if (m.still >= tickRate / 2) issue = "input_without_displacement";
        else if (intent && (room.lastState.phase == DuelPhase::freeze ||
                            room.lastState.phase == DuelPhase::paused ||
                            room.lastState.phase == DuelPhase::loading)) issue = "phase_locked";
        else if (m.rewinds) issue = "rewind_missing";
        if (issue != m.issue && (m.lastLog == 0 || now - m.lastLog >= tickRate / 4)) {
            m.issue = issue;
            report(room, peer, now, issue.empty() ? "recovered" : issue);
        } else if (!m.lastLog || now - m.lastLog >= 10 * tickRate) {
            report(room, peer, now, m.lastLog ? "summary" : "connected");
        }
    }

    State(std::size_t limit, std::string secret, SimulationFactory simulation, RewindMode rewind,
          SoloBotFactory soloBot, DuelHistory history,
          std::function<bool(std::string_view)> refreshScenes, DuelFlagSink flags)
        : limit(limit), secret(std::move(secret)), simulation(std::move(simulation)), rewind(rewind),
          soloBot(std::move(soloBot)), history(std::move(history)),
          refreshScenes(std::move(refreshScenes)), flags(std::move(flags)) {}

    void remove(Room& room, Peer& peer, Tick now)
    {
        report(room, peer, now, now - peer.lastPacket >= peerTimeout ? "timeout" : "disconnected");
        const auto seat = static_cast<std::size_t>(&peer - room.players.data());
        room.skins[seat] = {};
        sessions.erase(peer.session);
        peer = {};
        if (room.everJoined && !has_human(room) && !room.noHumanSince) {
            room.noHumanSince = now;
        }
        if (std::ranges::all_of(room.players, [](const Peer& p) { return p.session == 0; })) {
            room.emptySince = now;
        }
    }

    [[nodiscard]] std::size_t private_rooms() const
    {
        return static_cast<std::size_t>(std::ranges::count_if(rooms, [](const auto& entry) {
            return !entry.second.arenaPod;
        }));
    }

    // A pod is a normal two seat room the arena owns. A new pod starts its snapshot generation
    // and event ids above everything its players saw, so a client treats the move as a new scene.
    Room* make_pod(Tick now, bool solo, std::initializer_list<const Room*> sources)
    {
        auto& arena = *this->arena;
        const auto& mode = solo ? std::string("pvp") : arena.config.mode;
        std::unique_ptr<RoomSimulation> next;
        try {
            next = simulation(arena.config.map, mode);
        } catch (const MapLoading&) {
            return nullptr;
        } catch (const MapBusy&) {
            return nullptr;
        } catch (const std::exception& error) {
            if (now - arena.lastFailureLog >= 60 * tickRate || arena.lastFailureLog == 0) {
                arena.lastFailureLog = now;
                av::log(av::LogLevel::error, std::string("Arena pod unavailable: ") + error.what());
            }
            return nullptr;
        } catch (const NoPlayableScenes&) {
            return nullptr;
        }
        if (!next) return nullptr;
        Tag id;
        do {
            id = random_tag();
        } while (id == Tag{} || id == arenaRoomId || rooms.contains(id)
                 || std::ranges::find(closedSessions, id, &ClosedSession::id)
                        != closedSessions.end());
        auto& room = rooms.try_emplace(id).first->second;
        room.id = id;
        room.createdAt = now;
        room.emptySince = now;
        room.load(std::move(next));
        room.map = arena.config.map;
        room.mode = mode;
        room.arenaPod = true;
        room.arenaSolo = solo;
        auto generation = arena.generation;
        auto events = arena.eventBase;
        for (const auto* source : sources) {
            generation = std::max(generation, source->generation);
            events = std::max(events, source->lastEvent);
        }
        room.generation = arena.generation = generation + 1;
        room.lastEvent = arena.eventBase = events;
        return &room;
    }

    Peer detach(Room& room, std::size_t seat)
    {
        Peer peer = std::move(room.players[seat]);
        room.players[seat] = {};
        room.skins[seat] = {};
        sessions.erase(peer.session);
        return peer;
    }

    // Seats a session in a pod and drops everything tied to its old pod's streams.
    void place(Room& target, std::size_t seat, Peer peer, const SlotSkins& skins)
    {
        peer.snapshots = {};
        peer.moves = {};
        peer.snapshotAck = 0;
        peer.eventAck = peer.lastEventSent = target.lastEvent;
        target.players[seat] = std::move(peer);
        auto& slot = target.players[seat];
        sessions[slot.session] = {&target, &slot};
        target.skins[seat] = skins;
        target.simulation->set_agent(seat, slot.agent);
        target.simulation->set_skins(seat, skins);
    }

    // Applies the requested player model after the player's permission changed.
    void reapply_model(Room& room, Peer& peer, Tick now)
    {
        const auto seat = static_cast<std::size_t>(&peer - room.players.data());
        if (seat >= room.players.size()) return;
        auto skins = room.skins[seat];
        skins[playerModelSlot] = peer.requestedModel;
        apply_model_rule(skins, peer);
        if (room.skins[seat] == skins) return;
        room.skins[seat] = skins;
        room.simulation->set_skins(seat, skins);
        room.add_event(now, SkinsEvent{static_cast<std::uint8_t>(seat), skins});
    }

    void announce_skins(Room& pod, Tick now)
    {
        for (std::size_t seat = 0; seat < pod.players.size(); ++seat) {
            if (pod.players[seat].session == 0) continue;
            pod.add_event(now, SkinsEvent{static_cast<std::uint8_t>(seat), pod.skins[seat]});
        }
    }

    // Ends a pod: its remaining players each get a fresh solo pod. False when a solo pod could
    // not be made yet (map busy), in which case nothing changed and the caller retries.
    bool dissolve(const Tag& podId, Tick now)
    {
        const auto found = rooms.find(podId);
        if (found == rooms.end()) return true;
        auto& pod = found->second;
        std::array<Room*, roomCapacity> solos{};
        for (std::size_t seat = 0; seat < pod.players.size(); ++seat) {
            if (pod.players[seat].session == 0) continue;
            solos[seat] = make_pod(now, true, {&pod});
            if (!solos[seat]) {
                for (auto* solo : solos) if (solo) rooms.erase(solo->id);
                return false;
            }
        }
        if (!pod.arenaSolo && pod.simulation->duel_state()) {
            pod.end(now);
            pod.record_result(pod.id, history);
        }
        std::array<std::uint64_t, roomCapacity> before{};
        for (std::size_t seat = 0; seat < pod.players.size(); ++seat)
            before[seat] = pod.players[seat].session;
        for (std::size_t seat = 0; seat < pod.players.size(); ++seat) {
            if (!solos[seat]) continue;
            const auto skins = pod.skins[seat];
            auto peer = detach(pod, seat);
            auto& info = arena->seats[peer.session];
            info.since = now;
            if (!pod.arenaSolo && before[1 - seat]) info.last = before[1 - seat];
            place(*solos[seat], 0, std::move(peer), skins);
        }
        rooms.erase(found);
        return true;
    }

    void discard_waiter(Room& room)
    {
        if (room.bot && room.players[1].session) sessions.erase(room.players[1].session);
        rooms.erase(room.id);
    }

    void choose_wait(Room& old, ArenaChoice choice, std::uint64_t target, Tick now, bool pause = false)
    {
        if (!old.arenaSolo) return;
        if (choice == ArenaChoice::watch) {
            const auto found = sessions.find(target);
            if (found == sessions.end() || !found->second.first->arenaPod
                || found->second.first->arenaSolo) return;
        } else target = 0;
        const bool practice = choice == ArenaChoice::practice;
        if (practice == bool(old.bot) && target == old.watching) return;
        auto bot = practice && soloBot ? soloBot("gold") : nullptr;
        if (practice && !bot) return;
        auto* next = make_pod(now, !practice, {&old});
        if (!next) return;
        next->arenaSolo = true;
        next->bot = std::move(bot);
        next->watching = target;
        next->pausedQueue = target && (pause || old.pausedQueue);
        const auto skins = old.skins[0];
        place(*next, 0, detach(old, 0), skins);
        if (target) {
            const auto* source = sessions.at(target).first;
            next->observedThrough = source->lastEvent;
            for (std::uint8_t i = 0; i < roomCapacity; ++i)
                next->add_event(now, SkinsEvent{i, source->skins[i]});
        } else announce_skins(*next, now);
        discard_waiter(old);
    }

    // A session leaves the arena: it closes, times out or sends leave.
    void arena_leave(std::uint64_t session, Tick now)
    {
        const auto found = sessions.find(session);
        if (found == sessions.end()) return;
        auto* room = found->second.first;
        const auto seat = static_cast<std::size_t>(found->second.second - room->players.data());
        const auto podId = room->id;
        arena->seats.erase(session);
        const bool alone = std::ranges::count_if(room->players, [](const Peer& p) {
            return p.session != 0;
        }) == 1;
        if (!room->arenaSolo && !alone) {
            // Record who left so the survivor's next pairing can avoid a replay.
            const auto other = room->players[1 - seat].session;
            arena->seats[other].last = session;
        }
        static_cast<void>(detach(*room, seat));
        if (room->arenaSolo || alone) {
            discard_waiter(*room);
        } else {
            leavers.emplace_back(podId);
            dissolve_pending(now);
        }
    }

    void dissolve_pending(Tick now)
    {
        std::erase_if(leavers, [&](const Tag& id) { return dissolve(id, now); });
    }

    // Pairs unpaired sessions that waited at least a second, one pod per pair.
    void arena_pair(Tick now)
    {
        auto& arena = *this->arena;
        struct Waiter {
            Tag pod;
            std::uint64_t session;
            Tick since;
            std::uint64_t last;
        };
        std::vector<Waiter> waiters;
        for (const auto& [id, room] : rooms) {
            if (!room.arenaPod || !room.arenaSolo || room.pausedQueue || room.players[0].session == 0) continue;
            const auto& seat = arena.seats[room.players[0].session];
            if (now - seat.since >= arenaPairDelay)
                waiters.push_back({id, room.players[0].session, seat.since, seat.last});
        }
        if (waiters.size() < 2) return;
        std::shuffle(waiters.begin(), waiters.end(), arena.random);
        std::stable_sort(waiters.begin(), waiters.end(),
                         [](const Waiter& a, const Waiter& b) { return a.since < b.since; });
        while (waiters.size() >= 2) {
            const auto fresh = [&](std::size_t i, std::size_t j) {
                return waiters[i].last != waiters[j].session && waiters[j].last != waiters[i].session;
            };
            constexpr std::size_t a = 0;
            std::vector<std::size_t> choices;
            for (std::size_t j = 1; j < waiters.size(); ++j) {
                if (!fresh(a, j)) continue;
                // Avoid forcing a replay in the last pair when another split works.
                if (waiters.size() == 4 && !fresh(j == 1 ? 2 : 1, j == 3 ? 2 : 3)) continue;
                choices.push_back(j);
            }
            if (choices.empty())
                for (std::size_t j = 1; j < waiters.size(); ++j)
                    if (fresh(a, j)) choices.push_back(j);
            const auto b = choices.empty()
                ? std::uniform_int_distribution<std::size_t>(1, waiters.size() - 1)(arena.random)
                : choices[std::uniform_int_distribution<std::size_t>(0, choices.size() - 1)(arena.random)];
            const std::array<Room*, 2> solos{&rooms.at(waiters[a].pod), &rooms.at(waiters[b].pod)};
            auto* pod = make_pod(now, false, {solos[0], solos[1]});
            if (!pod) {
                arena.nextPair = now + tickRate;
                return;
            }
            const std::size_t flip = arena.random() & 1;
            std::array<SlotSkins, 2> skins{solos[0]->skins[0], solos[1]->skins[0]};
            for (std::size_t i = 0; i < 2; ++i) {
                auto peer = detach(*solos[i], 0);
                place(*pod, i ^ flip, std::move(peer), skins[i]);
            }
            announce_skins(*pod, now);
            discard_waiter(*solos[0]);
            discard_waiter(*solos[1]);
            waiters.erase(waiters.begin() + b);
            waiters.erase(waiters.begin() + a);
        }
    }

    void send_roster(Tick now, const SendPacket& send)
    {
        // Each player gets the whole roster twice a second. Eight groups take turns to avoid a burst.
        constexpr Tick groups = 8, interval = tickRate / 2 / groups;
        if (now % interval != 0) return;
        const auto due = [&](const auto& entry) { return (now / interval + entry.first) % groups == 0; };
        if (std::ranges::none_of(arena->seats, due)) return;
        Writer page;
        std::uint8_t index = 0;
        for (const auto& [session, seat] : arena->seats) {
            if (index % arenaPageSize == 0) {
                page.data.clear();
                page.put(index);
                page.put(static_cast<std::uint8_t>(arena->seats.size()));
            }
            const auto [room, peer] = sessions.at(session);
            const auto& row = seat.score;
            page.put(session);
            page.put(room->arenaSolo ? std::uint64_t{} : room->players[peer == &room->players[0] ? 1 : 0].session);
            page.put(room->watching);
            page.put(row.kills);
            page.put(row.deaths);
            page.put(row.streak);
            page.put(row.headshots);
            page.put(row.hits);
            page.put(row.wins);
            page.put(row.losses);
            page.put(row.draws);
            page.put(row.ping);
            page.put(static_cast<std::uint8_t>(row.name.size()));
            page.data += row.name;
            ++index;
            if (index % arenaPageSize && index != arena->seats.size()) continue;
            for (const auto& entry : arena->seats) {
                if (!due(entry)) continue;
                const auto id = entry.first;
                const auto* recipient = sessions.at(id).second;
                send(recipient->endpoint, seal(Kind::arenaRoster, {id, now, 0}, page.data,
                                                recipient->key, recipient->protocol));
            }
        }
    }

    void arena_step(Tick now)
    {
        std::vector<std::uint64_t> timedOut;
        std::vector<Tag> finished;
        for (const auto& [id, room] : rooms) {
            if (!room.arenaPod) continue;
            std::size_t humans = 0;
            for (const auto& peer : room.players) {
                if (peer.session == 0 || (room.bot && peer.endpoint == soloEndpoint)) continue;
                ++humans;
                if (now - peer.lastPacket >= peerTimeout) timedOut.push_back(peer.session);
            }
            const auto* duel = room.simulation->duel_state();
            const bool presented = duel && (duel->phase == DuelPhase::death || duel->phase == DuelPhase::result)
                && now >= duel->nextFreeze;
            if (!room.arenaSolo && (presented || humans < roomCapacity || room.simulation->finished()
                                    || room.endedAt)) finished.push_back(id);
        }
        for (const auto session : timedOut) arena_leave(session, now);
        leavers.insert(leavers.end(), finished.begin(), finished.end());
        dissolve_pending(now);
        if (now >= arena->nextPair) arena_pair(now);
        for (const auto& [session, seat] : arena->seats) {
            auto* room = sessions.at(session).first;
            if (!room->watching) continue;
            const auto target = sessions.find(room->watching);
            if (target == sessions.end() || target->second.first->arenaSolo)
                choose_wait(*room, ArenaChoice::roam, 0, now);
        }
    }

    void connect_arena(UdpEndpoint from, const Challenge& proof, const RoomToken& token,
                       const SlotSkins& skins, Tick now, const SendPacket& send, GameProtocol protocol)
    {
        if (!arena) return;
        for (const auto& [session, where] : sessions) {
            const auto& [room, peer] = where;
            if (room->arenaPod && peer->protocol == protocol && peer->endpoint == from && peer->joinNonce == token.nonce
                && peer->handshakeNonce == proof.nonce
                && same_tag(peer->key, session_key(proof, token))) {
                welcome(*room, *peer, static_cast<std::size_t>(peer - room->players.data()), send);
                return;
            }
        }
        if (redeemed.size() >= maxRedemptions || redeemed.contains(token.nonce)
            || arena->seats.size() >= arena->config.capacity
            || std::ranges::any_of(sessions, [&](const auto& entry) {
                   return entry.second.second->endpoint == from;
               })) return;
        auto* pod = make_pod(now, true, {});
        if (!pod) return;
        redeemed.emplace(token.nonce, token.expires);
        auto& slot = pod->players[0];
        slot.endpoint = from;
        slot.session = nextSession++;
        slot.joinNonce = token.nonce;
        slot.handshakeNonce = proof.nonce;
        slot.key = session_key(proof, token);
        slot.protocol = protocol;
        slot.lastPacket = slot.joined = now;
        slot.eventAck = slot.lastEventSent = pod->lastEvent;
        auto applied = skins;
        if (arena->mask) slot.agent = sim::agent_from_string(arena->config.allowedAgents.front());
        pod->simulation->set_agent(0, slot.agent);
        slot.modelAllowed = !arena->config.forceDefaultModel;
        apply_model_rule(applied, slot);
        pod->skins[0] = applied;
        pod->simulation->set_skins(0, applied);
        sessions.emplace(slot.session, std::pair(pod, &slot));
        arena->seats[slot.session] = {now, 0};
        welcome(*pod, slot, 0, send);
    }

    std::vector<Tag> leavers;

    void connect(UdpEndpoint from, Reader& body, Tick now, const SendPacket& send, GameProtocol protocol)
    {
        Challenge proof;
        if (!body.get(proof.nonce) || !body.get(proof.cookie)) {
            return;
        }
        const auto token = read_token(body);
        SlotSkins joinSkins{};
        if (!token || !read_slot_skins(body, joinSkins) || !body.rest.empty()
            || !cookies.verify(from, proof, now, Kind::hello, protocol)
            || token->expires <= unixSeconds || token->expires - unixSeconds > maxTokenLifetime
            || !same_tag(token->signature, token_signature(secret, *token))) {
            return;
        }
        if (token->room == arenaRoomId) {
            connect_arena(from, proof, *token, joinSkins, now, send, protocol);
            return;
        }
        const auto found = rooms.find(token->room);
        if (found == rooms.end()) {
            return;
        }
        auto& room = found->second;
        const auto deadline = room.admission_deadline();
        if (room.endedAt || (deadline && now >= *deadline)) return;
        for (std::size_t i = 0; i < room.players.size(); ++i) {
            const auto& peer = room.players[i];
            if (peer.session != 0 && peer.protocol == protocol && peer.endpoint == from && peer.joinNonce == token->nonce
                && peer.handshakeNonce == proof.nonce
                && same_tag(peer.key, session_key(proof, *token))) {
                welcome(room, peer, i, send);
                return;
            }
        }
        if (room.simulation->finished() && !room.reconnectUntil) return;
        if (protocol == GameProtocol::previous && !room.simulation->can_join_previous_protocol()) return;
        if (redeemed.size() >= maxRedemptions || redeemed.contains(token->nonce)) {
            return;
        }
        auto slot = std::ranges::find_if(room.players, [](const Peer& p) {
            return p.session == 0;
        });
        if (room.bot && from == soloEndpoint) {
            if (!room.botClient) return;
            slot = room.players.begin() + 1;
        } else if (room.seats[0] != Tag{}) {
            const auto seat = std::ranges::find_if(room.seats, [&](const Tag& seat) {
                return seat != Tag{} && same_tag(token->nonce, seat_nonce(seat, token->nonce));
            });
            if (seat == room.seats.end()) return;
            slot = room.players.begin() + (seat - room.seats.begin());
        } else if (room.bot) {
            slot = room.players.begin();
        }
        if (slot == room.players.end() || slot->session != 0
            || std::ranges::any_of(room.players, [&](const Peer& p) {
                return p.session != 0 && p.endpoint == from;
            })) {
            return;
        }
        const auto seat = static_cast<std::size_t>(slot - room.players.begin());
        apply_model_rule(joinSkins, *slot);
        if (room.skins[seat] != joinSkins) {
            room.skins[seat] = joinSkins;
            room.simulation->set_skins(seat, joinSkins);
            room.add_event(now, SkinsEvent{static_cast<std::uint8_t>(seat), joinSkins});
        }
        if (!room.bot || from != soloEndpoint) {
            room.noHumanSince.reset();
        }
        redeemed.emplace(token->nonce, token->expires);
        slot->endpoint = from;
        slot->session = nextSession++;
        slot->joinNonce = token->nonce;
        slot->handshakeNonce = proof.nonce;
        slot->key = session_key(proof, *token);
        slot->protocol = protocol;
        slot->lastPacket = slot->joined = now;
        slot->eventAck = slot->lastEventSent = room.lastEvent;
        sessions.emplace(slot->session, std::pair(&room, &*slot));
        if (room.initialJoinUntil && !room.everJoined) {
            room.initialJoinUntil = now + duelLoadTimeout;
            room.everJoined = true;
        }
        if ((room.bot && from != soloEndpoint)
            || std::ranges::all_of(room.players, [](const Peer& p) { return p.session != 0; })) {
            room.initialJoinUntil.reset();
            room.reconnectUntil.reset();
        }
        welcome(room, *slot, seat, send);
    }
};

void write_token(Writer& writer, const RoomToken& token)
{
    writer.put(token.room);
    writer.put(token.nonce);
    writer.put(token.expires);
    writer.put(token.signature);
}

std::optional<RoomToken> read_token(Reader& reader)
{
    RoomToken token;
    if (reader.get(token.room) && reader.get(token.nonce) && reader.get(token.expires)
        && reader.get(token.signature)) {
        return token;
    }
    return std::nullopt;
}

RoomToken issue_token(std::string_view secret, const Tag& room, std::uint64_t expires,
                     const Tag& seat)
{
    RoomToken token{room, random_tag(), expires, {}};
    if (seat != Tag{}) token.nonce = seat_nonce(seat, token.nonce);
    token.signature = token_signature(secret, token);
    return token;
}

Tag session_key(const Challenge& proof, const RoomToken& token)
{
    Writer material{"AimVal session v1"};
    material.put(proof.nonce);
    material.put(token.signature);
    return mac(bytes(proof.cookie), material.data);
}

std::string create_room_request(const Challenge& proof, std::string_view secret,
                                std::string_view map, std::string_view mode, std::string_view bot,
                                const std::array<Tag, roomCapacity>& seats, DuelTiming timing)
{
    auto request = message(Kind::createRoom);
    request.put(proof.nonce);
    request.put(proof.cookie);
    if (map.empty() || mode.empty()) throw std::invalid_argument("Empty map or mode");
    if (timing.freeze.value_or(0) > 60 * tickRate || timing.limit.value_or(0) > 600 * tickRate) {
        throw std::invalid_argument("Invalid duel timing");
    }
    for (const auto label : {map, mode}) {
        if (label.empty()) continue;
        if (label.size() > 32) {
            throw std::invalid_argument("Invalid map or mode length");
        }
        request.put(static_cast<std::uint8_t>(label.size()));
        request.data.append(label);
    }
    request.put(static_cast<std::uint32_t>(timing.freeze.value_or(authoredTiming)));
    request.put(static_cast<std::uint32_t>(timing.limit.value_or(authoredTiming)));
    if (!bot.empty()) {
        if (bot.size() > 32) throw std::invalid_argument("Invalid bot rank length");
        request.put(static_cast<std::uint8_t>(bot.size()));
        request.data.append(bot);
    }
    if (seats[0] != Tag{}) {
        request.put(std::uint8_t{0});
        for (const auto& seat : seats) request.put(seat);
    }
    request.put(mac(secret, request.data));
    return request.data;
}

Rooms::Rooms(std::size_t limit, std::string secret, SimulationFactory simulation, RewindMode rewind,
             SoloBotFactory soloBot, DuelHistory history,
             std::function<bool(std::string_view)> refreshScenes, DuelFlagSink flags)
    : state_(std::make_unique<State>(limit, std::move(secret), std::move(simulation), rewind,
                                     std::move(soloBot), std::move(history), std::move(refreshScenes),
                                     std::move(flags)))
{
    if (!state_->simulation || limit == 0 || limit > 1024 || state_->secret.size() > 1024
        || (!state_->secret.empty() && state_->secret.size() < 32)) {
        throw std::invalid_argument("Invalid room limit or lobby secret length");
    }
}

Rooms::~Rooms() = default;

void Rooms::set_movement_log(std::function<void(std::string)> sink)
{
    state_->movementLog = std::move(sink);
}

void Rooms::receive(UdpEndpoint from, std::string_view packet, Tick now,
                    std::uint64_t unixSeconds, const SendPacket& send)
{
    auto& state = *state_;
    if (state.secret.empty()) {
        return;
    }
    if (unixSeconds > state.unixSeconds) {
        state.unixSeconds = unixSeconds;
        std::erase_if(state.redeemed, [&](const auto& entry) {
            return entry.second <= unixSeconds;
        });
    }
    Reader body(packet);
    const auto protocol = packet.starts_with(previousGameUdpVersion) ? GameProtocol::previous : GameProtocol::current;
    const auto kind = read_kind(body, protocol);
    if (kind == Kind::hello) {
        send_challenge(state.cookies, from, *kind, body, now, send, protocol);
    } else if (kind == Kind::connect) {
        state.connect(from, body, now, send, protocol);
    } else if (kind == Kind::leave || kind == Kind::input || kind == Kind::arenaChoice
               || kind == Kind::arenaName || kind == Kind::arenaAgent || kind == Kind::arenaCrosshair
               || kind == Kind::movementReport) {
        std::uint64_t session = 0;
        if (!body.get(session)) {
            return;
        }
        const auto found = state.sessions.find(session);
        if (found == state.sessions.end()) {
            return;
        }
        auto [room, peer] = found->second;
        Header header;
        if (peer->protocol != protocol || peer->endpoint != from
            || !open(*kind, packet, peer->key, header, body, protocol)) {
            return;
        }
        auto& m = peer->motion;
        if (kind == Kind::movementReport) {
            std::uint64_t count;
            if (header.sequence > m.reportSequence && body.get(count) && body.rest.empty()) {
                m.reportSequence = header.sequence;
                m.corrections = count;
            }
            return;
        }
        if (kind == Kind::arenaCrosshair) {
            if (room->arenaPod && from != soloEndpoint && body.rest.size() <= 768
                && header.sequence > peer->received.newest() && peer->received.accept(header.sequence))
                peer->crosshair = body.rest;
            return;
        }
        if (kind == Kind::arenaAgent) {
            std::uint8_t id = 0;
            if (!room->arenaPod || from == soloEndpoint || !peer->snapshots.find(header.ack)
                || !body.get(id) || !body.rest.empty() || id >= 8 || !(state.arena->mask & (1u << id))
                || header.sequence <= peer->received.newest() || !peer->received.accept(header.sequence)) return;
            // Selection always applies to the next pod. Never refill a live kit.
            peer->agent = static_cast<sim::AgentId>(id);
            if (room->arenaSolo && !room->watching && !room->bot)
                room->simulation->set_agent(0, peer->agent);
            return;
        }
        if (kind == Kind::arenaName) {
            if (room->arenaPod && from != soloEndpoint && valid_arena_name(body.rest)
                && header.sequence > peer->received.newest() && peer->received.accept(header.sequence)) {
                auto& name = state.arena->seats.at(session).score.name;
                if (name.empty()) name = body.rest;
            }
            return;
        }
        if (kind == Kind::arenaChoice) {
            std::uint8_t choice = 0;
            std::uint64_t target = 0;
            if (room->arenaPod && from != soloEndpoint && peer->snapshots.find(header.ack)
                && body.get(choice) && body.get(target)
                && body.rest.empty() && choice <= static_cast<std::uint8_t>(ArenaChoice::watch)
                && header.sequence > peer->received.newest() && peer->received.accept(header.sequence))
            {
                const bool pause = !room->arenaSolo;
                if (pause) {
                    const auto source = state.sessions.find(target);
                    if (choice != static_cast<std::uint8_t>(ArenaChoice::watch)
                        || source == state.sessions.end() || source->second.first == room
                        || !source->second.first->arenaPod || source->second.first->arenaSolo) return;
                    const auto pod = room->id;
                    if (!state.dissolve(pod, now)) return;
                    room = state.sessions.at(session).first;
                }
                state.choose_wait(*room, static_cast<ArenaChoice>(choice), target, now, pause);
            }
            return;
        }
        if (kind == Kind::leave) {
            if (body.rest.empty() && header.sequence > peer->received.newest()) {
                if (room->arenaPod) {
                    state.arena_leave(session, now);
                    return;
                }
                if (room->simulation->duel_state() || room->seats[0] != Tag{} || room->bot)
                    room->end(now);
                state.remove(*room, *peer, now);
            }
            return;
        }
        auto batch = decode_moves(body);
        const auto previous = peer->received.newest();
        const bool newest = header.sequence > peer->received.newest();
        if (!batch || !peer->received.accept(header.sequence)) {
            return;
        }
        ++m.packets;
        m.maxGap = std::max(m.maxGap, now - peer->lastPacket);
        if (newest) {
            m.gaps += header.sequence - previous - 1;
            m.received = batch->moves.front().moveAxes;
        }
        peer->lastPacket = now;
        if (newest && batch->skins) {
            const auto seat = static_cast<std::size_t>(peer - room->players.data());
            auto skins = *batch->skins;
            apply_model_rule(skins, *peer);
            if (room->skins[seat] != skins) {
                room->skins[seat] = skins;
                room->simulation->set_skins(seat, skins);
                room->add_event(now, SkinsEvent{static_cast<std::uint8_t>(seat), skins});
            }
        }
        if (batch->eventAck > peer->eventAck && batch->eventAck <= peer->lastEventSent)
            peer->eventAck = batch->eventAck;
        const auto* ack = peer->snapshots.find(header.ack);
        if (header.ack > peer->snapshotAck && ack) {
            peer->snapshotAck = header.ack;
            if (now >= ack->tick) {
                m.ping = static_cast<int>((now - ack->tick) * 1000 / tickRate);
                m.lastAck = now;
            }
            if (room->arenaPod && from != soloEndpoint && now >= ack->tick)
                state.arena->seats.at(session).score.ping = static_cast<std::uint16_t>(
                    std::min<Tick>(65535, (now - ack->tick) * 1000 / tickRate));
        }
        if (room->watching) return;
        if (newest && ack && ack->duel && batch->control != DuelControl::none
            && !(room->arenaPod && (batch->control == DuelControl::pause
                                    || batch->control == DuelControl::changeMap
                                    || batch->control == DuelControl::endSession))) {
            const std::string_view arg = batch->control == DuelControl::buyWeapon
                    || batch->control == DuelControl::buyArmor
                ? std::string_view(batch->weapon) : std::string_view(batch->map);
            room->simulation->duel_control(static_cast<std::size_t>(peer - room->players.data()),
                                           batch->control, *ack->duel, now, arg);
            for (const auto& flag : room->simulation->take_flags()) {
                if (!state.flags || !state.flags(room->id, room->map, flag))
                    room->simulation->fail_flag(flag);
            }
            room->record_controls(now);
        }
        for (auto& views : batch->views) {
            for (auto& view : views) {
                // Keep the shot's original snapshot bound on retransmission.
                if (view && view->snapshotSequence > header.ack) {
                    view.reset();
                }
            }
        }
        const auto round = room->simulation->round();
        if (newest) {
            const auto tick = batch->moves.front().tick;
            m.rejection = {};
            if (round && (!ack || !ack->duel)) {
                ++m.missingAck;
                m.rejection = "missing_snapshot";
            } else if (round && ack->duel->round != round) {
                ++m.wrongRound;
                m.rejection = "wrong_round";
            } else if (tick < now) {
                ++m.late;
                m.rejection = "late_input";
            } else if (tick - now >= maxMoveLead) {
                ++m.early;
                m.rejection = "early_input";
            }
        }
        if (round == 0 || (ack && ack->duel && ack->duel->round == round)) {
            if (!room->arenaPod || !state.arena->mask || !ack || !ack->duel
                || (ack->duel->phase != DuelPhase::fight && ack->duel->phase != DuelPhase::death)
                || !newest)
                for (auto& move : batch->moves) move.buttons &= ~kitButtons;
            peer->moves.insert(now, *batch);
        }
    }
}

void Rooms::admin(UdpEndpoint from, std::string_view packet, Tick now, const SendPacket& send)
{
    auto& state = *state_;
    if (state.secret.empty()) {
        return;
    }
    Reader body(packet);
    const auto kind = read_kind(body);
    if (kind == Kind::adminHello) {
        send_challenge(state.cookies, from, *kind, body, now, send);
        return;
    }
    Challenge proof;
    std::string_view map;
    std::string_view mode;
    std::string_view botRank;
    DuelTiming timing;
    std::array<Tag, roomCapacity> seats{};
    Tag roomId{};
    Tag signature;
    std::uint32_t sceneIndex = 0;
    if (!is_admin_request(kind)
        || !body.get(proof.nonce) || !body.get(proof.cookie)
        || (kind == Kind::createRoom && (!read_label(body, map) || !read_label(body, mode)))
        || (kind == Kind::createRoom && !read_timing(body, timing))
        || (kind == Kind::createRoom && !read_room_options(body, mode, botRank, seats))
        || (kind != Kind::createRoom && kind != Kind::refreshScenes
            && kind != Kind::listRooms && !body.get(roomId))
        || (kind == Kind::sessionScene && !body.get(sceneIndex))
        || ((kind == Kind::loadRoomMap || kind == Kind::refreshScenes) && !read_label(body, map))
        || !body.get(signature) || !body.rest.empty()
        || !state.cookies.verify(from, proof, now, Kind::adminHello)
        || !same_tag(signature, mac(state.secret, packet.substr(0, packet.size() - 16)))) {
        return;
    }
    if (kind == Kind::listRooms) {
        auto reply = message(Kind::roomList);
        reply.put(proof.nonce);
        nlohmann::json list = nlohmann::json::array();
        if (state.arena) {
            list.push_back({
                {"id", hex_tag(arenaRoomId)},
                {"map", state.arena->config.map},
                {"mode", "arena"},
                {"gameUdpVersion", gameUdpVersion},
                {"previousGameUdpVersion", previousGameUdpVersion},
                {"weapon", state.arena->config.weapon},
                {"humans", state.arena->seats.size()},
                {"capacity", state.arena->config.capacity},
                {"abilities", state.arena->config.abilities},
                {"allowedAgents", state.arena->config.allowedAgents},
                {"forceDefaultModel", state.arena->config.forceDefaultModel},
                {"bots", 0},
                {"ageSeconds", 0},
            });
        }
        for (const auto& [id, room] : state.rooms) {
            if (room.arenaPod) continue;
            const std::size_t humans = room.bot
                ? (room.players[0].session != 0 ? 1u : 0u)
                : static_cast<std::size_t>(std::ranges::count_if(
                    room.players, [](const Peer& p) { return p.session != 0; }));
            const std::size_t bots = room.bot && room.botClient ? 1u : 0u;
            list.push_back({
                {"id", hex_tag(id)},
                {"map", room.map},
                {"mode", room.mode},
                {"humans", humans},
                {"bots", bots},
                {"ageSeconds", (now - room.createdAt) / tickRate},
            });
            if (reply.data.size() + list.dump().size() + 16 > maxDatagram) {
                list.erase(list.end() - 1);
                break;
            }
        }
        reply.data.append(list.dump());
        reply.put(mac(state.secret, reply.data));
        if (reply.data.size() <= maxDatagram) send(from, reply.data);
        return;
    }
    if (kind == Kind::loadRoomMap || kind == Kind::refreshScenes) {
        std::erase_if(state.adminResults, [&](const auto& entry) { return entry.second.expires <= now; });
        auto prior = state.adminResults.find(proof.nonce);
        if (prior == state.adminResults.end() && state.adminResults.size() < maxAdminRequests) {
            Tag response{};
            if (kind == Kind::refreshScenes) {
                if (state.refreshScenes && state.refreshScenes(map)) response = proof.nonce;
            } else if (const auto found = state.rooms.find(roomId);
                       found != state.rooms.end() && !found->second.endedAt
                       && found->second.simulation->request_map(map)) {
                response = roomId;
            }
            prior = state.adminResults.emplace(proof.nonce,
                AdminResult{now + adminRetention, response}).first;
        }
        auto reply = message(Kind::roomStatus);
        reply.put(proof.nonce);
        reply.put(prior != state.adminResults.end() ? prior->second.room : Tag{});
        reply.put(mac(state.secret, reply.data));
        send(from, reply.data);
        return;
    }
    if (kind == Kind::sessionStatus || kind == Kind::endSession || kind == Kind::sessionScene) {
        const auto found = state.rooms.find(roomId);
        Room* room = found == state.rooms.end() ? nullptr : &found->second;
        if (room && kind == Kind::endSession) room->end(now);
        if (room) room->record_result(roomId, state.history);
        const auto closed = std::ranges::find(state.closedSessions, roomId, &ClosedSession::id);
        const auto* results = room ? &room->results :
            closed != state.closedSessions.end() ? &closed->results : nullptr;
        if (kind == Kind::sessionScene) {
            auto reply = message(Kind::sceneReport);
            reply.put(proof.nonce);
            const nlohmann::json result = results && sceneIndex < results->size()
                ? nlohmann::json((*results)[sceneIndex]) : nlohmann::json(nullptr);
            reply.data.append(result.dump());
            reply.put(mac(state.secret, reply.data));
            if (reply.data.size() <= maxDatagram) send(from, reply.data);
            return;
        }
        SessionReport report;
        if (room) {
            report = room->report;
        } else {
            if (closed != state.closedSessions.end()) report = closed->report;
        }
        auto reply = message(Kind::sessionReport);
        reply.put(proof.nonce);
        reply.put(static_cast<std::uint8_t>(room && !room->endedAt));
        reply.put(report.mapGeneration);
        for (const auto& seat : report.results) {
            reply.put(seat.wins);
            reply.put(seat.losses);
            reply.put(seat.draws);
        }
        reply.put(static_cast<std::uint32_t>(results ? results->size() : 0));
        const auto deadline = room ? room->admission_deadline() : std::nullopt;
        reply.put(deadline ? static_cast<std::uint32_t>(*deadline > now ? *deadline - now : 0)
                           : std::uint32_t{0xffffffff});
        reply.put(mac(state.secret, reply.data));
        send(from, reply.data);
        return;
    }
    if (kind == Kind::lookupRoom) {
        auto reply = message(Kind::roomStatus);
        reply.put(proof.nonce);
        const auto found = state.rooms.find(roomId);
        reply.put((found != state.rooms.end() && !found->second.endedAt)
                      || (state.arena && roomId == arenaRoomId) ? roomId : Tag{});
        reply.put(mac(state.secret, reply.data));
        send(from, reply.data);
        return;
    }
    std::erase_if(state.adminResults, [&](const auto& entry) {
        return entry.second.expires <= now;
    });
    roomId = {};
    RoomError roomError = RoomError::none;
    auto prior = state.adminResults.find(proof.nonce);
    if (prior != state.adminResults.end()) {
        roomId = prior->second.room;
        roomError = prior->second.error;
    } else if (state.adminResults.size() < maxAdminRequests) {
        std::unique_ptr<RoomSimulation> simulation;
        std::unique_ptr<DuelBot> bot;
        try {
            if (state.private_rooms() < state.limit && (botRank.empty() || state.soloBot)) {
                simulation = state.simulation(map, mode);
                if (simulation && !simulation->set_duel_timing(timing)) simulation.reset();
                if (simulation && !botRank.empty()) {
                    bot = state.soloBot(botRank);
                    if (bot) simulation->set_solo(true);
                }
            }
        } catch (const MapLoading&) {
            return;
        } catch (const NoPlayableScenes&) {
            roomError = RoomError::noPlayableScenes;
        } catch (const MapBusy&) {
            roomError = RoomError::mapBusy;
        } catch (const RulesetMissing& error) {
            av::log(av::LogLevel::error, error.what());
            roomError = RoomError::rulesetMissing;
        }
        if (simulation && (botRank.empty() || bot)) {
            do {
                roomId = random_tag();
            } while (roomId == Tag{} || state.rooms.contains(roomId)
                || std::ranges::find(state.closedSessions, roomId, &ClosedSession::id)
                       != state.closedSessions.end());
            auto [room, inserted] = state.rooms.try_emplace(roomId);
            room->second.id = roomId;
            room->second.createdAt = now;
            room->second.emptySince = now;
            room->second.load(std::move(simulation));
            room->second.map = map;
            room->second.mode = mode;
            room->second.bot = std::move(bot);
            room->second.seats = seats;
            if (room->second.simulation->duel_state())
                room->second.initialJoinUntil = now + emptyRoomTimeout;
        }
        state.adminResults.emplace(proof.nonce, AdminResult{now + adminRetention, roomId, roomError});
    }
    if (roomError != RoomError::none) {
        auto reply = message(Kind::roomError);
        reply.put(proof.nonce);
        reply.put(static_cast<std::uint8_t>(roomError));
        reply.put(mac(state.secret, reply.data));
        send(from, reply.data);
        return;
    }
    auto reply = message(Kind::roomCreated);
    reply.put(proof.nonce);
    reply.put(roomId);
    reply.put(mac(state.secret, reply.data));
    send(from, reply.data);
}

std::size_t Rooms::step(Tick now, const SendPacket& send, const SendBatch& batch)
{
    auto& state = *state_;
    std::size_t activeRooms = 0;
    if (state.arena) state.arena_step(now);
    struct Job {
        Tag id;
        Room* room;
        std::array<PlayerMove, roomCapacity> moves{};
        std::array<ShotViews, roomCapacity> views{};
        std::uint32_t previousRound = 0, previousMapGeneration = 0;
        PlayerStates players{};
        std::vector<Datagram> packets{};
    };
    std::vector<Job> jobs;
    jobs.reserve(state.rooms.size());
    for (auto& [id, room] : state.rooms) {
        if (room.endedAt && !room.simulation->duel_state()) {
            for (auto& peer : room.players) state.remove(room, peer, now);
            continue;
        }
        const SendPacket sendPeer = [&](UdpEndpoint to, std::string_view packet) {
            if (to == soloEndpoint && room.botClient) room.botClient->receive(packet, now);
            else send(to, packet);
        };
        for (auto& peer : room.players) {
            if (room.arenaPod || !peer.session || now - peer.lastPacket < peerTimeout) continue;
            state.remove(room, peer, now);
            if (!room.endedAt && (room.seats[0] != Tag{} || room.bot)) {
                if (!room.initialJoinUntil && !room.reconnectUntil)
                    room.reconnectUntil = now + (room.bot ? noHumanTimeout : emptyRoomTimeout);
                room.simulation->wait_for_reconnect(now);
                for (auto& member : room.players) member.moves = {};
                room.hitboxes = {};
            } else if (room.simulation->duel_state()) {
                room.end(now);
            }
        }
        if (!room.endedAt && !room.arenaPod && (room.bot || room.seats[0] == Tag{})
            && room.noHumanSince && now - *room.noHumanSince >= noHumanTimeout)
            room.end(now);
        if (const auto deadline = room.admission_deadline(); deadline && now >= *deadline)
            room.end(now);
        room.record_result(id, state.history);
        if (room.bot) {
            if (room.endedAt || room.players[0].session == 0) {
                if (room.players[1].session != 0) state.remove(room, room.players[1], now);
                room.botClient.reset();
                if (room.endedAt) room.bot.reset();
            } else {
                if (!room.botClient) {
                    auto token = issue_token(state.secret, id, state.unixSeconds + maxTokenLifetime);
                    room.botClient = std::make_unique<Client>(token,
                        [](PlayerState p, const sim::PlayerInput&) { return p; });
                    room.botClient->set_skins(room.bot->skins());
                    room.simulation->enable_bot_peeks();
                }
                auto& client = *room.botClient;
                if (const auto& duel = client.latest().duel; duel && duel->phase == DuelPhase::loading)
                    client.map_ready(duel->loadId);
                const auto hint = room.simulation->bot_hint(1);
                const auto packet = client.step(
                    now, room.bot->input(client, now, room.simulation->projectile_world(),
                                         room.simulation->collision_world(),
                                         hint ? &*hint : nullptr));
                if (!packet.empty()) receive(soloEndpoint, packet, now, state.unixSeconds, sendPeer);
            }
        }
        auto& job = jobs.emplace_back(Job{id, &room});
        auto& moves = job.moves;
        auto& views = job.views;
        bool active = false;
        for (std::size_t i = 0; i < room.players.size(); ++i) {
            auto& peer = room.players[i];
            if (peer.session != 0) {
                bool fresh = false;
                moves[i] = {peer.session, peer.moves.take(now, &views[i], &fresh)};
                peer.motion.applied = moves[i].input.moveAxes;
                if (fresh) peer.motion.lastFresh = now;
                else ++peer.motion.held;
                active = true;
            }
        }
        if (!active) {
            jobs.pop_back();
            continue;
        }
        ++activeRooms;
        job.previousRound = room.simulation->round();
        const auto* beforeDuel = room.simulation->duel_state();
        job.previousMapGeneration = beforeDuel ? beforeDuel->mapGeneration : 0;
        // AV20 predicts against static doors, so the room keeps its doors closed while an AV20 seat is active.
        const auto hasPreviousPeer = std::ranges::any_of(room.players, [](const Peer& peer) {
            return peer.session != 0 && peer.protocol == GameProtocol::previous;
        });
        room.simulation->set_map_door_interaction(!hasPreviousPeer);
    }
    // Room simulations share only read-only map data, so they step in parallel.
    state.pool.run(jobs.size(), [&](std::size_t i) {
        jobs[i].players = jobs[i].room->simulation->step(now, jobs[i].moves);
    });
    for (auto& job : jobs) {
        const auto& id = job.id;
        auto& room = *job.room;
        const auto& moves = job.moves;
        const auto& views = job.views;
        const auto& players = job.players;
        const auto previousRound = job.previousRound;
        const auto previousMapGeneration = job.previousMapGeneration;
        room.record_controls(now);
        const auto round = room.simulation->round();
        const auto* afterDuel = room.simulation->duel_state();
        if (state.movementLog && !room.watching) {
            for (std::size_t i = 0; i < room.players.size(); ++i) {
                auto& peer = room.players[i];
                if (peer.session && peer.endpoint != soloEndpoint)
                    state.observe(room, peer, now, players[i].movement.position);
            }
        }
        const auto currentMapGeneration = afterDuel ? afterDuel->mapGeneration : 0;
        if (round != previousRound || currentMapGeneration != previousMapGeneration) {
            room.hitboxes = {};
            for (std::size_t i = 0; i < moves.size(); ++i) {
                const auto yaw = players[i].movement.view.yaw;
                room.players[i].moves.reset(static_cast<std::uint16_t>(
                    std::lround(yaw * 65536 / (2 * std::numbers::pi))));
            }
        }
        const auto current = room.simulation->hitboxes(players);
        for (std::size_t i = 0; i < moves.size(); ++i) {
            const auto& move = moves[i];
            const auto count = std::max<std::size_t>(move.input.shotCount,
                room.simulation->continuing_attack(i) ? 1 : 0);
            for (std::size_t shot = 0; shot < count; ++shot) {
                const auto& view = views[i][shot];
                const auto& snapshots = room.players[i].snapshots;
                const auto* first = view ? snapshots.find(view->previousSequence) : nullptr;
                const auto* last = view ? snapshots.find(view->snapshotSequence) : nullptr;
                if (state.rewind == RewindMode::enabled && view && (!first || !last)) {
                    ++room.players[i].motion.rewinds;
                    av::log(av::LogLevel::warning,
                            "Rewind rejected: shot snapshot sequence missing from peer history");
                }
                const auto targets = state.rewind == RewindMode::enabled && first && last
                    ? room.hitboxes.sample(now, *view, {first->tick, last->tick}, current)
                    : current;
                if (room.simulation->fire(move, move.input.shots[shot], targets) != 0) {
                    ++state.hits;
                }
            }
        }
        room.simulation->finish_tick();
        if (!room.watching) {
            for (const auto& event : room.simulation->events()) room.add_event(now, event);
        } else if (const auto source = state.sessions.find(room.watching); source != state.sessions.end()) {
            for (const auto& event : source->second.first->events) {
                if (event.id <= room.observedThrough) continue;
                room.observedThrough = event.id;
                room.add_event(now, event.payload);
            }
        }
        room.record_controls(now);
        while (!room.events.empty() && now - room.events.front().tick >= eventRetention)
            room.events.pop_front();
        room.hitboxes.save(now, current);
        const bool firstResult = room.arenaPod && !room.arenaSolo && room.results.empty();
        room.record_result(id, state.history);
        if (firstResult && !room.results.empty() && room.players[0].session && room.players[1].session) {
            const auto& result = room.results.front();
            if (result.reason == DuelEnd::timeout || result.reason == DuelEnd::elimination) {
                if (const auto& completed = state.arena->config.completed)
                    completed(id, {room.players[0].joinNonce, room.players[1].joinNonce}, result);
                for (std::size_t i = 0; i < roomCapacity; ++i) {
                    auto& score = state.arena->seats.at(room.players[i].session).score;
                    const auto& hits = result.shots[i].zoneHits;
                    score.hits += hits[0] + hits[1] + hits[2];
                    score.headshots += hits[0];
                    if (!result.winner) ++score.draws;
                    else if (result.winner == i + 1) {
                        ++score.wins;
                        if (result.reason == DuelEnd::elimination) {
                            ++score.kills;
                            ++score.streak;
                        }
                    } else {
                        ++score.losses;
                        if (result.reason == DuelEnd::elimination) {
                            ++score.deaths;
                            score.streak = 0;
                        }
                    }
                }
            }
        }
    }
    // Reads shared state and writes only its own room, so rooms encode and send in parallel.
    const auto send_snapshots = [&](Job& job) {
        auto& room = *job.room;
        const auto& players = job.players;
        const auto sendPeer = [&](UdpEndpoint to, std::string packet) {
            if (to == soloEndpoint && room.botClient) room.botClient->receive(packet, now);
            else job.packets.push_back({to, std::move(packet)});
        };
        const auto retiredThrough = room.events.empty() ? room.lastEvent : room.events.front().id - 1;
        for (std::size_t i = 0; i < room.players.size(); ++i) {
            auto& peer = room.players[i];
            if (peer.session == 0) {
                continue;
            }
            const auto sequence = peer.nextSnapshot++;
            Snapshot view{now, players};
            view.generation = room.generation;
            view.arenaWaiting = room.arenaSolo;
            room.simulation->personalize(view, i);
            if (peer.protocol == GameProtocol::previous) view.mapDoors = 0;
            const auto* source = room.simulation.get();
            if (room.watching) {
                const auto found = state.sessions.find(room.watching);
                if (found == state.sessions.end() || found->second.first->arenaSolo) continue;
                const auto* target = found->second.second;
                const auto* latest = target->snapshots.find(target->nextSnapshot - 1);
                if (!latest || !latest->duel) continue;
                source = found->second.first->simulation.get();
                view.players = latest->players;
                view.duel = latest->duel;
            }
            const auto through = std::max(peer.eventAck, retiredThrough);
            const auto start = static_cast<std::size_t>(through - retiredThrough);
            std::array<RoomEvent, maxEventsPerSnapshot> events;
            const auto count = std::min(events.size(), room.events.size() - start);
            for (std::size_t event = 0; event < count; ++event)
                events[event] = room.events[start + event];
            const auto baseline = peer.eventAck < retiredThrough ? 0 : peer.snapshotAck;
            std::size_t written = 0;
            const auto body = encode_snapshot(view, baseline, peer.snapshots, through,
                                              std::span(events).first(count), &written);
            peer.lastEventSent = std::max(peer.lastEventSent, through + written);
            peer.snapshots.save(sequence, view);
            const Header header{peer.session, sequence, room.watching ? room.watching : peer.received.newest()};
            sendPeer(peer.endpoint, seal(room.watching ? Kind::arenaView : Kind::snapshot,
                                         header, body, peer.key, peer.protocol));
            if (room.arenaPod && peer.endpoint != soloEndpoint) {
                ArenaKits kits{state.arena->mask, state.arena->config.forceDefaultModel, peer.agent};
                for (std::size_t s = 0; s < roomCapacity; ++s) {
                    kits.seats[s] = source->kit(s);
                    kits.buttons[s] = source->kit_buttons(s);
                }
                sendPeer(peer.endpoint, seal(Kind::arenaKit, header, encode_kits(kits), peer.key, peer.protocol));
                if (room.watching && sequence % 12 == 0) {
                    const auto& profile = state.sessions.at(room.watching).second->crosshair;
                    if (!profile.empty())
                        sendPeer(peer.endpoint, seal(Kind::arenaCrosshair, header, profile, peer.key, peer.protocol));
                }
            }
        }
        if (batch) batch(job.packets);
    };
    const auto watches = [](const Job& job) { return job.room->watching != 0; };
    state.pool.run(jobs.size(), [&](std::size_t i) {
        if (!watches(jobs[i])) send_snapshots(jobs[i]);
    });
    // Watchers copy the newest snapshot of the room they watch, so that room must be done.
    if (std::ranges::any_of(jobs, watches)) {
        state.pool.run(jobs.size(), [&](std::size_t i) {
            if (watches(jobs[i])) send_snapshots(jobs[i]);
        });
    }
    if (!batch) {
        for (const auto& job : jobs)
            for (const auto& packet : job.packets) send(packet.to, packet.bytes);
    }
    if (state.arena) state.send_roster(now, send);
    while (!state.closedSessions.empty() && state.closedSessions.front().expires <= now)
        state.closedSessions.pop_front();
    std::erase_if(state.rooms, [&](const auto& entry) {
        const auto& room = entry.second;
        if (room.arenaPod) return false;
        const bool empty = std::ranges::all_of(room.players, [](const Peer& p) { return !p.session; });
        if (room.endedAt && (empty || now - *room.endedAt >= emptyRoomTimeout)) {
            for (const auto& peer : room.players) state.sessions.erase(peer.session);
            if (state.closedSessions.size() == maxAdminRequests) state.closedSessions.pop_front();
            state.closedSessions.push_back({entry.first, now + emptyRoomTimeout,
                                            room.report, room.results});
            return true;
        }
        return !room.endedAt && !room.admission_deadline()
            && now - room.emptySince >= emptyRoomTimeout && empty;
    });
    return activeRooms;
}

void Rooms::enable_arena(ArenaConfig config)
{
    auto& state = *state_;
    if (state.arena || config.map.empty() || config.map.size() > 32 || config.mode.size() > 32
        || config.capacity < 2 || config.capacity > maxArenaCapacity) {
        throw std::invalid_argument("Invalid or repeated arena configuration");
    }
    const auto seed = config.seed ? config.seed : std::random_device{}();
    const auto mask = config.agent_mask();
    state.arena.emplace();
    state.arena->mask = mask;
    state.arena->config = std::move(config);
    state.arena->random.seed(seed);
}

std::size_t Rooms::arena_players() const
{
    return state_->arena ? state_->arena->seats.size() : 0;
}

std::vector<ArenaPod> Rooms::arena_pods() const
{
    std::vector<ArenaPod> pods;
    for (const auto& [id, room] : state_->rooms) {
        if (!room.arenaPod) continue;
        ArenaPod pod;
        pod.duel = !room.arenaSolo;
        for (std::size_t seat = 0; seat < room.players.size(); ++seat)
            pod.sessions[seat] = room.players[seat].session;
        pods.push_back(pod);
    }
    return pods;
}

std::size_t Rooms::room_count() const { return state_->rooms.size(); }
std::size_t Rooms::peer_count() const { return state_->sessions.size(); }
std::uint64_t Rooms::hit_count() const { return state_->hits; }

DuelStorage Rooms::duel_storage() const
{
    DuelStorage result;
    for (const auto& [id, room] : state_->rooms) {
        if (const auto simulation = room.simulation->duel_storage_bytes()) {
            auto& peak = room.bot ? result.solo : result.pvp;
            const auto bot = room.bot ? sizeof(DuelBot) + sizeof(Client) : 0;
            peak = std::max(peak, sizeof(Room) + simulation + bot);
        }
    }
    return result;
}

} // namespace av::net
