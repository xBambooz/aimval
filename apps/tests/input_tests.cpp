#include "av/input/raw_input.hpp"
#include "av/core/json.hpp"
#include "av/platform/window.hpp"
#include "menu_side_button.hpp"
#include "player_settings.hpp"
#include "render_thread.hpp"

#include <doctest/doctest.h>
#include <commctrl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <random>
#include <span>
#include <thread>
#include <tuple>
#include <vector>

namespace av::detail {
struct RawInputTestAccess {
    static bool drain_passive(RawInput& input, decltype(&GetRawInputBuffer) read)
    {
        input.begin_sample();
        if (!input.drain_buffered(false, read)) return false;
        // The hidden window cannot pass the production foreground check.
        input.finish_passive_side_buttons(true);
        return true;
    }
};
}

namespace {
thread_local std::span<const RAWINPUT> pending_replay;

UINT WINAPI read_replay(PRAWINPUT data, PUINT size, UINT header_size)
{
    if (pending_replay.empty()) return 0;
    const auto reports = pending_replay.first(std::min<std::size_t>(pending_replay.size(), 64));
    if (header_size != sizeof(RAWINPUTHEADER) || *size < reports.size_bytes()) return UINT(-1);
    std::memcpy(data, reports.data(), reports.size_bytes());
    pending_replay = pending_replay.subspan(reports.size());
    return static_cast<UINT>(reports.size());
}

struct ReplayMessages {
    std::vector<WPARAM> posted;
    std::vector<unsigned> side_presses;

    static LRESULT CALLBACK observe(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR self)
    {
        auto& messages = *reinterpret_cast<ReplayMessages*>(self);
        if (message == WM_APP + 21) {
            messages.posted.push_back(wp);
            return 0;
        }
        const auto side = aimval::menu_side_button(message, wp, lp);
        if (side && message != WM_XBUTTONUP) messages.side_presses.push_back(side);
        if (message == WM_NCDESTROY) RemoveWindowSubclass(window, observe, id);
        return DefSubclassProc(window, message, wp, lp);
    }
};

unsigned clip_calls{};
bool mouse_clipped{};
RECT current_clip{};

BOOL WINAPI read_clip(RECT* bounds)
{
    *bounds = current_clip;
    return TRUE;
}

BOOL WINAPI record_clip(const RECT* bounds)
{
    ++clip_calls;
    mouse_clipped = bounds != nullptr;
    if (bounds) current_clip = *bounds;
    return TRUE;
}
}

TEST_CASE("Raw input releases mouse clipping on focus loss and minimize")
{
    av::detail::MouseClip clip;
    const RECT bounds{0, 0, 128, 128};
    clip_calls = 0;
    clip.update(&bounds, record_clip, read_clip);
    REQUIRE(mouse_clipped);
    CHECK(clip.on_window_message(WM_ACTIVATE, WA_INACTIVE, record_clip, read_clip));
    CHECK_FALSE(mouse_clipped);
    clip.update(&bounds, record_clip, read_clip);
    REQUIRE(mouse_clipped);
    CHECK(clip.on_window_message(WM_SIZE, SIZE_MINIMIZED, record_clip, read_clip));
    CHECK_FALSE(mouse_clipped);
    clip.update(&bounds, record_clip, read_clip);
    REQUIRE(mouse_clipped);
    CHECK(clip.on_window_message(WM_ENTERMENULOOP, 0, record_clip, read_clip));
    CHECK_FALSE(mouse_clipped);
    CHECK(clip_calls == 6);
}

TEST_CASE("Raw input leaves a replacement cursor clip owned by the new foreground window")
{
    av::detail::MouseClip clip;
    const RECT bounds{50, 50, 200, 200};
    clip_calls = 0;
    clip.update(&bounds, record_clip, read_clip);
    const RECT replacement{300, 30, 600, 200};
    current_clip = replacement;
    CHECK(clip.on_window_message(WM_ACTIVATEAPP, FALSE, record_clip, read_clip));
    CHECK(clip.on_window_message(WM_KILLFOCUS, 0, record_clip, read_clip));
    CHECK_FALSE(clip.on_window_message(WM_ACTIVATEAPP, TRUE, record_clip, read_clip));
    CHECK(clip_calls == 1);
    CHECK(EqualRect(&current_clip, &replacement));
    // Reacquisition must actually install our own clip again.
    clip.update(&bounds, record_clip, read_clip);
    CHECK(clip_calls == 2);
    CHECK(EqualRect(&current_clip, &bounds));
}

TEST_CASE("Raw input releases held keys only once and discards partial wheel notches")
{
    av::RawInput input(nullptr);
    std::array<RAWINPUT, 2> records{};
    records[0].header = {RIM_TYPEMOUSE, sizeof(RAWINPUT)};
    records[0].data.mouse.usButtonFlags = RI_MOUSE_WHEEL | RI_MOUSE_LEFT_BUTTON_DOWN;
    records[0].data.mouse.usButtonData = WHEEL_DELTA / 2;
    records[1].header = {RIM_TYPEKEYBOARD, sizeof(RAWINPUT)};
    records[1].data.keyboard.VKey = 'W';
    input.begin_sample();
    input.consume(std::as_bytes(std::span{records}), 2, 10);
    REQUIRE(input.sample().edges.size() == 2);
    CHECK(input.sample().wheel == 0);
    input.begin_sample();
    input.release_state(11);
    input.release_state(12);
    REQUIRE(input.sample().edges.size() == 2);
    CHECK(input.sample().edges[0].key == VK_LBUTTON);
    CHECK(input.sample().edges[1].key == 'W');
    for (const auto& edge : input.sample().edges) {
        CHECK_FALSE(edge.down);
        CHECK(edge.qpc == 11);
    }
    input.begin_sample();
    input.consume(std::as_bytes(std::span{records}), 2, 13);
    CHECK(input.sample().edges.size() == 2);
    CHECK(input.sample().wheel == 0);
    input.begin_sample();
    input.consume(std::as_bytes(std::span{records}), 2, 14);
    CHECK(input.sample().edges.empty());
    CHECK(input.sample().wheel == 1);
}

TEST_CASE("Raw input preserves ordered wheel notches across high-resolution and late reports")
{
    av::RawInput input(nullptr);
    RAWINPUT mouse{};
    mouse.header = {RIM_TYPEMOUSE, sizeof(RAWINPUT)};
    mouse.data.mouse.usButtonFlags = RI_MOUSE_WHEEL;
    const auto wheel = [&](int delta) {
        mouse.data.mouse.usButtonData = static_cast<USHORT>(delta);
        input.consume(std::as_bytes(std::span{&mouse, 1}), 1, 0);
    };
    input.begin_sample();
    wheel(WHEEL_DELTA / 2);
    CHECK(input.sample().wheel_runs.empty());
    input.begin_sample();
    wheel(WHEEL_DELTA / 2);
    wheel(-2 * WHEEL_DELTA);
    CHECK(input.sample().wheel == -1);
    const std::vector<int> earlier_runs{1, -2};
    CHECK(input.sample().wheel_runs == earlier_runs);
    input.finish_late_sample();
    input.begin_sample();
    wheel(WHEEL_DELTA);
    auto sample = input.sample();
    sample.prepend(input.late_sample());
    CHECK(sample.wheel == 0);
    const std::vector<int> combined_runs{1, -2, 1};
    CHECK(sample.wheel_runs == combined_runs);
    input.release_state(0);
    CHECK(input.sample().wheel_runs.empty());
}

TEST_CASE("Raw input forwards the release of movement held across an overlay")
{
    av::RawInput input(nullptr);
    std::array<RAWINPUT, 2> records{};
    records[0].header = {RIM_TYPEKEYBOARD, sizeof(RAWINPUT)};
    records[0].data.keyboard.VKey = 'W';
    records[0].data.keyboard.Flags = RI_KEY_BREAK;
    records[1].header = {RIM_TYPEMOUSE, sizeof(RAWINPUT)};
    records[1].data.mouse.usButtonFlags = RI_MOUSE_BUTTON_4_UP;
    input.begin_sample();
    input.consume(std::as_bytes(std::span{records}), 2, 1);
    input.release_state(2);
    REQUIRE(input.sample().edges.size() == 2);
    REQUIRE(input.sample().events.size() == 2);
    CHECK(input.sample().edges[0].key == 'W');
    CHECK(input.sample().edges[1].key == VK_XBUTTON1);
    for (const auto& event : input.sample().events) {
        CHECK_FALSE(event.down);
    }

    records[0].data.keyboard.Flags = 0;
    records[1].data.mouse.usButtonFlags = RI_MOUSE_BUTTON_4_DOWN;
    input.begin_sample();
    input.consume(std::as_bytes(std::span{records}), 2, 3);
    input.consume(std::as_bytes(std::span{records}), 2, 4);
    CHECK(input.sample().edges.size() == 2);
}

