#include "workshop.hpp"
#include "workshop_replay.hpp"
#include "av/sim/scene_doc.hpp"
#include "av/sim/drill_round.hpp"

#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <array>
#include <algorithm>
#include <format>
#include <memory>
#include <limits>
#include <stdexcept>
#include <cmath>
#include <cctype>
#include <map>
#include <thread>

namespace av::workshop {

namespace {
constexpr std::string_view buddy_weapons[] = {"ghost", "sheriff", "vandal", "phantom", "guardian", "operator"};
bool valid_buddy(const WorkshopSession& session, std::string_view id) {
    return id == "none" || ((id == "immortal" || id == "radiant") &&
        std::any_of(session.buddies.begin(), session.buddies.end(), [id](const auto& award) { return award.id == id; }));
}
bool valid_weapon(std::string_view weapon) {
    return std::find(std::begin(buddy_weapons), std::end(buddy_weapons), weapon) != std::end(buddy_weapons);
}
std::string account_key(std::string_view id) {
    thread_local std::string last_id, last_key;
    if (last_id != id || last_key.empty()) {
        last_key = pkce_challenge(std::string("AimVal Workshop buddy selections v1:") + std::string(id));
        last_id = id;
    }
    return last_key;
}
}

nlohmann::json clean_buddy_selections(const nlohmann::json& input) {
    auto result = nlohmann::json::object();
    if (!input.is_object()) return result;
    for (const auto& [key, weapons] : input.items()) {
        if (key.size() != 43 || key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos ||
            std::string_view("AEIMQUYcgkosw048").find(key.back()) == std::string_view::npos || !weapons.is_object()) continue;
        for (const auto& [weapon, id] : weapons.items()) {
            if (valid_weapon(weapon) && id.is_string() && (id == "none" || id == "immortal" || id == "radiant"))
                result[key][weapon] = id;
        }
    }
    return result;
}

std::string equipped_buddy(const WorkshopSession& session, const nlohmann::json& preferences, std::string_view weapon) {
    if (!session.account_id || session.account_id->empty() || !valid_weapon(weapon) || !preferences.is_object()) return "none";
    const auto account = preferences.find(account_key(*session.account_id));
    if (account == preferences.end() || !account->is_object()) return "none";
    const auto value = account->find(std::string(weapon));
    if (value == account->end() || !value->is_string()) return "none";
    const auto id = value->get<std::string>();
    return valid_buddy(session, id) ? id : "none";
}

bool equip_buddy(const WorkshopSession& session, nlohmann::json& preferences, std::string_view weapon, std::string_view id, bool all) {
    if (!session.account_id || session.account_id->empty() || !valid_weapon(weapon) || !valid_buddy(session, id) ||
        (!preferences.is_null() && !preferences.is_object())) return false;
    const auto key = account_key(*session.account_id);
    if (preferences.contains(key) && !preferences[key].is_object()) return false;
    auto& account = preferences[key];
    if (all) for (const auto target : buddy_weapons) account[std::string(target)] = std::string(id);
    else account[std::string(weapon)] = std::string(id);
    return true;
}
std::optional<nlohmann::json> score_payload(const av::sim::DrillResult& result)
{
    if (!result.complete || !result.targetsTotal || !std::isfinite(result.score) ||
        result.score < 0 || result.score > 1e9 || !std::isfinite(result.time) ||
        result.time < 0 || result.time > 86400 || result.hits > result.shots ||
        result.kills > *result.targetsTotal || *result.targetsTotal > 1000000)
        return std::nullopt;
    return nlohmann::json{{"score", result.score}, {"seconds", result.time},
        {"accuracy", result.hit_rate()}, {"killed", result.kills}, {"total", *result.targetsTotal}};
}
namespace {
bool js_whitespace(wchar_t c)
{
    return c == 0x20 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
        c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}
struct Close { void operator()(void* h) const { if (h) WinHttpCloseHandle(h); } };
using Handle = std::unique_ptr<void, Close>;

std::string base64url(const std::array<unsigned char, 32>& bytes)
{
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string result;
    unsigned int bits = 0, count = 0;
    for (auto byte : bytes) {
        bits = (bits << 8) | byte;
        count += 8;
        while (count >= 6) { count -= 6; result += alphabet[(bits >> count) & 63]; }
    }
    if (count) result += alphabet[(bits << (6 - count)) & 63];
    return result;
}

std::string random_token()
{
    std::array<unsigned char, 32> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("Could not generate Workshop authentication token");
    return base64url(bytes);
}

std::string normalized_code(std::string_view code)
{
    if (code.size() != 16 || code.find_first_not_of("0123456789abcdefABCDEF") != code.npos)
        throw std::invalid_argument("Invalid Workshop share code");
    std::string result(code);
    for (auto& c : result) if (c >= 'A' && c <= 'F') c += 'a' - 'A';
    return result;
}

bool valid_filter(std::string_view value, int limit)
{
    if (value.empty()) return true;
    if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return false;
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    return length > 0 && length <= limit;
}

std::wstring encode(std::string_view value)
{
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring result;
    for (unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') result += wchar_t(c);
        else { result += L'%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}

void validate_token(std::string_view token)
{
    if (token.size() != 64 || token.find_first_not_of("0123456789abcdef") != token.npos)
        throw std::runtime_error("Workshop authentication failed");
}

nlohmann::json get(const std::wstring& path, const std::string* payload = nullptr, std::string_view token = {}, const wchar_t* method = L"GET", std::string_view ticket = {})
{
    if (!token.empty()) validate_token(token);
    if (!ticket.empty()) {
        validate_token(ticket);
        if (token.empty() || std::wstring_view(method) != L"POST") throw std::invalid_argument("Invalid Workshop run request");
    }
    Handle session(WinHttpOpen(L"AimVal", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 30000))
        throw std::runtime_error("Could not initialize Workshop connection");
    Handle connection(WinHttpConnect(session.get(), L"bambooz.dev", INTERNET_DEFAULT_HTTPS_PORT, 0));
    Handle request(connection ? WinHttpOpenRequest(connection.get(), method, path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr);
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    std::wstring headers;
    if (payload) headers = L"Content-Type: application/json\r\n";
    if (!token.empty()) headers += L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
    if (!ticket.empty()) headers += L"X-Run-Ticket: " + std::wstring(ticket.begin(), ticket.end()) + L"\r\n";
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.get(), headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
            headers.empty() ? 0 : static_cast<DWORD>(-1), payload ? const_cast<char*>(payload->data()) : nullptr,
            payload ? static_cast<DWORD>(payload->size()) : 0, payload ? static_cast<DWORD>(payload->size()) : 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        throw std::runtime_error(std::format("Workshop connection failed (WinHTTP {})", GetLastError()));
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        throw std::runtime_error("Invalid Workshop response");
    std::string body;
    char buffer[8192];
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &count))
            throw std::runtime_error("Could not read Workshop response");
        if (!count) break;
        if (body.size() + count > 8 * 1024 * 1024) throw std::runtime_error("Workshop response is too large");
        body.append(buffer, count);
    }
    auto json = nlohmann::json::parse(body, nullptr, false);
    if (status >= 300) {
        if (json.is_object() && json.contains("error") && json["error"].is_string())
            throw std::runtime_error(json["error"].get<std::string>());
        throw std::runtime_error(std::format("Workshop request failed ({})", status));
    }
    if (!json.is_object()) throw std::runtime_error("Invalid Workshop JSON response");
    return json;
}
}

std::string validate_authorization_url(const nlohmann::json& value, const PendingAuth& pending)
{
    constexpr std::string_view prefix = "https://discord.com/oauth2/authorize?";
    if (!value.is_object() || !value.contains("url") || !value["url"].is_string()) throw std::runtime_error("Invalid authorization URL");
    const auto url = value["url"].get<std::string>();
    if (!url.starts_with(prefix) || url.find('#') != url.npos) throw std::runtime_error("Invalid authorization URL");
    auto decode = [](std::string_view input) {
        std::string out;
        auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
        for (size_t i = 0; i < input.size(); ++i) {
            unsigned char c = input[i];
            if (c == '%') {
                if (i + 2 >= input.size() || hex(input[i + 1]) < 0 || hex(input[i + 2]) < 0) throw std::runtime_error("Invalid authorization URL");
                c = static_cast<unsigned char>(hex(input[i + 1]) * 16 + hex(input[i + 2])); i += 2;
            } else if (c == '+') c = ' ';
            if (c < 32 || c >= 127) throw std::runtime_error("Invalid authorization URL");
            out += static_cast<char>(c);
        }
        return out;
    };
    std::map<std::string, std::string> fields;
    std::string_view query(url.data() + prefix.size(), url.size() - prefix.size());
    while (!query.empty()) {
        auto end = query.find('&'); auto part = query.substr(0, end); auto eq = part.find('=');
        if (eq == part.npos || !fields.emplace(decode(part.substr(0, eq)), decode(part.substr(eq + 1))).second)
            throw std::runtime_error("Invalid authorization URL");
        if (end == query.npos) break;
        query.remove_prefix(end + 1);
        if (query.empty()) throw std::runtime_error("Invalid authorization URL");
    }
    if (fields.size() != 7 || fields["client_id"].empty() || fields["client_id"].find_first_not_of("0123456789") != std::string::npos ||
        fields["redirect_uri"] != "http://127.0.0.1:7420/api/local/workshop/oauth/callback" || fields["response_type"] != "code" ||
        fields["scope"] != "identify" || fields["state"] != pending.state || fields["code_challenge"] != pkce_challenge(pending.verifier) ||
        fields["code_challenge_method"] != "S256") throw std::runtime_error("Invalid authorization URL");
    return url;
}

std::string authorization_url(const PendingAuth& pending)
{
    return validate_authorization_url(get(L"/aimval/workshop/v1/auth/discord/url?state=" + encode(pending.state) +
        L"&challenge=" + encode(pkce_challenge(pending.verifier))), pending);
}

namespace {
std::optional<std::chrono::system_clock::time_point> parse_utc(const std::string& s)
{
    using namespace std::chrono;
    if (s.size() != 24 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':' || s[19] != '.' || s[23] != 'Z') return std::nullopt;
    for (size_t i : {0,1,2,3,5,6,8,9,11,12,14,15,17,18,20,21,22})
        if (s[i] < '0' || s[i] > '9') return std::nullopt;
    auto number = [&](size_t pos, size_t count) { return std::stoi(s.substr(pos, count)); };
    year_month_day date{year{number(0, 4)}, month{static_cast<unsigned>(number(5, 2))}, day{static_cast<unsigned>(number(8, 2))}};
    int hour = number(11, 2), minute = number(14, 2), second = number(17, 2);
    if (!date.ok() || hour > 23 || minute > 59 || second > 59) return std::nullopt;
    return sys_days{date} + hours{hour} + minutes{minute} + seconds{second} + milliseconds{number(20, 3)};
}
}

WorkshopSession parse_session(const nlohmann::json& value, std::chrono::system_clock::time_point now)
{
    if (!value.is_object() || !value.contains("token") || !value["token"].is_string() ||
        !value.contains("user") || !value["user"].is_object() || !value["user"].contains("name") ||
        !value["user"]["name"].is_string() || !value.contains("expiresUtc") || !value["expiresUtc"].is_string())
        throw std::runtime_error("Workshop authentication failed");
    WorkshopSession result{value["token"].get<std::string>(), value["user"]["name"].get<std::string>(), value["expiresUtc"].get<std::string>()};
    const auto& user = value["user"];
    if (user.contains("id") && user["id"].is_string() && !user["id"].get_ref<const std::string&>().empty())
        result.account_id = user["id"].get<std::string>();
    if (result.token.size() != 64 || result.token.find_first_not_of("0123456789abcdef") != std::string::npos ||
        result.name.empty()) throw std::runtime_error("Workshop authentication failed");
    const auto expiry = parse_utc(result.expiresUtc);
    if (!expiry || *expiry <= now)
        throw std::runtime_error("Workshop authentication failed");
    return result;
}

WorkshopSession exchange(const CallbackResult& callback)
{
    if (callback.status != CallbackStatus::success || callback.code.empty() || callback.verifier.empty())
        throw std::runtime_error("Workshop authentication failed");
    try {
        const auto payload = nlohmann::json{{"code", callback.code}, {"verifier", callback.verifier}}.dump();
        return parse_session(get(L"/aimval/workshop/v1/auth/discord/exchange", &payload, {}, L"POST"));
    } catch (...) { throw std::runtime_error("Workshop authentication failed"); }
}

nlohmann::json fetch_identity(std::string_view token)
{
    validate_token(token);
    try { return get(L"/aimval/workshop/v1/auth/session", nullptr, token); }
    catch (...) { throw std::runtime_error("Workshop authentication failed"); }
}

bool apply_identity(WorkshopSession& current, std::string_view requested_token, const nlohmann::json& response)
{
    if (requested_token.empty() || current.token != requested_token || !response.is_object() ||
        !response.contains("user") || !response["user"].is_object()) return false;
    const auto& user = response["user"];
    if (!user.contains("id") || !user["id"].is_string() || user["id"].get_ref<const std::string&>().empty() ||
        !user.contains("name") || !user["name"].is_string() || user["name"].get_ref<const std::string&>().empty()) return false;
    current.account_id = user["id"].get<std::string>();
    current.name = user["name"].get<std::string>();
    current.buddies.clear();
    if (user.contains("buddies") && user["buddies"].is_array()) {
        for (const auto& buddy : user["buddies"]) {
            if (!buddy.is_object() || !buddy.contains("id") || !buddy["id"].is_string() ||
                !buddy.contains("place") || !buddy["place"].is_number_integer() ||
                !buddy.contains("season") || !buddy["season"].is_number_integer()) continue;
            const auto& id = buddy["id"].get_ref<const std::string&>();
            if ((id != "immortal" && id != "radiant") || buddy["place"] < 1 ||
                buddy["place"] > (id == "radiant" ? 1 : 10) || buddy["season"] < 0 ||
                buddy["season"] > (std::numeric_limits<int>::max)()) continue;
            current.buddies.push_back({id, buddy["place"].get<int>(), buddy["season"].get<int>()});
        }
    }
    return true;
}

void logout(std::string_view token)
{
    validate_token(token);
    try {
        const std::string payload = "{}";
        (void)get(L"/aimval/workshop/v1/auth/logout", &payload, token, L"POST");
    } catch (...) { throw std::runtime_error("Workshop authentication failed"); }
}

std::optional<WorkshopSession> sign_in(std::stop_token stop, const std::function<void(const std::string&)>& open_url)
{
    if (stop.stop_requested()) return std::nullopt;
    try {
        auto pending = make_pending_auth();
        auto url = authorization_url(pending);
        auto callback = receive_auth_callback(std::move(pending), stop, [&] {
            if (!stop.stop_requested()) open_url(url);
        });
        if (stop.stop_requested() || callback.status == CallbackStatus::cancelled) return std::nullopt;
        if (callback.status != CallbackStatus::success) throw std::runtime_error("Workshop authentication failed");
        auto session = exchange(callback);
        if (stop.stop_requested()) {
            try { logout(session.token); } catch (...) {}
            return std::nullopt;
        }
        return session;
    } catch (...) { throw std::runtime_error("Workshop authentication failed"); }
}

CallbackResult handle_auth_request(std::optional<PendingAuth>& pending, std::string_view request)
{
    const CallbackResult invalid{CallbackStatus::invalid, {}, {}};
    if (request.size() > 8192 || !request.ends_with("\r\n\r\n")) return invalid;
    const auto end = request.find("\r\n");
    if (end == request.npos) return invalid;
    const auto line = request.substr(0, end);
    if (!line.starts_with("GET /") || !line.ends_with(" HTTP/1.1")) return invalid;
    const auto target = line.substr(4, line.size() - 13);
    if (target.starts_with("//") || target.find('#') != target.npos) return invalid;
    for (unsigned char c : target) if (c <= 32 || c >= 127) return invalid;
    std::string_view host;
    bool has_host = false;
    bool has_length = false;
    size_t pos = end + 2;
    while (pos < request.size() - 2) {
        const auto next = request.find("\r\n", pos);
        if (next == request.npos || next == pos) return invalid;
        const auto header = request.substr(pos, next - pos);
        const auto colon = header.find(':');
        if (colon == header.npos || colon == 0) return invalid;
        std::string name;
        for (unsigned char c : header.substr(0, colon)) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos)) return invalid;
            name += c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c);
        }
        auto value = header.substr(colon + 1);
        for (unsigned char c : value) if (c < 32 || c == 127) return invalid;
        while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
        while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
        if (name == "host") { if (has_host || value.empty()) return invalid; has_host = true; host = value; }
        if (name == "transfer-encoding") return invalid;
        if (name == "content-length") {
            if (has_length || value.empty() || value.find_first_not_of('0') != value.npos) return invalid;
            has_length = true;
        }
        pos = next + 2;
    }
    if (!has_host || pos != request.size() - 2) return invalid;
    return handle_auth_callback(pending, host, target);
}

