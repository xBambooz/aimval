#include "installer.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include <array>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>

namespace av::installer {
namespace {
// WinHTTP codes (12xxx) have no system message, so system_category reports "unknown error".
[[noreturn]] void fail(DWORD err, const char* operation) {
    if (err < WINHTTP_ERROR_BASE || err > WINHTTP_ERROR_LAST) {
        throw std::system_error(err, std::system_category(), operation);
    }
    std::string text;
#ifdef _WIN32
    char* message = nullptr;
    if (FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE |
            FORMAT_MESSAGE_IGNORE_INSERTS, GetModuleHandleW(L"winhttp.dll"), err, 0,
            reinterpret_cast<char*>(&message), 0, nullptr) && message) {
        text = message;
        LocalFree(message);
        while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' ||
                                 text.back() == '.')) text.pop_back();
    }
#else
    switch (err) {
    case ERROR_WINHTTP_TIMEOUT: text = "The connection timed out"; break;
    case ERROR_WINHTTP_NAME_NOT_RESOLVED: text = "The server name could not be found"; break;
    case ERROR_WINHTTP_CANNOT_CONNECT: text = "Could not connect to the server"; break;
    case ERROR_WINHTTP_CONNECTION_ERROR: text = "The connection was lost"; break;
    case ERROR_WINHTTP_SECURE_FAILURE: text = "The secure connection failed"; break;
    default: break;
    }
#endif
    if (text.empty()) text = "network error";
    if (err == ERROR_WINHTTP_SECURE_FAILURE) {
        text += ". Antivirus HTTPS scanning, a VPN or a wrong system clock can cause this";
    }
    throw std::runtime_error(std::string(operation) + ": " + text + " (" + std::to_string(err) + ")");
}
void check(BOOL ok, const char* operation) {
    if (!ok) fail(GetLastError(), operation);
}
struct BackgroundThread {
    BackgroundThread() {
        check(SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN),
              "Set download background mode");
    }
    ~BackgroundThread() { SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); }
};

struct Handle {
    HINTERNET value{};
    Handle() = default;
    explicit Handle(HINTERNET handle, const char* operation) : value(handle) {
        check(handle != nullptr, operation);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(other.value) { other.value = nullptr; }
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (value) WinHttpCloseHandle(value);
            value = other.value;
            other.value = nullptr;
        }
        return *this;
    }
    ~Handle() {
        if (value) WinHttpCloseHandle(value);
    }
};

struct ConnectionKey {
    std::wstring host;
    INTERNET_PORT port{};
    bool secure{};
    bool operator<(const ConnectionKey& other) const {
        return std::tie(host, port, secure) < std::tie(other.host, other.port, other.secure);
    }
};

std::wstring query(HINTERNET request, DWORD field) {
    std::array<wchar_t, 256> text{};
    DWORD size = sizeof(text);
    if (!WinHttpQueryHeaders(request, field, nullptr, text.data(), &size, nullptr)) {
        if (GetLastError() == ERROR_WINHTTP_HEADER_NOT_FOUND) return {};
        check(false, "Read HTTP header");
    }
    return text.data();
}

std::uint64_t number(std::wstring_view text) {
    if (text.empty() || text.find_first_not_of(L"0123456789") != text.npos) {
        throw std::runtime_error("Invalid HTTP length");
    }
    return std::stoull(std::wstring(text));
}
}

struct DownloadSession::Impl {
    Handle session;
    std::map<ConnectionKey, Handle> connections;

    Impl()
        : session(WinHttpOpen(L"AimVal Installer", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0),
                  "Open HTTP session") {
        check(WinHttpSetTimeouts(session.value, 15000, 15000, 15000, 30000), "Set HTTP timeouts");
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
        DWORD http2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
        WinHttpSetOption(session.value, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2, sizeof(http2));
#endif
    }