TEST_CASE("Raw input ignores background reports and keys held when capture starts")
{
    av::RawInput input(nullptr);
    const auto consume = [&](WPARAM source, USHORT key_flags, USHORT mouse_flags) {
        std::array<RAWINPUT, 2> reports{};
        reports[0].header = {RIM_TYPEKEYBOARD, sizeof(RAWINPUT), nullptr, source};
        reports[0].data.keyboard.VKey = 'W';
        reports[0].data.keyboard.Flags = key_flags;
        reports[1].header = {RIM_TYPEMOUSE, sizeof(RAWINPUT), nullptr, source};
        reports[1].data.mouse.usButtonFlags = mouse_flags;
        reports[1].data.mouse.usButtonData = WHEEL_DELTA;
        input.consume(std::as_bytes(std::span{reports}), 2, 1);
    };
    input.begin_sample();
    consume(RIM_INPUTSINK, 0, RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_WHEEL);
    CHECK(input.sample().edges.empty());
    CHECK(input.sample().wheel == 0);

    std::bitset<256> held;
    held.set('W').set(VK_XBUTTON2);
    input.block_held_keys(held);
    consume(RIM_INPUT, 0, RI_MOUSE_BUTTON_5_DOWN);
    CHECK(input.sample().edges.empty());
    consume(RIM_INPUT, RI_KEY_BREAK, RI_MOUSE_BUTTON_5_UP);
    CHECK(input.sample().edges.empty());
    consume(RIM_INPUT, 0, RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_WHEEL);
    REQUIRE(input.sample().edges.size() == 2);
    CHECK(input.sample().edges[0].key == 'W');
    CHECK(input.sample().edges[1].key == VK_XBUTTON2);
    CHECK(input.sample().wheel == 1);
}

TEST_CASE("Mouse side buttons bind through Win32 and keep their raw press and release codes")
{
    using aimval::menu_side_button;
    CHECK(menu_side_button(WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1), 0) == VK_XBUTTON1);
    CHECK(menu_side_button(WM_XBUTTONDBLCLK, MAKEWPARAM(0, XBUTTON2), 0) == VK_XBUTTON2);
    CHECK(menu_side_button(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2), 0) == VK_XBUTTON2);
    CHECK(menu_side_button(WM_APPCOMMAND, 0,
        MAKELPARAM(0, FAPPCOMMAND_MOUSE | APPCOMMAND_BROWSER_BACKWARD)) == VK_XBUTTON1);
    CHECK(menu_side_button(WM_APPCOMMAND, 0,
        MAKELPARAM(0, FAPPCOMMAND_MOUSE | APPCOMMAND_BROWSER_FORWARD)) == VK_XBUTTON2);
    CHECK(menu_side_button(WM_APPCOMMAND, 0,
        MAKELPARAM(0, FAPPCOMMAND_KEY | APPCOMMAND_BROWSER_FORWARD)) == VK_BROWSER_FORWARD);
    CHECK(menu_side_button(WM_APPCOMMAND, 0,
        MAKELPARAM(0, FAPPCOMMAND_OEM | APPCOMMAND_BROWSER_BACKWARD)) == VK_XBUTTON1);
    CHECK(menu_side_button(WM_APPCOMMAND, 0,
        MAKELPARAM(0, FAPPCOMMAND_OEM | APPCOMMAND_BROWSER_FORWARD)) == VK_XBUTTON2);
    CHECK(menu_side_button(WM_LBUTTONDOWN, MK_LBUTTON, 0) == 0);
    CHECK(menu_side_button(WM_KEYDOWN, 'W', 0) == 0);

    av::RawInput input(nullptr);
    RAWINPUT record{};
    record.header = {RIM_TYPEMOUSE, sizeof(record)};
    const auto send = [&](USHORT flags) -> const auto& {
        input.begin_sample();
        record.data.mouse.usButtonFlags = flags;
        input.consume(std::as_bytes(std::span{&record, 1}), 1, 1);
        return input.sample().edges;
    };
    const auto& down = send(RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_DOWN);
    REQUIRE(down.size() == 2);
    CHECK(down[0].key == VK_XBUTTON1);
    CHECK(down[0].down);
    CHECK(down[1].key == VK_XBUTTON2);
    CHECK(down[1].down);
    CHECK(send(RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_DOWN).empty());
    const auto& up = send(RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_UP);
    REQUIRE(up.size() == 2);
    CHECK(up[0].key == VK_XBUTTON1);
    CHECK_FALSE(up[0].down);
    CHECK(up[1].key == VK_XBUTTON2);
    CHECK_FALSE(up[1].down);
}

TEST_CASE("Mouse side window presses dispatch once alongside raw input")
{
    av::RawInput input(nullptr);
    RAWINPUT report{};
    report.header = {RIM_TYPEMOUSE, sizeof(RAWINPUT)};
    report.data.mouse.usButtonFlags = RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_4_UP;
    input.begin_sample();
    input.consume(std::as_bytes(std::span{&report, 1}), 1, 2);

    const std::array window{
        av::KeyEdge{av::detail::window_side_button(WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1)), true, 1},
        av::KeyEdge{av::detail::window_side_button(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1)), false, 1},
        av::KeyEdge{av::detail::window_side_button(WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON2)), true, 1},
        av::KeyEdge{av::detail::window_side_button(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2)), false, 1},
    };
    input.finish_side_buttons(window);
    REQUIRE(input.sample().edges.size() == 4);
    CHECK(input.sample().edges[0].key == VK_XBUTTON1);
    CHECK(input.sample().edges[0].qpc == 2);
    CHECK(input.sample().edges[0].down);
    CHECK_FALSE(input.sample().edges[1].down);
    CHECK(input.sample().edges[2].key == VK_XBUTTON2);
    CHECK(input.sample().edges[2].qpc == 1);
    CHECK(input.sample().edges[2].down);
    CHECK_FALSE(input.sample().edges[3].down);
}

TEST_CASE("Mouse side raw down and Win32 double-click do not hide a Win32 release")
{
    for (const auto button : {XBUTTON1, XBUTTON2}) {
        CAPTURE(button);
        av::RawInput input(nullptr);
        RAWINPUT report{};
        report.header = {RIM_TYPEMOUSE, sizeof(report)};
        report.data.mouse.usButtonFlags = button == XBUTTON1
            ? RI_MOUSE_BUTTON_4_DOWN : RI_MOUSE_BUTTON_5_DOWN;
        input.begin_sample();
        input.consume(std::as_bytes(std::span{&report, 1}), 1, 1);
        const std::array window{
            av::KeyEdge{av::detail::window_side_button(WM_XBUTTONDBLCLK, MAKEWPARAM(MK_LBUTTON, button)), true, 1},
            av::KeyEdge{av::detail::window_side_button(WM_XBUTTONUP, MAKEWPARAM(MK_LBUTTON, button)), false, 2},
        };
        input.finish_side_buttons(window);
        REQUIRE(input.sample().edges.size() == 2);
        CHECK(input.sample().edges.front().down);
        CHECK_FALSE(input.sample().edges.back().down);
        CHECK_FALSE(input.captured_key_down(window.back().key));

        input.begin_sample();
        report.data.mouse.usButtonFlags = button == XBUTTON1
            ? RI_MOUSE_BUTTON_4_UP : RI_MOUSE_BUTTON_5_UP;
        input.consume(std::as_bytes(std::span{&report, 1}), 1, 2);
        input.finish_side_buttons(window);
        REQUIRE(input.sample().edges.size() == 3);
        CHECK(input.sample().edges[1].down);
        CHECK_FALSE(input.sample().edges.back().down);
        CHECK_FALSE(input.captured_key_down(window.back().key));
    }
}

TEST_CASE("Mouse raw reports stay registered without taking the cursor from Settings")
{
    const av::Window window({1, true, true, true});
    av::RawInput input(&window);
    (void)input.drain(false);
    std::array<RAWINPUTDEVICE, 4> devices{};
    UINT count = static_cast<UINT>(devices.size());
    const auto registered = GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE));
    REQUIRE(registered <= devices.size());
    CHECK(std::ranges::any_of(std::span{devices}.first(registered), [&](const RAWINPUTDEVICE& device) {
        return device.usUsagePage == 1 && device.usUsage == 2 &&
            device.hwndTarget == window.handle() && device.dwFlags == 0;
    }));
    CHECK_FALSE(IsWindowVisible(window.handle()));
}

TEST_CASE("Mouse side buttons are tracked across raw interfaces while the cursor is free")
{
    av::RawInput input(nullptr);
    const auto send = [&](ULONG_PTR device, WPARAM delivery, USHORT flags) {
        RAWINPUT report{};
        report.header = {RIM_TYPEMOUSE, sizeof(report), reinterpret_cast<HANDLE>(device), delivery};
        report.data.mouse.usButtonFlags = flags;
        report.data.mouse.lLastX = 100;
        input.consume(std::as_bytes(std::span{&report, 1}), 1, 1, true);
    };
    send(1, RIM_INPUT, RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_BUTTON_4_DOWN);
    send(2, RIM_INPUT, RI_MOUSE_BUTTON_5_DOWN);
    send(2, RIM_INPUTSINK, RI_MOUSE_BUTTON_5_UP);
    CHECK(input.key_down(VK_XBUTTON1));
    CHECK(input.key_down(VK_XBUTTON2));
    CHECK(input.sample().edges.empty());
    CHECK(input.sample().dx == 0);
    CHECK(input.stats().discarded_reports == 1);
    send(1, RIM_INPUT, RI_MOUSE_BUTTON_4_UP);
    send(2, RIM_INPUT, RI_MOUSE_BUTTON_5_UP);
    CHECK(input.key_down(VK_XBUTTON1) == av::physical_key_down(VK_XBUTTON1));
    CHECK(input.key_down(VK_XBUTTON2) == av::physical_key_down(VK_XBUTTON2));
}