CallbackResult receive_auth_callback(PendingAuth auth, std::stop_token stop, const std::function<void()>& on_ready)
{
    using clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    auto ended = [&]() -> std::optional<CallbackResult> {
        if (stop.stop_requested()) return CallbackResult{CallbackStatus::cancelled, {}, {}};
        if (clock::now() < auth.started || clock::now() - auth.started >= 5min)
            return CallbackResult{CallbackStatus::expired, {}, {}};
        return std::nullopt;
    };
    if (auto result = ended()) return *result;
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("Could not initialize callback listener");
    struct Cleanup { ~Cleanup() { WSACleanup(); } } cleanup;
    struct Socket { SOCKET value; ~Socket() { if (value != INVALID_SOCKET) closesocket(value); } };
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    BOOL exclusive = TRUE;
    u_long nonblocking = 1;
    sockaddr_in address{};
    address.sin_family = AF_INET; address.sin_port = htons(7420); address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (listener.value == INVALID_SOCKET || setsockopt(listener.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) ||
        ioctlsocket(listener.value, FIONBIO, &nonblocking) || bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener.value, SOMAXCONN))
        throw std::runtime_error("Could not start callback listener");
    if (auto result = ended()) return *result;
    on_ready();
    std::optional<PendingAuth> pending(std::move(auth));
    for (;;) {
        if (auto result = ended()) return *result;
        Socket client{accept(listener.value, nullptr, nullptr)};
        if (client.value == INVALID_SOCKET) {
            if (WSAGetLastError() != WSAEWOULDBLOCK) throw std::runtime_error("Callback listener failed");
            std::this_thread::sleep_for(20ms); continue;
        }
        if (ioctlsocket(client.value, FIONBIO, &nonblocking)) continue;
        std::string request;
        const auto deadline = clock::now() + 2s;
        while (clock::now() < deadline && request.size() < 8192) {
            if (auto result = ended()) return *result;
            char buffer[1024];
            int count = recv(client.value, buffer, static_cast<int>((std::min)(sizeof(buffer), 8192 - request.size())), 0);
            if (count > 0) { request.append(buffer, count); if (request.find("\r\n\r\n") != request.npos) break; }
            else if (count == 0 || WSAGetLastError() != WSAEWOULDBLOCK) break;
            else std::this_thread::sleep_for(20ms);
        }
        auto result = handle_auth_request(pending, request);
        constexpr char reply[] = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 31\r\nConnection: close\r\n\r\nYou may close this browser tab.\n";
        send(client.value, reply, sizeof(reply) - 1, 0);
        if (!pending) return result;
    }
}

