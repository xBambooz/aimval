#include <imgui_impl_win32.h>

#include <SDL3/SDL.h>
#include <windows.h>

#include <algorithm>
#include <iterator>
#include <utility>

LRESULT ImGui_ImplWin32_WndProcHandler(HWND window, UINT message, WPARAM wp, LPARAM lp);

namespace {

struct Backend {
    SDL_Window* window{};
    Uint64 last{};
    unsigned buttons{};
};

Backend* backend()
{
    return ImGui::GetCurrentContext() ? static_cast<Backend*>(ImGui::GetIO().BackendPlatformUserData) : nullptr;
}

ImGuiKey imgui_key(WPARAM key)
{
    if (key >= 'A' && key <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (key - 'A'));
    if (key >= '0' && key <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (key - '0'));
    if (key >= VK_F1 && key <= VK_F12) return static_cast<ImGuiKey>(ImGuiKey_F1 + (key - VK_F1));
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) return static_cast<ImGuiKey>(ImGuiKey_Keypad0 + (key - VK_NUMPAD0));
    static constexpr std::pair<WPARAM, ImGuiKey> keys[]{
        {VK_TAB, ImGuiKey_Tab}, {VK_LEFT, ImGuiKey_LeftArrow}, {VK_RIGHT, ImGuiKey_RightArrow},
        {VK_UP, ImGuiKey_UpArrow}, {VK_DOWN, ImGuiKey_DownArrow}, {VK_PRIOR, ImGuiKey_PageUp},
        {VK_NEXT, ImGuiKey_PageDown}, {VK_HOME, ImGuiKey_Home}, {VK_END, ImGuiKey_End},
        {VK_INSERT, ImGuiKey_Insert}, {VK_DELETE, ImGuiKey_Delete}, {VK_BACK, ImGuiKey_Backspace},
        {VK_SPACE, ImGuiKey_Space}, {VK_RETURN, ImGuiKey_Enter}, {VK_ESCAPE, ImGuiKey_Escape},
        {VK_SHIFT, ImGuiKey_LeftShift}, {VK_CONTROL, ImGuiKey_LeftCtrl}, {VK_MENU, ImGuiKey_LeftAlt},
    };
    const auto* found = std::ranges::find(keys, key, &std::pair<WPARAM, ImGuiKey>::first);
    return found == std::end(keys) ? ImGuiKey_None : found->second;
}

void set_button(Backend& state, int button, bool down)
{
    const unsigned bit = 1u << button;
    if (down && !state.buttons) SDL_CaptureMouse(true);
    state.buttons = down ? state.buttons | bit : state.buttons & ~bit;
    if (!down && !state.buttons) SDL_CaptureMouse(false);
    ImGui::GetIO().AddMouseButtonEvent(button, down);
}

}

bool ImGui_ImplWin32_Init(void* window)
{
    auto& io = ImGui::GetIO();
    io.BackendPlatformUserData = IM_NEW(Backend){static_cast<SDL_Window*>(window), SDL_GetTicksNS()};
    io.BackendPlatformName = "aimval_sdl3";
    auto& platform = ImGui::GetPlatformIO();
    platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { SDL_SetClipboardText(text); };
    platform.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* {
        static char* text;
        SDL_free(text);
        return text = SDL_GetClipboardText();
    };
    return true;
}

void ImGui_ImplWin32_Shutdown()
{
    auto& io = ImGui::GetIO();
    IM_DELETE(backend());
    io.BackendPlatformUserData = nullptr;
    io.BackendPlatformName = nullptr;
}

void ImGui_ImplWin32_NewFrame()
{
    auto& state = *backend();
    auto& io = ImGui::GetIO();
    int width = 0;
    int height = 0;
    SDL_GetWindowSizeInPixels(state.window, &width, &height);
    io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
    const auto now = SDL_GetTicksNS();
    io.DeltaTime = std::max(static_cast<float>(now - state.last) * 1e-9f, 1e-6f);
    state.last = now;
}

LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT message, WPARAM wp, LPARAM lp)
{
    auto* state = backend();
    if (!state) return 0;
    auto& io = ImGui::GetIO();
    switch (message) {
    case WM_MOUSEMOVE:
        io.AddMousePosEvent(static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp)));
        return 0;
    case WM_MOUSELEAVE: io.AddMousePosEvent(-FLT_MAX, -FLT_MAX); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: set_button(*state, 0, true); return 0;
    case WM_LBUTTONUP: set_button(*state, 0, false); return 0;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: set_button(*state, 1, true); return 0;
    case WM_RBUTTONUP: set_button(*state, 1, false); return 0;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: set_button(*state, 2, true); return 0;
    case WM_MBUTTONUP: set_button(*state, 2, false); return 0;
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: set_button(*state, HIWORD(wp) == XBUTTON1 ? 3 : 4, true); return 0;
    case WM_XBUTTONUP: set_button(*state, HIWORD(wp) == XBUTTON1 ? 3 : 4, false); return 0;
    case WM_MOUSEWHEEL: io.AddMouseWheelEvent(0, float(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA); return 0;
    case WM_MOUSEHWHEEL: io.AddMouseWheelEvent(-float(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA, 0); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        io.AddKeyEvent(ImGuiMod_Ctrl, GetKeyState(VK_CONTROL) < 0);
        io.AddKeyEvent(ImGuiMod_Shift, GetKeyState(VK_SHIFT) < 0);
        io.AddKeyEvent(ImGuiMod_Alt, GetKeyState(VK_MENU) < 0);
        if (const auto key = imgui_key(wp); key != ImGuiKey_None) io.AddKeyEvent(key, down);
        return 0;
    }
    case WM_CHAR: io.AddInputCharacterUTF16(static_cast<ImWchar16>(wp)); return 0;
    case WM_ACTIVATEAPP: io.AddFocusEvent(wp != 0); return 0;
    case WM_KILLFOCUS: io.AddFocusEvent(false); return 0;
    default: return 0;
    }
}
