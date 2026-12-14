#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace aimval::quick_host {

inline constexpr std::uint32_t quickHostProtocolVersion = 1;
inline constexpr std::size_t maxIpcFrameBytes = 64 * 1024;
inline constexpr std::size_t maxGamePacketBytes = 2048;
inline constexpr std::size_t maxQueueDepth = 256;
inline constexpr std::size_t maxPacketsPerSecond = 512;
inline constexpr std::size_t roomTokenBytes = 56;

enum class MsgType : std::uint8_t {
    hello = 1,
    helloAck = 2,
    localSdp = 3,
    localCandidate = 4,
    remoteSdp = 5,
    remoteCandidate = 6,
    peerOpen = 7,
    peerClosed = 8,
    hostReady = 9,
    guestToken = 10,
    outboundPacket = 11,
    inboundPacket = 12,
    shutdown = 13,
};

struct IpcFrame {
    MsgType type{};
    std::string payload;
};

inline std::string trim_copy(std::string_view value)
{
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' ||
                              value.front() == '\r' || value.front() == '\n')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' ||
                              value.back() == '\r' || value.back() == '\n')) {
        value.remove_suffix(1);
    }
    return std::string(value);
}

inline std::string normalize_fingerprint_text(std::string_view value)
{
    const auto trimmed = trim_copy(value);
    if (trimmed.size() != 8 + 95 || !trimmed.starts_with("sha-256 ")) {
        throw std::runtime_error("Invalid DTLS fingerprint");
    }
    std::string out = "sha-256 ";
    for (std::size_t i = 8; i < trimmed.size(); ++i) {
        const char ch = trimmed[i];
        const std::size_t pos = (i - 8) % 3;
        if (pos == 2) {
            if (ch != ':') throw std::runtime_error("Invalid DTLS fingerprint");
            out.push_back(':');
        } else {
            const auto uch = static_cast<unsigned char>(ch);
            if (!std::isxdigit(uch)) throw std::runtime_error("Invalid DTLS fingerprint");
            out.push_back(static_cast<char>(std::toupper(uch)));
        }
    }
    return out;
}

inline std::string extract_sdp_fingerprint(std::string_view sdp)
{
    std::string found;
    std::size_t pos = 0;
    while (pos < sdp.size()) {
        const auto end = sdp.find('\n', pos);
        auto line = end == std::string_view::npos ? sdp.substr(pos) : sdp.substr(pos, end - pos);
        pos = end == std::string_view::npos ? sdp.size() : end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        constexpr std::string_view prefix = "a=fingerprint:";
        if (line.starts_with(prefix)) {
            auto fp = normalize_fingerprint_text(line.substr(prefix.size()));
            if (!found.empty() && found != fp) {
                throw std::runtime_error("Inconsistent DTLS fingerprint in SDP");
            }
            found = std::move(fp);
        }
    }
    if (found.empty()) throw std::runtime_error("Missing DTLS fingerprint in SDP");
    return found;
}

inline bool write_exact(HANDLE pipe, const void* data, std::size_t size)
{
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE) return false;
    const auto* ptr = static_cast<const char*>(data);
    std::size_t remaining = size;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, 32768));
        DWORD written = 0;
        if (!WriteFile(pipe, ptr, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        ptr += written;
        remaining -= written;
    }
    return true;
}

inline bool read_exact(HANDLE pipe, void* data, std::size_t size)
{
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE) return false;
    auto* ptr = static_cast<char*>(data);
    std::size_t remaining = size;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, 32768));
        DWORD read = 0;
        if (!ReadFile(pipe, ptr, chunk, &read, nullptr) || read == 0) {
            return false;
        }
        ptr += read;
        remaining -= read;
    }
    return true;
}

inline bool write_ipc_frame(HANDLE pipe, MsgType type, std::string_view payload = {})
{
    if (1 + payload.size() > maxIpcFrameBytes) return false;
    const std::uint32_t total = static_cast<std::uint32_t>(1 + payload.size());
    std::array<char, 5> header{};
    std::memcpy(header.data(), &total, sizeof(total));
    header[4] = static_cast<char>(type);
    if (!write_exact(pipe, header.data(), header.size())) return false;
    if (!payload.empty() && !write_exact(pipe, payload.data(), payload.size())) return false;
    return true;
}

inline std::optional<IpcFrame> read_ipc_frame(HANDLE pipe)
{
    std::uint32_t total = 0;
    if (!read_exact(pipe, &total, sizeof(total))) return std::nullopt;
    if (total == 0 || total > maxIpcFrameBytes) return std::nullopt;
    std::uint8_t raw_type = 0;
    if (!read_exact(pipe, &raw_type, 1)) return std::nullopt;
    if (raw_type < static_cast<std::uint8_t>(MsgType::hello) ||
        raw_type > static_cast<std::uint8_t>(MsgType::shutdown)) {
        return std::nullopt;
    }
    IpcFrame frame;
    frame.type = static_cast<MsgType>(raw_type);
    const std::size_t payload_size = static_cast<std::size_t>(total - 1);
    if (payload_size > 0) {
        frame.payload.resize(payload_size);
        if (!read_exact(pipe, frame.payload.data(), payload_size)) return std::nullopt;
    }
    return frame;
}

} // namespace aimval::quick_host