PendingAuth make_pending_auth()
{
    return {random_token(), random_token()};
}

CallbackResult handle_auth_callback(std::optional<PendingAuth>& pending, std::string_view host, std::string_view target,
    std::chrono::steady_clock::time_point now)
{
    constexpr std::string_view path = "/api/local/workshop/oauth/callback";
    const auto query = target.find('?');
    if (host != "127.0.0.1:7420" || target.substr(0, query) != path || query == target.npos || !pending)
        return {CallbackStatus::unrelated, {}, {}};
    auto decode = [](std::string_view input, std::string& output) {
        auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
        for (size_t i = 0; i < input.size(); ++i) {
            unsigned char c = input[i];
            if (c == '%') {
                if (i + 2 >= input.size() || hex(input[i + 1]) < 0 || hex(input[i + 2]) < 0) return false;
                c = static_cast<unsigned char>(hex(input[i + 1]) * 16 + hex(input[i + 2])); i += 2;
            } else if (c == '+') c = ' ';
            if (c < 32 || c == 127) return false;
            output += static_cast<char>(c);
        }
        return true;
    };
    std::map<std::string, std::string> fields;
    auto remaining = target.substr(query + 1);
    while (!remaining.empty()) {
        const auto end = remaining.find('&');
        const auto part = remaining.substr(0, end);
        const auto equal = part.find('=');
        std::string key, value;
        if (equal == part.npos || !decode(part.substr(0, equal), key) || key.empty() ||
            !decode(part.substr(equal + 1), value) || !fields.emplace(key, value).second)
            return {CallbackStatus::invalid, {}, {}};
        if (end == remaining.npos) break;
        remaining.remove_prefix(end + 1);
        if (remaining.empty()) return {CallbackStatus::invalid, {}, {}};
    }
    const auto state = fields.find("state");
    if (state == fields.end() || state->second.size() != pending->state.size()) return {CallbackStatus::unrelated, {}, {}};
    unsigned char difference = 0;
    for (size_t i = 0; i < pending->state.size(); ++i) difference |= state->second[i] ^ pending->state[i];
    if (difference) return {CallbackStatus::unrelated, {}, {}};
    auto auth = std::move(*pending);
    pending.reset();
    if (now < auth.started || now - auth.started > std::chrono::minutes(5)) return {CallbackStatus::expired, {}, {}};
    const auto code = fields.find("code"), error = fields.find("error");
    if (code != fields.end() && error == fields.end()) {
        auto& value = code->second;
        if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return {CallbackStatus::invalid, {}, {}};
        int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
        if (!length) return {CallbackStatus::invalid, {}, {}};
        std::wstring wide(length, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), wide.data(), length);
        size_t first = 0;
        while (first < wide.size() && js_whitespace(wide[first])) ++first;
        if (first == wide.size()) value.clear();
        else {
            size_t last = wide.size();
            while (last > first && js_whitespace(wide[last - 1])) --last;
            int start = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(first), nullptr, 0, nullptr, nullptr);
            int count = WideCharToMultiByte(CP_UTF8, 0, wide.data() + first, static_cast<int>(last - first), nullptr, 0, nullptr, nullptr);
            value = value.substr(start, count);
        }
        if (valid_filter(value, 512) && !valid_filter(value, 3) &&
            valid_filter(auth.verifier, 128) && !valid_filter(auth.verifier, 42) &&
            auth.verifier.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~") == std::string::npos)
            return {CallbackStatus::success, value, std::move(auth.verifier)};
    }
    if (error != fields.end() && code == fields.end() && !error->second.empty()) return {CallbackStatus::cancelled, {}, {}};
    return {CallbackStatus::invalid, {}, {}};
}

