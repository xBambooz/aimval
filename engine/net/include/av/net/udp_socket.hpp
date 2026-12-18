#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace av::net {

struct UdpEndpoint {
    std::uint32_t ipv4; // Network byte order.
    std::uint16_t port; // Host byte order.

    bool operator==(const UdpEndpoint&) const = default;
};

struct Datagram {
    UdpEndpoint to;
    std::string bytes;
};

class UdpSocket {
public:
    UdpSocket();
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    static UdpEndpoint resolve(const char* host, std::uint16_t port);
    void bind(std::uint16_t port, bool loopback = false);
    void bind(UdpEndpoint endpoint);
    [[nodiscard]] std::uint16_t port() const;
    [[nodiscard]] bool send(UdpEndpoint endpoint, std::string_view bytes) const;
    // Sends in order with as few system calls as the platform allows. Safe from several threads.
    void send(std::span<const Datagram> packets) const;
    // Bind explicitly or send a datagram before the first receive.
    [[nodiscard]] std::optional<std::string_view> receive(std::span<char> buffer,
                                                         UdpEndpoint& sender) const;

private:
    std::uintptr_t handle_;
    mutable std::atomic<bool> segmentation_{true}; // Cleared when the host refuses UDP segmentation.
};

} // namespace av::net
