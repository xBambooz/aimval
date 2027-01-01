#pragma once

#include "av/net/client.hpp"
#include "net_fixture.hpp"

#include <doctest/doctest.h>

namespace av::net::test {

inline std::pair<Client, std::string> connect_client(const std::string& secret, const Tag& room,
                                              std::uint64_t session, Tag& key,
                                              PredictMove predict = [](PlayerState p, const av::sim::PlayerInput&) {
                                                  return p;
                                              },
                                              std::function<Client::Clock::time_point()> now = Client::Clock::now)
{
    const auto token = issue_token(secret, room, 1030);
    Client client(token, std::move(predict), std::move(now));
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
} // namespace av::net::test
