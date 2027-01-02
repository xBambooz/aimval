#pragma once

#include "lobby_http.hpp"
#include "menus.hpp"
#include "online_session.hpp"
#include "av/input/raw_input.hpp"
#include <commctrl.h>
#include <future>
#include <utility>

namespace aimval {

class ScoreboardMenu {
    using Json = nlohmann::json;
    using Clock = std::chrono::steady_clock;
    std::future<Json> pending;
    std::uint64_t generation{}, sent{}, session{};
    av::net::Tag nonce{};
    ScoreboardMode mode{};
    int seat{-1};
    HWND window;
    ScoreboardPointer pointer;
    int wheel_delta{};
    bool reporting{}, staff{}, watching{};
    std::string target, operation, confirm, notice;
    Clock::time_point next{};
    Menus::PlayerMenu view;

    static LRESULT CALLBACK message(HWND window, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR, DWORD_PTR self)
    {
        auto& menu = *reinterpret_cast<ScoreboardMenu*>(self);
        if (menu.hits) {
            auto& input = menu.pointer;
            if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && !wp) || msg == WM_SIZE) {
                input.interrupt();
                menu.wheel_delta = 0;
            }
            if (input.interrupted) return DefSubclassProc(window, msg, wp, lp);
            if (msg == WM_MOUSEWHEEL && GetForegroundWindow() == window) {
                menu.wheel_delta += short(HIWORD(wp));
                return 0;
            }
            const ScoreboardPointer::Point point{short(LOWORD(lp)), short(HIWORD(lp))};
            if (msg == WM_LBUTTONDOWN) input.press(input.left, point);
            if (msg == WM_RBUTTONDOWN) input.press(input.right, point);
            if (msg == WM_MBUTTONDOWN) input.middle = true;
            if (msg == WM_KEYDOWN && wp == VK_ESCAPE && !(lp & (1 << 30))) input.escape = true;
        }
        return DefSubclassProc(window, msg, wp, lp);
    }

    void close()
    {
        ++generation;
        view = {};
        session = 0;
        target.clear();
        confirm.clear();
        notice.clear();
        reporting = staff = watching = false;
    }

    void send(std::string op, const std::filesystem::path& root, const std::wstring& endpoint)
    {
        std::string hex;
        for (unsigned char byte : nonce) hex += std::format("{:02x}", byte);
        Json body{{"nonce", hex}, {"op", op}};
        if (op != "roster") {
            body["target"] = target;
            body["session"] = std::to_string(session);
        }
        if (op == "report") body["reason"] = view.name + " | " + confirm;
        operation = op;
        sent = generation;
        pending = std::async(std::launch::async, [root, endpoint, body = std::move(body)] {
            return Lobby(root, endpoint).post(L"/moderation", body);
        });
    }

    void receive(const Json& reply)
    {
        if (operation == "roster") {
            staff = moderation_staff(reply);
            target = moderation_target(reply, session, seat);
            if (target.empty()) notice = "Player unavailable";
        } else if (operation == "flags") {
            view.rows = {"Back"};
            for (const auto& flag : reply.at("flags")) {
                if (view.rows.size() == 9) break;
                view.rows.push_back(std::format("{}  VL {}  Tick {}", flag.at("rule").get<std::string>(),
                    flag.at("vl").dump(), flag.at("tick").dump()));
            }
            if (view.rows.size() == 1) view.rows.push_back("No flags");
            next = Clock::now() + std::chrono::seconds(2);
        } else {
            notice = reply.value("ok", false) ? (operation == "report" ? "Report sent" : "Action completed")
                                              : "Action failed";
        }
    }

