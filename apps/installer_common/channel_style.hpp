#pragma once

#include "theme.hpp"

namespace av::installer {

inline void size_launcher_combo(HWND combo, int height) {
    RECT bounds{};
    if (!GetWindowRect(combo, &bounds)) return;
    const auto item = SendMessageW(combo, CB_GETITEMHEIGHT, -1, 0);
    const auto adjust = height - (bounds.bottom - bounds.top);
    if (item > 0 && adjust) SendMessageW(combo, CB_SETITEMHEIGHT, -1, item + adjust);
}

struct LauncherHeaderLayout {
    bool show_channel;
    int logs_left;
    int discord_left;
    int logs_top;
    int account_left;
    int account_top;
    int account_width;
};

inline LauncherHeaderLayout launcher_header_layout(bool show_channel, bool show_discord,
                                                    bool versioned = false) {
    const int right = show_channel ? 402 : 506;
    const int logs = right - (show_channel && show_discord ? 140 : 96);
    const int discord = right - (show_channel ? 36 : 140);
    const int account_width = show_channel ? 80 : 160;
    const bool logs_below = versioned && show_channel;
    const int account_right = versioned ? (logs_below ? 402 : 506) :
        (show_channel || !show_discord ? logs : discord) - 8;
    return {show_channel, logs_below ? 410 : logs, discord, logs_below ? 79 : 20,
            account_right - account_width, versioned ? 79 : 20, account_width};
}

struct ChannelRowStyle {
    RECT bounds;
    COLORREF fill;
    COLORREF text;
    bool stroke;
};

inline ChannelRowStyle channel_row_style(const theme::LauncherPalette& palette, RECT bounds,
    UINT dpi, bool selected, bool highlighted, bool disabled) {
    InflateRect(&bounds, -MulDiv(7, dpi, 96), -MulDiv(3, dpi, 96));
    const auto wash = theme::LauncherPalette::mix(palette.panel, palette.accent, 13);
    return {bounds, selected ? wash : highlighted ? palette.hover : palette.panel,
        disabled ? palette.muted : selected ? palette.active_text : palette.text,
        selected && highlighted && !disabled};
}

}