std::string pkce_challenge(std::string_view verifier)
{
    if (verifier.size() > (std::numeric_limits<ULONG>::max)())
        throw std::invalid_argument("Workshop verifier is too large");
    std::array<unsigned char, 32> digest{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        throw std::runtime_error("Could not initialize Workshop authentication hash");
    const auto status = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(verifier.data())), static_cast<ULONG>(verifier.size()),
        digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) throw std::runtime_error("Could not hash Workshop verifier");
    return base64url(digest);
}

std::wstring catalog_path(std::string_view search, std::string_view map, int page, CatalogSort sort, bool ranked)
{
    if (page < 1 || !valid_filter(search, 128) || !valid_filter(map, 32))
        throw std::invalid_argument("Invalid Workshop search");
    return L"/aimval/workshop/v1/workshop?page=" + std::to_wstring(page) + L"&q=" + encode(search) +
        L"&map=" + encode(map) + L"&sort=" + (sort == CatalogSort::popular ? L"popular" : sort == CatalogSort::weekly ? L"weekly" : L"newest") + (ranked ? L"&ranked=1" : L"");
}

std::wstring download_path(std::string_view code)
{
    return L"/aimval/workshop/v1/scenes/" + encode(normalized_code(code)) + L"?format=drill";
}

nlohmann::json catalog(std::string_view search, std::string_view map, int page, CatalogSort sort, bool ranked, std::string_view token)
{ return get(catalog_path(search, map, page, sort, ranked), nullptr, token); }