TEST_CASE("Cursor-free 8 kHz replay drains every frame and delivers each side press once")
{
    constexpr unsigned hz = 8000;
    constexpr unsigned frame_hz = 60;
    constexpr unsigned frames = 3 * frame_hz;
    ReplayMessages messages;
    av::Window window(av::WindowOptions{1, true, true, true});
    av::RawInput input(&window);
    REQUIRE_FALSE(IsWindowVisible(window.handle()));
    REQUIRE_FALSE(window.focused());
    REQUIRE(SetWindowSubclass(window.handle(), ReplayMessages::observe, 1,
                              reinterpret_cast<DWORD_PTR>(&messages)));

    std::array<RAWINPUT, hz / frame_hz + 1> reports{};
    for (auto& report : reports) {
        report.header = {RIM_TYPEMOUSE, sizeof(report)};
        report.data.mouse.lLastX = 1;
    }
    const auto started = std::chrono::steady_clock::now();
    for (unsigned frame = 1; frame <= frames; ++frame) {
        CAPTURE(frame);
        const auto total = frame * hz / frame_hz;
        const auto count = total - (frame - 1) * hz / frame_hz;
        reports.front().data.mouse.usButtonFlags = frame == 30
            ? RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_4_UP
            : frame == 60 || frame == 90 ? RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_BUTTON_5_UP : 0;
        pending_replay = std::span{reports}.first(count);
        if (frame == 30 || frame == 150) {
            const auto button = MAKEWPARAM(0, frame == 30 ? XBUTTON1 : XBUTTON2);
            REQUIRE(PostMessageW(window.handle(), WM_XBUTTONDOWN, button, 0));
            REQUIRE(PostMessageW(window.handle(), WM_XBUTTONUP, button, 0));
        }
        if (frame == 60) {
            REQUIRE(PostMessageW(window.handle(), WM_APPCOMMAND, 0,
                                 MAKELPARAM(0, APPCOMMAND_BROWSER_FORWARD | FAPPCOMMAND_MOUSE)));
        }
        REQUIRE(PostMessageW(window.handle(), WM_APP + 21, frame, 0));
        std::this_thread::sleep_until(started + std::chrono::microseconds(frame * 1'000'000 / frame_hz));
        REQUIRE(window.pump_messages());
        REQUIRE(av::detail::RawInputTestAccess::drain_passive(input, read_replay));
        CHECK(pending_replay.empty());
        CHECK(input.stats().mouse_reports == total);
        CHECK(input.sample().dx == 0);
        REQUIRE(messages.posted.size() == frame);
        CHECK(messages.posted.back() == frame);
        CHECK(messages.side_presses.size() == (frame >= 30) + (frame >= 60) + (frame >= 90) + (frame >= 150));
    }
    CHECK(input.stats().mouse_reports == 24000);
    CHECK(input.stats().api_errors == 0);
    const std::vector<unsigned> expected{VK_XBUTTON1, VK_XBUTTON2, VK_XBUTTON2, VK_XBUTTON2};
    CHECK(messages.side_presses == expected);
}

TEST_CASE("Mouse side buttons survive settings reload, swap, clear and reset")
{
    namespace fs = std::filesystem;
    const auto path = fs::path(AV_TEST_SCRATCH) / "side-binds/settings.json";
    fs::create_directories(path.parent_path());
    aimval::PlayerSettings defaults;
    defaults.binds = av::read_json(fs::path(AV_TEST_SOURCE_ROOT) / "data/input/default-binds.json");
    auto settings = defaults;
    settings.binds.at("fire") = {VK_XBUTTON1, VK_LBUTTON};
    settings.binds.at("jump") = {VK_XBUTTON2, VK_SPACE};
    const auto reload = [&] {
        aimval::save_player_settings(path, settings);
        CHECK(aimval::load_player_settings(path, defaults).binds == settings.binds);
    };
    reload();
    std::swap(settings.binds.at("fire").at(0), settings.binds.at("jump").at(0));
    reload();
    settings.binds.at("fire").at(0) = 0;
    reload();
    settings.binds = defaults.binds;
    reload();
}

TEST_CASE("Raw input decodes horizontal wheel notches and discards partial remainders")
{
    av::RawInput input(nullptr);
    RAWINPUT record{};
    record.header = {RIM_TYPEMOUSE, sizeof(record)};
    record.data.mouse.usButtonFlags = RI_MOUSE_HWHEEL;
    record.data.mouse.usButtonData = static_cast<USHORT>(WHEEL_DELTA / 2);
    input.begin_sample();
    input.consume(std::as_bytes(std::span{&record, 1}), 1, 1);
    CHECK(input.sample().hwheel == 0);
    input.begin_sample();
    input.consume(std::as_bytes(std::span{&record, 1}), 1, 2);
    CHECK(input.sample().hwheel == 1);
    record.data.mouse.usButtonData = static_cast<USHORT>(static_cast<short>(-WHEEL_DELTA));
    input.begin_sample();
    input.consume(std::as_bytes(std::span{&record, 1}), 1, 3);
    CHECK(input.sample().hwheel == -1);
}

TEST_CASE("Focus loss mid-drain cancels new presses and preserves earlier releases")
{
    av::RawInput input(nullptr);
    const auto key = [&](USHORT code, USHORT flags, std::int64_t qpc) {
        RAWINPUT record{};
        record.header = {RIM_TYPEKEYBOARD, sizeof(RAWINPUT)};
        record.data.keyboard.VKey = code;
        record.data.keyboard.Flags = flags;
        input.consume(std::as_bytes(std::span{&record, 1}), 1, qpc);
    };
    input.begin_sample();
    key('W', 0, 1);
    key('A', 0, 1);

    input.begin_sample();
    key('W', RI_KEY_BREAK, 2);
    key('W', 0, 3);
    key('E', 0, 3);
    key('E', RI_KEY_BREAK, 3);
    RAWINPUT mouse{};
    mouse.header = {RIM_TYPEMOUSE, sizeof(RAWINPUT)};
    mouse.data.mouse.lLastX = 13;
    mouse.data.mouse.lLastY = -8;
    mouse.data.mouse.usButtonFlags = RI_MOUSE_WHEEL | RI_MOUSE_LEFT_BUTTON_DOWN;
    mouse.data.mouse.usButtonData = WHEEL_DELTA + WHEEL_DELTA / 2;
    input.consume(std::as_bytes(std::span{&mouse, 1}), 1, 4);
    input.release_state(5);
    input.release_state(6);

    const auto& sample = input.sample();
    CHECK(sample.dx == 0);
    CHECK(sample.dy == 0);
    CHECK(sample.wheel == 0);
    REQUIRE(sample.edges.size() == 2);
    CHECK(sample.edges[0].key == 'W');
    CHECK_FALSE(sample.edges[0].down);
    CHECK(sample.edges[0].qpc == 2);
    CHECK(sample.edges[1].key == 'A');
    CHECK_FALSE(sample.edges[1].down);
    CHECK(sample.edges[1].qpc == 5);

    input.begin_sample();
    mouse.data.mouse.usButtonData = WHEEL_DELTA / 2;
    input.consume(std::as_bytes(std::span{&mouse, 1}), 1, 7);
    key('W', 0, 7);
    CHECK(input.sample().wheel == 0);
    REQUIRE(input.sample().edges.size() == 2);
    CHECK(input.sample().edges[0].key == VK_LBUTTON);
    CHECK(input.sample().edges[1].key == 'W');
}

