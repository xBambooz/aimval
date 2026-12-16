#include "distribution.hpp"
#include "notes_history.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <objidl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include "theme.hpp"

#include <algorithm>
#include <cmath>
// gdiplus.h calls unqualified min and max, which NOMINMAX removes.
namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace av::installer {
namespace {
constexpr UINT refresh = WM_APP + 1;
constexpr UINT complete = WM_APP + 2;
enum Id { channel = 101, primary, repair, folder, browse, desktop, notes, version, status, check_on_play,
          discord_icon = 111 };
constexpr wchar_t discord_url[] = L"https://discord.bambooz.dev";
constexpr wchar_t notes_class[] = L"AimValNotes";

struct Result {
    std::wstring error;
    bool restart{};
    bool dev_access_denied{};
};

struct Update {
    std::wstring text;
    int percent;
};

std::wstring value(HWND control) {
    std::wstring result(GetWindowTextLengthW(control) + 1, L'\0');
    result.resize(GetWindowTextW(control, result.data(), static_cast<int>(result.size())));
    return result;
}

void fill(HDC dc, const RECT& rect, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

std::wstring trim_whitespace(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return {};
    const auto last = text.find_last_not_of(L" \t\r\n");
    return std::wstring(text.substr(first, last - first + 1));
}

Gdiplus::Color gdi_color(COLORREF color) {
    return Gdiplus::Color(255, GetRValue(color), GetGValue(color), GetBValue(color));
}

void fill_round(HDC dc, const RECT& rect, int radius, COLORREF color) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    const auto x = static_cast<Gdiplus::REAL>(rect.left);
    const auto y = static_cast<Gdiplus::REAL>(rect.top);
    const auto w = static_cast<Gdiplus::REAL>(rect.right - rect.left);
    const auto h = static_cast<Gdiplus::REAL>(rect.bottom - rect.top);
    const auto d = static_cast<Gdiplus::REAL>(std::min<LONG>({2L * radius, rect.right - rect.left,
                                                        rect.bottom - rect.top}));
    Gdiplus::GraphicsPath path;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
    const Gdiplus::SolidBrush brush(gdi_color(color));
    graphics.FillPath(&brush, &path);
}

// Logo art from aimval-logo.svg (512 unit box, every arc centred on 256,256) and
// aimval-text-logo.svg (640 x 140 box, letters skewed 14 degrees).
void add_mark(Gdiplus::GraphicsPath& reticle, Gdiplus::GraphicsPath& v_shape) {
    using Gdiplus::PointF;
    constexpr float centre = 256;
    constexpr float degrees = 57.29578f;
    struct Step { char kind; float x, y, radius; bool clockwise; };
    const auto figure = [&](std::initializer_list<Step> steps) {
        PointF at{};
        reticle.StartFigure();
        for (const auto& step : steps) {
            const PointF to{step.x, step.y};
            if (step.kind == 'L') {
                reticle.AddLine(at, to);
            } else if (step.kind == 'A') {
                const float from = std::atan2(at.Y - centre, at.X - centre) * degrees;
                float sweep = std::atan2(to.Y - centre, to.X - centre) * degrees - from;
                if (step.clockwise && sweep < 0) sweep += 360;
                if (!step.clockwise && sweep > 0) sweep -= 360;
                reticle.AddArc(centre - step.radius, centre - step.radius, 2 * step.radius,
                               2 * step.radius, from, sweep);
            }
            at = to;
        }
        reticle.CloseFigure();
    };
    figure({{'M', 158.7f, 124}, {'A', 214, 97.5f, 164, true}, {'L', 214, 126.6f},
            {'A', 187.6f, 138.5f, 136, false}});
    figure({{'M', 298, 97.5f}, {'A', 353.3f, 124, 164, true}, {'L', 324.4f, 138.5f},
            {'A', 298, 126.6f, 136, false}});
    figure({{'M', 189.5f, 405.9f}, {'A', 97.5f, 298, 164, true}, {'L', 126.6f, 298},
            {'A', 162.5f, 354.8f, 136, false}});
    figure({{'M', 414.5f, 298}, {'A', 322.5f, 405.9f, 164, true}, {'L', 349.5f, 354.8f},
            {'A', 385.4f, 298, 136, false}});
    const auto polygon = [&](Gdiplus::GraphicsPath& path, std::initializer_list<PointF> points) {
        path.AddPolygon(points.begin(), static_cast<INT>(points.size()));
    };
    polygon(reticle, {{242, 40}, {270, 40}, {270, 204}, {242, 204}});
    polygon(reticle, {{40, 242}, {103, 242}, {117.8f, 270}, {40, 270}});
    polygon(reticle, {{472, 242}, {409, 242}, {394.2f, 270}, {472, 270}});
    reticle.AddEllipse(232.0f, 232.0f, 48.0f, 48.0f);
    polygon(v_shape, {{64, 108}, {196, 174}, {212, 218}, {167, 200}, {256, 368}, {345, 200},
                      {300, 218}, {316, 174}, {448, 108}, {256, 472}});
}

// Simple Discord mark: a wide rounded controller face with two eye cutouts.
void draw_discord(HDC dc, const RECT& box, COLORREF color) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    const auto width = static_cast<Gdiplus::REAL>(box.right - box.left);
    const auto height = static_cast<Gdiplus::REAL>(box.bottom - box.top);
    const auto left = static_cast<Gdiplus::REAL>(box.left);
    const auto top = static_cast<Gdiplus::REAL>(box.top);
    const auto at = [&](float x, float y) {
        return Gdiplus::PointF(left + x * width / 100.0f, top + y * height / 100.0f);
    };
    Gdiplus::GraphicsPath path(Gdiplus::FillModeAlternate);
    const Gdiplus::PointF body[] = {
        at(14, 24), at(32, 12), at(50, 10), at(68, 12), at(86, 24), at(97, 46),
        at(99, 68), at(94, 86), at(79, 95), at(63, 86), at(37, 86), at(21, 95),
        at(6, 86), at(1, 68), at(3, 46)
    };
    path.AddClosedCurve(body, static_cast<INT>(std::size(body)), 0.35f);
    path.AddEllipse(left + 28.0f * width / 100.0f, top + 42.0f * height / 100.0f,
                    16.0f * width / 100.0f, 17.0f * height / 100.0f);
    path.AddEllipse(left + 56.0f * width / 100.0f, top + 42.0f * height / 100.0f,
                    16.0f * width / 100.0f, 17.0f * height / 100.0f);
    const Gdiplus::SolidBrush brush(gdi_color(color));
    graphics.FillPath(&brush, &path);
}

// Draws the red reticle with white V mark at (x, y), size px square, then the white wordmark
// beside it with letters letter px tall. Returns the right edge of the wordmark.
int draw_logo(HDC dc, int x, int y, int size, int letter, int gap) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    {
        // The mark's artwork spans 40 to 472 in its 512 unit box.
        Gdiplus::GraphicsPath reticle(Gdiplus::FillModeWinding);
        Gdiplus::GraphicsPath v_shape(Gdiplus::FillModeWinding);
        add_mark(reticle, v_shape);
        Gdiplus::Matrix place;
        place.Translate(static_cast<float>(x), static_cast<float>(y));
        place.Scale(size / 432.0f, size / 432.0f);
        place.Translate(-40, -40);
        reticle.Transform(&place);
        v_shape.Transform(&place);
        const Gdiplus::SolidBrush red(gdi_color(theme::accent));
        const Gdiplus::SolidBrush white(gdi_color(theme::text));
        graphics.FillPath(&red, &reticle);
        graphics.FillPath(&white, &v_shape);
    }
    using Letter = std::vector<Gdiplus::PointF>;
    const std::vector<Letter> letters{
        {{0, 120}, {38, 20}, {62, 20}, {100, 120}, {76, 120}, {68, 98}, {44, 98}, {51, 78},
         {61, 78}, {50, 48}, {24, 120}},
        {{118, 20}, {140, 20}, {140, 120}, {118, 120}},
        {{162, 120}, {162, 20}, {190, 20}, {217, 74}, {244, 20}, {272, 20}, {272, 120},
         {250, 120}, {250, 54}, {225, 102}, {209, 102}, {184, 54}, {184, 120}},
        {{286, 20}, {310, 20}, {336, 92}, {362, 20}, {386, 20}, {348, 120}, {324, 120}},
        {{382, 120}, {420, 20}, {444, 20}, {482, 120}, {458, 120}, {450, 98}, {426, 98},
         {433, 78}, {443, 78}, {432, 48}, {406, 120}},
        {{496, 20}, {518, 20}, {518, 98}, {568, 98}, {568, 120}, {496, 120}},
    };
    const float slant = std::tan(14.0f / 57.29578f);
    float left = 1e9f, right = -1e9f;
    for (const auto& points : letters) {
        for (const auto& point : points) {
            left = std::min(left, point.X - slant * point.Y);
            right = std::max(right, point.X - slant * point.Y);
        }
    }
    const float scale = letter / 100.0f;
    const float origin_x = static_cast<float>(x + size + gap);
    const float origin_y = static_cast<float>(y) + (size - letter) / 2.0f;
    Gdiplus::GraphicsPath word(Gdiplus::FillModeWinding);
    for (const auto& points : letters) {
        Letter placed;
        for (const auto& point : points) {
            placed.push_back({origin_x + (point.X - slant * point.Y - left) * scale,
                              origin_y + (point.Y - 20) * scale});
        }
        word.AddPolygon(placed.data(), static_cast<INT>(placed.size()));
    }
    const Gdiplus::SolidBrush white(gdi_color(theme::text));
    graphics.FillPath(&white, &word);
    return static_cast<int>(origin_x + (right - left) * scale + 0.5f);
}