std::wstring like_path(std::string_view code)
{ return L"/aimval/workshop/v1/workshop/" + encode(normalized_code(code)) + L"/like"; }

void validate_like(const nlohmann::json& value)
{
    if (!value.is_object() || !value.contains("likes") || !value["likes"].is_number_integer() ||
        (value["likes"].is_number_unsigned() ? false : value["likes"].get<int64_t>() < 0) ||
        !value.contains("liked") || !value["liked"].is_boolean())
        throw std::runtime_error("Invalid Workshop like response");
}

nlohmann::json set_liked(std::string_view code, std::string_view token, bool liked)
{
    validate_token(token);
    auto result = get(like_path(code), nullptr, token, liked ? L"PUT" : L"DELETE");
    validate_like(result);
    return result;
}

std::string catalog_map_id(const nlohmann::json& item)
{ return item.contains("mapId") && item.at("mapId").is_null() ? std::string{} : item.value("mapId", std::string{}); }

nlohmann::json download(std::string_view code) { return get(download_path(code)); }

static bool private_doc(const nlohmann::json& value)
{
    if (value.is_string()) {
        const auto s = value.get<std::string>();
        return s.starts_with('/') || s.starts_with('\\') ||
            (s.size() >= 2 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':') ||
            (s.size() >= 5 && (s[0] == 'f' || s[0] == 'F') && (s[1] == 'i' || s[1] == 'I') &&
             (s[2] == 'l' || s[2] == 'L') && (s[3] == 'e' || s[3] == 'E') && s[4] == ':');
    }
    if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it) {
            std::string key;
            for (unsigned char c : it.key()) if (std::isalnum(c)) key += static_cast<char>(std::tolower(c));
            if (key.find("token") != key.npos || key.find("password") != key.npos ||
                key.find("secret") != key.npos || key.find("authorization") != key.npos ||
                key.find("recording") != key.npos || key == "recorddir" || key == "collisionpath" || private_doc(it.value())) return true;
        }
    } else if (value.is_array()) {
        for (const auto& item : value) if (private_doc(item)) return true;
    }
    return false;
}