TEST_CASE("Buffered raw input preserves 64-bit counts and timestamped edges")
{
    // consume() needs no HWND. The lifetime here exercises only the decoder.
    const auto run = [](av::RawInput& input) {
        std::array<RAWINPUT, 4> records{};
        records[0].header = {RIM_TYPEMOUSE, sizeof(RAWINPUT)};
        records[0].data.mouse.lLastX = 2'000'000'000;
        records[0].data.mouse.lLastY = -1;
        records[0].data.mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN;
        records[1] = records[0];
        records[2].header = {RIM_TYPEKEYBOARD, sizeof(RAWINPUT)};
        records[2].data.keyboard.VKey = 'W';
        records[3] = records[2];
        records[3].data.keyboard.Flags = RI_KEY_BREAK;

        input.begin_sample();
        const auto span = std::span{records};
        input.consume(std::as_bytes(span.first<3>()), 3, 100);
        input.consume(std::as_bytes(span.last<1>()), 1, 110);
        CHECK(input.sample().dx == 4'000'000'000LL);
        CHECK(input.sample().dy == -2);
        const auto& edges = input.sample().edges;
        REQUIRE(edges.size() == 3);
        CHECK(edges[0].key == VK_LBUTTON);
        CHECK(edges[0].down);
        CHECK(edges[0].qpc == 100);
        CHECK(edges[1].key == 'W');
        CHECK(edges[1].down);
        CHECK(edges[1].qpc == 100);
        CHECK(edges[2].key == 'W');
        CHECK_FALSE(edges[2].down);
        CHECK(edges[2].qpc == 110);
    };

    av::RawInput input(nullptr);
    run(input);
}

TEST_CASE("Raw typing keys follow their position across layouts")
{
    struct Key {
        USHORT scan, flags, reported;
        unsigned expected;
    };
    constexpr Key keys[]{
        {0x11, 0, 'Z', 'W'}, {0x1E, 0, 'Q', 'A'}, {0x10, 0, 'A', 'Q'},
        {0x2C, 0, 'W', 'Z'}, {0x15, 0, 'Z', 'Y'}, {0x56, 0, VK_OEM_102, VK_OEM_102},
        {0x35, RI_KEY_E0, VK_DIVIDE, VK_DIVIDE}, {0x48, RI_KEY_E0, VK_UP, VK_UP},
    };
    av::RawInput input(nullptr);
    for (const auto& key : keys) {
        for (const bool release : {false, true}) {
            RAWINPUT record{};
            record.header = {RIM_TYPEKEYBOARD, sizeof(RAWINPUT)};
            record.data.keyboard.MakeCode = key.scan;
            record.data.keyboard.VKey = key.reported;
            record.data.keyboard.Flags = static_cast<USHORT>(key.flags | (release ? RI_KEY_BREAK : 0));
            input.begin_sample();
            input.consume(std::as_bytes(std::span{&record, 1}), 1, 1);
            REQUIRE(input.sample().edges.size() == 1);
            CHECK(input.sample().edges[0].key == key.expected);
            CHECK(input.sample().edges[0].down == !release);
        }
    }
}

TEST_CASE("Valorant yaw retains fractional counts across sample batches")
{
    constexpr double sens = 0.15;
    constexpr double dpi = 1600;
    constexpr double degrees_per_count = 0.07 * sens;
    std::mt19937 random{42};
    std::uniform_int_distribution<int> counts{-1600, 1600};
    std::int64_t total = 0;
    av::ViewAngles view;
    for (int i = 0; i < 10'000; ++i) {
        av::InputSample sample;
        sample.dx = counts(random);
        total += sample.dx;
        view.apply_look(sample, degrees_per_count, 89.9);
    }
    const double inches = static_cast<double>(total) / dpi;
    CHECK(std::abs(view.yaw + inches * dpi * degrees_per_count) < 1e-9);
}

TEST_CASE("Counts turn into the same degrees as VALORANT at the same sensitivity")
{
    // VALORANT turns 0.07 degrees per count at sensitivity 1 and scales linearly with sens.
    // Each row is worked out by hand: counts * 0.07 * sens.
    struct Row {
        double sens;
        std::int64_t counts;
        double degrees;
    };
    constexpr std::array<Row, 6> rows{{
        {0.4, 1000, 28.0},
        {0.25, 800, 14.0},
        {0.15, 1600, 16.8},
        {2.0, 100, 14.0},
        {1.0, 1, 0.07},
        {0.314, 3180, 69.8964},
    }};
    for (const auto& row : rows) {
        av::ViewAngles view;
        av::InputSample sample;
        sample.dx = row.counts;
        view.apply_look(sample, 0.07 * row.sens, 89.9);
        // Moving the mouse right turns right, which lowers yaw.
        CHECK(view.yaw == doctest::Approx(-row.degrees).epsilon(1e-12));
        CHECK(view.pitch == 0.0);
    }

    // 0.4 sens at 800 DPI is 40.82 cm per 360, the figure sensitivity calculators give.
    constexpr double counts_360 = 360.0 / (0.07 * 0.4);
    CHECK(counts_360 / 800.0 * 2.54 == doctest::Approx(40.8214).epsilon(1e-5));
    av::ViewAngles turn;
    av::InputSample full;
    full.dx = static_cast<std::int64_t>(std::llround(counts_360));
    turn.apply_look(full, 0.07 * 0.4, 89.9);
    CHECK(std::abs(turn.yaw + 360.0) < 0.07 * 0.4);

    // The ADS or scope multiplier scales the same counts, and invert flips only pitch.
    av::ViewAngles zoomed;
    av::InputSample both;
    both.dx = 100;
    both.dy = 100;
    zoomed.apply_look(both, 0.07 * 0.4, 89.9, 0.5, true);
    CHECK(zoomed.yaw == doctest::Approx(-1.4).epsilon(1e-12));
    CHECK(zoomed.pitch == doctest::Approx(1.4).epsilon(1e-12));
}

TEST_CASE("Pitch clamps at 89.9 degrees without winding up")
{
    av::ViewAngles view;
    av::InputSample up;
    up.dy = -1'000'000;
    view.apply_look(up, 0.07 * 0.3, 89.9);
    CHECK(view.pitch == 89.9);
    // One count back moves off the limit at once, so no clamped movement is banked.
    av::InputSample back;
    back.dy = 1;
    view.apply_look(back, 0.07 * 0.3, 89.9);
    CHECK(view.pitch == doctest::Approx(89.9 - 0.07 * 0.3).epsilon(1e-12));
}

namespace {

RAWINPUT mouse_report(LONG dx, LONG dy, USHORT flags = MOUSE_MOVE_RELATIVE)
{
    RAWINPUT record{};
    record.header = {RIM_TYPEMOUSE, sizeof(RAWINPUT)};
    record.data.mouse.usFlags = flags;
    record.data.mouse.lLastX = dx;
    record.data.mouse.lLastY = dy;
    return record;
}

// An 8 kHz mouse for `seconds`, one report every 125 us, with the report time in microseconds.
struct Stream {
    std::vector<RAWINPUT> reports;
    std::vector<std::int64_t> at_us;
    std::int64_t dx{};
    std::int64_t dy{};
};

Stream make_stream(unsigned seed, int seconds, int rate_hz)
{
    std::mt19937 random{seed};
    std::uniform_int_distribution<int> counts{-40, 40};
    Stream stream;
    const std::int64_t gap_us = 1'000'000 / rate_hz;
    for (std::int64_t t = 0; t < std::int64_t{seconds} * 1'000'000; t += gap_us) {
        const int dx = counts(random);
        const int dy = counts(random);
        stream.reports.push_back(mouse_report(dx, dy));
        stream.at_us.push_back(t);
        stream.dx += dx;
        stream.dy += dy;
    }
    return stream;
}

struct Delivered {
    std::int64_t dx{};
    std::int64_t dy{};
    double yaw{};
    double pitch{};
    unsigned frames{};
};

// Plays the stream into RawInput with frame times that jump between 1 and 16 ms. Each frame
// reads the reports that arrived before it, either as GetRawInputBuffer batches of random
// size up to what fits in the 64 KB buffer, or one WM_INPUT report at a time.
Delivered play(const Stream& stream, bool buffered, unsigned seed, double degrees_per_count)
{
    std::mt19937 random{seed};
    std::mt19937 batch_random{seed + 1};
    std::uniform_int_distribution<int> frame_us{1000, 16000};
    std::uniform_int_distribution<std::size_t> batch{1, 64 * 1024 / sizeof(RAWINPUT)};
    av::RawInput input(nullptr);
    av::ViewAngles view;
    Delivered out;
    std::size_t next = 0;
    std::int64_t frame_end = frame_us(random);
    while (next < stream.reports.size()) {
        input.begin_sample();
        while (next < stream.reports.size() && stream.at_us[next] < frame_end) {
            const std::size_t ready = [&] {
                std::size_t n = 0;
                while (next + n < stream.reports.size() && stream.at_us[next + n] < frame_end) ++n;
                return n;
            }();
            const std::size_t take = buffered ? std::min(batch(batch_random), ready) : 1;
            const auto records = std::span<const RAWINPUT>(stream.reports).subspan(next, take);
            input.consume(std::as_bytes(records), static_cast<unsigned>(take), 0);
            next += take;
        }
        const auto& sample = input.sample();
        out.dx += sample.dx;
        out.dy += sample.dy;
        view.apply_look(sample, degrees_per_count, 89.9);
        out.pitch = view.pitch;
        out.yaw = view.yaw;
        ++out.frames;
        frame_end += frame_us(random);
    }
    return out;
}

}

TEST_CASE("A high rate mouse stream loses and repeats no counts")
{
    // 8 kHz for 20 s: 160000 reports. Counts are compared before any pitch clamp.
    const auto stream = make_stream(7, 20, 8000);
    REQUIRE(stream.reports.size() == 160'000);
    constexpr double degrees_per_count = 0.07 * 0.3;
    for (const bool buffered : {true, false}) {
        CAPTURE(buffered);
        const auto played = play(stream, buffered, 99, degrees_per_count);
        CHECK(played.frames > 1000);
        CHECK(played.dx == stream.dx);
        CHECK(played.dy == stream.dy);
        CHECK(std::abs(played.yaw + static_cast<double>(stream.dx) * degrees_per_count) < 1e-9);
    }
}

TEST_CASE("Buffered and per message reads give the same view angles")
{
    // The Raw Input Buffer setting changes how reports are read, never what they add up to.
    for (const int rate : {125, 1000, 4000, 8000}) {
        CAPTURE(rate);
        const auto stream = make_stream(static_cast<unsigned>(rate), 5, rate);
        constexpr double degrees_per_count = 0.07 * 0.4;
        const auto buffered = play(stream, true, 5, degrees_per_count);
        const auto single = play(stream, false, 5, degrees_per_count);
        CHECK(buffered.dx == single.dx);
        CHECK(buffered.dy == single.dy);
        CHECK(buffered.frames == single.frames);
        CHECK(buffered.yaw == single.yaw);
        CHECK(buffered.dx == stream.dx);
    }
}

TEST_CASE("Absolute pointer reports add no look counts")
{
    av::RawInput input(nullptr);
    input.begin_sample();
    std::array<RAWINPUT, 3> reports{
        mouse_report(30000, 20000, MOUSE_MOVE_ABSOLUTE | MOUSE_VIRTUAL_DESKTOP),
        mouse_report(5, -6),
        mouse_report(1, 1, MOUSE_MOVE_ABSOLUTE),
    };
    input.consume(std::as_bytes(std::span{reports}), 3, 0);
    CHECK(input.sample().dx == 5);
    CHECK(input.sample().dy == -6);
}

namespace {
RECT reported_clip{};
unsigned apply_calls{};
BOOL WINAPI report_clip(RECT* out)
{
    *out = reported_clip;
    return TRUE;
}
bool trim_clip{};
BOOL WINAPI take_clip(const RECT* bounds)
{
    ++apply_calls;
    if (bounds) {
        reported_clip = *bounds;
        if (trim_clip) reported_clip.bottom -= 70;
    }
    return TRUE;
}
}

TEST_CASE("Mouse clip is put back when another program lifts it")
{
    av::detail::MouseClip clip;
    const RECT bounds{100, 50, 1380, 770};
    apply_calls = 0;
    clip.update(&bounds, take_clip, report_clip);
    CHECK(apply_calls == 1);
    // Unchanged clip costs no ClipCursor call.
    clip.update(&bounds, take_clip, report_clip);
    CHECK(apply_calls == 1);
    // Another program clears it to the whole desktop.
    reported_clip = {-1920, 0, 3840, 1440};
    clip.update(&bounds, take_clip, report_clip);
    CHECK(apply_calls == 2);
    CHECK(EqualRect(&reported_clip, &bounds));
    // A system that trims the rectangle it was given does not trigger a call every frame.
    trim_clip = true;
    const RECT moved{200, 60, 1480, 780};
    clip.update(&moved, take_clip, report_clip);
    CHECK(apply_calls == 3);
    clip.update(&moved, take_clip, report_clip);
    CHECK(apply_calls == 3);
    trim_clip = false;
}

TEST_CASE("Smooth aim passes movement straight through while disabled")
{
    av::MouseRetimer retimer;
    CHECK_FALSE(retimer.enabled());
    retimer.feed(10, 5, 100.0);
    auto delta = retimer.take(100.0);
    CHECK(delta.dx == 10);
    CHECK(delta.dy == 5);
    delta = retimer.take(200.0);
    CHECK(delta.dx == 0);
    CHECK(delta.dy == 0);
}

TEST_CASE("Smooth aim spreads a report over its span and holds back the delay")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    // The first report gets a 1 ms span ([999, 1000]), so nothing before it.
    retimer.feed(100, 0, 1000.0);
    CHECK(retimer.take(998.0).dx == 0);
    CHECK(retimer.take(1000.0).dx == 100);
}

TEST_CASE("Smooth aim spreads consecutive reports over the gap between them")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    retimer.feed(100, 0, 1000.0); // span [999, 1000]
    retimer.feed(40, 0, 1004.0);  // gap 4 ms, span [1000, 1004]
    // Up to 1002: the first report fully (100) plus half the second (20).
    auto delta = retimer.take(1002.0);
    CHECK(delta.dx == 120);
    // The remaining 20 apply after the second report's end.
    CHECK(retimer.take(1006.0).dx == 20);
}

