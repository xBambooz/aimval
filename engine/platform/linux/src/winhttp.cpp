#include <winhttp.h>

#include "win32_error.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace {

struct Timeouts {
    long connect_ms{60'000};
    long receive_ms{30'000};
};

// Keeps finished connections, so a batch of small files does not redo TLS for each one.
struct Share {
    CURLSH* handle = curl_share_init();
    std::mutex mutexes[CURL_LOCK_DATA_LAST];

    Share()
    {
        curl_share_setopt(handle, CURLSHOPT_USERDATA, this);
        curl_share_setopt(handle, CURLSHOPT_LOCKFUNC,
            +[](CURL*, curl_lock_data data, curl_lock_access, void* self) {
                static_cast<Share*>(self)->mutexes[data].lock();
            });
        curl_share_setopt(handle, CURLSHOPT_UNLOCKFUNC, +[](CURL*, curl_lock_data data, void* self) {
            static_cast<Share*>(self)->mutexes[data].unlock();
        });
        curl_share_setopt(handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
        curl_share_setopt(handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
    }
    ~Share() { curl_share_cleanup(handle); }
};

struct Handle {
    virtual ~Handle() = default;
    Timeouts timeouts;
};

struct Session : Handle {
    std::string agent;
    std::shared_ptr<Share> share = std::make_shared<Share>();
};

struct Connection : Handle {
    std::string agent;
    std::string host;
    INTERNET_PORT port{};
    std::shared_ptr<Share> share;
    // Requests on one connection run one after another, so they can reuse its sockets.
    std::shared_ptr<CURLM> multi{curl_multi_init(), curl_multi_cleanup};
};

struct Request : Handle {
    std::shared_ptr<Share> share;
    std::shared_ptr<CURLM> multi;
    CURL* easy = curl_easy_init();
    curl_slist* headers{};
    std::string body;
    std::map<std::string, std::string> response;
    std::string data;
    std::size_t used{};
    bool added{};
    bool headers_done{};
    bool finished{};
    bool paused{};
    CURLcode result{CURLE_OK};

    ~Request() override
    {
        if (added) curl_multi_remove_handle(multi.get(), easy);
        curl_easy_cleanup(easy);
        curl_slist_free_all(headers);
    }
};

constexpr std::size_t read_ahead = 1024 * 1024;

std::string narrow(LPCWSTR text) { return std::filesystem::path(text).string(); }

DWORD http_error(CURLcode code)
{
    switch (code) {
    case CURLE_OPERATION_TIMEDOUT: return ERROR_WINHTTP_TIMEOUT;
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY: return ERROR_WINHTTP_NAME_NOT_RESOLVED;
    case CURLE_COULDNT_CONNECT: return ERROR_WINHTTP_CANNOT_CONNECT;
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_PEER_FAILED_VERIFICATION: return ERROR_WINHTTP_SECURE_FAILURE;
    case CURLE_WEIRD_SERVER_REPLY: return ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
    default: return ERROR_WINHTTP_CONNECTION_ERROR;
    }
}

std::size_t on_header(char* text, std::size_t, std::size_t size, void* self)
{
    auto& request = *static_cast<Request*>(self);
    std::string_view line(text, size);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
    if (line.starts_with("HTTP/")) {
        request.response.clear();
    } else if (line.empty()) {
        long status = 0;
        curl_easy_getinfo(request.easy, CURLINFO_RESPONSE_CODE, &status);
        request.headers_done = status >= 200;
    } else if (const auto colon = line.find(':'); colon != line.npos) {
        std::string name(line.substr(0, colon));
        std::ranges::transform(name, name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
        auto value = line.substr(colon + 1);
        while (value.starts_with(' ')) value.remove_prefix(1);
        request.response[name] = value;
    }
    return size;
}

std::size_t on_body(char* text, std::size_t, std::size_t size, void* self)
{
    auto& request = *static_cast<Request*>(self);
    if (request.data.size() - request.used >= read_ahead) {
        request.paused = true;
        return CURL_WRITEFUNC_PAUSE;
    }
    request.data.append(text, size);
    return size;
}

// Runs the transfer until `done`, its end, or nothing has arrived for the receive timeout.
template<class Done>
bool run(Request& request, Done done)
{
    while (!done() && !request.finished) {
        int running = 0;
        if (curl_multi_perform(request.multi.get(), &running) != CURLM_OK) {
            set_last_error(ERROR_WINHTTP_CONNECTION_ERROR);
            return false;
        }
        int left = 0;
        while (const auto* message = curl_multi_info_read(request.multi.get(), &left)) {
            if (message->msg == CURLMSG_DONE && message->easy_handle == request.easy) {
                request.finished = true;
                request.result = message->data.result;
            }
        }
        if (!done() && !request.finished) curl_multi_poll(request.multi.get(), nullptr, 0, 1000, nullptr);
    }
    if (request.finished && request.result != CURLE_OK) {
        set_last_error(http_error(request.result));
        return false;
    }
    return true;
}

}

BOOL WinHttpCrackUrl(LPCWSTR url, DWORD length, DWORD flags, URL_COMPONENTS* parts)
{
    const std::wstring_view text = length ? std::wstring_view(url, length) : std::wstring_view(url);
    const auto fail = [] { set_last_error(ERROR_WINHTTP_INVALID_SERVER_RESPONSE); return FALSE; };
    const auto scheme = text.find(L"://");
    if (scheme == text.npos) return fail();
    const auto name = text.substr(0, scheme);
    if (name == L"https") parts->nScheme = INTERNET_SCHEME_HTTPS;
    else if (name == L"http") parts->nScheme = INTERNET_SCHEME_HTTP;
    else return fail();

    const auto start = scheme + 3;
    const auto path = std::min(text.find_first_of(L"/?#", start), text.size());
    auto host = text.substr(start, path - start);
    if (host.find(L'@') != host.npos && (flags & ICU_REJECT_USERPWD)) return fail();
    if (const auto user = host.rfind(L'@'); user != host.npos) host.remove_prefix(user + 1);
    parts->nPort = parts->nScheme == INTERNET_SCHEME_HTTPS ? 443 : 80;
    if (const auto colon = host.rfind(L':'); colon != host.npos && host.back() != L']') {
        unsigned port = 0;
        for (const auto digit : host.substr(colon + 1)) {
            if (digit < L'0' || digit > L'9' || port > 65535) return fail();
            port = port * 10 + (digit - L'0');
        }
        if (!port || port > 65535) return fail();
        parts->nPort = static_cast<INTERNET_PORT>(port);
        host = host.substr(0, colon);
    }
    if (host.empty()) return fail();
    const auto extra = std::min(text.find_first_of(L"?#", path), text.size());
    const auto set = [](LPWSTR& out, DWORD& size, std::wstring_view value) {
        if (!size) return;
        out = const_cast<LPWSTR>(value.data());
        size = static_cast<DWORD>(value.size());
    };
    set(parts->lpszHostName, parts->dwHostNameLength, host);
    set(parts->lpszUrlPath, parts->dwUrlPathLength, text.substr(path, extra - path));
    set(parts->lpszExtraInfo, parts->dwExtraInfoLength, text.substr(extra));
    return TRUE;
}

HINTERNET WinHttpOpen(LPCWSTR agent, DWORD, LPCWSTR, LPCWSTR, DWORD)
{
    static const auto ready = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (ready != CURLE_OK) return nullptr;
    auto session = std::make_unique<Session>();
    session->agent = narrow(agent);
    return static_cast<Handle*>(session.release());
}

BOOL WinHttpSetTimeouts(HINTERNET handle, int resolve, int connect, int, int receive)
{
    static_cast<Handle*>(handle)->timeouts = {static_cast<long>(resolve) + connect, receive};
    return TRUE;
}

HINTERNET WinHttpConnect(HINTERNET handle, LPCWSTR host, INTERNET_PORT port, DWORD)
{
    const auto& session = static_cast<Session&>(*static_cast<Handle*>(handle));
    auto connection = std::make_unique<Connection>();
    connection->timeouts = session.timeouts;
    connection->agent = session.agent;
    connection->share = session.share;
    connection->host = narrow(host);
    connection->port = port;
    return static_cast<Handle*>(connection.release());
}

HINTERNET WinHttpOpenRequest(HINTERNET handle, LPCWSTR method, LPCWSTR path, LPCWSTR, LPCWSTR, LPCWSTR*, DWORD flags)
{
    const auto& connection = static_cast<Connection&>(*static_cast<Handle*>(handle));
    auto request = std::make_unique<Request>();
    request->timeouts = connection.timeouts;
    request->share = connection.share;
    request->multi = connection.multi;
    const bool secure = (flags & WINHTTP_FLAG_SECURE) != 0;
    const auto target = narrow(path);
    const auto url = std::string(secure ? "https://" : "http://") + connection.host + ':' +
        std::to_string(connection.port) + (target.starts_with('/') ? "" : "/") + target;
    auto* easy = request->easy;
    curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
    curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, secure ? "https" : "http");
    curl_easy_setopt(easy, CURLOPT_USERAGENT, connection.agent.c_str());
    curl_easy_setopt(easy, CURLOPT_SHARE, connection.share->handle);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_PATH_AS_IS, 1L);
    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, request.get());
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, request.get());
    if (std::wstring_view(method) != L"GET") curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, narrow(method).c_str());
    return static_cast<Handle*>(request.release());
}

