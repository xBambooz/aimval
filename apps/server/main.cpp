#include "av/core/json.hpp"
#include "av/net/rooms.hpp"
#include "av/net/duel_bot.hpp"
#include "console.hpp"
#include "map_cache.hpp"
#include "room_profile.hpp"
#include "status.hpp"
#include "tick_profile.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <atomic>
#include <charconv>
#include <csignal>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using av::net::UdpSocket;
using av::net::UdpEndpoint;

std::atomic<bool> stopping = false;
static_assert(std::atomic<bool>::is_always_lock_free);

void stop_on_signal(int)
{
    stopping.store(true, std::memory_order_relaxed);
}

#ifdef _WIN32
BOOL WINAPI stop_on_ctrl(DWORD event)
{
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        stop_on_signal(0);
        return TRUE;
    }
    return FALSE;
}
#endif

std::uint64_t unix_seconds()
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

// Keep disk latency off the simulation thread. Bound memory if storage stalls.
class MovementLog {
    std::mutex mutex;
    std::condition_variable_any ready;
    std::deque<std::pair<std::uint64_t, std::string>> pending;
    std::atomic<unsigned> dropped = 0;
    std::jthread worker{[this](std::stop_token stop) {
        std::ofstream file;
        std::uint64_t hour = 0;
        bool failed = false;
        for (;;) {
            std::unique_lock lock(mutex);
            ready.wait(lock, stop, [&] { return !pending.empty(); });
            if (pending.empty()) return;
            auto [time, row] = std::move(pending.front());
            pending.pop_front();
            lock.unlock();
            if (!file.is_open() || hour != time / 3600 || !file) {
                hour = time / 3600;
                std::error_code error;
                std::filesystem::create_directories("movement-logs", error);
                file = std::ofstream("movement-logs/movement-" + std::to_string(hour) + ".jsonl",
                                     std::ios::app);
            }
            file << "{\"time\":" << time << ',' << std::string_view(row).substr(1) << std::endl;
            if (!file && !failed) std::cerr << "Cannot write movement logs\n";
            failed = !file;
            if (const auto count = dropped.exchange(0))
                std::cerr << "Dropped " << count << " movement log entries\n";
        }
    }};

public:
    void append(std::string row)
    {
        std::lock_guard lock(mutex);
        if (pending.size() >= 1024) {
            ++dropped;
            return;
        }
        pending.emplace_back(unix_seconds(), std::move(row));
        ready.notify_one();
    }
};

std::string hex_tag(const av::net::Tag& tag)
{
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    text.reserve(tag.size() * 2);
    for (unsigned char byte : tag) {
        text += digits[byte >> 4];
        text += digits[byte & 15];
    }
    return text;
}

void emit_arena_result(const av::net::Tag& id,
                       const std::array<av::net::Tag, av::net::roomCapacity>& sessions,
                       const av::net::DuelResult& result)
{
    auto players = nlohmann::json::array();
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        const auto& hits = result.shots[i].zoneHits;
        const bool won = result.winner == i + 1;
        const bool lost = result.winner && !won;
        const bool elimination = result.reason == av::net::DuelEnd::elimination;
        players.push_back({{"session", hex_tag(sessions[i])}, {"wins", int(won)}, {"losses", int(lost)},
                           {"draws", int(!result.winner)}, {"kills", int(elimination && won)},
                           {"deaths", int(elimination && lost)}, {"headshots", hits[0]},
                           {"hits", hits[0] + hits[1] + hits[2]}});
    }
    const nlohmann::json scene{{"sceneId", hex_tag(id)}, {"completed", true},
                               {"practice", false}, {"players", std::move(players)}};
    std::cout << "AimVal result " + scene.dump() << std::endl;
}

std::filesystem::path config_path()
{
#ifdef _WIN32
    std::array<wchar_t, 32768> path{};
    const auto length = GetModuleFileNameW(nullptr, path.data(), path.size());
    if (length == 0 || length >= path.size()) {
        throw std::runtime_error("Could not locate aimval_server");
    }
    const std::filesystem::path executable(path.data());
#else
    const auto executable = std::filesystem::read_symlink("/proc/self/exe");
#endif
    return executable.parent_path() / "aimval-server.json";
}

