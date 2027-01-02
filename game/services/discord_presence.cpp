#include "discord_presence.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#ifndef _WIN32
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <filesystem>
#endif

namespace aimval::discord {

namespace {

void put_u32(std::string& out, std::uint32_t value)
{
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
}

std::uint32_t get_u32(const char* bytes)
{
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << (8 * i);
    return value;
}

bool log_enabled()
{
    static const bool enabled = std::getenv("AIMVAL_DISCORD_LOG") != nullptr;
    return enabled;
}

std::string title_case(std::string_view id)
{
    std::string out(id);
    if (!out.empty()) out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

#ifdef _WIN32
bool write_all(HANDLE pipe, const std::string& bytes)
{
    DWORD written = 0;
    return WriteFile(pipe, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
           written == bytes.size();
}

bool bytes_ready(HANDLE pipe, DWORD& available)
{
    return PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr);
}

bool read_some(HANDLE pipe, char* out, DWORD size, DWORD& read)
{
    return ReadFile(pipe, out, size, &read, nullptr);
}
#else
// The same protocol runs over a Unix socket here.
int socket_of(HANDLE pipe) { return static_cast<int>(reinterpret_cast<std::intptr_t>(pipe)) - 1; }

bool write_all(HANDLE pipe, const std::string& bytes)
{
    for (std::size_t sent = 0; sent < bytes.size();) {
        const auto count = send(socket_of(pipe), bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
        if (count <= 0) return false;
        sent += static_cast<std::size_t>(count);
    }
    return true;
}

bool bytes_ready(HANDLE pipe, DWORD& available)
{
    pollfd state{socket_of(pipe), POLLIN, 0};
    if (poll(&state, 1, 0) < 0) return false;
    int count = 0;
    if (ioctl(state.fd, FIONREAD, &count) < 0) return false;
    available = static_cast<DWORD>(count);
    return count > 0 || !(state.revents & (POLLIN | POLLHUP | POLLERR));
}

bool read_some(HANDLE pipe, char* out, DWORD size, DWORD& read)
{
    const auto count = recv(socket_of(pipe), out, size, MSG_DONTWAIT);
    read = count > 0 ? static_cast<DWORD>(count) : 0;
    return count > 0;
}
#endif

// Waits up to timeout_ms for one frame. Returns false when the pipe is broken.
bool read_frame(HANDLE pipe, int timeout_ms, Opcode& opcode, std::string& payload, bool& got)
{
    got = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::string data;
    for (;;) {
        DWORD available = 0;
        if (!bytes_ready(pipe, available)) return false;
        if (available) {
            char chunk[4096];
            DWORD read = 0;
            if (!read_some(pipe, chunk, sizeof chunk, read)) return false;
            data.append(chunk, read);
            if (decode_frame(data, opcode, payload)) {
                got = true;
                return true;
            }
            continue;
        }
        if (std::chrono::steady_clock::now() >= deadline) return true;
        Sleep(10);
    }
}

#ifdef _WIN32
HANDLE connect_pipe()
{
    for (int i = 0; i < 10; ++i) {
        const std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
        const HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) return pipe;
    }
    return INVALID_HANDLE_VALUE;
}
#else
HANDLE connect_pipe()
{
    namespace fs = std::filesystem;
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    const fs::path base = runtime && *runtime ? runtime : "/tmp";
    // Discord itself, then its Flatpak and Snap builds, then Vesktop's Flatpak.
    for (const char* folder : {"", "app/com.discordapp.Discord", "snap.discord",
                               ".flatpak/dev.vencord.Vesktop/xdg-run"}) {
        for (int i = 0; i < 10; ++i) {
            const auto path = (base / folder / ("discord-ipc-" + std::to_string(i))).string();
            sockaddr_un address{};
            if (path.size() >= sizeof(address.sun_path) || access(path.c_str(), F_OK) != 0) continue;
            address.sun_family = AF_UNIX;
            path.copy(address.sun_path, path.size());
            const int client = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (client < 0) return INVALID_HANDLE_VALUE;
            if (connect(client, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
                return reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(client) + 1);
            close(client);
        }
    }
    return INVALID_HANDLE_VALUE;
}
#endif

} // namespace

std::string encode_frame(Opcode opcode, std::string_view payload)
{
    std::string out;
    out.reserve(8 + payload.size());
    put_u32(out, static_cast<std::uint32_t>(opcode));
    put_u32(out, static_cast<std::uint32_t>(payload.size()));
    out.append(payload);
    return out;
}

std::size_t decode_frame(std::string_view data, Opcode& opcode, std::string& payload)
{
    if (data.size() < 8) return 0;
    const std::uint32_t size = get_u32(data.data() + 4);
    if (size > (1u << 20)) return data.size(); // Garbage: drop what we have.
    if (data.size() < 8 + size) return 0;
    opcode = static_cast<Opcode>(get_u32(data.data()));
    payload.assign(data.substr(8, size));
    return 8 + size;
}

std::string handshake_payload(std::string_view application_id)
{
    return nlohmann::json{{"v", 1}, {"client_id", std::string(application_id)}}.dump();
}

std::string activity_payload(std::uint32_t pid, std::string_view nonce, const std::optional<Activity>& activity)
{
    nlohmann::json args{{"pid", pid}};
    if (activity) {
        nlohmann::json body = nlohmann::json::object();
        if (!activity->details.empty()) body["details"] = activity->details;
        if (!activity->state.empty()) body["state"] = activity->state;
        if (activity->start > 0) body["timestamps"] = {{"start", activity->start}};
        body["assets"] = {{"large_image", std::string(large_image_key)}, {"large_text", "AimVal"}};
        body["buttons"] = nlohmann::json::array({{{"label", "Try AIMVAL"}, {"url", std::string(site_url)}}});
        args["activity"] = std::move(body);
    }
    return nlohmann::json{{"cmd", "SET_ACTIVITY"}, {"args", std::move(args)}, {"nonce", std::string(nonce)}}.dump();
}

Activity describe(const Place& place, std::int64_t start)
{
    Activity activity;
    activity.start = start;
    switch (place.kind) {
    case Place::Kind::menu: activity.details = "Main menu"; break;
    case Place::Kind::drill: activity.details = place.name.empty() ? "Training" : "Drill: " + place.name; break;
    case Place::Kind::duel: activity.details = place.name.empty() ? "Duel" : "Duel on " + title_case(place.name); break;
    case Place::Kind::arena: activity.details = place.name.empty() ? "Arena" : "Arena on " + title_case(place.name); break;
    case Place::Kind::other: activity.details = "Playing"; break;
    }
    if (place.kind == Place::Kind::duel) {
        if (place.waiting) {
            activity.state = "Waiting for opponent";
        } else if (place.score) {
            activity.state = std::to_string(place.score->first) + " - " + std::to_string(place.score->second);
            if (!place.opponent.empty()) activity.state += " vs " + place.opponent;
        } else if (!place.opponent.empty()) {
            activity.state = "vs " + place.opponent;
        }
        if (activity.state.size() > 128) activity.state.resize(128);
    }
    return activity;
}

Presence::Presence(std::string application_id)
    : application_id_(std::move(application_id))
{
    if (application_id_.empty()) return;
    thread_ = std::thread([this] { run(); });
}

Presence::~Presence()
{
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
        wanted_.reset();
        dirty_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Presence::set(std::optional<Activity> activity)
{
    {
        const std::lock_guard lock(mutex_);
        if (wanted_ == activity) return;
        wanted_ = std::move(activity);
        dirty_ = true;
    }
    wake_.notify_all();
}

void Presence::run()
{
    HANDLE pipe = INVALID_HANDLE_VALUE;
    unsigned nonce = 0;
    const auto close_pipe = [&] {
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
    };
    const auto log = [](const char* what, const std::string& text) {
        if (log_enabled()) std::fprintf(stderr, "discord %s %s\n", what, text.c_str());
    };
    for (;;) {
        std::optional<Activity> wanted;
        bool stopping = false;
        {
            std::unique_lock lock(mutex_);
            // Without Discord running, look again every few seconds; with it, wait for a change.
            const auto wait = pipe == INVALID_HANDLE_VALUE ? std::chrono::seconds(5) : std::chrono::seconds(30);
            wake_.wait_for(lock, wait, [&] { return dirty_ || stop_; });
            stopping = stop_;
            if (!dirty_ && pipe != INVALID_HANDLE_VALUE) continue;
            wanted = wanted_;
            if (!wanted && pipe == INVALID_HANDLE_VALUE) {
                dirty_ = false;
                if (stopping) return;
                continue;
            }
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = connect_pipe();
            if (pipe != INVALID_HANDLE_VALUE) {
                Opcode opcode{};
                std::string reply;
                bool got = false;
                if (!write_all(pipe, encode_frame(Opcode::handshake, handshake_payload(application_id_))) ||
                    !read_frame(pipe, 2000, opcode, reply, got) || !got) {
                    log("handshake failed", "");
                    close_pipe();
                } else {
                    log("handshake reply", reply);
                }
            }
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            // Discord is not running: stay quiet and look again in a few seconds.
            if (stopping) return;
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::seconds(5), [&] { return stop_; });
            if (stop_) return;
            continue;
        }
        {
            const auto payload = activity_payload(GetCurrentProcessId(), std::to_string(++nonce), wanted);
            Opcode opcode{};
            std::string reply;
            bool got = false;
            if (!write_all(pipe, encode_frame(Opcode::frame, payload)) ||
                !read_frame(pipe, 2000, opcode, reply, got)) {
                log("send failed", "");
                close_pipe();
                continue; // dirty_ stays set, so the next wake retries.
            }
            log("set_activity", payload);
            if (got) log("reply", reply);
        }
        {
            const std::lock_guard lock(mutex_);
            dirty_ = wanted != wanted_;
        }
        if (stopping) break;
    }
    close_pipe();
}

} // namespace aimval::discord