BOOL WinHttpSetOption(HINTERNET, DWORD, void*, DWORD) { return TRUE; }

BOOL WinHttpSendRequest(HINTERNET handle, LPCWSTR headers, DWORD length, void* body, DWORD body_length, DWORD, DWORD_PTR)
{
    auto& request = static_cast<Request&>(*static_cast<Handle*>(handle));
    if (headers) {
        const std::wstring_view wide = length == DWORD(-1) ? std::wstring_view(headers) : std::wstring_view(headers, length);
        const auto text = std::filesystem::path(wide).string();
        for (std::size_t at = 0; at < text.size();) {
            const auto end = std::min(text.find("\r\n", at), text.size());
            if (end > at) request.headers = curl_slist_append(request.headers, text.substr(at, end - at).c_str());
            at = end + 2;
        }
    }
    auto* easy = request.easy;
    if (body) {
        request.body.assign(static_cast<const char*>(body), body_length);
        curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size()));
        curl_easy_setopt(easy, CURLOPT_POSTFIELDS, request.body.data());
        request.headers = curl_slist_append(request.headers, "Expect:");
    }
    curl_easy_setopt(easy, CURLOPT_HTTPHEADER, request.headers);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, request.timeouts.connect_ms);
    // WinHTTP times out a silent connection, not a long download.
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, std::max(1L, (request.timeouts.receive_ms + 999) / 1000));
    request.added = curl_multi_add_handle(request.multi.get(), easy) == CURLM_OK;
    if (!request.added) set_last_error(ERROR_WINHTTP_CONNECTION_ERROR);
    return request.added;
}