struct Settings {
    av::server::Config status;
    bool adminOnGamePort = false;
    std::string lobbySecret;
    std::filesystem::path collisionPath = "assets-local/server-maps";
    bool fetchCollision = true;
    std::size_t maxLoadedMaps = 6;
    std::string duelSceneUrl;
    std::optional<av::net::ArenaConfig> arena;
};

// "arena": {"map": "ascent", "weapon": "vandal", "capacity": 8}
av::net::ArenaConfig parse_arena(const nlohmann::json& json)
{
    if (!json.is_object()) throw std::runtime_error("arena must be an object");
    av::net::ArenaConfig arena;
    arena.map = json.value("map", std::string{});
    if (arena.map.empty() || arena.map.size() > 32
        || arena.map.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")
               != std::string::npos) {
        throw std::runtime_error("arena.map must name a map");
    }
    arena.weapon = json.value("weapon", std::string("vandal"));
    const bool tier = arena.weapon == "random-early" || arena.weapon == "random-mid"
        || arena.weapon == "random-end";
    if (!tier && (arena.weapon.empty() || arena.weapon.size() > 24
        || arena.weapon.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789")
               != std::string::npos)) {
        throw std::runtime_error("arena.weapon must name a loadout");
    }
    // Rooms rotates the pod when the first scene's presentation ends.
    arena.mode = arena.weapon != "vandal" ? "duels-" + arena.weapon : "duels";
    arena.forceDefaultModel = json.value("forceDefaultModel", false);
    arena.abilities = json.value("abilities", false);
    arena.allowedAgents = json.value("allowedAgents", std::vector<std::string>{});
    (void)arena.agent_mask();
    const auto capacity = json.contains("capacity") ? json.at("capacity") : nlohmann::json(arena.capacity);
    if (!capacity.is_number_integer() || capacity < 2 || capacity > av::net::maxArenaCapacity) {
        throw std::runtime_error("arena.capacity must be 2 to 64");
    }
    arena.capacity = capacity.get<std::size_t>();
    return arena;
}

std::string read_secret_file(const std::string& name)
{
    const auto path = std::filesystem::u8path(name);
    if (path.empty() || path != path.filename() || path == "." || path == "..") {
        throw std::runtime_error("lobbySecretFile must name a file in the working folder");
    }
    std::ifstream file(path, std::ios::binary);
    std::array<char, 1027> buffer{};
    file.read(buffer.data(), buffer.size());
    if (!file.eof() || file.bad()) {
        throw std::runtime_error("Could not read lobby secret file");
    }
    std::string secret(buffer.data(), static_cast<std::size_t>(file.gcount()));
    if (secret.ends_with('\n')) {
        secret.pop_back();
        if (secret.ends_with('\r')) {
            secret.pop_back();
        }
    }
    if (secret.size() < 32 || secret.size() > 1024) {
        throw std::runtime_error("Invalid lobby secret file length");
    }
    return secret;
}

