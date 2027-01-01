#pragma once
#include <windows.h>
#include <string_view>

namespace av::installer::theme {
// Port: open-aim app/theme-esports.css:12-30 @ f74986c5b731826985c9a325efd165d404b0d5b8
inline constexpr auto background = RGB(9, 11, 15);
inline constexpr auto panel = RGB(16, 19, 26);
inline constexpr auto raised = RGB(23, 27, 35);
inline constexpr auto hover = RGB(30, 35, 45);
inline constexpr auto border = RGB(52, 59, 74);
inline constexpr auto text = RGB(244, 245, 247);
inline constexpr auto muted = RGB(154, 161, 174);
// Native equivalents of .es-amber, .es-rank-platinum and .es-green in data/ui/theme.rcss.
inline constexpr auto amber = RGB(255, 210, 63);
inline constexpr auto platinum = RGB(63, 182, 200);
inline constexpr auto green = RGB(74, 222, 128);
inline constexpr auto dim = RGB(107, 114, 128);
inline constexpr auto accent = RGB(255, 70, 85);
inline constexpr auto accent_hover = RGB(255, 107, 119);
inline constexpr auto pressed = RGB(196, 47, 60);
inline constexpr auto face = L"Bahnschrift";
inline constexpr int body = 15;
inline constexpr int heading = 32;

struct LauncherPalette {
    std::string_view name;
    COLORREF background, panel, raised, text, muted, accent, on_accent;
    bool light = false;

    static constexpr COLORREF mix(COLORREF from, COLORREF to, int percent) {
        const auto channel = [percent](int a, int b) { return (a * (100 - percent) + b * percent + 50) / 100; };
        return RGB(channel(GetRValue(from), GetRValue(to)), channel(GetGValue(from), GetGValue(to)),
                   channel(GetBValue(from), GetBValue(to)));
    }

    COLORREF border = mix(background, text, 17);
    COLORREF button = mix(background, text, 9);
    COLORREF hover = mix(background, text, 15);
    COLORREF selected = mix(background, accent, 13);
    COLORREF accent_hover = mix(accent, RGB(255, 255, 255), 17);
    COLORREF pressed = mix(accent, text, 30);
    COLORREF active_text = light ? RGB(155, 64, 25) : accent;
    COLORREF danger = light ? RGB(165, 38, 52) : RGB(255, 119, 130);
};

constexpr COLORREF rgb(unsigned hex) { return RGB(hex >> 16, hex >> 8, hex); }

// AimVal UI Lab appearanceThemes, in the same order as the game menu.
inline constexpr LauncherPalette launcher_palettes[]{
    {"AimVal Red", rgb(0x0e0d11), rgb(0x17151b), rgb(0x201c23), rgb(0xf5f0f2), rgb(0xbfb2bb), rgb(0xff4655), rgb(0x0e0d11)},
    {"Matt", rgb(0x0f0d0c), rgb(0x171513), rgb(0x201d1a), rgb(0xf3efeb), rgb(0xb4ada6), rgb(0xf5975c), rgb(0x1a0e06)},
    {"Emerald", rgb(0x0c0d0f), rgb(0x141618), rgb(0x1b1e21), rgb(0xeef0f2), rgb(0xaab0b7), rgb(0x5dde89), rgb(0x07160e)},
    {"Violet", rgb(0x0e0c13), rgb(0x16141d), rgb(0x1f1c28), rgb(0xefedf7), rgb(0xafabc0), rgb(0xa78bfa), rgb(0x130b25)},
    {"Ice", rgb(0x0a0e11), rgb(0x121820), rgb(0x19212b), rgb(0xedf3f7), rgb(0xa6b2bd), rgb(0x67d8ff), rgb(0x06161d)},
    {"Ember", rgb(0x110c0a), rgb(0x1a1411), rgb(0x241c18), rgb(0xf6efeb), rgb(0xbbaca4), rgb(0xff9b62), rgb(0x211006)},
    {"Mono", rgb(0x0d0d0e), rgb(0x161617), rgb(0x1f1f21), rgb(0xf1f1f3), rgb(0xababb1), rgb(0xf1f1f3), rgb(0x09090b)},
    {"OLED", rgb(0x000000), rgb(0x090909), rgb(0x141414), rgb(0xf2f2f2), rgb(0xb8b8b8), rgb(0xeeeeee), rgb(0x000000)},
    {"Catppuccin Mocha", rgb(0x1e1e2e), rgb(0x181825), rgb(0x313244), rgb(0xcdd6f4), rgb(0xbac2de), rgb(0xcba6f7), rgb(0x1e1e2e)},
    {"Catppuccin Macchiato", rgb(0x24273a), rgb(0x1e2030), rgb(0x363a4f), rgb(0xcad3f5), rgb(0xb8c0e0), rgb(0xc6a0f6), rgb(0x24273a)},
    {"Catppuccin Frapp\xC3\xA9", rgb(0x303446), rgb(0x292c3c), rgb(0x414559), rgb(0xc6d0f5), rgb(0xb5bfe2), rgb(0xca9ee6), rgb(0x303446)},
    {"Light", rgb(0xf2f2ef), rgb(0xffffff), rgb(0xf6f6f3), rgb(0x17181a), rgb(0x45484e), rgb(0xc4581f), rgb(0x15110e), true},
};

inline constexpr auto launcher_face = L"Roboto";
inline constexpr int launcher_body = 14;
inline constexpr int launcher_heading = 18;
inline constexpr int launcher_control = 36;
inline constexpr int launcher_radius = 8;
}