TEST_CASE("Smooth aim gives a report after a pause a short span")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    retimer.feed(100, 0, 1000.0); // span [999, 1000]
    retimer.feed(50, 0, 1020.0);  // 20 ms pause, span [1019, 1020]
    auto delta = retimer.take(1019.5);
    CHECK(delta.dx == 125); // 100 + 50 * (1019.5 - 1019) / 1
}

TEST_CASE("Smooth aim flush applies everything received so far")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    retimer.feed(100, 20, 1000.0);
    retimer.feed(40, 5, 1003.0);
    const auto delta = retimer.take(0.0, true);
    CHECK(delta.dx == 140);
    CHECK(delta.dy == 25);
    CHECK(retimer.take(2000.0).dx == 0);
}

TEST_CASE("Disabling smooth aim flushes pending movement without dropping counts")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    retimer.feed(100, 0, 1000.0);
    retimer.set_enabled(false);
    CHECK_FALSE(retimer.enabled());
    const auto delta = retimer.take(0.0);
    CHECK(delta.dx == 100);
}

TEST_CASE("Smooth aim starts a fresh timing span after capture is released")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    retimer.feed(100, 20, 1000.0);
    retimer.clear();
    retimer.feed(8, 0, 1004.0);
    CHECK(retimer.take(1002.0).dx == 0);
    const auto delta = retimer.take(1004.0);
    CHECK(delta.dx == 8);
    CHECK(delta.dy == 0);
}

TEST_CASE("Rapid smoothing toggles deliver a pending flush exactly once")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    retimer.feed(13, -6, 1000.0);
    retimer.set_enabled(false);
    retimer.feed(2, 1, 1001.0);
    retimer.set_enabled(true);
    retimer.feed(4, 0, 1004.0);
    const auto delta = retimer.take(1002.0);
    CHECK(delta.dx == 15);
    CHECK(delta.dy == -5);
    CHECK(retimer.take(1004.0).dx == 4);
    CHECK(retimer.take(1005.0).dx == 0);
}

TEST_CASE("Smooth aim preserves signed counts when a report splits into thirds")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    retimer.feed(0, 0, 1000.0);
    retimer.feed(5, -2, 1003.0);
    retimer.feed(0, 0, 1004.0); // the queue still has work after the split report
    av::MouseRetimer::Delta total;
    for (int t = 1001; t <= 1003; ++t) {
        const auto delta = retimer.take(t);
        total.dx += delta.dx;
        total.dy += delta.dy;
    }
    CHECK(total.dx == 5);
    CHECK(total.dy == -2);
}

TEST_CASE("Smooth aim conserves signed counts across fractional frame boundaries")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    for (int count = -128; count <= 128; ++count) {
        for (int span = 2; span <= 8; ++span) {
            for (int steps = 2; steps <= 16; ++steps) {
                retimer.clear();
                retimer.feed(0, 0, 1000.0);
                retimer.feed(count, -count, 1000.0 + span);
                retimer.feed(0, 0, 1001.0 + span);
                av::MouseRetimer::Delta total;
                for (int step = 1; step <= steps; ++step) {
                    const auto delta = retimer.take(1000.0 + double(span * step) / steps);
                    total.dx += delta.dx;
                    total.dy += delta.dy;
                }
                CAPTURE(count);
                CAPTURE(span);
                CAPTURE(steps);
                REQUIRE(total.dx == count);
                REQUIRE(total.dy == -count);
            }
        }
    }
}

TEST_CASE("Smooth aim preserves total movement across many reports")
{
    av::MouseRetimer retimer;
    retimer.set_enabled(true);
    std::int64_t fed = 0;
    std::int64_t applied = 0;
    for (int i = 0; i < 100; ++i) {
        const double t = 1000.0 + i * 4.0; // 4 ms apart, inside the 8 ms gap
        const std::int64_t dx = (i * 37) % 200 - 100;
        retimer.feed(dx, 0, t);
        fed += dx;
        applied += retimer.take(t + 4.0).dx;
    }
    applied += retimer.take(1e9, true).dx;
    CHECK(applied == fed);
}

TEST_CASE("Live video display changes preserve the hidden window")
{
    av::Window window({1, true, true, true});
    const auto hwnd = window.handle();
    for (bool borderless : {false, true}) {
        window.set_display({1, borderless, true, true});
        CHECK(window.handle() == hwnd);
        CHECK_FALSE(IsWindowVisible(hwnd));
        CHECK(((GetWindowLongW(hwnd, GWL_STYLE) & WS_POPUP) != 0) == borderless);
        RECT rect{};
        REQUIRE(GetWindowRect(hwnd, &rect));
        CHECK((rect.right - rect.left == GetSystemMetrics(SM_CXSCREEN)) == borderless);
    }
}

TEST_CASE("Window pump stays responsive past the Windows hung window timeout")
{
    av::Window window(av::WindowOptions{1, true, true, true});
    const auto end = GetTickCount64() + 6500;
    while (GetTickCount64() < end) {
        REQUIRE(window.pump_messages());
        Sleep(20);
    }
    CHECK_FALSE(IsHungAppWindow(window.handle()));
}

