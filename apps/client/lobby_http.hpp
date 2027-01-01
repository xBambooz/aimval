#pragma once

#include "online_launch.hpp"
#include "av/core/json.hpp"
#include "av/net/lobby_protocol.hpp"
#include <windows.h>
#include <winhttp.h>
#include <format>
#include <fstream>
#include <mutex>

namespace aimval {

struct AccountExpired : std::runtime_error {
    AccountExpired() : std::runtime_error("Session expired. Sign in again.") {}
};

// Process memory only. The game endpoint never receives this credential.
class LobbyIdentity {
public:
    std::string get(std::wstring_view url)
    {
        std::lock_guard lock(mutex_);
        return url == url_ ? token_ : std::string{};
    }
    void set(std::wstring url, std::string token)
    {
        std::lock_guard lock(mutex_);
        url_ = std::move(url);
        token_ = std::move(token);
    }
    void expire(std::wstring_view url, std::string_view token)
    {
        std::lock_guard lock(mutex_);
        if (url_ == url && token_ == token) token_.clear();
    }
private:
    std::mutex mutex_;
    std::wstring url_;
    std::string token_;
};
inline LobbyIdentity lobby_identity;

struct HttpClose {
    void operator()(HINTERNET handle) const { WinHttpCloseHandle(handle); }
};
using Http = std::unique_ptr<void, HttpClose>;

inline std::wstring lobby_key(const std::filesystem::path& root)
{
    std::string key;
    if (const auto* key_file = _wgetenv(L"AIMVAL_LOBBY_KEY_FILE")) {
        std::ifstream source{std::filesystem::path(key_file)};
        if (!std::getline(source, key)) throw std::runtime_error("Could not read AimVal access key");
    } else {
        auto launch_settings = root.parent_path().parent_path() / "launcher.json";
        if (root.parent_path().filename() != "versions") {
            const auto* local = _wgetenv(L"LOCALAPPDATA");
            if (!local) return {};
            launch_settings = std::filesystem::path(local) / "Programs/AimVal/launcher.json";
        }
        if (!std::filesystem::is_regular_file(launch_settings)) return {};
        key = av::read_json(launch_settings).value("key", std::string{});
        if (key.empty()) return {};
    }
    if (key.empty() || key.size() > 32 || key.find_first_not_of(
        "0123456789abcdefABCDEF") != key.npos) {
        throw std::runtime_error("Invalid AimVal access key");
    }
    return {key.begin(), key.end()};
}

class Lobby {
public:
    Lobby(const std::filesystem::path& root, std::wstring_view lobby_override)
    {
        endpoint_ = lobby_url(lobby_override, _wgetenv(L"AIMVAL_LOBBY_URL"));
        const auto& url = endpoint_;
        URL_COMPONENTS parts{sizeof(parts)};
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
        if (!WinHttpCrackUrl(url.c_str(), 0, ICU_REJECT_USERPWD, &parts) ||
            !parts.dwHostNameLength || parts.dwExtraInfoLength) {
            throw std::runtime_error("Invalid lobby URL");
        }
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        secure_ = parts.nScheme == INTERNET_SCHEME_HTTPS;
        if (!secure_ && (parts.nScheme != INTERNET_SCHEME_HTTP || host != L"127.0.0.1")) {
            throw std::runtime_error("Lobby requires HTTPS");
        }
        if (parts.dwUrlPathLength) path_.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (path_.ends_with(L'/')) path_.pop_back();
        session_.reset(WinHttpOpen(L"AimVal", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session_ || !WinHttpSetTimeouts(session_.get(), 5000, 5000, 5000, 30000)) {
            throw std::runtime_error("Could not initialize the lobby connection");
        }
        connection_.reset(WinHttpConnect(session_.get(), host.c_str(), parts.nPort, 0));
        if (!connection_) throw std::runtime_error("Could not connect to the lobby");
        headers_ = L"Content-Type: application/json\r\n";
#if __has_include("devtools/dev_auth.hpp")
        headers_ += L"X-AimVal-Channel: dev\r\n";
#endif
        headers_ += L"X-AimVal-Game-Protocol: ";
        headers_.append(av::net::gameUdpVersion.begin(), av::net::gameUdpVersion.end());
        headers_ += L"\r\n";
        if (host == L"bambooz.dev" && secure_) {
            const auto key = lobby_key(root);
            if (!key.empty()) headers_ += L"X-AimVal-Key: " + key + L"\r\n";
        }
    }

    nlohmann::json account(std::wstring_view expected, const nlohmann::json& payload,
                           const std::string& token)
    {
        if (endpoint_ != expected) throw std::runtime_error("Lobby changed");
        return exchange(L"/account", &payload, token);
    }

    nlohmann::json post(std::wstring_view route, const nlohmann::json& payload)
    {
        return exchange(route, &payload);
    }

    nlohmann::json online_count()
    {
        return exchange(L"/online", nullptr);
    }

    void check_protocols()
    {
        av::net::require_lobby_protocols(exchange(L"/health", nullptr));
    }

private:
    nlohmann::json exchange(std::wstring_view route, const nlohmann::json* payload,
                            const std::string& account_token = {})
    {
        const auto path = path_ + std::wstring(route);
        Http request(WinHttpOpenRequest(connection_.get(), payload ? L"POST" : L"GET", path.c_str(),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
            secure_ ? WINHTTP_FLAG_SECURE : 0));
        DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
        auto headers = headers_;
        if (route == L"/join") headers += L"X-AimVal-Server-Modes: 1\r\n";
        const auto operation = payload ? payload->value("op", std::string{}) : std::string{};
        const bool live_chat = (route == L"/party" || route == L"/quick") &&
            (operation == "globalChat" || operation == "globalPoll" ||
             operation == "matchChat" || operation == "matchPoll" || operation == "privateChat" ||
             operation == "reportChat" || operation == "duelPost" ||
             (route == L"/party" && (operation == "chat" || operation == "poll")));
        const bool quick_account = route == L"/quick" &&
            (operation == "ice" || operation == "host" || operation == "join" || payload->contains("ticket")) &&
            !payload->contains("guestToken");
        const bool use_identity = route == L"/join" || route == L"/party" || route == L"/moderation" || quick_account;
        const auto token = use_identity ? lobby_identity.get(endpoint_) : account_token;
        if (!token.empty()) headers += L"Authorization: Bearer " +
            std::wstring(token.begin(), token.end()) + L"\r\n";
        auto body = payload ? payload->dump() : std::string{};
        const auto size = static_cast<DWORD>(body.size());
        // A cold local Debug server can take longer than 30 seconds to load collision.
        // The lobby waits up to 240 seconds for room creation, including the map load.
        const bool local_create = !secure_ && (route == L"/rooms" || operation == "update");
        const bool session_action = operation == "reconnect" || operation == "finish" ||
                                    operation == "results";
        if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE,
                                          &disable, sizeof(disable)) ||
            (local_create && !WinHttpSetTimeouts(request.get(), 5000, 5000, 5000, 245000)) ||
            ((session_action || live_chat || route == L"/moderation" || route == L"/account" ||
              route == L"/online" || operation == "list") &&
             !WinHttpSetTimeouts(request.get(), 2000, 2000, 2000, 5000)) ||
            !WinHttpSendRequest(request.get(), headers.c_str(), DWORD(-1),
                                payload ? body.data() : nullptr, size, size, 0)
            || !WinHttpReceiveResponse(request.get(), nullptr)) {
            throw std::runtime_error(std::format("Lobby connection failed (WinHTTP {})", GetLastError()));
        }
        DWORD status = 0, length = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &length,
                                 WINHTTP_NO_HEADER_INDEX)) {
            throw std::runtime_error("Invalid lobby response");
        }
        std::vector<char> response(route == L"/account" || operation == "list" ? 512 * 1024 + 1 :
                                  live_chat ? 128 * 1024 + 1 : 16385);
        DWORD used = 0;
        while (used < response.size()) {
            DWORD count = 0;
            if (!WinHttpReadData(request.get(), response.data() + used,
                                 static_cast<DWORD>(response.size() - used), &count)) {
                throw std::runtime_error("Could not read lobby response");
            }
            if (!count) break;
            used += count;
        }
        if (used == response.size()) throw std::runtime_error("Lobby response is too large");
        auto json = nlohmann::json::parse(response.data(), response.data() + used, nullptr, false);
        if (status >= 300) {
            if (status == 401 && !token.empty() && (route != L"/quick" ||
                (json.contains("error") && json["error"] == "Sign in again"))) {
                lobby_identity.expire(endpoint_, token);
                throw AccountExpired{};
            }
            if (route == L"/account") throw std::runtime_error("Account request failed");
            if (route != L"/quick" && !live_chat && (status == 401 || status == 403))
                throw std::runtime_error("Lobby access denied");
            if (!payload && status == 404) return nullptr;
            if (json.is_object() && json.contains("error") && json["error"].is_string()) {
                if (status == 404 && route == L"/party" && payload && payload->at("op") == "join" &&
                    json["error"] == "Route not found") {
                    return {{"legacy", true}, {"code", payload->at("code")}};
                }
                throw std::runtime_error(json["error"].get<std::string>());
            }
            if (route == L"/quick" && (status == 401 || status == 403)) {
                throw std::runtime_error(std::format("Quick Host access denied ({}, HTTP {})", operation, status));
            }
            throw std::runtime_error(std::format("Lobby request failed ({})", status));
        }
        if (payload && !json.is_object()) throw std::runtime_error("Invalid lobby response");
        return json;
    }

    Http session_, connection_;
    std::wstring path_, headers_, endpoint_;
    bool secure_{};
};


}
