#pragma once

#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_scancode.h>

namespace av {

struct KeyPosition {
    SDL_Scancode scancode;
    unsigned key;        // Virtual key at this position on a US keyboard.
    unsigned scan;       // PC scan code, as WM_KEYDOWN reports it.
    bool extended;
};

[[nodiscard]] const KeyPosition* key_position(SDL_Scancode scancode) noexcept;
[[nodiscard]] const KeyPosition* key_position(unsigned key) noexcept;
[[nodiscard]] const KeyPosition* key_position_from_scan(unsigned scan, bool extended) noexcept;
// The virtual key the current layout puts on this key. Only letters move between layouts.
[[nodiscard]] unsigned layout_key(SDL_Keycode keycode, const KeyPosition& position) noexcept;
// 1-5 in SDL order to VK_LBUTTON and friends, 0 for anything else.
[[nodiscard]] unsigned mouse_key(unsigned button) noexcept;

}