TEST_CASE("Display transitions drain queued frames without terminating the render worker")
{
    struct Frame { std::uint64_t id; };
    std::uint64_t displayed = 0;
    aimval::RenderThread<Frame> worker(1, [&](Frame& frame) { displayed = frame.id; });
    for (std::uint64_t id = 1; id <= 3; ++id) {
        worker.begin(id);
        worker.submit(Frame{id});
        REQUIRE(worker.drain());
        CHECK(displayed == id);
    }
}

TEST_CASE("Render worker drains lagged frames and pumps close before returning")
{
    struct Frame { std::uint64_t id; };
    av::Window window(av::WindowOptions{1, true, true, true});
    std::unique_ptr<void, decltype(&CloseHandle)> first_drawn(
        CreateEventW(nullptr, TRUE, FALSE, nullptr), &CloseHandle);
    REQUIRE(first_drawn);
    std::vector<std::uint64_t> drawn;
    aimval::RenderThread<Frame> worker(1, [&](Frame& frame) {
        drawn.push_back(frame.id);
        if (frame.id == 1) SetEvent(first_drawn.get());
        if (frame.id == 2) {
            SendMessageW(window.handle(), WM_CLOSE, 0, 0);
        }
    }, 0, &window);
    worker.begin(1);
    worker.submit({1});
    worker.begin(2);
    // The previous frame can render while frame 2 is still waiting on the cap.
    REQUIRE(WaitForSingleObject(first_drawn.get(), 1000) == WAIT_OBJECT_0);
    worker.submit({2});
    worker.flush();
    CHECK(window.closed());
    CHECK(drawn == std::vector<std::uint64_t>{1, 2});
}

TEST_CASE("Render worker reports a draw failure after window close")
{
    struct Frame { std::uint64_t id; };
    av::Window window(av::WindowOptions{1, true, true, true});
    aimval::RenderThread<Frame> worker(1, [&](Frame&) {
        SendMessageW(window.handle(), WM_CLOSE, 0, 0);
        throw std::runtime_error("draw failed");
    }, 0, &window);
    worker.submit({1});
    CHECK_THROWS_WITH(worker.flush(), "draw failed");
    CHECK(window.closed());
}

TEST_CASE("Bounded wait pumps posted messages and exits on timeout or signal")
{
    std::unique_ptr<void, decltype(&CloseHandle)> event(
        CreateEventW(nullptr, TRUE, FALSE, nullptr), &CloseHandle);
    REQUIRE(event);

    // Timeout path fires watchdog and returns timed_out without blocking forever.
    unsigned watchdog_calls = 0;
    const auto timed = av::wait_bounded_pumping(
        event.get(), 80, 15, 25,
        [] { return false; },
        [&](std::uint64_t) { ++watchdog_calls; });
    CHECK(timed == av::WaitResult::timed_out);
    CHECK(watchdog_calls >= 1);

    // Posted messages are pumped while waiting, and a signaled handle returns signaled.
    const DWORD main_thread_id = GetCurrentThreadId();
    std::atomic<bool> posted{false};
    std::jthread notifier([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        posted = PostThreadMessageW(main_thread_id, WM_APP + 1, 0, 0) != FALSE;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        SetEvent(event.get());
    });

    bool saw_posted = false;
    const auto signaled = av::wait_bounded_pumping(
        event.get(), 1000, 10, 500,
        nullptr, nullptr,
        [&] {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, WM_INPUT - 1, PM_REMOVE) ||
                   PeekMessageW(&msg, nullptr, WM_INPUT + 1, 0xffff, PM_REMOVE)) {
                if (msg.message == WM_APP + 1) {
                    saw_posted = true;
                }
            }
            return true;
        });
    CHECK(signaled == av::WaitResult::signaled);
    CHECK(posted.load());
    CHECK(saw_posted);

    // Ready predicate short-circuits without waiting.
    const auto immediate = av::wait_bounded_pumping(
        event.get(), 10, 5, 0, [] { return true; });
    CHECK(immediate == av::WaitResult::signaled);

    // WM_CLOSE posted to a hidden borderless window returns WaitResult::quit via pump_posted.
    av::Window window(av::WindowOptions{1, true, true, true});
    PostMessageW(window.handle(), WM_NCRBUTTONDOWN, HTCAPTION, 0);
    PostMessageW(window.handle(), WM_NCRBUTTONUP, HTCAPTION, 0);
    PostMessageW(window.handle(), WM_CLOSE, 0, 0);
    const auto quit = av::wait_bounded_pumping(
        event.get(), 500, 10, 0,
        [] { return false; },
        nullptr,
        [&] { return window.pump_messages(); });
    CHECK(quit == av::WaitResult::quit);
    CHECK(window.closed());
}

TEST_CASE("Bounded wait does not repeatedly wake on messages left queued")
{
    constexpr UINT deferred_message = WM_APP + 17;
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    REQUIRE(PostThreadMessageW(GetCurrentThreadId(), deferred_message, 0, 0));

    unsigned pumps = 0;
    const auto result = av::wait_bounded_pumping(nullptr, 30, 0, 0, {}, {}, [&] {
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
        return ++pumps < 8;
    });

    CHECK(PeekMessageW(&message, nullptr, deferred_message, deferred_message, PM_REMOVE));
    CHECK(result == av::WaitResult::timed_out);
}

// Ordered subframe input and the buffered path as the canonical reader.
namespace {

RAWINPUT button_report(USHORT button_flags, LONG dx = 0, LONG dy = 0)
{
    auto record = mouse_report(dx, dy);
    record.data.mouse.usButtonFlags = button_flags;
    return record;
}

// Feeds records through the decoder in one call, as one GetRawInputBuffer batch.
void feed(av::RawInput& input, std::span<const RAWINPUT> records, std::int64_t qpc = 0)
{
    input.consume(std::as_bytes(records), static_cast<unsigned>(records.size()), qpc);
}

constexpr double test_dpc = 0.07 * 0.2;

// Camera yaw and pitch after every motion event up to the first press of the left button.
struct ClickAim {
    double yaw{};
    double pitch{};
    bool seen{};
};

ClickAim click_aim(const av::InputSample& sample, double pitch_limit = 89.9)
{
    av::ViewAngles view;
    ClickAim out;
    for (const auto& event : sample.events) {
        if (event.kind == av::InputEvent::Kind::motion) {
            view.apply_counts(event.dx, event.dy, test_dpc, pitch_limit);
        } else if (event.down && event.key == VK_LBUTTON && !out.seen) {
            out = {view.yaw, view.pitch, true};
        }
    }
    return out;
}

}

TEST_CASE("Click aim follows the order of motion and button reports")
{
    const std::array reports{mouse_report(100, 0), button_report(RI_MOUSE_LEFT_BUTTON_DOWN),
                             mouse_report(20, 0)};
    av::RawInput input(nullptr);
    input.begin_sample();
    feed(input, reports, 77);
    const auto& sample = input.sample();
    REQUIRE(sample.events.size() == 3);
    CHECK(sample.events[0].kind == av::InputEvent::Kind::motion);
    CHECK(sample.events[1].kind == av::InputEvent::Kind::key);
    CHECK(sample.events[2].kind == av::InputEvent::Kind::motion);
    CHECK(sample.events[0].sequence < sample.events[1].sequence);
    CHECK(sample.events[1].sequence < sample.events[2].sequence);
    // One batch shares one retrieval time. Order comes from the sequence.
    CHECK(sample.events[0].qpc == 77);
    CHECK(sample.events[2].qpc == 77);
    const auto aim = click_aim(sample);
    REQUIRE(aim.seen);
    CHECK(aim.yaw == doctest::Approx(-100 * test_dpc).epsilon(1e-12));
    av::ViewAngles final_view;
    final_view.apply_look(sample, test_dpc, 89.9);
    CHECK(final_view.yaw == doctest::Approx(-120 * test_dpc).epsilon(1e-12));
    CHECK(sample.dx == 120);
}

TEST_CASE("Click then move and move then click share a final camera but not a click aim")
{
    const std::array click_first{button_report(RI_MOUSE_LEFT_BUTTON_DOWN), mouse_report(120, 0)};
    const std::array move_first{mouse_report(120, 0), button_report(RI_MOUSE_LEFT_BUTTON_DOWN)};
    av::RawInput a(nullptr), b(nullptr);
    a.begin_sample();
    b.begin_sample();
    feed(a, click_first);
    feed(b, move_first);
    const auto first = click_aim(a.sample());
    const auto second = click_aim(b.sample());
    CHECK(first.yaw == doctest::Approx(0));
    CHECK(second.yaw == doctest::Approx(-120 * test_dpc).epsilon(1e-12));
    av::ViewAngles va, vb;
    va.apply_look(a.sample(), test_dpc, 89.9);
    vb.apply_look(b.sample(), test_dpc, 89.9);
    CHECK(va.yaw == doctest::Approx(vb.yaw).epsilon(1e-12));
}

