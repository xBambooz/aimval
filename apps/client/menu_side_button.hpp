#pragma once

#include "av/input/raw_input.hpp"

namespace aimval {

// Some mouse drivers send a browser command instead of a legacy X-button message.
inline unsigned menu_side_button(UINT message, WPARAM state, LPARAM data)
{
    if (const auto button = av::detail::window_side_button(message, state)) return button;
    return av::detail::browser_command_key(message, data);
}

}