BOOL WinHttpReceiveResponse(HINTERNET handle, void*)
{
    auto& request = static_cast<Request&>(*static_cast<Handle*>(handle));
    return run(request, [&] { return request.headers_done; });
}

BOOL WinHttpQueryHeaders(HINTERNET handle, DWORD level, LPCWSTR, void* out, DWORD* size, DWORD*)
{
    const auto& request = static_cast<Request&>(*static_cast<Handle*>(handle));
    const DWORD field = level & ~WINHTTP_QUERY_FLAG_NUMBER;
    std::string value;
    if (field == WINHTTP_QUERY_STATUS_CODE) {
        long status = 0;
        curl_easy_getinfo(request.easy, CURLINFO_RESPONSE_CODE, &status);
        value = std::to_string(status);
    } else {
        const auto found = request.response.find(field == WINHTTP_QUERY_CONTENT_LENGTH ? "content-length" :
            field == WINHTTP_QUERY_CONTENT_RANGE ? "content-range" : "retry-after");
        if (found == request.response.end()) {
            set_last_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
            return FALSE;
        }
        value = found->second;
    }
    if (level & WINHTTP_QUERY_FLAG_NUMBER) {
        DWORD number = 0;
        if (std::from_chars(value.data(), value.data() + value.size(), number).ec != std::errc{}) return FALSE;
        std::memcpy(out, &number, sizeof(number));
        *size = sizeof(number);
        return TRUE;
    }
    const auto text = std::filesystem::path(value).wstring();
    const auto bytes = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    if (!out || *size < bytes + sizeof(wchar_t)) {
        *size = static_cast<DWORD>(bytes + sizeof(wchar_t));
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    std::memcpy(out, text.c_str(), bytes + sizeof(wchar_t));
    *size = bytes;
    return TRUE;
}

BOOL WinHttpReadData(HINTERNET handle, void* out, DWORD size, DWORD* read)
{
    auto& request = static_cast<Request&>(*static_cast<Handle*>(handle));
    *read = 0;
    if (request.used == request.data.size()) {
        request.data.clear();
        request.used = 0;
        if (std::exchange(request.paused, false)) curl_easy_pause(request.easy, CURLPAUSE_CONT);
        if (!run(request, [&] { return !request.data.empty(); })) return FALSE;
    }
    *read = static_cast<DWORD>(std::min<std::size_t>(size, request.data.size() - request.used));
    std::memcpy(out, request.data.data() + request.used, *read);
    request.used += *read;
    return TRUE;
}

BOOL WinHttpCloseHandle(HINTERNET handle)
{
    delete static_cast<Handle*>(handle);
    return TRUE;
}
