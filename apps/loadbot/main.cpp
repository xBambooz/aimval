// Load generator for dedicated server capacity tests: many real protocol clients in one process,
// each on its own UDP socket and driven by the Duel bot, reporting delivery health every 10 s.
// Usage: aimval_loadbot --host H --port P --tokens FILE [--threads N] [--seconds S] [--rank R]
// FILE holds one "<hex room token> <map>" line per client; two lines per room fill both seats.
#include "av/core/json.hpp"
#include "av/net/duel_bot.hpp"
#include "av/net/map_assets.hpp"
#include "../server/tick_scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace av;
using namespace av::net;
using Clock = std::chrono::steady_clock;

struct Stats {
    std::atomic<bool> joined = false, timedOut = false, complete = false;
    std::atomic<std::uint64_t> snapshots = 0, sentBytes = 0, receivedBytes = 0, rounds = 0;
    std::atomic<Tick> maxGap = 0; // Longest local tick span without a snapshot, per report window.
    std::atomic<int> rttMicro = -1, lossPermille = -1;
};

struct Bot {
    RoomToken token;
    std::string map;
    std::unique_ptr<Client> client;
    std::unique_ptr<DuelBot> ai;
    std::unique_ptr<UdpSocket> socket;
    std::shared_ptr<const MovementMap> collision;
    Stats stats;
    Tick lastSnapshot = 0;
    std::uint64_t seenSnapshots = 0;
    std::uint32_t resultRound = 0;
};

RoomToken parse_token(std::string_view hex)
{
    std::array<char, 56> raw{};
    if (hex.size() != raw.size() * 2) throw std::runtime_error("Invalid room token length");
    for (std::size_t i = 0; i < raw.size(); ++i) {
        unsigned byte = 0;
        const auto* begin = hex.data() + 2 * i;
        const auto result = std::from_chars(begin, begin + 2, byte, 16);
        if (result.ec != std::errc{} || result.ptr != begin + 2) {
            throw std::runtime_error("Invalid room token encoding");
        }
        raw[i] = static_cast<char>(byte);
    }
    Reader reader({raw.data(), raw.size()});
    return *read_token(reader);
}

std::shared_ptr<const MovementMap> load_map(const std::string& name)
{
    const auto assets = map_assets(name);
    if (!assets) return nullptr;
    const char* upstream = std::getenv("AIMVAL_UPSTREAM");
    for (const std::filesystem::path root : {
             upstream && *upstream ? std::filesystem::u8path(upstream) : std::filesystem::path{},
             std::filesystem::path(".upstream/open-aim"),
             std::filesystem::path("assets-local/server-maps")}) {
        if (root.empty() || !std::filesystem::is_directory(root)) continue;
        try {
            return std::make_shared<const MovementMap>(load_movement_map(root, *assets, true));
        } catch (...) {
        }
    }
    std::cerr << "Warning: no collision for " << name << "; bots aim without occlusion\n";
    return nullptr;
}

void run_bot_tick(Bot& bot, UdpEndpoint server, Tick now)
{
    auto& client = *bot.client;
    std::array<char, maxDatagram> buffer;
    UdpEndpoint sender{};
    for (int i = 0; i < 64; ++i) {
        const auto packet = bot.socket->receive(buffer, sender);
        if (!packet) break;
        if (sender != server) continue;
        bot.stats.receivedBytes.fetch_add(packet->size(), std::memory_order_relaxed);
        client.receive(*packet, now);
    }
    const auto count = client.snapshot_count();
    if (count != bot.seenSnapshots) {
        if (!bot.stats.joined.load(std::memory_order_relaxed)) bot.stats.joined = true;
        bot.stats.snapshots.fetch_add(count - bot.seenSnapshots, std::memory_order_relaxed);
        bot.seenSnapshots = count;
        bot.lastSnapshot = now;
    } else if (bot.seenSnapshots > 0) {
        const auto gap = now - bot.lastSnapshot;
        if (gap > bot.stats.maxGap.load(std::memory_order_relaxed)) bot.stats.maxGap = gap;
    }
    if (const auto& duel = client.latest().duel) {
        if (duel->phase == DuelPhase::loading) client.map_ready(duel->loadId);
        if (duel->result.round > bot.resultRound) {
            bot.resultRound = duel->result.round;
            bot.stats.rounds.fetch_add(1, std::memory_order_relaxed);
        }
        if (duel->phase == DuelPhase::complete) bot.stats.complete = true;
    }
    const auto& net = client.network_stats();
    if (net.rttMs) bot.stats.rttMicro = static_cast<int>(*net.rttMs * 1000);
    if (net.packetLossPercent) bot.stats.lossPermille = static_cast<int>(*net.packetLossPercent * 10);
    const auto* map = bot.collision.get();
    const auto packet = client.step(now, bot.ai->input(client, now, map ? &map->projectiles : nullptr,
                                                        map ? &map->collision : nullptr));
    if (!packet.empty() && bot.socket->send(server, packet)) {
        bot.stats.sentBytes.fetch_add(packet.size(), std::memory_order_relaxed);
    }
    if (client.status() == Client::Status::timedOut) bot.stats.timedOut = true;
}

double percentile(std::vector<double> values, double fraction)
{
    if (values.empty()) return -1;
    const auto index = static_cast<std::size_t>(fraction * (values.size() - 1) + 0.5);
    std::nth_element(values.begin(), values.begin() + index, values.end());
    return values[index];
}

} // namespace

