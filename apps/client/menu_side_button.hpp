#pragma once

#include "av/input/raw_input.hpp"

#include <windows.h>
#include <windowsx.h>

namespace aimval {

// Some mouse drivers send a browser command instead of a legacy X-button message.
inline unsigned menu_side_button(UINT message, WPARAM state, LPARAM data)
{
    if (const auto button = av::detail::window_side_button(message, state)) return button;
    if (message == WM_APPCOMMAND && GET_DEVICE_LPARAM(data) == FAPPCOMMAND_MOUSE) {
        switch (GET_APPCOMMAND_LPARAM(data)) {
        case APPCOMMAND_BROWSER_BACKWARD: return VK_XBUTTON1;
        case APPCOMMAND_BROWSER_FORWARD: return VK_XBUTTON2;
        }
    }
    return 0;
}

}