    HINTERNET connect(const std::wstring& host, INTERNET_PORT port, bool secure, bool& reused) {
        const ConnectionKey key{host, port, secure};
        if (const auto it = connections.find(key); it != connections.end()) {
            reused = true;
            return it->second.value;
        }
        reused = false;
        Handle conn(WinHttpConnect(session.value, host.c_str(), port, 0), "Connect");
        const auto raw = conn.value;
        connections.emplace(key, std::move(conn));
        return raw;
    }

    void drop(const std::wstring& host, INTERNET_PORT port, bool secure) {
        connections.erase(ConnectionKey{host, port, secure});
    }
};

DownloadSession::DownloadSession() : impl_(std::make_unique<Impl>()) {}
DownloadSession::~DownloadSession() = default;

namespace {
std::wstring bearer_header(std::string_view token) {
    if (token.empty() || token.size() > 4096 || token.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~+/=") != token.npos) {
        throw std::runtime_error("Invalid account session.");
    }
    return L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
}

bool dev_download_url(std::wstring_view url) {
    if (!url.starts_with(dev_feed_url)) return false;
    auto path = url.substr(dev_feed_url.size());
    if (path == L"channels.json" || path == L"dev/manifest.json" || path == L"dev/server.json") return true;
    if (!path.starts_with(L"blobs/")) return false;
    path.remove_prefix(6);
    if (path.ends_with(L".zst")) path.remove_suffix(4);
    return path.size() == 64 && path.find_first_not_of(L"0123456789abcdef") == path.npos;
}

void disable_redirects(HINTERNET request) {
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    check(WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)),
          "Disable HTTP redirects");
}
}

DevAccess DownloadSession::dev_access(std::string_view bearer, bool launcher_visibility) {
    const auto headers = bearer_header(bearer);
    bool reused{};
    const auto conn = impl_->connect(L"development.bambooz.dev", INTERNET_DEFAULT_HTTPS_PORT, true, reused);
    const auto path = launcher_visibility ? L"/aimval/launcher-dev" : L"/aimval/access";
    Handle request(WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), "Open access request");
    disable_redirects(request.value);
    check(WinHttpSetTimeouts(request.value, 3000, 3000, 3000, 4000), "Set access timeouts");
    if (!WinHttpSendRequest(request.value, headers.c_str(), static_cast<DWORD>(headers.size()),
                            nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request.value, nullptr)) return DevAccess::unavailable;
    DWORD status{}, size = sizeof(status);
    return WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                               nullptr, &status, &size, nullptr) ? dev_access_status(status) : DevAccess::unavailable;
}