public:
    explicit ScoreboardMenu(HWND owner) : window(owner)
    {
        if (!SetWindowSubclass(window, message, 0, reinterpret_cast<DWORD_PTR>(this)))
            throw std::runtime_error("Could not listen for scoreboard cursor input");
    }

    ~ScoreboardMenu() { RemoveWindowSubclass(window, message, 0); }

    bool take_middle() { return std::exchange(pointer.middle, false); }
    int take_wheel()
    {
        const int notches = wheel_delta / WHEEL_DELTA;
        wheel_delta %= WHEEL_DELTA;
        return notches;
    }
    bool take_escape() { return std::exchange(pointer.escape, false); }
    auto take_left_click() { return std::exchange(pointer.left, std::nullopt); }
    auto take_right_click() { return std::exchange(pointer.right, std::nullopt); }
    bool focus_interrupted() const { return pointer.interrupted; }

    static std::vector<std::string> actions(bool privileged, bool muted)
    {
        std::vector<std::string> rows{"Report", muted ? "Unmute chat" : "Mute chat"};
        if (privileged) rows.insert(rows.end(),
            {"Kick", "Server mute", "Ban account", "Permanent IP ban", "Live flags"});
        return rows;
    }

    std::shared_ptr<ScoreboardHits> hits;

    void reset()
    {
        wheel_delta = 0;
        if (hits) close();
        hits.reset();
        pointer = {};
    }

    Menus::PlayerMenu update(OnlineSession& online, ScoreboardMode current,
                             LobbyChat& chat, const std::filesystem::path& root,
                             const std::wstring& endpoint)
    {
        const auto& client = online.client();
        const auto& players = client.latest().players;
        const int opponent = 1 - int(client.seat() % 2);
        if (hits && (current != mode || nonce != online.room_nonce())) {
            reset();
            return {};
        }
        if (!hits) {
            hits = std::make_shared<ScoreboardHits>();
            nonce = online.room_nonce();
            mode = current;
        }
        const auto present = [&] {
            if (client.latest().deathmatchActive)
                return std::ranges::any_of(client.latest().deathmatch, [&](const auto& row) {
                    return !row.bot && row.player.id == session;
                });
            if (seat >= 0) return seat == opponent && players[seat].id == session;
            return std::ranges::find(client.roster(), session, &av::net::ArenaRow::session) != client.roster().end();
        };
        if (session && !present()) close();
        const auto click = take_left_click();
        const auto rightClick = take_right_click();
        const auto previous_rows = click ? view.rows : std::vector<std::string>{};
        const int previous_x = view.x, previous_y = view.y;
        if (pending.valid() && pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto result = pending.get();
                if (sent == generation) receive(result);
            } catch (const std::exception& error) {
                if (sent == generation) {
                    static constexpr std::array<std::string_view, 8> messages{
                        "Player unavailable", "Session ended", "Report limit reached", "Invalid report",
                        "Staff only", "Protected player", "Account required for account ban",
                        "Server unavailable"};
                    const std::string_view detail = error.what();
                    notice = std::ranges::find(messages, detail) == messages.end() ? "Request failed" : detail;
                }
            }
        }
        POINT p{};
        RECT rect{};
        if (!GetCursorPos(&p) || !ScreenToClient(window, &p) || !GetClientRect(window, &rect)) return {};
        if (rightClick) {
            close();
            if (auto name = hits->right_click(true, float(rightClick->x), float(rightClick->y))) {
                session = name->session;
                seat = mode == ScoreboardMode::arena || client.latest().deathmatchActive ? -1 : opponent;
                if (!present()) { close(); return {}; }
                view.name = name->label;
                view.x = rightClick->x;
                view.y = rightClick->y;
            }
        }
        if (!session) return {};
        if (!pending.valid() && notice.empty()) {
            if (target.empty()) send("roster", root, endpoint);
            else if (watching && Clock::now() >= next) send("flags", root, endpoint);
        }
        static constexpr std::array ops{"report", "local", "kick", "mute", "ban", "ipban", "flags"};
        if (!notice.empty()) view.rows = {notice};
        else if (!watching && pending.valid()) view.rows = {"Loading..."};
        else if (reporting) view.rows = {"Cheating", "Abusive chat", "Disruptive play", "Cancel"};
        else if (!confirm.empty()) view.rows = {
            confirm == "ipban" ? "Confirm permanent IP ban" :
            confirm == "ban" ? "Confirm account ban" :
            confirm == "mute" ? "Confirm server mute" : "Confirm kick", "Cancel"};
        else if (!watching) view.rows = actions(staff, chat.muted(target));
        int duel_rows = 0;
        auto first_choice = av::net::ArenaChoice::challenge;
        if (mode == ScoreboardMode::arena && !reporting && !watching && confirm.empty()) {
            const auto& rows = client.roster();
            const auto me = std::ranges::find(rows, client.id(), &av::net::ArenaRow::session);
            const auto other = std::ranges::find(rows, session, &av::net::ArenaRow::session);
            if (me != rows.end() && other != rows.end() && session != client.id()) {
                if (me->partner == session || me->challenge == session) {
                    first_choice = av::net::ArenaChoice::unpair;
                    view.rows.insert(view.rows.begin(), me->partner ? "End pairing" : "Cancel challenge");
                    duel_rows = 1;
                } else if (!me->partner && !other->partner && !me->spectator && !other->spectator
                           && !client.arena_afk(client.id()) && !client.arena_afk(session)) {
                    if (other->challenge == client.id()) {
                        first_choice = av::net::ArenaChoice::accept;
                        view.rows.insert(view.rows.begin(), {"Accept duel", "Decline duel"});
                        duel_rows = 2;
                    } else {
                        view.rows.insert(view.rows.begin(), "Challenge to duel");
                        duel_rows = 1;
                    }
                }
            }
        }
        const int h = view.height * (1 + int(view.rows.size()));
        view.x = std::clamp(view.x, 0, std::max(0, int(rect.right) - view.width));
        view.y = std::clamp(view.y, 0, std::max(0, int(rect.bottom) - h));
        const auto row_at = [&](auto point) {
            return point.x >= view.x && point.x < view.x + view.width &&
                   point.y >= view.y && point.y < view.y + h
                ? (int(point.y) - view.y) / view.height - 1 : -1;
        };
        view.hover = row_at(p);
        if (!click || rightClick || previous_rows != view.rows ||
            previous_x != view.x || previous_y != view.y) return view;
        const int clicked = row_at(*click);
        if (clicked >= 0 && clicked < duel_rows) {
            online.arena_choice(clicked == 0 ? first_choice : av::net::ArenaChoice::unpair, session);
            close();
            return {};
        }
        const int row = clicked - duel_rows;
        if (row < 0 || !notice.empty()) close();
        else if (watching) {
            if (!row) {
                ++generation;
                watching = false;
                view.rows = actions(staff, chat.muted(target));
            }
        } else if (pending.valid()) {
            return view;
        } else if (reporting) {
            reporting = false;
            if (row != 3) {
                confirm = view.rows[row];
                send("report", root, endpoint);
                confirm.clear();
            }
        } else if (!confirm.empty()) {
            if (!row) send(confirm, root, endpoint);
            confirm.clear();
        } else if (row == 1) {
            chat.toggle_mute(target);
            close();
        } else if (row == 6) {
            watching = true;
            next = {};
            view.rows = {"Back", "Loading..."};
        } else if (row >= 2) confirm = ops[row];
        else reporting = true;
        return view;
    }
};

}
