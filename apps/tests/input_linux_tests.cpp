#include "av/input/raw_input.hpp"
#include "av/platform/window.hpp"

#include <SDL3/SDL.h>
#include <commctrl.h>
#include <doctest/doctest.h>

#include <memory>
#include <random>
#include <vector>

namespace {

struct Message {
    UINT id;
    WPARAM wp;
    LPARAM lp;
};
std::vector<Message> messages;

LRESULT CALLBACK record(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    if (message == WM_KEYDOWN || message == WM_CHAR || message == WM_LBUTTONDOWN)
        messages.push_back({message, wp, lp});
    return DefSubclassProc(window, message, wp, lp);
}

template <class Fill>
void push(const av::Window& window, Uint32 type, Fill fill)
{
    SDL_Event event{};
    event.type = type;
    event.common.timestamp = SDL_GetTicksNS();
    event.window.windowID = SDL_GetWindowID(static_cast<SDL_Window*>(window.handle()));
    fill(event);
    REQUIRE(SDL_PushEvent(&event));
}

std::unique_ptr<av::Window> open_window()
{
    try {
        return std::make_unique<av::Window>(
            av::WindowOptions{.borderless = false, .no_activate = true, .hidden = true});
    } catch (const std::exception&) {
        MESSAGE("This test needs a desktop session");
        return nullptr;
    }
}

} // namespace

TEST_CASE("Menus get the layout's letter and the key's position")
{
    const auto window = open_window();
    if (!window) return;
    messages.clear();
    REQUIRE(SetWindowSubclass(window->handle(), record, 1, 0));
    // The key right of Tab types an A on a French keyboard.
    push(*window, SDL_EVENT_KEY_DOWN, [](SDL_Event& event) {
        event.key.scancode = SDL_SCANCODE_Q;
        event.key.key = SDLK_A;
        event.key.down = true;
    });
    push(*window, SDL_EVENT_TEXT_INPUT, [](SDL_Event& event) { event.text.text = "\xc3\xa9\xf0\x9f\x98\x80"; });
    REQUIRE(window->pump_messages());
    RemoveWindowSubclass(window->handle(), record, 1);

    REQUIRE(messages.size() == 4);
    CHECK(messages[0].wp == 'A');
    CHECK(av::window_physical_key('A', messages[0].lp) == 'Q');
    // Characters outside the BMP come as two UTF-16 halves.
    CHECK(messages[1].wp == 0xE9);
    CHECK(messages[2].wp == 0xD83D);
    CHECK(messages[3].wp == 0xDE00);
}

TEST_CASE("Quitting while another part of the game pumps events still closes the window")
{
    const auto window = open_window();
    if (!window) return;
    push(*window, SDL_EVENT_QUIT, [](SDL_Event&) {});
    CHECK_FALSE(window->pump_messages());
    CHECK_FALSE(window->pump_messages());
}

TEST_CASE("SDL mouse reports keep every count and their order around clicks")
{
    av::RawInput input(nullptr);
    std::mt19937 random{7};
    std::uniform_int_distribution<int> step{-20, 20};
    long long sent_x{}, sent_y{}, got_x{}, got_y{}, sent_at_clicks{}, got_at_clicks{};
    unsigned clicks{};
    std::uint64_t next_sequence{};
    for (int frame = 0; frame < 200; ++frame) {
        input.begin_sample();
        for (int report = 0; report < 16; ++report) {
            SDL_Event move{};
            move.type = SDL_EVENT_MOUSE_MOTION;
            move.common.timestamp = SDL_GetTicksNS();
            move.motion.xrel = static_cast<float>(step(random));
            move.motion.yrel = static_cast<float>(step(random));
            sent_x += static_cast<int>(move.motion.xrel);
            sent_y += static_cast<int>(move.motion.yrel);
            input.consume(move);
            if (report != 7) continue;
            sent_at_clicks += sent_x;
            for (const bool down : {true, false}) {
                SDL_Event click{};
                click.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
                click.common.timestamp = SDL_GetTicksNS();
                click.button.button = SDL_BUTTON_LEFT;
                click.button.down = down;
                input.consume(click);
            }
        }
        input.finish_sample();
        for (const auto& event : input.sample().events) {
            CHECK(event.sequence >= next_sequence);
            next_sequence = event.sequence + 1;
            if (event.kind == av::InputEvent::Kind::motion) {
                got_x += event.dx;
                got_y += event.dy;
            } else if (event.down) {
                ++clicks;
                got_at_clicks += got_x;
            }
        }
    }
    CHECK(got_x == sent_x);
    CHECK(got_y == sent_y);
    CHECK(clicks == 200);
    CHECK(got_at_clicks == sent_at_clicks);
}

TEST_CASE("SDL fractions of a count add up instead of getting lost")
{
    av::RawInput input(nullptr);
    input.begin_sample();
    SDL_Event move{};
    move.type = SDL_EVENT_MOUSE_MOTION;
    move.motion.xrel = 0.25f;
    for (int i = 0; i < 10; ++i) input.consume(move);
    input.finish_sample();
    CHECK(input.sample().dx == 2);
}

TEST_CASE("SDL wheel notches keep their direction within a frame")
{
    av::RawInput input(nullptr);
    input.begin_sample();
    for (const float notch : {1.0f, -1.0f}) {
        SDL_Event wheel{};
        wheel.type = SDL_EVENT_MOUSE_WHEEL;
        wheel.wheel.y = notch;
        input.consume(wheel);
    }
    input.finish_sample();
    CHECK(input.sample().wheel == 0);
    CHECK(input.sample().wheel_runs.size() == 2);
}