void DownloadSession::download(std::wstring_view url, std::wstring_view access_key,
                               const std::filesystem::path& partial,
                               const std::function<void(std::uint64_t, std::uint64_t)>& progress,
                               const std::atomic<bool>* cancel, const UpdatePause& pause,
                               std::string_view bearer) {
    std::wstring authorization;
    if (!bearer.empty()) {
        if (!access_key.empty() || !dev_download_url(url))
            throw std::runtime_error("Invalid Dev download address.");
        authorization = bearer_header(bearer);
    }
    std::optional<BackgroundThread> background_mode;
    if (background) background_mode.emplace();
    const auto check_cancel = [&] {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            throw std::runtime_error("Download cancelled");
        }
    };
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    check(WinHttpCrackUrl(url.data(), static_cast<DWORD>(url.size()), 0, &parts), "Parse URL");
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && (parts.nScheme != INTERNET_SCHEME_HTTP || host != L"127.0.0.1")) {
        throw std::runtime_error("Download requires HTTPS or loopback HTTP");
    }
    if (access_key.find_first_of(L"\r\n") != access_key.npos ||
        access_key.find(L'\0') != access_key.npos) {
        throw std::runtime_error("Invalid access key");
    }

    std::wstring resource(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) resource.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    bool retried = false;
    int throttled = 0;
    int read_retries = 0;
    int connect_retries = 0;
    int server_retries = 0;
    const auto retry = [&](std::string reason, std::string detail, int attempt, int limit,
                           DWORD delay, std::uint64_t offset) {
        if (notice) notice(reason + ", retrying (" + std::to_string(attempt) + "/" +
            std::to_string(limit) + ")", detail + " offset=" + std::to_string(offset) +
            " wait_ms=" + std::to_string(delay));
        for (DWORD waited = 0; waited < delay; waited += 250) {
            check_cancel();
            if (pause) pause(); // Also checks for a window close during Retry-After.
            Sleep(250);
        }
    };
    for (;;) {
        while (pause && pause()) {
            check_cancel();
            Sleep(250);
        }
        check_cancel();
        if (retry_at && retry_at->load() > GetTickCount64()) {
            if (notice) notice("Waiting for server", "Shared rate limit");
            while (retry_at->load() > GetTickCount64()) {
                check_cancel();
                if (pause) pause();
                Sleep(250);
            }
            continue;
        }
        auto offset = std::filesystem::exists(partial) ? std::filesystem::file_size(partial) : 0;
        bool reused = false;
        const auto conn = impl_->connect(host, parts.nPort, secure, reused);
        Handle request(WinHttpOpenRequest(conn, L"GET", resource.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0),
            "Open download request");
        disable_redirects(request.value);

        std::wstring headers = L"Accept-Encoding: identity\r\n" + authorization;
        if (!access_key.empty()) headers += L"X-AimVal-Key: " + std::wstring(access_key) + L"\r\n";
        if (offset) headers += L"Range: bytes=" + std::to_wstring(offset) + L"-\r\n";

        if (!WinHttpSendRequest(request.value, headers.c_str(), static_cast<DWORD>(headers.size()),
                nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(request.value, nullptr)) {
            const DWORD err = GetLastError();
            impl_->drop(host, parts.nPort, secure);
            if (reused && !retried) {
                retried = true;
                retry("Connection lost", "WinHTTP " + std::to_string(err), 1, 1, 0, offset);
                continue;
            }
            const bool transient = err == ERROR_WINHTTP_TIMEOUT || err == ERROR_WINHTTP_CANNOT_CONNECT ||
                err == ERROR_WINHTTP_CONNECTION_ERROR || err == ERROR_WINHTTP_NAME_NOT_RESOLVED;
            if (transient && connect_retries < 3) {
                ++connect_retries;
                retry("Connection failed", "WinHTTP " + std::to_string(err), connect_retries,
                      3, 1000u << (connect_retries - 1), offset);
                continue;
            }
            fail(err, "Receive download response");
        }

        const auto status = number(query(request.value, WINHTTP_QUERY_STATUS_CODE));
        const auto range = query(request.value, WINHTTP_QUERY_CONTENT_RANGE);
        const auto length = query(request.value, WINHTTP_QUERY_CONTENT_LENGTH);
        if (status == 416 && offset && range == L"bytes */" + std::to_wstring(offset)) return;

        std::optional<std::uint64_t> expected;
        if (!length.empty()) expected = number(length);
        if (status == 206 && offset) {
            const auto prefix = L"bytes " + std::to_wstring(offset) + L"-";
            const auto slash = range.find('/');
            if (!range.starts_with(prefix) || slash == range.npos || slash <= prefix.size()) {
                throw std::runtime_error("Unexpected HTTP resume range");
            }
            const auto last = number(std::wstring_view(range).substr(prefix.size(), slash - prefix.size()));
            const auto total = number(std::wstring_view(range).substr(slash + 1));
            if (total <= offset || last != total - 1 || (expected && *expected != total - offset)) {
                throw std::runtime_error("Inconsistent HTTP resume range");
            }
            expected = total - offset;
        } else if (status == 200) {
            if (offset && notice) notice("Restarting file", "HTTP 200 ignored Range at " +
                                         std::to_string(offset));
            offset = 0;
        } else if ((status == 429 || status == 503) && throttled < 8) {
            // Server rate limit: wait (Retry-After when given, else backoff) and try again.
            DWORD wait = 1000u << (throttled < 5 ? throttled : 5);
            const auto after = query(request.value, WINHTTP_QUERY_RETRY_AFTER);
            if (!after.empty() && after.size() < 4 &&
                after.find_first_not_of(L"0123456789") == after.npos) {
                wait = static_cast<DWORD>(std::stoul(after)) * 1000u;
            }
            // The server can round the last fraction of a Retry-After second down to zero.
            if (!wait) wait = 1000;
            if (wait > 60000) wait = 60000;
            if (retry_at) {
                const auto until = GetTickCount64() + wait;
                auto previous = retry_at->load();
                while (previous < until && !retry_at->compare_exchange_weak(previous, until)) {}
            }
            ++throttled;
            retry("Server busy", "HTTP " + std::to_string(status), throttled, 8, wait, offset);
            continue;
        } else if ((status == 408 || status == 500 || status == 502 || status == 504 ||
                    (status >= 520 && status <= 524)) && server_retries < 3) {
            ++server_retries;
            retry("Server error", "HTTP " + std::to_string(status), server_retries,
                  3, 500u << (server_retries - 1), offset);
            continue;
        } else if (status == 401 || status == 403) {
            throw HttpAccessDenied(static_cast<int>(status),
                "Access denied by the server (HTTP " + std::to_string(status) + ").");
        } else {
            throw std::runtime_error("Download HTTP status " + std::to_string(status));
        }

        std::ofstream output(partial, std::ios::binary | (offset ? std::ios::app : std::ios::trunc));
        if (!output) throw std::runtime_error("Cannot open partial download");
        std::array<char, 65536> buffer;
        std::uint64_t received = 0;
        bool paused = false;
        DWORD read_error = ERROR_SUCCESS;
        for (;;) {
            check_cancel();
            if (pause && pause()) {
                paused = true;
                break;
            }
            DWORD count = 0;
            if (!WinHttpReadData(request.value, buffer.data(), buffer.size(), &count)) {
                read_error = GetLastError();
                break;
            }
            if (!count) break;
            received += count;
            if (expected && received > *expected) throw std::runtime_error("Oversized download");
            output.write(buffer.data(), count);
            if (!output) throw std::runtime_error("Write failed for partial download");
            if (progress) progress(offset + received, count);
        }
        output.close();
        if (!output) throw std::runtime_error("Could not close partial download");
        if (paused) {
            retried = false;
            continue; // Close the HTTP response and resume from the saved byte offset.
        }
        if (read_error || (expected && received != *expected)) {
            const bool transient = !read_error || read_error == ERROR_WINHTTP_TIMEOUT ||
                read_error == ERROR_WINHTTP_CONNECTION_ERROR || read_error == ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
            if (transient && read_retries++ < 4) {
                impl_->drop(host, parts.nPort, secure);
                retry(read_error == ERROR_WINHTTP_TIMEOUT ? "Connection stalled" : "Download interrupted",
                      read_error ? "WinHTTP " + std::to_string(read_error) : "Incomplete HTTP body",
                      read_retries, 4, 500u << (read_retries - 1), offset + received);
                continue;
            }
            if (read_error) fail(read_error, "Read download");
            throw std::runtime_error("Incomplete download");
        }
        return;
    }
}

void download(std::wstring_view url, std::wstring_view access_key,
              const std::filesystem::path& partial,
              const std::function<void(std::uint64_t)>& progress) {
    DownloadSession session;
    session.download(url, access_key, partial,
                     progress ? [&, progress](std::uint64_t total, std::uint64_t) { progress(total); }
                              : std::function<void(std::uint64_t, std::uint64_t)>{},
                     nullptr, {});
}
}