nlohmann::json publish_payload(std::string_view title, std::string_view description, const nlohmann::json& doc)
{
    auto trim = [](std::string_view s) {
        if (s.empty() || s.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return s;
        int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (!length) return s;
        std::wstring wide(length, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), wide.data(), length);
        auto space = [](wchar_t c) { return js_whitespace(c) || (c >= 9 && c <= 13); };
        size_t first = 0, last = wide.size();
        while (first < last && space(wide[first])) ++first;
        while (last > first && space(wide[last - 1])) --last;
        int start = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(first), nullptr, 0, nullptr, nullptr);
        int count = WideCharToMultiByte(CP_UTF8, 0, wide.data() + first, static_cast<int>(last - first), nullptr, 0, nullptr, nullptr);
        s = s.substr(start, count);
        return s;
    };
    title = trim(title); description = trim(description);
    auto control = [](std::string_view s, bool multiline) {
        for (unsigned char c : s) if ((c < 32 && (!multiline || (c != 9 && c != 10 && c != 13))) || (!multiline && c == 127)) return true;
        return false;
    };
    if (title.empty() || !valid_filter(title, 80) || !valid_filter(description, 500) || control(title, false) || control(description, true) || !doc.is_object() ||
        !doc.contains("schemaVersion") || doc["schemaVersion"] != 2 || doc.dump().size() > 100 * 1024 || private_doc(doc))
        throw std::invalid_argument("Invalid Workshop drill");
    nlohmann::json map = nullptr;
    if (doc.contains("environment") && !doc["environment"].is_object() && !doc["environment"].is_null())
        throw std::invalid_argument("Invalid Workshop drill");
    if (doc.contains("environment") && doc["environment"].is_object() && doc["environment"].contains("map"))
        map = doc["environment"]["map"];
    if (!map.is_null() && (!map.is_string() || map.get<std::string>().empty() || map.get<std::string>().size() > 32 ||
        map.get<std::string>().find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos))
        throw std::invalid_argument("Invalid Workshop map");
    nlohmann::json payload = {{"title", title}, {"description", description}, {"mapId", map}, {"doc", doc}};
    if (payload.dump().size() > 128 * 1024) throw std::invalid_argument("Workshop drill is too large");
    return payload;
}

