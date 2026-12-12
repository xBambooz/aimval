#pragma once

// Discord Rich Presence over the local IPC pipe (\\.\pipe\discord-ipc-0 to 9), no SDK.
// Frame format: u32 opcode, u32 payload size (both little endian), then a JSON payload.
// Opcodes: 0 handshake, 1 frame, 2 close, 3 ping, 4 pong.

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace aimval::discord {

// The public Application ID of the AimVal app in the Discord developer portal.
inline constexpr std::string_view default_application_id = "1580635420859826340";
inline constexpr std::string_view large_image_key = "logo";
// Clickable button other people see on the activity.
inline constexpr std::string_view site_url = "https://bambooz.dev/aimval";

enum class Opcode : std::uint32_t { handshake = 0, frame = 1, close = 2, ping = 3, pong = 4 };

struct Activity {
    std::string details;
    std::string state;
    std::int64_t start{}; // Unix seconds, 0 for none.
    bool operator==(const Activity&) const = default;
};

// Where the player is, as the frame loop knows it.
struct Place {
    enum class Kind { menu, drill, duel, arena, other } kind{Kind::menu};
    std::string name; // Drill name or map id.
    std::string opponent; // Duel opponent, empty when unknown.
    std::optional<std::pair<std::uint32_t, std::uint32_t>> score; // Own, other.
    bool waiting = false; // Duel lobby before the first round.
};

[[nodiscard]] std::string encode_frame(Opcode opcode, std::string_view payload);
[[nodiscard]] std::string handshake_payload(std::string_view application_id);
[[nodiscard]] std::string activity_payload(std::uint32_t pid, std::string_view nonce,
                                           const std::optional<Activity>& activity);
[[nodiscard]] Activity describe(const Place& place, std::int64_t start);
// Reads one frame from the front of data; returns the bytes it used, 0 when incomplete.
[[nodiscard]] std::size_t decode_frame(std::string_view data, Opcode& opcode, std::string& payload);

// Background connection. set() is cheap and never blocks; every failure stays silent.
class Presence {
public:
    explicit Presence(std::string application_id);
    ~Presence();
    Presence(const Presence&) = delete;
    Presence& operator=(const Presence&) = delete;
    void set(std::optional<Activity> activity);

private:
    void run();
    std::string application_id_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<Activity> wanted_;
    bool stop_ = false;
    bool dirty_ = false;
    std::thread thread_;
};

} // namespace aimval::discord