int main(int argc, char** argv)
{
    try {
        std::string host, tokensPath, rank = "gold";
        std::uint16_t port = 0;
        unsigned threads = 4;
        int seconds = 120;
        for (int i = 1; i + 1 < argc; i += 2) {
            const std::string_view option(argv[i]);
            const std::string value(argv[i + 1]);
            if (option == "--host") host = value;
            else if (option == "--port") port = static_cast<std::uint16_t>(std::stoi(value));
            else if (option == "--tokens") tokensPath = value;
            else if (option == "--threads") threads = static_cast<unsigned>(std::stoi(value));
            else if (option == "--seconds") seconds = std::stoi(value);
            else if (option == "--rank") rank = value;
            else throw std::runtime_error("Unknown option " + std::string(option));
        }
        if (host.empty() || port == 0 || tokensPath.empty() || threads == 0 || seconds < 1) {
            throw std::runtime_error("Usage: aimval_loadbot --host H --port P --tokens FILE"
                                     " [--threads N] [--seconds S] [--rank R]");
        }
        const auto profile = BotProfile::load("data/duels/bot-ranks.json", rank);
        std::vector<std::unique_ptr<Bot>> bots;
        std::map<std::string, std::shared_ptr<const MovementMap>> maps;
        std::ifstream file(tokensPath);
        std::string tokenHex, mapName;
        while (file >> tokenHex >> mapName) {
            auto bot = std::make_unique<Bot>();
            bot->token = parse_token(tokenHex);
            if (!maps.contains(mapName)) maps[mapName] = load_map(mapName);
            bot->collision = maps[mapName];
            bot->map = mapName;
            bots.push_back(std::move(bot));
        }
        if (bots.empty()) throw std::runtime_error("No tokens in " + tokensPath);
        const auto server = UdpSocket::resolve(host.c_str(), port);
        std::uint32_t seed = 1;
        for (auto& bot : bots) {
            bot->client = std::make_unique<Client>(bot->token,
                [](PlayerState state, const sim::PlayerInput&) { return state; });
            bot->ai = std::make_unique<DuelBot>(profile, seed++);
            bot->socket = std::make_unique<UdpSocket>();
            bot->socket->bind(0);
        }

        std::atomic<bool> stop = false;
        std::atomic<std::uint64_t> generatorTicks = 0, generatorLate = 0;
        const auto epoch = Clock::now();
        std::vector<std::jthread> workers;
        threads = std::min<unsigned>(threads, static_cast<unsigned>(bots.size()));
        for (unsigned t = 0; t < threads; ++t) {
            workers.emplace_back([&, t] {
                av::server::TickScheduler<Clock> schedule(epoch);
                while (!stop.load(std::memory_order_relaxed)) {
                    std::this_thread::sleep_until(schedule.deadline());
                    const auto started = Clock::now();
                    const auto now = schedule.tick();
                    // Stagger joins by one client per tick so the server sees a ramp, not one burst.
                    for (std::size_t i = t; i < bots.size() && i <= now; i += threads) {
                        run_bot_tick(*bots[i], server, now);
                    }
                    const auto finished = Clock::now();
                    schedule.finish(started, finished);
                    generatorTicks.fetch_add(1, std::memory_order_relaxed);
                    if (finished > schedule.deadline()) generatorLate.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }

        std::uint64_t previousSnapshots = 0, previousSent = 0, previousReceived = 0;
        for (int elapsed = 10; elapsed <= seconds; elapsed += 10) {
            std::this_thread::sleep_until(epoch + std::chrono::seconds(elapsed));
            std::size_t joined = 0, timedOut = 0, complete = 0;
            std::uint64_t snapshots = 0, sent = 0, received = 0, rounds = 0;
            std::vector<double> rtt, loss, gaps;
            for (auto& bot : bots) {
                auto& s = bot->stats;
                joined += s.joined;
                timedOut += s.timedOut;
                complete += s.complete;
                snapshots += s.snapshots;
                sent += s.sentBytes;
                received += s.receivedBytes;
                rounds += s.rounds;
                if (s.joined) gaps.push_back(static_cast<double>(s.maxGap.exchange(0)));
                if (const int r = s.rttMicro; r >= 0) rtt.push_back(r / 1000.0);
                if (const int l = s.lossPermille; l >= 0) loss.push_back(l / 10.0);
            }
            const double window = 10.0;
            const auto ticks = generatorTicks.exchange(0), late = generatorLate.exchange(0);
            const nlohmann::json line{
                {"elapsed", elapsed}, {"clients", bots.size()}, {"joined", joined},
                {"timedOut", timedOut}, {"complete", complete}, {"roundsSeen", rounds},
                {"snapshotsPerClientSecond", joined ? (snapshots - previousSnapshots) / window / joined : 0},
                {"upKbps", (sent - previousSent) * 8 / window / 1000},
                {"downKbps", (received - previousReceived) * 8 / window / 1000},
                {"rttMs", {{"p50", percentile(rtt, 0.5)}, {"p95", percentile(rtt, 0.95)},
                           {"max", percentile(rtt, 1)}}},
                {"lossPercent", {{"p50", percentile(loss, 0.5)}, {"max", percentile(loss, 1)}}},
                {"snapshotGapTicks", {{"p50", percentile(gaps, 0.5)}, {"p99", percentile(gaps, 0.99)},
                                      {"max", percentile(gaps, 1)}}},
                {"generatorLatePercent", ticks ? 100.0 * late / ticks : 0}};
            std::cout << line.dump() << std::endl;
            previousSnapshots = snapshots;
            previousSent = sent;
            previousReceived = received;
        }
        stop = true;
        workers.clear();
        for (auto& bot : bots) {
            const auto leave = bot->client->leave();
            for (int i = 0; i < 3; ++i) static_cast<void>(bot->socket->send(server, leave));
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