Settings load_config()
{
    Settings settings;
    auto& config = settings.status;
    if (const auto* secret = std::getenv("AIMVAL_LOBBY_SECRET")) {
        settings.lobbySecret = secret;
    }
    if (const auto* upstream = std::getenv("AIMVAL_UPSTREAM"); upstream && *upstream) {
        settings.collisionPath = std::filesystem::u8path(upstream);
        settings.fetchCollision = false;
    }
    const auto path = config_path();
    if (std::filesystem::exists(path)) {
        const auto json = av::read_json(path);
        config.name = json.value("name", config.name);
        settings.adminOnGamePort = json.value("adminOnGamePort", false);
        // Installed servers follow the dashboard feed unless the config opts out or names a mirror.
        settings.duelSceneUrl = json.value("duelSceneUrl",
            std::string("https://bambooz.dev/aimval/duel-scenes"));
        if (!settings.duelSceneUrl.empty()) {
            if (!settings.duelSceneUrl.starts_with("https://")
                || settings.duelSceneUrl.find_first_of("?#\r\n") != std::string::npos) {
                throw std::runtime_error("duelSceneUrl must name an HTTPS directory");
            }
            if (settings.duelSceneUrl.ends_with('/')) settings.duelSceneUrl.pop_back();
        }
        if (json.contains("collisionPath")) {
            settings.collisionPath = std::filesystem::u8path(
                json.at("collisionPath").get<std::string>());
            if (settings.collisionPath.empty()) {
                throw std::runtime_error("collisionPath must name a directory");
            }
            settings.fetchCollision = true;
        }
        if (json.contains("lobbySecretFile")) {
            settings.lobbySecret = read_secret_file(json.at("lobbySecretFile").get<std::string>());
        }
        if (json.contains("maxRooms")) {
            const auto& rooms = json.at("maxRooms");
            if (!rooms.is_number_integer() || rooms < 1 || rooms > 1024) {
                throw std::runtime_error("maxRooms must be an integer from 1 to 1024");
            }
            config.maxRooms = rooms.get<int>();
        }
        if (json.contains("arena")) settings.arena = parse_arena(json.at("arena"));
        if (json.contains("maxLoadedMaps")) {
            const auto& maps = json.at("maxLoadedMaps");
            if (!maps.is_number_integer() || maps < 1 || maps > 10) {
                throw std::runtime_error("maxLoadedMaps must be an integer from 1 to 10");
            }
            settings.maxLoadedMaps = maps.get<std::size_t>();
        }
        if (config.name.empty() || config.name.size() > 80) {
            throw std::runtime_error("name must contain 1 to 80 UTF-8 bytes");
        }
    }
    return settings;
}

std::uint16_t parse_port(std::string_view input, bool allow_zero = false)
{
    unsigned int value = 0;
    const auto* end = input.data() + input.size();
    const auto result = std::from_chars(input.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || (!allow_zero && value == 0)
        || value > 65535) {
        throw std::runtime_error("Expected a UDP port from 1 to 65535");
    }
    return static_cast<std::uint16_t>(value);
}

int query(std::string_view target)
{
    const auto colon = target.find(':');
    if (colon == std::string_view::npos || colon == 0) {
        throw std::runtime_error("Expected --query <host:port> with an IPv4 host");
    }
    const std::string host(target.substr(0, colon));
    const auto endpoint = UdpSocket::resolve(host.c_str(), parse_port(target.substr(colon + 1)));
    const UdpSocket socket;
    const auto deadline = Clock::now() + 3s;
    if (!socket.send(endpoint, av::server::statusQuery)) {
        throw std::runtime_error("Could not send UDP status query");
    }
    std::array<char, av::net::maxDatagram> buffer{};
    av::net::UdpEndpoint sender{};
    while (Clock::now() < deadline) {
        const auto reply = socket.receive(buffer, sender);
        if (reply && sender == endpoint) {
            std::cout << *reply << '\n';
            return 0;
        }
        std::this_thread::sleep_for(1ms);
    }
    std::cerr << "AimVal status query timed out after 3 seconds\n";
    return 1;
}