// Focus rings follow the keyboard: Windows hides them after mouse input until Tab is used.
bool focus_visible(HWND item) {
    return GetFocus() == item &&
           (SendMessageW(item, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) == 0;
}

struct PromptState {
    HWND hwnd{};
    HWND edit{};
    HWND ok{};
    HFONT body{};
    HBRUSH raised{CreateSolidBrush(theme::raised)};
    HBRUSH background{CreateSolidBrush(theme::background)};
    UINT dpi{96};
    std::wstring code;
    bool done{};

    ~PromptState() {
        if (body) DeleteObject(body);
        DeleteObject(raised);
        DeleteObject(background);
    }

    int px(int number) const { return MulDiv(number, dpi, 96); }
};

LRESULT CALLBACK prompt_edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR,
                                  DWORD_PTR state) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return 0;
    }
    if (msg == WM_CHAR && (wp == L'\r' || wp == L'\n')) return 0;
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        InvalidateRect(GetParent(hwnd), nullptr, FALSE);
    }
    (void)state;
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK prompt_button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR,
                                    DWORD_PTR) {
    if (msg == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd};
        TrackMouseEvent(&tracking);
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (msg == WM_MOUSELEAVE) {
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK prompt_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* state = static_cast<PromptState*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        state->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }
    auto* state = reinterpret_cast<PromptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!state) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        RECT rect{};
        GetClientRect(hwnd, &rect);
        fill(dc, rect, theme::background);
        fill(dc, {0, 0, rect.right, state->px(3)}, theme::accent);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, state->body);
        SetTextColor(dc, theme::muted);
        const wchar_t* label = L"Dev access code";
        TextOutW(dc, state->px(20), state->px(18), label, lstrlenW(label));
        const RECT box{state->px(20), state->px(44), state->px(340), state->px(82)};
        fill(dc, box, GetFocus() == state->edit ? theme::accent_hover : theme::border);
        fill(dc, {box.left + 1, box.top + 1, box.right - 1, box.bottom - 1}, theme::raised);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        const auto dc = reinterpret_cast<HDC>(wp);
        SetBkColor(dc, theme::raised);
        SetTextColor(dc, theme::text);
        return reinterpret_cast<LRESULT>(state->raised);
    }
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        auto rect = item.rcItem;
        const auto dc = item.hDC;
        const bool focused = (item.itemState & ODS_FOCUS) != 0 &&
                             (item.itemState & ODS_NOFOCUSRECT) == 0;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        const bool accent = item.CtlID == IDOK;
        POINT cursor{};
        bool hovered = false;
        if (GetCursorPos(&cursor)) {
            ScreenToClient(item.hwndItem, &cursor);
            hovered = PtInRect(&rect, cursor) != 0;
        }
        const auto color = accent ?
            (pressed ? theme::pressed : hovered ? theme::accent_hover : theme::accent) :
            (pressed ? theme::border : hovered ? theme::hover : theme::raised);
        fill(dc, rect, focused ? theme::accent_hover : accent ? color : theme::border);
        InflateRect(&rect, -1, -1);
        fill(dc, rect, color);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, state->body);
        SetTextColor(dc, accent && !pressed ? theme::background : theme::text);
        const auto caption = value(item.hwndItem);
        DrawTextW(dc, caption.c_str(), -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_CENTER);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            const auto entered = trim_whitespace(value(state->edit));
            if (entered.empty()) {
                SetFocus(state->edit);
                return 0;
            }
            state->code = entered;
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wp) == IDCANCEL) {
            state->code.clear();
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        state->code.clear();
        state->done = true;
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::wstring prompt_dev_access_code(HWND parent, UINT dpi) {
    const auto instance = GetModuleHandleW(nullptr);
    constexpr wchar_t class_name[] = L"AimValDevAccessPrompt";
    WNDCLASSW wc{};
    if (!GetClassInfoW(instance, class_name, &wc)) {
        wc.hInstance = instance;
        wc.lpszClassName = class_name;
        wc.lpfnWndProc = prompt_proc;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&wc)) return {};
    }
    PromptState state;
    state.dpi = dpi;
    constexpr DWORD flags = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT rect{0, 0, state.px(360), state.px(146)};
    AdjustWindowRectExForDpi(&rect, flags, FALSE, 0, dpi);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    RECT parent_rect{};
    GetWindowRect(parent, &parent_rect);
    const int x = parent_rect.left + ((parent_rect.right - parent_rect.left) - width) / 2;
    const int y = parent_rect.top + ((parent_rect.bottom - parent_rect.top) - height) / 2;
    const auto hwnd = CreateWindowExW(0, class_name, L"Dev access code", flags,
        x, y, width, height, parent, nullptr, instance, &state);
    if (!hwnd) return {};
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    state.body = CreateFontW(-state.px(theme::body), 0, 0, 0, FW_NORMAL, 0, 0, 0,
                             DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, theme::face);
    state.edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(201)), instance, nullptr);
    state.ok = CreateWindowExW(0, L"BUTTON", L"OK",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW | BS_DEFPUSHBUTTON,
        0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), instance, nullptr);
    const auto cancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), instance, nullptr);
    SendMessageW(state.edit, WM_SETFONT, WPARAM(state.body), 1);
    SendMessageW(state.ok, WM_SETFONT, WPARAM(state.body), 1);
    SendMessageW(cancel, WM_SETFONT, WPARAM(state.body), 1);
    const auto dc = GetDC(hwnd);
    const auto previous = SelectObject(dc, state.body);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    SelectObject(dc, previous);
    ReleaseDC(hwnd, dc);
    const int inset = (state.px(38) - metrics.tmHeight) / 2;
    MoveWindow(state.edit, state.px(31), state.px(44) + inset, state.px(298), metrics.tmHeight, TRUE);
    MoveWindow(state.ok, state.px(244), state.px(96), state.px(96), state.px(34), TRUE);
    MoveWindow(cancel, state.px(140), state.px(96), state.px(96), state.px(34), TRUE);
    SetWindowSubclass(state.edit, prompt_edit_proc, 1, reinterpret_cast<DWORD_PTR>(&state));
    SetWindowSubclass(state.ok, prompt_button_proc, 1, reinterpret_cast<DWORD_PTR>(&state));
    SetWindowSubclass(cancel, prompt_button_proc, 1, reinterpret_cast<DWORD_PTR>(&state));
    SendMessageW(hwnd, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
    EnableWindow(parent, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetFocus(state.edit);
    MSG message{};
    while (!state.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
    return state.code;
}

struct Window {
    Options options;
    bool setup;
    std::string_view verification_key;
    HWND hwnd{};
    HWND controls[discord_icon - channel + 1]{};
    HFONT body{}, heading{};
    HBRUSH panel{CreateSolidBrush(theme::panel)};
    HBRUSH raised{CreateSolidBrush(theme::raised)};
    HBRUSH background{CreateSolidBrush(theme::background)};
    UINT dpi{96};
    int percent{-1};
    bool busy{};
    bool waiting{};
    bool closing{};
    bool playable{};
    bool reopen{};
    UpdateControl update_control;
    bool error{};
    bool pending_join{};
    bool shortcut{true};
    bool play_check{true};
    HFONT strong{};
    // Patch notes view: scroll offset in pixels and scrollbar thumb interaction.
    int notes_scroll{};
    int notes_drag{-1};
    bool notes_thumb_hot{};
    static constexpr std::size_t notes_page = 2;
    std::vector<NotesVersion> notes_history;
    std::size_t notes_shown{};
    std::wstring notes_text;
    std::thread worker;

    ~Window() {
        if (worker.joinable()) worker.join();
        if (body) DeleteObject(body);
        if (heading) DeleteObject(heading);
        if (strong) DeleteObject(strong);
        DeleteObject(panel);
        DeleteObject(raised);
        DeleteObject(background);
    }

    HWND control(Id id) const { return controls[id - channel]; }
    int px(int number) const { return MulDiv(number, dpi, 96); }
    static constexpr int label_to_panel = 23;
    static constexpr int folder_top = 78 + label_to_panel;
    static constexpr int field_height = 38;
    static constexpr int notes_pad = 14;

    void add(Id id, PCWSTR kind, PCWSTR caption, DWORD style) {
        controls[id - channel] = CreateWindowExW(0, kind, caption, WS_CHILD | WS_VISIBLE | style,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
    }

    void place(Id id, int x, int y, int width, int height) const {
        MoveWindow(control(id), px(x), px(y), px(width), px(height), TRUE);
    }

    void layout() {
        const auto previous_body = body;
        const auto previous_heading = heading;
        body = CreateFontW(-px(theme::body), 0, 0, 0, FW_NORMAL, 0, 0, 0,
                           DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, theme::face);
        heading = CreateFontW(-px(theme::heading), 0, 0, 0, FW_BOLD, 0, 0, 0,
                              DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, theme::face);
        const auto previous_strong = strong;
        strong = CreateFontW(-px(theme::body), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0,
                             DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, theme::face);
        for (const auto item : controls) if (item) SendMessageW(item, WM_SETFONT, WPARAM(body), 1);
        if (previous_body) DeleteObject(previous_body);
        if (previous_heading) DeleteObject(previous_heading);
        if (previous_strong) DeleteObject(previous_strong);
        SendMessageW(control(channel), CB_SETITEMHEIGHT, -1, px(28));
        SendMessageW(control(channel), CB_SETITEMHEIGHT, 0, px(28));
        place(channel, 388, 28, 118, 114);
        if (setup) {
            const auto dc = GetDC(hwnd);
            const auto previous = SelectObject(dc, body);
            TEXTMETRICW metrics{};
            GetTextMetricsW(dc, &metrics);
            SelectObject(dc, previous);
            ReleaseDC(hwnd, dc);
            const int inset = (px(field_height) - metrics.tmHeight) / 2;
            MoveWindow(control(folder), px(35), px(folder_top) + inset, px(340),
                       metrics.tmHeight, TRUE);
            place(browse, 398, folder_top, 108, field_height);
            place(desktop, 24, 145, 156, 34);
            place(primary, 374, 270, 132, 38);
        } else {
            place(version, 230, 102, 276, 20);
            place(notes, 24, 102 + label_to_panel, 482, 252 - 102 - label_to_panel);
            place(check_on_play, 24, 270, 218, 38);
            place(repair, 254, 270, 108, 38);
            place(primary, 374, 270, 132, 38);
            place(discord_icon, 346, 30, 30, 30);
        }
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    std::filesystem::path play_marker() const {
        return options.root / (options.channel == "dev" ? L".skip-dev-play-check" : L".skip-live-play-check");
    }

    void load_play_check() {
        std::error_code error_code;
        play_check = !std::filesystem::exists(play_marker(), error_code);
        InvalidateRect(control(check_on_play), nullptr, FALSE);
    }

    void choose_folder() {
        using Microsoft::WRL::ComPtr;
        ComPtr<IFileOpenDialog> dialog;
        ComPtr<IShellItem> selected;
        PWSTR path{};
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dialog))) &&
            SUCCEEDED(dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST))) {
            dialog->SetTitle(L"Choose an AimVal install folder");
            const auto result = dialog->Show(hwnd);
            if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
            if (SUCCEEDED(result) && SUCCEEDED(dialog->GetResult(&selected)) &&
                SUCCEEDED(selected->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                SetWindowTextW(control(folder), path);
                CoTaskMemFree(path);
                return;
            }
        }
        SetWindowTextW(control(status), L"Could not open the folder picker. Enter a path instead.");
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void display() {
        const auto state = installed(options);
        if (!setup) {
            load_play_check();
            auto shown = state.version;
            std::string primary = options.notes_requested && options.updates.empty()
                ? saved_notes(options, options.updates) : saved_notes(options, shown);
            if (options.notes_requested) {
                if (!options.updates.empty()) shown = options.updates;
                primary = saved_notes(options, options.updates);
            }
            SetWindowTextW(control(version), shown.empty() ? L"No installed version" :
                           (L"Version " + wide(shown)).c_str());
            notes_history.clear();
            if (!shown.empty() && primary.empty() && options.notes_requested &&
                !options.updates.empty()) {
                primary = "No patch notes are saved for version " + shown + ".";
            }
            if (!shown.empty() && !primary.empty()) notes_history.push_back({shown, primary});
            for (auto& entry : load_notes_history(options.root / L"notes")) {
                if (entry.version == shown) continue;
                if (!shown.empty() && compare_versions(entry.version, shown) > 0) continue;
                notes_history.push_back(std::move(entry));
            }
            notes_shown = std::min(notes_history.size(), notes_page);
            notes_scroll = 0;
            notes_text = wide(notes_history_text(notes_history, 0, notes_shown));
            InvalidateRect(control(notes), nullptr, FALSE);
        }
        playable = !state.slot.empty();
        if (setup) EnableWindow(control(primary), !busy || waiting);
        else enable_play();
    }

    void enable_play() const {
        EnableWindow(control(primary), playable && !(busy && update_control.shared_import));
    }

    // Starts the game for the invite stored in options and clears it on success. Returns the
    // error text so the caller can show it without losing its own status update.
    std::wstring play_invite() {
        if (options.invite.empty()) return {};
        try {
            play(options);
            options.invite.clear();
            return {};
        } catch (const std::exception& problem) {
            return wide(problem.what());
        }
    }

    void play_current() {
        try {
            if (options.invite.empty()) play(options);
            else {
                if (const auto problem = play_invite(); !problem.empty()) {
                    throw std::runtime_error(utf8(problem));
                }
            }
            options.play = false;
            pending_join = false;
        } catch (const std::exception& problem) {
            error = true;
            SetWindowTextW(control(status), wide(problem.what()).c_str());
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    }

    void receive_request() {
        if (setup) return;
        std::vector<std::filesystem::path> requests;
        std::error_code error;
        for (std::filesystem::directory_iterator it(options.root, error), end;
             !error && it != end; it.increment(error)) {
            if (!it->is_regular_file()) continue;
            const auto name = it->path().filename().wstring();
            if (name.starts_with(L".request-") && it->path().extension() == L".txt") {
                requests.push_back(it->path());
            }
        }
        std::ranges::sort(requests);
        bool found = false;
        bool joined = false;
        for (const auto& path : requests) {
            try {
                std::ifstream input(path, std::ios::binary);
                const std::string text{std::istreambuf_iterator<char>(input),
                                       std::istreambuf_iterator<char>()};
                bool request_join = false;
                if (apply_launcher_request(text, options, &request_join)) {
                    found = true;
                    joined = joined || request_join;
                }
            } catch (const std::exception&) {
                // Discard an unreadable request rather than retrying it forever.
            }
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
        std::error_code ignored;
        std::filesystem::remove(options.root / L".request.txt", ignored);
        if (found) display();
        if (!options.test) {
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        }
        if (joined) {
            if (busy) pending_join = true;
            else play_current();
        }
    }

    void init() {
        add(channel, L"COMBOBOX", L"Channel",
            WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS);
        SendMessageW(control(channel), CB_ADDSTRING, 0, LPARAM(L"Live"));
        SendMessageW(control(channel), CB_ADDSTRING, 0, LPARAM(L"Dev"));
        SendMessageW(control(channel), CB_SETCURSEL, options.channel == "dev", 0);
        if (setup) {
            add(browse, L"BUTTON", L"Browse...", WS_TABSTOP | BS_OWNERDRAW);
            add(folder, L"EDIT", options.root.c_str(), WS_TABSTOP | ES_AUTOHSCROLL);
            add(desktop, L"BUTTON", L"Desktop shortcut", WS_TABSTOP | BS_OWNERDRAW);
        } else {
            add(version, L"STATIC", L"", SS_RIGHT);
            add(notes, notes_class, L"", WS_TABSTOP);
            SetWindowLongPtrW(control(notes), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            add(repair, L"BUTTON", L"Repair", WS_TABSTOP | BS_OWNERDRAW);
            add(check_on_play, L"BUTTON", L"Check for updates on Play", WS_TABSTOP | BS_OWNERDRAW);
            add(discord_icon, L"BUTTON", L"Join the AimVal Discord", WS_TABSTOP | BS_OWNERDRAW);
        }
        add(primary, L"BUTTON", setup ? L"Install" : L"Play", WS_TABSTOP | BS_OWNERDRAW);
        add(status, L"STATIC", L"", SS_NOPREFIX);
        ShowWindow(control(status), SW_HIDE);
        layout();
        display();
        SendMessageW(hwnd, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
    }

    // Patch notes: "- " lines become bullets with a hanging indent, "## " lines a bold line.
    // Returns the content height; draws only when draw is set.
    int render_notes(HDC dc, int width, int offset, bool draw) const {
        const auto& text = notes_text;
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, body);
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        const int pad = px(notes_pad);
        const int indent = px(16);
        int y = px(12) - offset;
        bool first = true;
        for (size_t start = 0; start <= text.size();) {
            auto end = text.find(L'\n', start);
            if (end == text.npos) end = text.size();
            auto line = trim_whitespace(std::wstring_view(text).substr(start, end - start));
            start = end + 1;
            if (line.empty()) continue;
            const bool bullet = line.starts_with(L"- ") || line.starts_with(L"* ");
            const bool title = line.starts_with(L"## ") || line.starts_with(L"# ");
            if (bullet) line = trim_whitespace(std::wstring_view(line).substr(2));
            if (title) line = trim_whitespace(std::wstring_view(line).substr(line.find(L' ')));
            if (!first) y += px(title ? 14 : 8);
            first = false;
            SelectObject(dc, title ? strong : body);
            RECT box{pad + (bullet ? indent : 0), y, width - pad, y};
            DrawTextW(dc, line.c_str(), -1, &box, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
            if (draw && box.bottom > 0) {
                if (bullet) {
                    const int dot = px(5);
                    const int top = y + (metrics.tmHeight - dot) / 2;
                    fill_round(dc, {pad + px(2), top, pad + px(2) + dot, top + dot}, dot, theme::accent);
                }
                RECT target{box.left, y, width - pad, box.bottom};
                SetTextColor(dc, theme::text);
                DrawTextW(dc, line.c_str(), -1, &target, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
            }
            y = box.bottom;
        }
        if (first && draw) {
            RECT target{pad, y, width - pad, y + metrics.tmHeight};
            SetTextColor(dc, theme::muted);
            DrawTextW(dc, L"No patch notes for this version.", -1, &target, DT_SINGLELINE | DT_NOPREFIX);
        }
        return y + offset + px(12);
    }

    struct NotesBar { int view, content, max_scroll; RECT track, thumb; };

    NotesBar notes_bar(HWND item) const {
        RECT client{};
        GetClientRect(item, &client);
        NotesBar bar{client.bottom, client.bottom, 0, {}, {}};
        const auto dc = GetDC(item);
        bar.content = render_notes(dc, client.right, 0, false);
        ReleaseDC(item, dc);
        bar.max_scroll = std::max(0, bar.content - bar.view);
        // The bar sits inside the right text gap, so both gaps stay equal.
        bar.track = {client.right - px(9), px(6), client.right - px(5), client.bottom - px(6)};
        const int length = bar.track.bottom - bar.track.top;
        const int thumb = bar.max_scroll ? std::max(px(24), length * bar.view / bar.content) : length;
        const int top = bar.max_scroll ? (length - thumb) * std::clamp(notes_scroll, 0, bar.max_scroll) /
                                             bar.max_scroll : 0;
        bar.thumb = {bar.track.left, bar.track.top + top, bar.track.right, bar.track.top + top + thumb};
        return bar;
    }

    void load_more_notes(HWND item) {
        if (notes_shown >= notes_history.size()) return;
        notes_shown = std::min(notes_history.size(), notes_shown + notes_page);
        notes_text = wide(notes_history_text(notes_history, 0, notes_shown));
        InvalidateRect(item, nullptr, FALSE);
    }

    void scroll_notes(HWND item, int to) {
        auto bar = notes_bar(item);
        int clamped = std::clamp(to, 0, bar.max_scroll);
        if (notes_shown < notes_history.size() &&
            bar.max_scroll - clamped <= px(90)) {
            load_more_notes(item);
            bar = notes_bar(item);
            clamped = std::clamp(to, 0, bar.max_scroll);
        }
        if (clamped == notes_scroll) return;
        notes_scroll = clamped;
        InvalidateRect(item, nullptr, FALSE);
    }

    void paint_notes(HWND item, HDC target) {
        RECT client{};
        GetClientRect(item, &client);
        const auto bar = notes_bar(item);
        notes_scroll = std::clamp(notes_scroll, 0, bar.max_scroll);
        const auto buffer = CreateCompatibleDC(target);
        const auto bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
        const auto old = SelectObject(buffer, bitmap);
        fill(buffer, client, theme::panel);
        render_notes(buffer, client.right, notes_scroll, true);
        if (bar.max_scroll) {
            fill_round(buffer, bar.track, px(2), theme::raised);
            fill_round(buffer, bar.thumb, px(2), notes_drag >= 0 ? theme::muted :
                       notes_thumb_hot ? theme::dim : theme::border);
        }
        if (focus_visible(item)) {
            const auto frame = CreateSolidBrush(theme::accent_hover);
            FrameRect(buffer, &client, frame);
            DeleteObject(frame);
        }
        BitBlt(target, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, old);
        DeleteObject(bitmap);
        DeleteDC(buffer);
    }

    void start(bool fix, bool play_after = false) {
        if (busy) return;
        options.channel = SendMessageW(control(channel), CB_GETCURSEL, 0, 0) == 1 ? "dev" : "live";
        options.repair = fix;
        options.play = play_after;
        if (setup && !options.test) {
            const auto path = value(control(folder));
            if (path.empty() || !std::filesystem::path(path).is_absolute()) {
                error = true;
                SetWindowTextW(control(status), L"Enter an absolute path for the install folder.");
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
            options.root = std::filesystem::path(path).lexically_normal();
            options.desktop = shortcut;
        }
        if (options.channel == "dev" && options.dev_access.empty() && !options.test) {
            const auto code = prompt_dev_access_code(hwnd, dpi);
            if (code.empty()) {
                SendMessageW(control(channel), CB_SETCURSEL, 0, 0);
                options.channel = "live";
                if (!setup) load_play_check();
                return;
            }
            options.dev_access = code;
            try {
                save_dev_access_code(options.root, code);
            } catch (const std::exception& problem) {
                error = true;
                SetWindowTextW(control(status), wide(problem.what()).c_str());
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
        }
        if (worker.joinable()) worker.join();
        busy = true;
        pending_join = !options.invite.empty();
        update_control.override_wait = false;
        update_control.cancelled = false;
        update_control.waiting = false;
        update_control.coexistence_watch = options.coexistence_watch;
        error = false;
        percent = -1;
        if (!setup) load_play_check();
        if (setup) EnableWindow(control(primary), FALSE);
        for (const auto id : {repair, channel, folder, browse, desktop, check_on_play}) {
            if (const auto item = control(id)) EnableWindow(item, FALSE);
        }
        SetWindowTextW(control(status), L"Checking for updates");
        SetTimer(hwnd, 1, 90, nullptr);
        worker = std::thread([this, update_options = options] {
            auto result = std::make_unique<Result>();
            try {
                result->restart = apply_release(update_options, [&](std::wstring text, int amount) {
                    auto update = std::make_unique<Update>(std::move(text), amount);
                    if (PostMessageW(hwnd, refresh, 0, LPARAM(update.get()))) update.release();
                }, &update_control, verification_key);
            } catch (const DevAccessDeniedError& problem) {
                result->dev_access_denied = true;
                result->error = wide(problem.what());
            } catch (const std::exception& problem) {
                result->error = wide(problem.what());
            }
            if (PostMessageW(hwnd, complete, 0, LPARAM(result.get()))) result.release();
        });
    }

    void show_waiting(bool value) {
        if (waiting == value) return;
        waiting = value;
        const auto action = control(setup ? primary : repair);
        SetWindowTextW(action, waiting ? L"Update now" : setup ? L"Install" : L"Repair");
        EnableWindow(action, waiting || !busy);
    }

    void done(Result& result) {
        worker.join();
        busy = false;
        if (closing) {
            DestroyWindow(hwnd);
            return;
        }
        show_waiting(false);
        KillTimer(hwnd, 1);
        if (result.error.empty()) {
            try {
                if (setup) finish_setup(options);
                if ((setup || result.restart) && options.capture.empty()) {
                    reopen = true;
                    DestroyWindow(hwnd);
                    return;
                }
            } catch (const std::exception& problem) {
                result.error = wide(problem.what());
            }
        }
        if (result.dev_access_denied) {
            options.dev_access.clear();
            options.channel = "live";
            SendMessageW(control(channel), CB_SETCURSEL, 0, 0);
            if (!setup) load_play_check();
        }
        if (!setup && !result.dev_access_denied && (pending_join || options.play)) {
            try {
                if (!options.invite.empty()) {
                    const auto problem = play_invite();
                    if (result.error.empty()) result.error = problem;
                } else if (result.error.empty() || playable) {
                    play(options);
                }
            } catch (const std::exception& problem) {
                if (result.error.empty()) result.error = wide(problem.what());
            }
        }
        pending_join = false;
        options.play = false;
        error = !result.error.empty();
        SetWindowTextW(control(status), result.error.c_str());
        for (const auto id : {repair, channel, folder, browse, desktop, check_on_play}) {
            if (const auto item = control(id)) EnableWindow(item, TRUE);
        }
        display();
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    void paint(HDC dc) const {
        RECT rect{};
        GetClientRect(hwnd, &rect);
        fill(dc, rect, theme::background);
        fill(dc, {0, 0, rect.right, px(3)}, theme::accent);
        SetBkMode(dc, TRANSPARENT);
        const auto label = [&](int x, int y, PCWSTR text, COLORREF color) {
            SetTextColor(dc, color);
            TextOutW(dc, px(x), px(y), text, lstrlenW(text));
        };
        // Mark centred on the channel box row (28 to 62), wordmark letters 24 px tall.
        const int word_right = draw_logo(dc, px(24), px(25), px(40), px(24), px(12));
        SelectObject(dc, body);
        if (setup) {
            TEXTMETRICW metrics{};
            GetTextMetricsW(dc, &metrics);
            SetTextColor(dc, theme::muted);
            // Baseline on the wordmark's bottom edge (25 + 8 + 24).
            TextOutW(dc, word_right + px(10), px(57) - metrics.tmAscent, L"Setup", 5);
        }
        if (setup) {
            label(24, 78, L"Install folder", theme::muted);
            fill(dc, {px(24), px(folder_top), px(386), px(folder_top + field_height)},
                 GetFocus() == control(folder) ? theme::accent_hover : theme::border);
            fill(dc, {px(25), px(folder_top + 1), px(385), px(folder_top + field_height - 1)},
                 theme::raised);
        } else {
            label(24, 102, L"Patch notes", theme::muted);
            fill(dc, {px(24), px(102 + label_to_panel), px(506), px(252)}, theme::panel);
        }
        if (busy && !waiting) {
            fill(dc, {px(24), px(316), px(506), px(320)}, theme::border);
            const int left = percent < 0 ? (GetTickCount64() / 8) % 385 : 0;
            const int width = percent < 0 ? 96 : 482 * std::clamp(percent, 0, 100) / 100;
            fill(dc, {px(24 + left), px(316), px(24 + left + width), px(320)}, theme::accent);
        }
        const auto message = waiting ? std::wstring(update_wait_message) :
            update_control.waiting_for_aimval ? std::wstring(aimval_wait_message) :
            !setup && update_control.shared_import ? std::wstring(import_wait_message) :
            value(control(status));
        if (!message.empty()) {
            RECT line{px(24), px(327), px(506), px(372)};
            SetTextColor(dc, error ? theme::accent_hover : theme::text);
            DrawTextW(dc, message.c_str(), -1, &line, DT_WORDBREAK | DT_NOPREFIX);
        }
    }

    void draw(const DRAWITEMSTRUCT& item) const {
        auto rect = item.rcItem;
        const auto dc = item.hDC;
        const bool focused = (item.itemState & ODS_FOCUS) != 0 &&
                             (item.itemState & ODS_NOFOCUSRECT) == 0;
        const bool disabled = !IsWindowEnabled(item.hwndItem);
        bool hovered = (item.itemState & ODS_HOTLIGHT) != 0;
        if (item.CtlType == ODT_BUTTON) {
            POINT cursor{};
            if (GetCursorPos(&cursor)) {
                ScreenToClient(item.hwndItem, &cursor);
                hovered = PtInRect(&rect, cursor) && WindowFromPoint([&] {
                    auto screen = cursor;
                    ClientToScreen(item.hwndItem, &screen);
                    return screen;
                }()) == item.hwndItem;
            }
        }
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        if (item.CtlID == discord_icon) {
            const auto color = disabled ? theme::panel :
                (pressed ? theme::border : hovered ? theme::hover : theme::raised);
            fill(dc, rect, focused ? theme::accent_hover : theme::border);
            InflateRect(&rect, -1, -1);
            fill(dc, rect, color);
            const int size = px(17);
            RECT glyph{rect.left + (rect.right - rect.left - size) / 2,
                       rect.top + (rect.bottom - rect.top - size) / 2,
                       rect.left + (rect.right - rect.left - size) / 2 + size,
                       rect.top + (rect.bottom - rect.top - size) / 2 + size};
            draw_discord(dc, glyph, disabled ? theme::muted : theme::text);
            return;
        }
        const bool accent = item.CtlID == primary && !disabled;
        const auto color = disabled ? theme::panel : accent ?
            (pressed ? theme::pressed : hovered ? theme::accent_hover : theme::accent) :
            (pressed ? theme::border : hovered ? theme::hover : theme::raised);
        const bool box = item.CtlID == desktop || item.CtlID == check_on_play;
        if (box) {
            fill(dc, rect, theme::background);
        } else {
            fill(dc, rect, focused ? theme::accent_hover : theme::border);
            InflateRect(&rect, -1, -1);
            fill(dc, rect, color);
        }
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, body);
        SetTextColor(dc, disabled ? theme::muted :
                     accent && !pressed ? theme::background : theme::text);
        std::wstring caption;
        if (item.CtlID == channel) {
            caption = item.itemID == 1 ? L"Dev" : L"Live";
        } else if (box) {
            // One checkbox style for both options: an 18 px square, red when checked.
            const bool checked = item.CtlID == desktop ? shortcut : play_check;
            caption = value(item.hwndItem);
            const int size = px(18);
            const int top = (rect.bottom - rect.top - size) / 2;
            RECT check{rect.left + px(1), rect.top + top, rect.left + px(1) + size, rect.top + top + size};
            if (focused) {
                RECT ring = check;
                InflateRect(&ring, px(2), px(2));
                fill_round(dc, ring, px(5), theme::accent_hover);
                InflateRect(&ring, -px(1), -px(1));
                fill_round(dc, ring, px(4), theme::background);
            }
            if (checked) {
                fill_round(dc, check, px(3), disabled ? theme::border :
                           pressed ? theme::pressed : hovered ? theme::accent_hover : theme::accent);
                Gdiplus::Graphics graphics(dc);
                graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                Gdiplus::Pen pen(gdi_color(disabled ? theme::muted : theme::background),
                                 static_cast<Gdiplus::REAL>(px(2)));
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                pen.SetLineJoin(Gdiplus::LineJoinRound);
                const auto x = static_cast<Gdiplus::REAL>(check.left);
                const auto y = static_cast<Gdiplus::REAL>(check.top);
                const auto s = static_cast<Gdiplus::REAL>(size) / 18;
                const Gdiplus::PointF tick[] = {{x + 4.5f * s, y + 9.5f * s},
                                                {x + 7.5f * s, y + 12.5f * s},
                                                {x + 13.5f * s, y + 5.5f * s}};
                graphics.DrawLines(&pen, tick, 3);
            } else {
                fill_round(dc, check, px(3), hovered && !disabled ? theme::dim : theme::border);
                InflateRect(&check, -px(1), -px(1));
                fill_round(dc, check, px(2), disabled ? theme::panel :
                           hovered ? theme::hover : theme::raised);
            }
            rect.left += px(1) + size;
        } else {
            caption = value(item.hwndItem);
        }
        rect.left += px(10);
        rect.right -= px(10);
        DrawTextW(dc, caption.c_str(), -1, &rect,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX |
                  (item.CtlID == channel || box ? DT_LEFT : DT_CENTER));
    }

    void draw_channel(HWND item, HDC dc) const {
        RECT rect{};
        GetClientRect(item, &rect);
        const bool enabled = IsWindowEnabled(item);
        POINT cursor{};
        GetCursorPos(&cursor);
        ScreenToClient(item, &cursor);
        const bool hover = PtInRect(&rect, cursor);
        const bool open = SendMessageW(item, CB_GETDROPPEDSTATE, 0, 0) != 0;
        fill(dc, rect, focus_visible(item) ? theme::accent_hover : theme::border);
        InflateRect(&rect, -1, -1);
        fill(dc, rect, !enabled ? theme::panel :
             open ? theme::border : hover ? theme::hover : theme::raised);
        const auto ink = enabled ? theme::text : theme::muted;
        SetTextColor(dc, ink);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, body);
        rect.left += px(12);
        const bool dev = SendMessageW(item, CB_GETCURSEL, 0, 0) == 1;
        DrawTextW(dc, dev ? L"Dev" : L"Live", -1, &rect, DT_SINGLELINE | DT_VCENTER);
        const auto pen = CreatePen(PS_SOLID, px(1), ink);
        const auto old = SelectObject(dc, pen);
        const auto x = rect.right - px(16);
        const auto y = (rect.top + rect.bottom) / 2;
        MoveToEx(dc, x - px(4), y - px(2), nullptr);
        LineTo(dc, x, y + px(2));
        LineTo(dc, x + px(5), y - px(3));
        SelectObject(dc, old);
        DeleteObject(pen);
    }

    void print_client(HDC dc) const {
        paint(dc);
        for (const auto item : controls) {
            if (!item || !IsWindowVisible(item)) continue;
            RECT rect{};
            GetWindowRect(item, &rect);
            MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&rect), 2);
            const auto saved = SaveDC(dc);
            IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
            OffsetViewportOrgEx(dc, rect.left, rect.top, nullptr);
            if (item == control(channel)) draw_channel(item, dc);
            else SendMessageW(item, WM_PRINT, WPARAM(dc), PRF_CLIENT | PRF_ERASEBKGND);
            RestoreDC(dc, saved);
        }
    }
};

LRESULT CALLBACK child(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR state) {
    auto& window = *reinterpret_cast<Window*>(state);
    if (hwnd == window.control(channel)) {
        if (msg == WM_PAINT) {
            PAINTSTRUCT paint{};
            window.draw_channel(hwnd, BeginPaint(hwnd, &paint));
            EndPaint(hwnd, &paint);
            return 0;
        }
        if (msg == WM_PRINTCLIENT) {
            window.draw_channel(hwnd, reinterpret_cast<HDC>(wp));
            return 0;
        }
        if (msg == WM_NCPAINT) return 0;
    }
    if (msg == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd};
        TrackMouseEvent(&tracking);
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (msg == WM_MOUSELEAVE) {
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        InvalidateRect(GetParent(hwnd), nullptr, FALSE);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK notes_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* window = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!window) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        window->paint_notes(hwnd, BeginPaint(hwnd, &paint));
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        window->paint_notes(hwnd, reinterpret_cast<HDC>(wp));
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SETTEXT: {
        const auto result = DefWindowProcW(hwnd, msg, wp, lp);
        window->notes_scroll = 0;
        InvalidateRect(hwnd, nullptr, FALSE);
        return result;
    }
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_MOUSEWHEEL:
        window->scroll_notes(hwnd, window->notes_scroll -
            GET_WHEEL_DELTA_WPARAM(wp) * window->px(54) / WHEEL_DELTA);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    case WM_KEYDOWN: {
        RECT client{};
        GetClientRect(hwnd, &client);
        const int page = std::max<int>(window->px(24), client.bottom - window->px(32));
        const int step = wp == VK_UP ? -window->px(24) : wp == VK_DOWN ? window->px(24) :
                         wp == VK_PRIOR ? -page : wp == VK_NEXT ? page :
                         wp == VK_HOME ? -(1 << 24) : wp == VK_END ? (1 << 24) : 0;
        if (step) window->scroll_notes(hwnd, window->notes_scroll + step);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        const auto bar = window->notes_bar(hwnd);
        if (!bar.max_scroll) return 0;
        const POINT at{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        // A generous hit strip: the whole right gap, not just the 4 px bar.
        if (at.x < bar.track.left - window->px(5)) return 0;
        if (at.y >= bar.thumb.top && at.y < bar.thumb.bottom) {
            window->notes_drag = at.y - bar.thumb.top;
            SetCapture(hwnd);
        } else {
            RECT client{};
            GetClientRect(hwnd, &client);
            const int page = client.bottom - window->px(32);
            window->scroll_notes(hwnd, window->notes_scroll + (at.y < bar.thumb.top ? -page : page));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd};
        TrackMouseEvent(&tracking);
        const auto bar = window->notes_bar(hwnd);
        const POINT at{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        if (window->notes_drag >= 0 && bar.max_scroll) {
            const int length = bar.track.bottom - bar.track.top;
            const int thumb = bar.thumb.bottom - bar.thumb.top;
            const int top = at.y - window->notes_drag - bar.track.top;
            window->scroll_notes(hwnd, length > thumb ?
                top * bar.max_scroll / (length - thumb) : 0);
            return 0;
        }
        const bool hot = bar.max_scroll && at.x >= bar.track.left - window->px(5) &&
                         at.y >= bar.thumb.top && at.y < bar.thumb.bottom;
        if (hot != window->notes_thumb_hot) {
            window->notes_thumb_hot = hot;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        window->notes_drag = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_MOUSELEAVE:
        window->notes_thumb_hot = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* window = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        window->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
    }
    auto* window = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!window) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == RegisterWindowMessageW(L"AimValLauncherRequest")) {
        window->receive_request();
        return 0;
    }
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        RECT rect{};
        GetClientRect(hwnd, &rect);
        const auto buffer = CreateCompatibleDC(dc);
        const auto bitmap = CreateCompatibleBitmap(dc, rect.right, rect.bottom);
        if (buffer && bitmap) {
            const auto old = SelectObject(buffer, bitmap);
            window->paint(buffer);
            BitBlt(dc, 0, 0, rect.right, rect.bottom, buffer, 0, 0, SRCCOPY);
            SelectObject(buffer, old);
        } else {
            window->paint(dc);
        }
        if (bitmap) DeleteObject(bitmap);
        if (buffer) DeleteDC(buffer);
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        window->paint(reinterpret_cast<HDC>(wp));
        return 0;
    case WM_PRINT:
        if ((lp & (PRF_CLIENT | PRF_NONCLIENT)) == PRF_CLIENT) {
            window->print_client(reinterpret_cast<HDC>(wp));
            return 0;
        }
        break;
    case WM_DRAWITEM:
        window->draw(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        const auto dc = reinterpret_cast<HDC>(wp);
        const auto item = reinterpret_cast<HWND>(lp);
        const bool edit = item == window->control(folder);
        SetBkColor(dc, edit ? theme::raised : theme::background);
        SetTextColor(dc, item == window->control(status) && window->error ?
                     theme::accent_hover : theme::text);
        return reinterpret_cast<LRESULT>(edit ? window->raised : window->background);
    }
    case WM_COMMAND:
        if (LOWORD(wp) == channel && HIWORD(wp) == CBN_SELCHANGE && !window->setup) {
            window->start(false);
        } else if (window->waiting && LOWORD(wp) == (window->setup ? primary : repair)) {
            window->update_control.override_wait = true;
            window->show_waiting(false);
        } else if (LOWORD(wp) == repair && !window->busy) {
            window->start(true);
        } else if (LOWORD(wp) == browse && window->setup && !window->busy) {
            window->choose_folder();
        } else if (LOWORD(wp) == desktop) {
            window->shortcut = !window->shortcut;
            InvalidateRect(window->control(desktop), nullptr, FALSE);
        } else if (LOWORD(wp) == discord_icon && HIWORD(wp) == BN_CLICKED) {
            ShellExecuteW(hwnd, L"open", discord_url, nullptr, nullptr, SW_SHOWNORMAL);
        } else if (LOWORD(wp) == check_on_play && HIWORD(wp) == BN_CLICKED && !window->busy) {
            const auto item = window->control(check_on_play);
            const auto checked = window->play_check = !window->play_check;
            InvalidateRect(item, nullptr, FALSE);
            const auto marker = window->play_marker();
            std::error_code failure;
            if (checked) std::filesystem::remove(marker, failure);
            else {
                std::ofstream output(marker);
                output.close();
                if (!output) failure = std::make_error_code(std::errc::io_error);
            }
            if (failure) {
                window->play_check = !checked;
                InvalidateRect(item, nullptr, FALSE);
                window->error = true;
                SetWindowTextW(window->control(status), L"Could not save the update setting.");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (LOWORD(wp) == primary) {
            if (window->setup) {
                if (!window->busy) window->start(false);
            } else if (!window->busy && window->play_check) {
                window->start(false, true);
            }
            else if (window->playable && !window->update_control.shared_import) {
                window->play_current();
            }
        }
        return 0;
    case WM_DPICHANGED: {
        window->dpi = HIWORD(wp);
        const auto rect = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left,
                     rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
        window->layout();
        return 0;
    }
    case refresh: {
        const std::unique_ptr<Update> update(reinterpret_cast<Update*>(lp));
        window->percent = update->percent;
        SetWindowTextW(window->control(status), update->text.c_str());
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case complete: {
        const std::unique_ptr<Result> result(reinterpret_cast<Result*>(lp));
        window->done(*result);
        return 0;
    }
    case WM_TIMER:
        window->show_waiting(window->update_control.waiting && !window->update_control.override_wait);
        if (!window->setup) window->enable_play();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_CLOSE:
        if (window->busy) {
            window->closing = true;
            window->update_control.cancelled = true;
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

BOOL CALLBACK secondary(HMONITOR monitor, HDC, LPRECT, LPARAM output) {
    MONITORINFO info{sizeof(MONITORINFO)};
    GetMonitorInfoW(monitor, &info);
    if ((info.dwFlags & MONITORINFOF_PRIMARY) == 0) {
        *reinterpret_cast<RECT*>(output) = info.rcWork;
        return FALSE;
    }
    return TRUE;
}
}

bool run_window(Options& options, bool setup, std::string_view verification_key) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // GDI+ draws the logo, checkboxes and scrollbar with anti-aliasing.
    struct GdiPlus {
        ULONG_PTR token{};
        GdiPlus() {
            const Gdiplus::GdiplusStartupInput input;
            Gdiplus::GdiplusStartup(&token, &input, nullptr);
        }
        ~GdiPlus() { if (token) Gdiplus::GdiplusShutdown(token); }
    } gdiplus;
    Window window{std::move(options), setup, verification_key};
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW notes_style{};
    if (!GetClassInfoW(instance, notes_class, &notes_style)) {
        notes_style.hInstance = instance;
        notes_style.lpszClassName = notes_class;
        notes_style.lpfnWndProc = notes_proc;
        notes_style.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&notes_style)) {
            throw std::runtime_error("Could not register the patch notes view.");
        }
    }
    WNDCLASSW style{};
    style.hInstance = instance;
    style.lpszClassName = setup ? L"AimValDistributionSetup" : L"AimValDistribution";
    style.lpfnWndProc = dispatch;
    style.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&style)) throw std::runtime_error("Could not register the AimVal window.");
    RECT area{};
    const bool hidden = window.options.test && window.options.capture == L"hidden";
    if (window.options.test && !hidden) {
        EnumDisplayMonitors(nullptr, nullptr, secondary, reinterpret_cast<LPARAM>(&area));
        if (IsRectEmpty(&area)) throw std::runtime_error("Secondary display is unavailable.");
    }
    constexpr DWORD flags = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
                            WS_CLIPCHILDREN;
    const auto hwnd = CreateWindowExW(window.options.test ? WS_EX_NOACTIVATE : 0,
        style.lpszClassName, setup ? L"AimVal Setup" : L"AimVal", flags,
        window.options.test ? area.left + 36 : CW_USEDEFAULT,
        window.options.test ? area.top + 36 : CW_USEDEFAULT, 560, 405,
        nullptr, nullptr, instance, &window);
    if (!hwnd) throw std::runtime_error("Could not open the AimVal window.");
    for (const bool tiny : {true, false}) {
        const int cx = GetSystemMetricsForDpi(tiny ? SM_CXSMICON : SM_CXICON, GetDpiForWindow(hwnd));
        const auto icon = LoadImageW(instance, L"IDI_AIMVAL", IMAGE_ICON, cx, cx, LR_DEFAULTCOLOR);
        if (icon) SendMessageW(hwnd, WM_SETICON, tiny ? ICON_SMALL : ICON_BIG, reinterpret_cast<LPARAM>(icon));
    }
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    window.dpi = GetDpiForWindow(hwnd);
    RECT size{0, 0, window.px(530), window.px(378)};
    AdjustWindowRectExForDpi(&size, flags, FALSE, 0, window.dpi);
    SetWindowPos(hwnd, nullptr, 0, 0, size.right - size.left, size.bottom - size.top,
                 SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    window.init();
    for (const auto item : window.controls) {
        if (item) SetWindowSubclass(item, child, 1, reinterpret_cast<DWORD_PTR>(&window));
    }
    if (!hidden) ShowWindow(hwnd, window.options.test ? SW_SHOWNOACTIVATE : SW_SHOW);
    // A notes-only protocol launch shows saved notes and must not check for, install or
    // restart an update. Channel changes and Repair still call start() explicitly.
    const bool notes_only = notes_only_launch(window.options, setup);
    if (!notes_only &&
        ((!setup && window.options.capture != L"idle") ||
         (setup && !window.options.capture.empty() && window.options.capture != L"idle"))) {
        window.start(false, window.options.play);
    }
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (window.reopen) options = std::move(window.options);
    return window.reopen;
}
}