TEST_CASE("Repeated presses and releases inside one frame all stay, in order")
{
    std::vector<RAWINPUT> reports;
    for (int i = 0; i < 4; ++i) {
        reports.push_back(mouse_report(i + 1, 0));
        reports.push_back(button_report(RI_MOUSE_LEFT_BUTTON_DOWN));
        reports.push_back(mouse_report(10, 0));
        reports.push_back(button_report(RI_MOUSE_LEFT_BUTTON_UP));
    }
    av::RawInput input(nullptr);
    input.begin_sample();
    feed(input, reports);
    const auto& sample = input.sample();
    REQUIRE(sample.edges.size() == 8);
    std::size_t keys = 0;
    bool expect_down = true;
    for (const auto& event : sample.events) {
        if (event.kind != av::InputEvent::Kind::key) continue;
        CHECK(event.down == expect_down);
        expect_down = !expect_down;
        ++keys;
    }
    CHECK(keys == 8);
    CHECK(sample.dx == 4 * 10 + 1 + 2 + 3 + 4);
}

TEST_CASE("Motion and a button in one report apply the motion first")
{
    // A RAWMOUSE report carries counts gathered up to the poll and the button state at the
    // poll. Windows does not say which came first inside it, so motion goes before buttons.
    const std::array report{button_report(RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_LEFT_BUTTON_UP, 50, 0)};
    av::RawInput input(nullptr);
    input.begin_sample();
    feed(input, report);
    const auto& events = input.sample().events;
    REQUIRE(events.size() == 3);
    CHECK(events[0].kind == av::InputEvent::Kind::motion);
    CHECK(events[1].kind == av::InputEvent::Kind::key);
    CHECK(events[1].down);
    CHECK_FALSE(events[2].down);
    CHECK(click_aim(input.sample()).yaw == doctest::Approx(-50 * test_dpc).epsilon(1e-12));
}

TEST_CASE("Pitch limit then a reversal matches the sequential reference")
{
    // Up past the limit, then back. A summed delta would end below the limit instead of at it.
    const std::array reports{mouse_report(0, -1000), mouse_report(0, 300)};
    av::RawInput input(nullptr);
    input.begin_sample();
    feed(input, reports);
    // The direction change must not merge the two reports.
    REQUIRE(input.sample().events.size() == 2);
    av::ViewAngles ordered;
    ordered.apply_look(input.sample(), 0.07, 30);
    av::ViewAngles reference;
    reference.apply_counts(0, -1000, 0.07, 30);
    reference.apply_counts(0, 300, 0.07, 30);
    CHECK(ordered.pitch == doctest::Approx(reference.pitch).epsilon(1e-12));
    av::ViewAngles summed;
    summed.apply_counts(0, -700, 0.07, 30);
    CHECK(ordered.pitch != doctest::Approx(summed.pitch));
}

TEST_CASE("Ordered replay is the same for any frame and batch split")
{
    // 4 kHz for 6 s of signed motion with presses, played through random frame and batch cuts.
    std::mt19937 random{4242};
    std::uniform_int_distribution<int> counts{-60, 60};
    std::uniform_int_distribution<int> press{0, 40};
    std::vector<RAWINPUT> reports;
    for (int i = 0; i < 24'000; ++i) {
        reports.push_back(mouse_report(counts(random), counts(random)));
        if (press(random) == 0) {
            reports.push_back(button_report((i / 40) % 2 ? RI_MOUSE_LEFT_BUTTON_UP : RI_MOUSE_LEFT_BUTTON_DOWN));
        }
    }
    const auto run = [&](unsigned seed) {
        std::mt19937 cut{seed};
        std::uniform_int_distribution<std::size_t> frame{1, 400};
        std::uniform_int_distribution<std::size_t> batch{1, 90};
        av::RawInput input(nullptr);
        av::ViewAngles view;
        std::int64_t dx = 0, dy = 0;
        std::uint64_t last_sequence = 0;
        bool first = true;
        std::size_t next = 0;
        while (next < reports.size()) {
            input.begin_sample();
            const std::size_t end = std::min(reports.size(), next + frame(cut));
            while (next < end) {
                const std::size_t take = std::min(batch(cut), end - next);
                feed(input, std::span<const RAWINPUT>(reports).subspan(next, take));
                next += take;
            }
            for (const auto& event : input.sample().events) {
                if (!first) CHECK(event.sequence > last_sequence);
                first = false;
                last_sequence = event.sequence;
            }
            view.apply_look(input.sample(), test_dpc, 60);
            dx += input.sample().dx;
            dy += input.sample().dy;
        }
        return std::tuple{view.yaw, view.pitch, dx, dy};
    };
    av::ViewAngles reference;
    std::int64_t dx = 0, dy = 0;
    for (const auto& report : reports) {
        reference.apply_counts(report.data.mouse.lLastX, report.data.mouse.lLastY, test_dpc, 60);
        dx += report.data.mouse.lLastX;
        dy += report.data.mouse.lLastY;
    }
    for (const unsigned seed : {1u, 2u, 3u}) {
        const auto [yaw, pitch, got_dx, got_dy] = run(seed);
        CHECK(got_dx == dx);
        CHECK(got_dy == dy);
        CHECK(yaw == doctest::Approx(reference.yaw).epsilon(1e-9));
        CHECK(pitch == doctest::Approx(reference.pitch).epsilon(1e-9));
    }
}