int serve(std::uint16_t port, bool loopback, bool profileRoomTicks, bool profileTickPhases,
          bool draftDuels)
{
#ifdef _WIN32
    if (!SetConsoleCtrlHandler(stop_on_ctrl, TRUE)) {
        throw std::runtime_error("Could not install Windows console control handler");
    }
#endif
    if (std::signal(SIGINT, stop_on_signal) == SIG_ERR
        || std::signal(SIGTERM, stop_on_signal) == SIG_ERR) {
        throw std::runtime_error("Could not install signal handlers");
    }

    auto settings = load_config();
    const bool roomsEnabled = !settings.lobbySecret.empty();
    av::server::MapCache maps(settings.collisionPath, settings.fetchCollision,
                              settings.maxLoadedMaps, draftDuels, std::move(settings.duelSceneUrl));
    if (roomsEnabled) {
        try {
            maps.preload_rules();
        } catch (const std::exception& error) {
            // Keep status queries available and retry when a room is requested.
            std::cerr << "Duel rules preload deferred: " << error.what() << '\n';
        }
    }
    std::ofstream history;
    bool historyError = false;
    MovementLog movement;
    av::net::Rooms rooms(settings.status.maxRooms, std::move(settings.lobbySecret),
        [&](std::string_view map, std::string_view mode) { return maps.create(map, mode); },
        av::net::RewindMode::enabled, [](std::string_view rank) {
            try {
                auto profile = av::net::BotProfile::load("data/duels/bot-ranks.json", rank);
                return std::make_unique<av::net::DuelBot>(profile, std::random_device{}());
            } catch (const std::exception& error) {
                std::cerr << "Solo bot load failed: " << error.what() << '\n';
                return std::unique_ptr<av::net::DuelBot>{};
            }
        }, [&](const av::net::Tag& room, std::string_view map, std::string_view setup,
               const av::net::DuelState& state) {
            if (historyError) return;
            if (!history.is_open()) history.open("duel-history.jsonl", std::ios::app);
            const auto& result = state.result;
            constexpr std::array reasons{"timeout", "elimination", "skipped", "abandoned"};
            const nlohmann::json entry{{"room", hex_tag(room)}, {"map", map}, {"setup", setup},
                {"round", result.round}, {"mapGeneration", result.mapGeneration},
                {"winner", result.winner}, {"score", state.score},
                {"reason", reasons[static_cast<std::size_t>(result.reason)]},
                {"outcome", reasons[static_cast<std::size_t>(result.reason)]},
                {"damageHundredths", result.damage}, {"durationTicks", result.duration},
                {"reactionTicks", result.reaction},
                {"firstShotFired", {result.shots[0].fired, result.shots[1].fired}},
                {"firstShotHit", {result.shots[0].hit, result.shots[1].hit}},
                {"counterStrafe", {result.shots[0].counterStrafe, result.shots[1].counterStrafe}},
                {"hitsByZone", {result.shots[0].zoneHits, result.shots[1].zoneHits}}};
            history << entry.dump() << std::endl;
            if (!history) {
                historyError = true;
                std::cerr << "Could not append duel-history.jsonl\n";
            }
        }, [&](std::string_view map) { return maps.refresh_scenes(map); },
        [&](const av::net::Tag& room, std::string_view map, const av::net::DuelFlag& flag) {
            constexpr std::array reasons{"stuckSpawn", "seenAtSpawn", "unfairAngle", "other"};
            const auto roomId = hex_tag(room);
            const auto flagId = roomId + "-" + std::to_string(flag.mapGeneration) +
                "-" + std::to_string(flag.round) + "-" + std::to_string(flag.seat);
            const nlohmann::json entry{{"id", flagId}, {"time", unix_seconds()}, {"room", roomId},
                {"map", map}, {"scene", flag.scene}, {"round", flag.round},
                {"mapGeneration", flag.mapGeneration},
                {"seat", flag.seat}, {"reason", reasons[static_cast<std::size_t>(flag.reason)]},
                {"tick", flag.tick}};
            const std::filesystem::path outbox = "duel-flag-outbox";
            const auto pending = outbox / (flagId + ".json");
            const auto temporary = outbox / (flagId + ".tmp");
            std::error_code error;
            std::filesystem::create_directories(outbox, error);
            if (error) return false;
            const auto payload = entry.dump();
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file << payload << '\n';
            file.close();
            if (file) std::filesystem::rename(temporary, pending, error);
            if (!file || error) {
                std::cerr << "Could not queue Duel scene flag\n";
                std::filesystem::remove(temporary, error);
                return false;
            }
            std::ofstream("duel-flags.jsonl", std::ios::app) << payload << '\n';
            return true;
        });
    rooms.set_movement_log([&](std::string row) { movement.append(std::move(row)); });
    if (settings.arena) {
        if (!roomsEnabled) throw std::runtime_error("The arena needs a lobby secret");
        maps.prepare_arena(*settings.arena);
        settings.arena->completed = emit_arena_result;
        rooms.enable_arena(*settings.arena);
        std::cout << "AimVal arena ready on " << settings.arena->map << " for up to "
                  << settings.arena->capacity << " players" << std::endl;
    }
    UdpSocket socket;
    socket.bind(port, loopback);
    std::optional<UdpSocket> admin;
    if (roomsEnabled && !settings.adminOnGamePort) {
        const auto* host = std::getenv("AIMVAL_ADMIN_BIND");
        const auto* adminPort = std::getenv("AIMVAL_ADMIN_PORT");
        admin.emplace();
        admin->bind(UdpSocket::resolve(host && *host ? host : "127.0.0.1",
            parse_port(adminPort ? adminPort : (port == 0 ? "0" : "7001"), true)));
        std::cout << "AimVal room admin ready on UDP port " << admin->port() << std::endl;
    }
    std::cout << "AimVal server ready on UDP port " << socket.port() << std::endl;

    const auto epoch = Clock::now();
    av::server::TickScheduler<Clock> schedule(epoch);
    auto nextReport = epoch + 60s;
    const auto status = [&] {
        const auto rejected = maps.rejected_scenes();
        return av::server::status_json(settings.status, AV_SERVER_VERSION, AV_SERVER_COMMIT,
                                       schedule.tick(),
                                       std::chrono::duration_cast<std::chrono::seconds>(
                                           Clock::now() - epoch), rooms.room_count(),
                                       rejected).dump();
    };
    av::server::Console console;
    av::server::RoomProfile roomProfile;
    av::server::TickPhaseProfile tickProfile(profileTickPhases);
    av::server::StatusCache statusCache;
    constexpr auto adminTimeBudget = 2ms;
    const auto phaseNow = [&] {
        return tickProfile.enabled() ? Clock::now() : Clock::time_point{};
    };
    while (!stopping.load(std::memory_order_relaxed)) {
        const auto deadline = schedule.deadline();
        std::this_thread::sleep_until(deadline - 150us);
        while (Clock::now() < deadline) {
        }

        const auto started = Clock::now();
        const auto tick = schedule.tick();
        auto phaseStart = started;
        if (tick % 8 == 0) {
            for (const auto& line : console.read_lines()) {
                if (line == "stop") {
                    roomProfile.report();
                    tickProfile.report(std::cout);
                    return 0;
                }
                if (line == "status") {
                    std::cout << statusCache.get(tick, status) << std::endl;
                } else if (line == "help") {
                    std::cout << "Commands: status, stop, help" << std::endl;
                } else {
                    std::cout << "Unknown command. Type help." << std::endl;
                }
            }
        }
        auto phaseEnd = phaseNow();
        tickProfile.record(av::server::TickPhase::console, phaseEnd - phaseStart);
        const auto unixSeconds = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const av::net::SendPacket gameSend = [&](UdpEndpoint to, std::string_view packet) {
            static_cast<void>(socket.send(to, packet));
        };
        const av::net::SendBatch gameBatch = [&](std::span<const av::net::Datagram> packets) {
            socket.send(packets);
        };
        const int budget = static_cast<int>(std::max<std::size_t>(256, rooms.peer_count() * 2 + 64));
        int adminBudget = 16;
        phaseStart = phaseEnd;
        av::server::receive_datagrams(socket, budget, [&](UdpEndpoint from,
                                                          std::string_view packet) {
            av::net::Reader reader(packet);
            const auto kind = av::net::read_kind(reader);
            if (av::net::is_admin_request(kind)) {
                if (settings.adminOnGamePort && adminBudget > 0) {
                    --adminBudget;
                    rooms.admin(from, packet, tick, gameSend);
                }
            } else if (!av::server::respond_to_status(socket, from, packet,
                           [&]() -> const std::string& { return statusCache.get(tick, status); })) {
                rooms.receive(from, packet, tick, static_cast<std::uint64_t>(unixSeconds),
                              gameSend);
            }
        });
        phaseEnd = phaseNow();
        tickProfile.record(av::server::TickPhase::gameNet, phaseEnd - phaseStart);
        phaseStart = phaseEnd;
        if (admin) {
            const av::net::SendPacket adminSend = [&](UdpEndpoint to, std::string_view packet) {
                static_cast<void>(admin->send(to, packet));
            };
            av::server::receive_datagrams_budgeted(*admin, 16,
                [&] { return (Clock::now() - started) < adminTimeBudget; },
                [&](UdpEndpoint from, std::string_view packet) {
                    rooms.admin(from, packet, tick, adminSend);
                });
        }
        phaseEnd = phaseNow();
        tickProfile.record(av::server::TickPhase::admin, phaseEnd - phaseStart);
        phaseStart = phaseEnd;
        maps.poll_scenes();
        phaseEnd = phaseNow();
        tickProfile.record(av::server::TickPhase::mapPoll, phaseEnd - phaseStart);
        phaseStart = phaseEnd;
        if (profileRoomTicks && rooms.peer_count() > 0) {
            const auto start = av::server::RoomProfile::sample();
            const auto active = rooms.step(tick, gameSend, gameBatch);
            roomProfile.record(start, active);
            roomProfile.record_storage(rooms.duel_storage());
        } else {
            rooms.step(tick, gameSend, gameBatch);
        }
        phaseEnd = phaseNow();
        tickProfile.record(av::server::TickPhase::roomStep, phaseEnd - phaseStart);
        phaseStart = phaseEnd;
        const auto finished = tickProfile.enabled() ? phaseEnd : Clock::now();
        schedule.finish(started, finished);
        if (finished >= nextReport) {
            const auto health = schedule.take_health();
            const auto total = std::chrono::duration<double, std::milli>(health.total).count();
            const auto max = std::chrono::duration<double, std::milli>(health.maximum).count();
            std::cout << std::fixed << std::setprecision(3)
                      << "Tick health: average " << total / health.ticks
                      << " ms, max " << max << " ms, late " << health.late
                      << " of " << health.ticks << std::endl;
            nextReport += 60s;
        }
        if (tickProfile.enabled()) {
            const auto reportEnd = Clock::now();
            tickProfile.record(av::server::TickPhase::report, reportEnd - phaseStart);
            tickProfile.finish_tick(reportEnd - started, finished > schedule.deadline());
        }
    }
    roomProfile.report();
    tickProfile.report(std::cout);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--query") {
            return query(argv[2]);
        }

        std::string_view port;
        bool loopback = false;
        bool profileRoomTicks = false;
        const char* profileTicksEnv = std::getenv("AIMVAL_PROFILE_TICKS");
        bool profileTickPhases = profileTicksEnv && std::string_view(profileTicksEnv) == "1";
        bool draftDuels = false;
        for (int i = 1; i < argc; ++i) {
            const std::string_view option(argv[i]);
            if (option == "--port" && i + 1 < argc) {
                port = argv[++i];
            } else if (option == "--loopback") {
                loopback = true;
            } else if (option == "--profile-room-ticks") {
                profileRoomTicks = true;
            } else if (option == "--profile-tick-phases") {
                profileTickPhases = true;
            } else if (option == "--dev-duel-drafts") {
                draftDuels = true;
            } else {
                throw std::runtime_error(
                    "Usage: aimval_server [--port PORT] [--loopback] [--profile-room-ticks]"
                    " [--profile-tick-phases] [--dev-duel-drafts]"
                    " | --query HOST:PORT");
            }
        }
        if (port.data() == nullptr) {
            const char* env = std::getenv("SERVER_PORT");
            port = env && *env ? env : "7000";
        }
        return serve(parse_port(port, loopback), loopback, profileRoomTicks, profileTickPhases,
                     draftDuels);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
