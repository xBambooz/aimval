#include "discord_login.hpp"
#include "../client/account_profile.hpp"
#include "../client/duel_account.hpp"

#include <shellapi.h>
#include <winhttp.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <future>
#include <utility>

namespace av::installer {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

enum class Operation { login, poll, cancel, logout };

struct Reply {
    DWORD status{};
    Json body;
};

struct CloseHttp {
    void operator()(HINTERNET handle) const { WinHttpCloseHandle(handle); }
};
using Http = std::unique_ptr<void, CloseHttp>;

Reply post_account(const Json& payload, std::string_view token) {
    const Http session(WinHttpOpen(L"AimVal Launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 2000, 2000, 2000, 5000)) return {};
    const Http connection(WinHttpConnect(session.get(), L"bambooz.dev", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return {};
    const Http request(WinHttpOpenRequest(connection.get(), L"POST", L"/aimval/lobby/account",
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE,
                                     &disable, sizeof(disable))) return {};

    std::wstring headers = L"Content-Type: application/json\r\n";
    if (!token.empty()) {
        if (!aimval::account_hex(token, 48)) return {};
        headers += L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
    }
    auto body = payload.dump();
    const auto size = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(request.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
                           body.data(), size, size, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return {};

    DWORD status{}, length = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            nullptr, &status, &length, nullptr)) return {};
    if (status != 200) return {status, {}};

    std::array<char, 32 * 1024> response;
    DWORD used = 0;
    while (used < response.size()) {
        DWORD count = 0;
        if (!WinHttpReadData(request.get(), response.data() + used,
                            static_cast<DWORD>(response.size() - used), &count)) return {};
        if (!count) return {status, Json::parse(response.data(), response.data() + used, nullptr, false)};
        used += count;
    }
    return {};
}

std::filesystem::path profile_directory() {
    const auto* appdata = _wgetenv(L"APPDATA");
    return appdata && *appdata ? std::filesystem::path(appdata) / L"AimVal" : std::filesystem::path{};
}

std::string text_field(const Json& object, const char* name) {
    const auto it = object.find(name);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

bool open_discord(const std::string& url) {
    if (!aimval::discord_url(url, "https://bambooz.dev/aimval/lobby")) return false;
    const std::wstring address(url.begin(), url.end());
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", address.c_str(),
                                                   nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}
}

struct DiscordLogin::Impl {
    std::filesystem::path directory = profile_directory();
    std::string token, key;
    std::wstring status;
    std::future<Reply> request;
    Operation operation{};
    Clock::time_point expires{}, next_poll{};
    bool canceled{}, local_logout_failed{};

    bool signing_in() const {
        return !canceled && (!key.empty() || (request.valid() &&
               (operation == Operation::login || operation == Operation::poll)));
    }

    void send(Operation op, Json payload, std::string bearer = {}) {
        try {
            request = std::async(std::launch::async, post_account, std::move(payload), std::move(bearer));
            operation = op;
        } catch (const std::system_error&) {
            key.clear();
            if (op != Operation::cancel && !canceled && !local_logout_failed)
                status = L"Could not contact the account service. Try again.";
        }
    }

    void abort(std::wstring message) {
        canceled = true;
        status = std::move(message);
        if (!request.valid() && !key.empty())
            send(Operation::cancel, {{"op", "cancel"}, {"key", std::exchange(key, {})}});
    }

    void revoke(std::string bearer) {
        send(Operation::logout, {{"op", "logout"}}, std::move(bearer));
    }

    void accept(std::string session, const Json& body) {
        if (canceled) {
            revoke(std::move(session));
            return;
        }
        const auto profile = body.find("profile");
        if (profile == body.end() || !aimval::account_hex(text_field(*profile, "id"), 24)) {
            abort(L"Discord sign-in failed. Try again.");
            revoke(std::move(session));
            return;
        }
        if (!aimval::TokenStore::save(aimval::account_token_path(directory), session)) {
            abort(L"Could not save your session.");
            revoke(std::move(session));
            return;
        }
        token = std::move(session);
        status.clear();
        try {
            auto saved = aimval::load_account_profile(directory);
            saved.sign_out();
            saved.apply_lobby_profile(*profile);
            saved.first_launch_seen = true;
            if (aimval::save_account_profile(directory, saved)) return;
        } catch (const std::exception&) {
        }
        status = L"Could not save your profile.";
    }

    void complete(Operation op, const Reply& reply, Clock::time_point now) {
        if (op == Operation::cancel) return;
        if (op == Operation::logout) {
            if (!canceled && !local_logout_failed && (reply.status != 401 &&
                (reply.status != 200 || reply.body.find("ok") == reply.body.end() || reply.body["ok"] != true)))
                status = L"Signed out locally. Could not confirm sign-out with the service.";
            return;
        }
        if (op == Operation::login && reply.status == 200) {
            auto login_key = text_field(reply.body, "key");
            if (aimval::account_hex(login_key, 48)) {
                key = std::move(login_key);
                if (canceled) abort(status);
                else if (!open_discord(text_field(reply.body, "url")))
                    abort(L"Could not open Discord. Try again.");
                else {
                    status = L"Finish signing in with Discord.";
                    next_poll = now + 3s;
                }
                return;
            }
        }
        if (op == Operation::poll && reply.status == 200) {
            auto session = text_field(reply.body, "token");
            if (aimval::account_hex(session, 48)) {
                key.clear();
                accept(std::move(session), reply.body);
                return;
            }
            const auto pending = reply.body.find("pending");
            if (!canceled && pending != reply.body.end() && *pending == true) {
                next_poll = now + 3s;
                return;
            }
        }
        if (reply.status == 409 || reply.status == 410) key.clear();
        if (canceled) abort(status);
        else if (reply.status == 409) abort(L"Sign-in canceled. Try again.");
        else if (reply.status == 410) abort(L"Sign-in expired. Try again.");
        else abort(L"Discord sign-in failed. Try again.");
    }
};

DiscordLogin::DiscordLogin() : impl_(std::make_unique<Impl>()) {
    auto& flow = *impl_;
    if (flow.directory.empty()) return;
    auto token = aimval::TokenStore::load(aimval::account_token_path(flow.directory));
    if (aimval::account_hex(token, 48)) flow.token = std::move(token);
}

DiscordLogin::~DiscordLogin() {
    try {
        cancel();
        while (impl_->request.valid()) {
            impl_->request.wait();
            tick();
        }
    } catch (const std::exception&) {
    }
}

void DiscordLogin::start() {
    auto& flow = *impl_;
    if (busy() || signed_in()) return;
    if (flow.directory.empty()) {
        flow.status = L"Could not open your account folder.";
        return;
    }
    flow.canceled = false;
    flow.local_logout_failed = false;
    flow.expires = Clock::now() + 5min;
    flow.status = L"Opening Discord...";
    flow.send(Operation::login, {{"op", "login"}});
}

void DiscordLogin::cancel() {
    if (signing_in()) impl_->abort(L"Sign-in canceled.");
}

void DiscordLogin::logout() {
    auto& flow = *impl_;
    if (busy() || !signed_in()) return;
    auto bearer = flow.token;
    flow.canceled = false;
    flow.local_logout_failed = false;
    flow.status.clear();
    const auto path = aimval::account_token_path(flow.directory);
    if (aimval::TokenStore::load(path) == bearer) {
        if (!aimval::TokenStore::remove(path)) {
            flow.local_logout_failed = true;
            flow.status = L"Could not remove your saved session.";
        } else {
            try {
                auto profile = aimval::load_account_profile(flow.directory);
                profile.sign_out();
                if (!aimval::save_account_profile(flow.directory, profile))
                    flow.status = L"Could not update your saved profile.";
            } catch (const std::exception&) {
                flow.status = L"Could not update your saved profile.";
            }
        }
    }
    if (!flow.local_logout_failed) flow.token.clear();
    flow.revoke(std::move(bearer));
}

void DiscordLogin::tick() {
    auto& flow = *impl_;
    const auto now = Clock::now();
    if (signing_in() && now >= flow.expires) flow.abort(L"Sign-in expired. Try again.");
    if (flow.request.valid()) {
        if (flow.request.wait_for(0s) != std::future_status::ready) return;
        const auto op = flow.operation;
        Reply reply;
        try {
            reply = flow.request.get();
        } catch (const std::exception&) {
        }
        flow.complete(op, reply, now);
    } else if (!flow.key.empty() && now >= flow.next_poll) {
        flow.send(Operation::poll, {{"op", "poll"}, {"key", flow.key}});
    }
}

bool DiscordLogin::signing_in() const { return impl_->signing_in(); }
bool DiscordLogin::signed_in() const { return !impl_->token.empty(); }
bool DiscordLogin::busy() const { return signing_in() || impl_->request.valid(); }
const std::wstring& DiscordLogin::status() const { return impl_->status; }
}