TEST_CASE("Yaw wraps and tiny steps keep their counts")
{
    av::RawInput input(nullptr);
    input.begin_sample();
    std::vector<RAWINPUT> reports(20'000, mouse_report(1, 0));
    feed(input, reports);
    av::ViewAngles view;
    view.apply_look(input.sample(), 0.07 * 0.01, 89.9);
    CHECK(view.yaw == doctest::Approx(-20'000 * 0.07 * 0.01).epsilon(1e-12));
    CHECK(input.sample().dx == 20'000);
}

TEST_CASE("A frame with more reports than the event cap keeps every count")
{
    av::RawInput input(nullptr);
    input.begin_sample();
    std::vector<RAWINPUT> reports;
    std::int64_t dy = 0;
    for (int i = 0; i < 100'000; ++i) {
        const int step = i % 2 ? 3 : -2;
        reports.push_back(mouse_report(1, step));
        dy += step;
    }
    feed(input, reports);
    CHECK(input.sample().dx == 100'000);
    CHECK(input.sample().dy == dy);
    CHECK(input.sample().events.size() <= (1u << 15) + 1);
    CHECK(input.stats().overflow_merges > 0);
    CHECK(input.stats().reports == 100'000);
    std::int64_t event_dx = 0, event_dy = 0;
    for (const auto& event : input.sample().events) {
        event_dx += event.dx;
        event_dy += event.dy;
    }
    CHECK(event_dx == input.sample().dx);
    CHECK(event_dy == input.sample().dy);
}

TEST_CASE("Report streams from 125 to 8000 Hz deliver each report exactly once")
{
    for (const int rate : {125, 500, 1000, 2000, 4000, 8000}) {
        CAPTURE(rate);
        const auto stream = make_stream(static_cast<unsigned>(rate) + 9, 4, rate);
        const auto played = play(stream, true, 12, 0.07 * 0.3);
        CHECK(played.dx == stream.dx);
        CHECK(played.dy == stream.dy);
    }
}

TEST_CASE("Frame rate does not change the angle from the same reports")
{
    const auto stream = make_stream(31, 3, 1000);
    constexpr double dpc = 0.07 * 0.3;
    av::ViewAngles reference;
    for (const auto& report : stream.reports) {
        reference.apply_counts(report.data.mouse.lLastX, report.data.mouse.lLastY, dpc, 89.9);
    }
    for (const int fps : {60, 144, 240, 360, 480, 1000}) {
        CAPTURE(fps);
        av::RawInput input(nullptr);
        av::ViewAngles view;
        const std::int64_t frame_us = 1'000'000 / fps;
        std::size_t next = 0;
        for (std::int64_t end = frame_us; next < stream.reports.size(); end += frame_us) {
            input.begin_sample();
            while (next < stream.reports.size() && stream.at_us[next] < end) {
                feed(input, std::span<const RAWINPUT>(stream.reports).subspan(next, 1));
                ++next;
            }
            view.apply_look(input.sample(), dpc, 89.9);
        }
        CHECK(view.yaw == doctest::Approx(reference.yaw).epsilon(1e-9));
        CHECK(view.pitch == doctest::Approx(reference.pitch).epsilon(1e-9));
    }
}

TEST_CASE("Canceling a sample drops its motion events and keeps one release per held key")
{
    av::RawInput input(nullptr);
    input.begin_sample();
    const std::array first{button_report(RI_MOUSE_LEFT_BUTTON_DOWN, 5, 5)};
    feed(input, first, 1);
    input.begin_sample();
    const std::array second{mouse_report(9, 9), button_report(RI_MOUSE_LEFT_BUTTON_UP)};
    feed(input, second, 2);
    input.release_state(3);
    const auto& sample = input.sample();
    CHECK(sample.dx == 0);
    REQUIRE(sample.events.size() == 1);
    CHECK(sample.events[0].kind == av::InputEvent::Kind::key);
    CHECK_FALSE(sample.events[0].down);
    CHECK(sample.edges.size() == 1);
}

TEST_CASE("Parity and smooth aim preserve motion around action edges")
{
    for (const bool smooth : {false, true}) {
        av::RawInput input(nullptr);
        input.set_smooth_aim(smooth);
        input.begin_sample();
        const std::array reports{mouse_report(40, -15),
            button_report(RI_MOUSE_LEFT_BUTTON_DOWN), mouse_report(90, 20),
            button_report(RI_MOUSE_LEFT_BUTTON_UP), mouse_report(-7, -10)};
        feed(input, reports, 5);
        input.finish_sample();
        const auto& sample = input.sample();
        REQUIRE(sample.events.size() == 5);
        CHECK(sample.dx == 123);
        CHECK(sample.dy == -5);
        CHECK(sample.events[0].dx == 40);
        CHECK(sample.events[1].key == VK_LBUTTON);
        CHECK(sample.events[1].down);
        CHECK(sample.events[1].qpc == 5);
        CHECK(sample.events[2].dx == 90);
        CHECK(sample.events[3].key == VK_LBUTTON);
        CHECK_FALSE(sample.events[3].down);
        CHECK(sample.events[4].dx == -7);
        for (std::size_t i = 1; i < sample.events.size(); ++i)
            CHECK(sample.events[i-1].sequence < sample.events[i].sequence);
        CHECK(input.stats().api_errors == 0);
    }
}

TEST_CASE("Smooth aim distinguishes click before motion and motion before click")
{
    const std::array click_first{button_report(RI_MOUSE_LEFT_BUTTON_DOWN), mouse_report(120, 0)};
    const std::array move_first{mouse_report(120, 0), button_report(RI_MOUSE_LEFT_BUTTON_DOWN)};
    av::RawInput a(nullptr), b(nullptr);
    a.set_smooth_aim(true);
    b.set_smooth_aim(true);
    a.begin_sample(); feed(a, click_first, 5); a.finish_sample();
    b.begin_sample(); feed(b, move_first, 5); b.finish_sample();
    const auto click = click_aim(a.sample());
    const auto moved = click_aim(b.sample());
    CHECK(click.seen);
    CHECK(moved.seen);
    CHECK(click.yaw == doctest::Approx(0.0));
    CHECK(std::abs(moved.yaw) == doctest::Approx(120 * test_dpc));
    CHECK(a.sample().dx == 120);
    CHECK(b.sample().dx == 120);
}

TEST_CASE("Raw input capture interruptions release previously delivered keys and discard late presses")
{
    av::RawInput input(nullptr);
    av::detail::MouseClip clip;
    const std::array held{button_report(RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN)};
    const std::array late{button_report(RI_MOUSE_LEFT_BUTTON_UP, 4, -2),
                          button_report(RI_MOUSE_RIGHT_BUTTON_DOWN),
                          button_report(RI_MOUSE_LEFT_BUTTON_DOWN),
                          button_report(RI_MOUSE_RIGHT_BUTTON_UP)};
    for (const UINT message : {WM_KILLFOCUS, WM_CAPTURECHANGED, WM_ENTERMENULOOP, WM_ENTERSIZEMOVE}) {
        for (const bool during_late : {false, true}) {
            CAPTURE(message);
            CAPTURE(during_late);
            input.begin_sample();
            feed(input, held);
            input.begin_sample();
            feed(input, late, 2);
            REQUIRE(clip.on_window_message(message, 0, record_clip, read_clip));
            if (during_late) input.release_state(3);
            input.finish_late_sample();
            if (during_late) {
                input.drain(false);
            } else {
                input.begin_sample();
                input.release_state(3);
            }
            const auto& resumed = input.sample();
            CHECK(resumed.dx == 0);
            CHECK(resumed.dy == 0);
            REQUIRE(resumed.edges.size() == 2);
            REQUIRE(resumed.events.size() == 2);
            CHECK(input.late_sample().events.empty());
            CHECK(resumed.edges[0].key == VK_LBUTTON);
            CHECK(resumed.edges[0].qpc == 2);
            CHECK(resumed.edges[1].key == VK_MBUTTON);
            CHECK(resumed.edges[1].qpc == 3);
            for (const auto& event : resumed.events) CHECK_FALSE(event.down);
            input.begin_sample();
            feed(input, held);
            CHECK(input.sample().edges.size() == 2);
            input.release_state(4);
        }
    }
}

TEST_CASE("A late mouse drain carries each high rate report into exactly one simulation frame")
{
    for (const int rate : {125, 500, 1000, 2000, 4000, 8000}) {
        for (const int frame_us : {1000, 2083, 4167}) {
            CAPTURE(rate);
            CAPTURE(frame_us);
            auto stream = make_stream(rate, 1, rate);
            for (std::size_t i = 0; i < stream.reports.size(); ++i) {
                if (i % 17 == 0) stream.reports[i].data.mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN;
                if (i % 17 == 5) stream.reports[i].data.mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_UP;
            }
            av::RawInput input(nullptr);
            av::ViewAngles simulation;
            std::size_t next = 0;
            const auto drain_until = [&](std::int64_t time, bool late) -> const av::InputSample& {
                input.begin_sample();
                const std::size_t begin = next;
                while (next < stream.reports.size() && stream.at_us[next] < time) ++next;
                const auto reports = std::span<const RAWINPUT>{stream.reports}.subspan(begin, next - begin);
                if (frame_us == 1000) {
                    for (const auto& report : reports) feed(input, std::span{&report, 1}, time);
                } else {
                    feed(input, reports, time);
                }
                if (late) {
                    input.finish_late_sample();
                    return input.late_sample();
                }
                input.finish_sample();
                return input.sample();
            };
            std::int64_t expected_main_count = 0, expected_present_count = 0;
            const auto expect_through = [&](std::int64_t time, std::size_t& checked, std::int64_t& tally) {
                while (checked < stream.reports.size() && stream.at_us[checked] < time)
                    tally += stream.reports[checked++].data.mouse.lLastX;
            };
            std::size_t main_checked = 0, present_checked = 0;
            std::size_t button_reports = 0;
            bool expect_press = true;
            std::uint64_t next_event_sequence = 0;
            constexpr double degrees_per_count = 0.0105;
            for (std::int64_t time = 0; time < 1'000'000 + frame_us; time += frame_us) {
                auto main = drain_until(time, false);
                main.prepend(input.late_sample());
                input.late_sample() = {};
                for (const auto& event : main.events) {
                    REQUIRE(event.sequence == next_event_sequence++);
                    if (event.kind == av::InputEvent::Kind::key) {
                        CHECK(event.down == expect_press);
                        expect_press = !expect_press;
                        ++button_reports;
                    }
                }
                simulation.apply_look(main, degrees_per_count, 89.9);
                expect_through(time, main_checked, expected_main_count);
                REQUIRE(std::abs(simulation.yaw + expected_main_count * degrees_per_count) < 1e-9);

                const auto late_time = time + frame_us * 3 / 4;
                const auto& late = drain_until(late_time, true);
                auto displayed = simulation;
                displayed.apply_look(late, degrees_per_count, 89.9);
                expect_through(late_time, present_checked, expected_present_count);
                REQUIRE(std::abs(displayed.yaw + expected_present_count * degrees_per_count) < 1e-9);
            }
            CHECK(expected_main_count == stream.dx);
            CHECK(expected_present_count == stream.dx);
            CHECK(input.stats().mouse_reports == stream.reports.size());
            CHECK(button_reports == std::ranges::count_if(stream.reports, [](const auto& report) {
                return report.data.mouse.usButtonFlags != 0;
            }));
        }
    }
}

TEST_CASE("Absolute reports are counted and ignored")
{
    av::RawInput input(nullptr);
    input.begin_sample();
    const std::array reports{mouse_report(30000, 20000, MOUSE_MOVE_ABSOLUTE | MOUSE_VIRTUAL_DESKTOP),
                             mouse_report(2, 3)};
    feed(input, reports);
    CHECK(input.sample().dx == 2);
    CHECK(input.stats().absolute_ignored == 1);
    CHECK(input.stats().mouse_reports == 2);
}

TEST_CASE("Sensitivity maps counts to angles with the documented hipfire factor")
{
    // Community-measured VALORANT hipfire yaw: 0.07 degrees per count at sensitivity 1. This is
    // an external target, not a Riot constant. 1600 DPI at sensitivity 0.2.
    constexpr double dpi = 1600;
    constexpr double sensitivity = 0.2;
    constexpr double degrees_per_count = 0.07 * sensitivity;
    CHECK(360 * 2.54 / (dpi * degrees_per_count) == doctest::Approx(40.82142857).epsilon(1e-9));
    av::RawInput input(nullptr);
    input.begin_sample();
    const std::vector<RAWINPUT> reports(1000, mouse_report(1, 0));
    feed(input, reports);
    av::ViewAngles view;
    view.apply_look(input.sample(), degrees_per_count, 89.9);
    CHECK(view.yaw == doctest::Approx(-14.0).epsilon(1e-12));
    // Counts for a full turn come back to a whole 360 degrees without drift.
    av::ViewAngles turn;
    for (int i = 0; i < 100; ++i) turn.apply_counts(7200, 0, 0.05, 89.9);
    CHECK(std::abs(std::remainder(turn.yaw, 360.0)) < 1e-6 * 100);
    // Inversion flips pitch only.
    av::ViewAngles inverted;
    inverted.apply_counts(10, 10, 0.07, 89.9, 1, true);
    CHECK(inverted.yaw < 0);
    CHECK(inverted.pitch > 0);
}