std::string parse_publish_response(const nlohmann::json& value)
{
    if (!value.is_object() || value.value("status", std::string{}) != "pending" ||
        !value.contains("shareCode") || !value["shareCode"].is_string())
        throw std::runtime_error("Invalid Workshop publish response");
    const auto code = value["shareCode"].get<std::string>();
    if (code.size() != 16 || code.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("Invalid Workshop publish response");
    return code;
}

std::string publish_drill(const WorkshopSession& session, std::string_view title, std::string_view description, const nlohmann::json& doc)
{
    validate_token(session.token);
    const auto body = publish_payload(title, description, doc).dump();
    return parse_publish_response(get(L"/aimval/workshop/v1/workshop", &body, session.token, L"POST"));
}

void upload_run(const WorkshopSession& session, std::string_view code, std::string_view ticket, std::string_view recording)
{
    validate_token(session.token);
    validate_token(ticket);
    const auto path = L"/aimval/workshop/v1/workshop/" + encode(normalized_code(code)) + L"/run";
    const auto body = nlohmann::json{{"run", encode_run(recording)}}.dump();
    if (get(path, &body, session.token, L"POST", ticket).value("kept", false) != true)
        throw std::runtime_error("Workshop run was not kept");
}

std::string download_run(std::string_view code, int place)
{
    if (place < 1 || place > 10) throw std::invalid_argument("Invalid Workshop run place");
    const auto path = L"/aimval/workshop/v1/workshop/" + encode(normalized_code(code)) + L"/run?place=" + std::to_wstring(place);
    return decode_run(get(path).at("gz").get<std::string>());
}

bool score_eligible(std::string_view account, std::string_view code, const av::sim::DrillFile& published, const nlohmann::json& identity, const nlohmann::json& current)
{
    try {
        if (account.empty() || !identity.at("user").at("id").is_string() || identity.at("user").at("id").get<std::string>() != account) return false;
        const auto fresh = av::sim::parse_drill(current, "workshop.json");
        const auto normalized = normalized_code(code);
        return normalized_code(published.item.shareCode) == normalized && normalized_code(fresh.item.shareCode) == normalized &&
            fresh.item.type == published.item.type && fresh.item.mapId == published.item.mapId &&
            fresh.item.sceneKey == published.item.sceneKey && av::sim::to_json(fresh.doc) == av::sim::to_json(published.doc);
    } catch (...) { return false; }
}

nlohmann::json submit_verified_score(const WorkshopSession& session, std::string_view account, std::string_view code, const av::sim::DrillFile& published, const nlohmann::json& payload)
{
    validate_token(session.token);
    if (!session.account_id || *session.account_id != account || account.empty()) throw std::runtime_error("Workshop account changed");
    if (!payload.is_object() || payload.size() != 5) throw std::runtime_error("Invalid Workshop score");
    for (const auto* key : {"score", "seconds", "accuracy", "killed", "total"})
        if (!payload.contains(key) || !payload[key].is_number() || !std::isfinite(payload[key].get<double>())) throw std::runtime_error("Invalid Workshop score");
    const auto score = payload.at("score").get<double>(), seconds = payload.at("seconds").get<double>(), accuracy = payload.at("accuracy").get<double>();
    const auto killed = payload.at("killed").get<double>(), total = payload.at("total").get<double>();
    if (score < 0 || score > 1e9 || seconds < 0 || seconds > 86400 || accuracy < 0 || accuracy > 1 || killed < 0 || total < killed || total > 1e6 || std::floor(killed) != killed || std::floor(total) != total) throw std::runtime_error("Invalid Workshop score");
    const auto identity = fetch_identity(session.token);
    const auto current = download(code);
    if (!score_eligible(account, code, published, identity, current)) throw std::runtime_error("Workshop score verification failed");
    const auto body = payload.dump();
    return get(L"/aimval/workshop/v1/workshop/" + encode(normalized_code(code)) + L"/scores", &body, session.token, L"POST");
}

std::wstring scores_path(std::string_view code)
{
    return L"/aimval/workshop/v1/workshop/" + encode(normalized_code(code)) + L"/scores?period=rolling&limit=100";
}

namespace {
bool positive_integer(const nlohmann::json& value)
{
    return value.is_number_integer() && value.get<double>() >= 1;
}
bool row_valid(const nlohmann::json& row, bool ranked)
{
    if (!row.is_object() || !row.contains("name") || !row["name"].is_string() ||
        !row.contains("createdUtc") || !row["createdUtc"].is_string()) return false;
    for (const auto* key : {"score", "seconds", "accuracy", "killed", "total"}) {
        if (!row.contains(key) || !row[key].is_number() || !std::isfinite(row[key].get<double>()) || row[key].get<double>() < 0) return false;
    }
    return row["killed"].is_number_integer() && row["total"].is_number_integer() &&
        (!ranked || (row.contains("rank") && positive_integer(row["rank"])));
}
}

bool score_already_held(const nlohmann::json& response, const nlohmann::json& payload, std::chrono::steady_clock::duration elapsed)
{
    if (!response.is_object() || !response.contains("best") || !response.contains("rollingBest") ||
        !row_valid(response["best"], false) || !row_valid(response["rollingBest"], false) ||
        !response.contains("serverUtc") || !response["serverUtc"].is_string() || !payload.is_object() ||
        !payload.contains("score") || !payload["score"].is_number() || !payload.contains("seconds") || !payload["seconds"].is_number() || elapsed < elapsed.zero()) return false;
    const auto now = parse_utc(response["serverUtc"].get<std::string>());
    const auto created = parse_utc(response["rollingBest"]["createdUtc"].get<std::string>());
    if (!now || !created || *created > *now || *now - *created >= std::chrono::hours{24 * 14} ||
        elapsed >= std::chrono::hours{24 * 14} - (*now - *created)) return false;
    const double score = payload["score"].get<double>(), seconds = payload["seconds"].get<double>();
    if (!std::isfinite(score) || !std::isfinite(seconds) || score < 0 || seconds < 0) return false;
    auto improves = [](double s, double t, const nlohmann::json& row) {
        return s > row["score"].get<double>() || (s == row["score"].get<double>() && t < row["seconds"].get<double>());
    };
    const double roundedScore = std::round(score), roundedSeconds = std::round(seconds * 100) / 100;
    if (response.contains("seasonBest") || response.contains("seasonEndsUtc")) {
        if (!response.contains("seasonBest") || !response["seasonBest"].is_object() ||
            !response.contains("seasonEndsUtc") || !response["seasonEndsUtc"].is_string()) return false;
        const auto& season = response["seasonBest"];
        for (const auto* key : {"score", "seconds"}) {
            if (!season.contains(key) || !season[key].is_number() ||
                !std::isfinite(season[key].get<double>()) || season[key].get<double>() < 0) return false;
        }
        const auto end = parse_utc(response["seasonEndsUtc"].get<std::string>());
        if (!end || *end <= *now || *end - *now > std::chrono::hours{24 * 7} ||
            elapsed >= *end - *now || improves(roundedScore, roundedSeconds, season)) return false;
    }
    return !improves(score, seconds, response["best"]) &&
        !improves(roundedScore, roundedSeconds, response["rollingBest"]);
}

void validate_boards(const nlohmann::json& value)
{
    if (!value.is_object() || !value.contains("days") || !positive_integer(value["days"]) ||
        !value.contains("boards") || !value["boards"].is_object() ||
        !value.contains("mine") || !value["mine"].is_object()) throw std::runtime_error("Invalid Workshop boards");
    for (auto it = value["boards"].begin(); it != value["boards"].end(); ++it) {
        (void)download_path(it.key());
        if (!it.value().is_object() || !it.value().contains("players") || !positive_integer(it.value()["players"]) ||
            !it.value().contains("leader") || !row_valid(it.value()["leader"], false)) throw std::runtime_error("Invalid Workshop board");
    }
    for (auto it = value["mine"].begin(); it != value["mine"].end(); ++it) {
        (void)download_path(it.key());
        if (!row_valid(it.value(), true)) throw std::runtime_error("Invalid Workshop board");
    }
}

std::optional<int> board_player_count(const nlohmann::json& catalog, std::string_view code)
{
    if (!catalog.contains("boards")) return std::nullopt;
    const auto& boards = catalog.at("boards");
    const auto it = boards.find(std::string(code));
    return it == boards.end() ? 0 : it->at("players").get<int>();
}

void validate_scores(const nlohmann::json& value)
{
    if (!value.is_object() || !value.contains("top") || !value["top"].is_array() ||
        value["top"].size() > 100 || !value.contains("playerCount") || !value["playerCount"].is_number_integer() ||
        value["playerCount"].get<double>() < 0 || !value.contains("best") ||
        (!value["best"].is_null() && !row_valid(value["best"], true))) throw std::runtime_error("Invalid Workshop scores");
    for (const auto& row : value["top"]) if (!row_valid(row, true)) throw std::runtime_error("Invalid Workshop score");
    if (value.contains("season")) {
        const auto& s = value["season"];
        auto integer = [](const nlohmann::json& n, double min, double max) {
            return n.is_number_integer() && n.get<double>() >= min && n.get<double>() <= max;
        };
        auto row = [&](const nlohmann::json& r) {
            if (!r.is_object() || r.size() != 5 || !r.contains("name") || !r["name"].is_string() ||
                r["name"].get<std::string>().empty() || r["name"].get<std::string>().size() > 256 ||
                !r.contains("rank") || !integer(r["rank"], 1, 1000000000) ||
                !r.contains("createdUtc") || !r["createdUtc"].is_string() || !parse_utc(r["createdUtc"].get<std::string>())) return false;
            for (const auto* key : {"score", "seconds"}) {
                if (!r.contains(key) || !r[key].is_number()) return false;
                const double n = r[key].get<double>();
                if (!std::isfinite(n) || n < 0 || n > (std::string_view(key) == "score" ? 1e9 : 86400)) return false;
            }
            return true;
        };
        if (!s.is_object() || !s.contains("index") || !integer(s["index"], 0, 1000000000) ||
            !s.contains("endsAt") || !s["endsAt"].is_string() || !parse_utc(s["endsAt"].get<std::string>()) ||
            !s.contains("minPlayers") || s["minPlayers"] != 30 || !s.contains("playerCount") ||
            !integer(s["playerCount"], 0, 1000000000) || !s.contains("top") || !s["top"].is_array() ||
            s["top"].size() > 100 || !s.contains("best") || (!s["best"].is_null() && !row(s["best"])))
            throw std::runtime_error("Invalid Workshop season");
        for (const auto& r : s["top"]) if (!row(r)) throw std::runtime_error("Invalid Workshop season score");
    }
}

nlohmann::json boards() { auto result = get(L"/aimval/workshop/v1/boards"); validate_boards(result); return result; }
nlohmann::json scores(std::string_view code, std::string_view token) { auto result = get(scores_path(code), nullptr, token); validate_scores(result); return result; }
void save_drill(std::string_view code, const std::filesystem::path& folder, const nlohmann::json& contents)
{
    const auto normalized = normalized_code(code);
    const auto drill = av::sim::parse_drill(contents, "workshop.json");
    if (normalized_code(drill.item.shareCode) != normalized)
        throw std::runtime_error("Workshop share code does not match drill");
    const auto bytes = contents.dump(2);
    std::filesystem::create_directories(folder);
    const auto path = folder / ("workshop-" + normalized + ".json");
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not create drill file (it may already exist)");
    DWORD written = 0;
    const bool ok = bytes.size() <= (std::numeric_limits<DWORD>::max)() &&
        WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
    const bool closed = CloseHandle(file);
    if (!ok || !closed) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        throw std::runtime_error("Could not write drill file");
    }
}

av::sim::DrillFile prepare_play_copy(std::string_view code, const std::filesystem::path& folder, const nlohmann::json& published)
{
    const auto normalized = normalized_code(code);
    auto drill = av::sim::parse_drill(published, "workshop.json");
    if (normalized_code(drill.item.shareCode) != normalized)
        throw std::runtime_error("Workshop share code does not match drill");
    const auto path = folder / ("workshop-" + normalized + ".json");
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
            throw std::runtime_error("Could not open Workshop drill copy");
        save_drill(code, folder, published);
        return drill;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    const bool valid = GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
        GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart <= 8 * 1024 * 1024;
    std::string bytes(valid ? static_cast<size_t>(size.QuadPart) : 0, '\0');
    DWORD read = 0;
    const bool ok = valid && ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
    CloseHandle(file);
    if (!ok)
        throw std::runtime_error("Workshop drill copy is invalid or has been changed");
    const auto existing = nlohmann::json::parse(bytes, nullptr, false);
    if (existing.is_discarded() || existing != published)
        throw std::runtime_error("Workshop drill copy is invalid or has been changed");
    return drill;
}
}
