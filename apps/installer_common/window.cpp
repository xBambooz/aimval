#include "distribution.hpp"
#include "discord_login.hpp"
#include "notes_history.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <objidl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include "channel_style.hpp"
#include "diagnostics.hpp"
#include "progress_display.hpp"
#include "theme.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
// gdiplus.h calls unqualified min and max, which NOMINMAX removes.
namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>
#include <fstream>
#include <future>
#include <nlohmann/json.hpp>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace av::installer {
namespace {
constexpr UINT refresh = WM_APP + 1;
constexpr UINT complete = WM_APP + 2;
constexpr UINT_PTR update_tick = 1;
constexpr UINT_PTR copy_feedback = 2;
constexpr UINT_PTR progress_frame = 3;
constexpr UINT_PTR account_tick = 4;
constexpr UINT_PTR play_after_compression = 5;
constexpr UINT_PTR glide_frame = 6;

bool motion_enabled() {
    BOOL enabled = FALSE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return enabled != FALSE;
}

const theme::LauncherPalette& launcher_palette() {
    std::string name;
    if (const auto* appdata = _wgetenv(L"APPDATA"); appdata && *appdata) {
        std::ifstream input(std::filesystem::path(appdata) / L"AimVal/settings.ui.json");
        if (input) {
            const auto prefs = nlohmann::json::parse(input, nullptr, false);
            if (const auto it = prefs.find("theme"); it != prefs.end() && it->is_string()) {
                name = it->get<std::string>();
            }
        }
    }
    if (name == "System") {
        DWORD light{}, size = sizeof light;
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
        name = light ? "Light" : "AimVal Red";
    }
    for (const auto& palette : theme::launcher_palettes) {
        if (palette.name == name) return palette;
    }
    return theme::launcher_palettes[0];
}

struct LauncherFonts {
    HANDLE fonts[2]{};
    LauncherFonts() {
        const auto module = GetModuleHandleW(nullptr);
        for (int i = 0; i < 2; ++i) {
            const auto resource = FindResourceW(module, MAKEINTRESOURCEW(201 + i), RT_RCDATA);
            if (const auto bytes = LoadResource(module, resource)) {
                DWORD count = 0;
                fonts[i] = AddFontMemResourceEx(LockResource(bytes), SizeofResource(module, resource),
                                               nullptr, &count);
            }
        }
    }
    ~LauncherFonts() {
        for (const auto font : fonts) if (font) RemoveFontMemResourceEx(font);
    }
};
enum Id { channel = 101, primary, repair, folder, browse, desktop, notes, status = 109, check_on_play,
          discord_icon = 111, dev_hide, dev_cancel, dev_continue, copy_logs, account_button };
constexpr wchar_t discord_url[] = L"https://discord.bambooz.dev";
constexpr wchar_t notes_class[] = L"AimValNotes";
constexpr wchar_t update_ready_text[] = L"Update installed. AimVal is ready to play.";
constexpr wchar_t dev_warning_text[] =
    L"Dev is the latest development build. Expect bugs, crashes and unfinished features.";

struct EditCommand {
    PCWSTR label;
    UINT message;
};

constexpr EditCommand folder_commands[]{
    {L"Undo", EM_UNDO}, {L"Cut", WM_CUT}, {L"Copy", WM_COPY},
    {L"Paste", WM_PASTE}, {L"Delete", WM_CLEAR}, {L"Select all", EM_SETSEL},
};

struct Result {
    std::wstring error;
    bool restart{};
    bool dev_denied{};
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
// Discord mark from discord.svg (Simple Icons, 24 unit box, art spans y 2.86 to 21.14),
// flattened to polygons. The eyes are holes under alternate fill.
const Gdiplus::PointF discord_body[] = {
        {20.32f, 4.37f}, {19.89f, 4.18f}, {19.46f, 4.0f}, {19.03f, 3.83f}, {18.59f, 3.67f}, {18.15f, 3.52f},
        {17.7f, 3.39f}, {17.25f, 3.26f}, {16.8f, 3.14f}, {16.35f, 3.04f}, {15.89f, 2.94f}, {15.43f, 2.85f},
        {15.14f, 3.3f}, {14.93f, 3.73f}, {14.75f, 4.14f}, {14.28f, 4.08f}, {13.82f, 4.03f}, {13.36f, 3.99f},
        {12.9f, 3.96f}, {12.45f, 3.94f}, {11.99f, 3.93f}, {11.53f, 3.94f}, {11.07f, 3.96f}, {10.62f, 3.99f},
        {10.16f, 4.03f}, {9.71f, 4.08f}, {9.26f, 4.14f}, {9.07f, 3.73f}, {8.86f, 3.3f}, {8.64f, 2.89f},
        {8.1f, 2.94f}, {7.65f, 3.03f}, {7.19f, 3.14f}, {6.74f, 3.26f}, {6.29f, 3.39f}, {5.85f, 3.52f},
        {5.41f, 3.67f}, {4.97f, 3.83f}, {4.53f, 4.0f}, {4.1f, 4.18f}, {3.68f, 4.37f}, {3.35f, 4.85f},
        {3.07f, 5.3f}, {2.8f, 5.74f}, {2.55f, 6.19f}, {2.31f, 6.64f}, {2.08f, 7.08f}, {1.87f, 7.53f},
        {1.67f, 7.97f}, {1.48f, 8.42f}, {1.31f, 8.86f}, {1.14f, 9.31f}, {0.99f, 9.75f}, {0.85f, 10.19f},
        {0.72f, 10.63f}, {0.6f, 11.07f}, {0.5f, 11.51f}, {0.4f, 11.95f}, {0.32f, 12.39f}, {0.24f, 12.83f},
        {0.18f, 13.27f}, {0.12f, 13.7f}, {0.08f, 14.14f}, {0.05f, 14.58f}, {0.02f, 15.02f}, {0.01f, 15.45f},
        {0.0f, 15.89f}, {0.0f, 16.32f}, {0.01f, 16.76f}, {0.03f, 17.19f}, {0.06f, 17.62f}, {0.1f, 18.06f},
        {0.54f, 18.41f}, {0.95f, 18.69f}, {1.35f, 18.95f}, {1.76f, 19.2f}, {2.16f, 19.43f}, {2.56f, 19.66f},
        {2.97f, 19.87f}, {3.36f, 20.06f}, {3.76f, 20.25f}, {4.16f, 20.42f}, {4.55f, 20.59f}, {4.95f, 20.74f},
        {5.34f, 20.88f}, {5.73f, 21.02f}, {6.12f, 21.14f}, {6.48f, 20.73f}, {6.74f, 20.34f}, {6.98f, 19.94f},
        {7.21f, 19.54f}, {7.43f, 19.12f}, {7.0f, 18.86f}, {6.62f, 18.69f}, {6.25f, 18.51f}, {5.88f, 18.32f},
        {5.52f, 18.12f}, {5.51f, 18.0f}, {5.88f, 17.7f}, {6.4f, 17.89f}, {6.84f, 18.06f}, {7.28f, 18.23f},
        {7.73f, 18.37f}, {8.17f, 18.51f}, {8.62f, 18.62f}, {9.07f, 18.73f}, {9.52f, 18.82f}, {9.97f, 18.89f},
        {10.42f, 18.95f}, {10.88f, 18.99f}, {11.33f, 19.02f}, {11.78f, 19.04f}, {12.24f, 19.04f}, {12.69f, 19.02f},
        {13.14f, 18.99f}, {13.59f, 18.95f}, {14.04f, 18.89f}, {14.49f, 18.82f}, {14.94f, 18.73f}, {15.39f, 18.62f},
        {15.83f, 18.51f}, {16.28f, 18.37f}, {16.72f, 18.23f}, {17.15f, 18.06f}, {17.59f, 17.89f}, {18.02f, 17.69f},
        {18.47f, 18.0f}, {18.47f, 18.12f}, {18.11f, 18.33f}, {17.74f, 18.52f}, {17.36f, 18.7f}, {16.98f, 18.86f},
        {16.59f, 19.01f}, {16.78f, 19.54f}, {17.01f, 19.94f}, {17.26f, 20.34f}, {17.51f, 20.73f}, {17.78f, 21.11f},
        {18.26f, 21.02f}, {18.65f, 20.88f}, {19.04f, 20.74f}, {19.44f, 20.59f}, {19.83f, 20.42f}, {20.23f, 20.25f},
        {20.63f, 20.06f}, {21.03f, 19.87f}, {21.43f, 19.66f}, {21.83f, 19.43f}, {22.24f, 19.2f}, {22.64f, 18.95f},
        {23.05f, 18.69f}, {23.46f, 18.41f}, {23.87f, 18.11f}, {23.94f, 17.56f}, {23.97f, 17.07f}, {23.99f, 16.57f},
        {24.0f, 16.09f}, {24.0f, 15.61f}, {23.98f, 15.13f}, {23.96f, 14.65f}, {23.92f, 14.18f}, {23.88f, 13.72f},
        {23.82f, 13.26f}, {23.76f, 12.8f}, {23.68f, 12.34f}, {23.59f, 11.89f}, {23.49f, 11.45f}, {23.38f, 11.0f},
        {23.27f, 10.56f}, {23.14f, 10.13f}, {23.0f, 9.7f}, {22.85f, 9.27f}, {22.69f, 8.84f}, {22.53f, 8.42f},
        {22.35f, 8.0f}, {22.16f, 7.59f}, {21.97f, 7.18f}, {21.76f, 6.77f}, {21.55f, 6.37f}, {21.33f, 5.97f},
        {21.1f, 5.57f}, {20.86f, 5.18f}, {20.61f, 4.79f}, {20.35f, 4.4f},
};
const Gdiplus::PointF discord_left_eye[] = {
        {8.02f, 15.33f}, {7.63f, 15.29f}, {7.27f, 15.18f}, {6.94f, 15.0f}, {6.63f, 14.76f}, {6.37f, 14.47f},
        {6.16f, 14.13f}, {6.0f, 13.76f}, {5.9f, 13.35f}, {5.86f, 12.91f}, {5.9f, 12.48f}, {6.0f, 12.07f},
        {6.16f, 11.69f}, {6.37f, 11.35f}, {6.63f, 11.06f}, {6.93f, 10.82f}, {7.26f, 10.64f}, {7.63f, 10.53f},
        {8.02f, 10.49f}, {8.41f, 10.53f}, {8.78f, 10.65f}, {9.12f, 10.83f}, {9.42f, 11.07f}, {9.68f, 11.36f},
        {9.9f, 11.7f}, {10.05f, 12.07f}, {10.15f, 12.48f}, {10.18f, 12.91f}, {10.14f, 13.35f}, {10.04f, 13.76f},
        {9.88f, 14.13f}, {9.67f, 14.47f}, {9.41f, 14.76f}, {9.11f, 15.0f}, {8.78f, 15.18f}, {8.41f, 15.29f},
        {8.02f, 15.33f},
};
const Gdiplus::PointF discord_right_eye[] = {
        {15.99f, 15.33f}, {15.61f, 15.29f}, {15.25f, 15.18f}, {14.91f, 15.0f}, {14.61f, 14.76f}, {14.35f, 14.47f},
        {14.13f, 14.13f}, {13.97f, 13.76f}, {13.87f, 13.35f}, {13.84f, 12.91f}, {13.87f, 12.48f}, {13.97f, 12.07f},
        {14.13f, 11.69f}, {14.34f, 11.35f}, {14.6f, 11.06f}, {14.9f, 10.82f}, {15.24f, 10.64f}, {15.6f, 10.53f},
        {15.99f, 10.49f}, {16.39f, 10.53f}, {16.76f, 10.65f}, {17.1f, 10.83f}, {17.4f, 11.07f}, {17.66f, 11.36f},
        {17.87f, 11.7f}, {18.03f, 12.07f}, {18.12f, 12.48f}, {18.15f, 12.91f}, {18.12f, 13.35f}, {18.02f, 13.76f},
        {17.86f, 14.13f}, {17.65f, 14.47f}, {17.39f, 14.76f}, {17.09f, 15.0f}, {16.76f, 15.18f}, {16.39f, 15.29f},
        {15.99f, 15.33f},
};

void draw_discord(HDC dc, const RECT& box, COLORREF color) {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::GraphicsPath path(Gdiplus::FillModeAlternate);
    path.AddPolygon(discord_body, static_cast<INT>(std::size(discord_body)));
    path.AddPolygon(discord_left_eye, static_cast<INT>(std::size(discord_left_eye)));
    path.AddPolygon(discord_right_eye, static_cast<INT>(std::size(discord_right_eye)));
    const auto scale = static_cast<Gdiplus::REAL>(std::min(box.right - box.left, box.bottom - box.top)) / 24.0f;
    Gdiplus::Matrix place;
    place.Translate(static_cast<Gdiplus::REAL>(box.left + box.right) / 2.0f,
                    static_cast<Gdiplus::REAL>(box.top + box.bottom) / 2.0f);
    place.Scale(scale, scale);
    place.Translate(-12.0f, -12.0f);
    path.Transform(&place);
    const Gdiplus::SolidBrush brush(gdi_color(color));
    graphics.FillPath(&brush, &path);
}

// Draws the red reticle with white V mark at (x, y), size px square, then the white wordmark
// beside it with letters letter px tall. Returns the right edge of the wordmark.
int draw_logo(HDC dc, int x, int y, int size, int letter, int gap,
              const theme::LauncherPalette& palette) {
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
        const Gdiplus::SolidBrush red(gdi_color(palette.accent));
        const Gdiplus::SolidBrush white(Gdiplus::Color::White);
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
    float left = 1e9f;
    for (const auto& points : letters) {
        for (const auto& point : points) {
            left = std::min(left, point.X - slant * point.Y);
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
    const Gdiplus::SolidBrush white(gdi_color(palette.text));
    graphics.FillPath(&white, &word);
    Gdiplus::RectF bounds;
    word.GetBounds(&bounds);
    return static_cast<int>(std::ceil(bounds.GetRight()));
}

// Focus rings follow the keyboard: Windows hides them after mouse input until Tab is used.
bool focus_visible(HWND item) {
    return GetFocus() == item &&
           (SendMessageW(item, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) == 0;
}

LRESULT CALLBACK child(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK channel_popup(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

struct Window {
    Options options;
    bool setup;
    std::string_view verification_key;
    std::wstring_view startup_error;
    bool dev_available;
    std::optional<DiscordLogin> account;
    std::future<bool> checking_access;
    struct DevSelection { bool fix; bool play_after; };
    std::optional<DevSelection> selecting_dev;
    bool checking_selection{};
    ULONGLONG checked_access_at{};
    HWND hwnd{};
    HWND controls[account_button - channel + 1]{};
    HWND hovered_control{};
    HWND channel_list{};
    int channel_hot_row{-1};
    int channel_selection{};
    bool channel_open{};
    bool channel_pressed{};
    bool folder_pressed{};
    const theme::LauncherPalette& palette{launcher_palette()};
    HFONT body{}, heading{};
    HBRUSH panel{CreateSolidBrush(palette.panel)};
    HBRUSH button{CreateSolidBrush(palette.button)};
    HBRUSH hover{CreateSolidBrush(palette.hover)};
    HBRUSH pressed{CreateSolidBrush(palette.border)};
    HBRUSH background{CreateSolidBrush(palette.background)};
    UINT dpi{96};
    ProgressDisplay progress;
    bool animate = motion_enabled();
    bool waiting_for_aimval{};
    bool busy{};
    bool waiting{};
    bool closing{};
    bool playable{};
    bool reopen{};
    UpdateControl update_control;
    bool error{};
    bool remove_confirmed{};
    std::wstring last_error;
    // The notes give way to the status area only while there is something to show in it.
    Glide status_reveal;
    bool status_ready{};
    bool status_open{};
    std::wstring shown_status;
    bool shown_error{};
    bool shown_bar{};
    std::chrono::steady_clock::time_point glide_time;
    bool pending_join{};
    bool shortcut{true};
    bool play_check{true};
    HFONT strong{};
    // Patch notes view: scroll offset in pixels and scrollbar thumb interaction.
    int notes_scroll{};
    Glide notes_glide;
    int notes_drag{-1};
    bool notes_thumb_hot{};
    static constexpr std::size_t notes_page = 2;
    std::vector<NotesVersion> notes_history;
    std::vector<std::string> remaining_notes;
    std::wstring notes_text;
    std::string installed_version;
    std::thread worker;
    std::atomic<bool> saving_pack_space{};
    std::jthread pack_worker;
    // The Dev warning replaces the notes panel and bottom row until the player answers.
    bool dev_warning{};
    bool leaving_hidden_dev{};
    bool dev_hide_checked{};
    bool dev_confirmed{};
    bool pending_fix{};
    bool pending_play{};
    std::string pending_channel;

    ~Window() {
        if (worker.joinable()) worker.join();
        if (body) DeleteObject(body);
        if (heading) DeleteObject(heading);
        if (strong) DeleteObject(strong);
        DeleteObject(panel);
        DeleteObject(button);
        DeleteObject(hover);
        DeleteObject(pressed);
        DeleteObject(background);
    }

    HWND control(Id id) const { return controls[id - channel]; }
    int px(int number) const { return MulDiv(number, dpi, 96); }
    static constexpr int field_height = theme::launcher_control;
    static constexpr int folder_top = 121;
    static constexpr int footer_top = 329;
    static constexpr int notes_pad = 10;

    void add(Id id, PCWSTR kind, PCWSTR caption, DWORD style) {
        controls[id - channel] = CreateWindowExW(0, kind, caption, WS_CHILD | WS_VISIBLE | style,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
    }

    void place(Id id, int x, int y, int width, int height) const {
        MoveWindow(control(id), px(x), px(y), px(width), px(height), TRUE);
    }

    void tile(HDC dc, RECT box, COLORREF color, bool focused = false) const {
        const int radius = px(theme::launcher_radius);
        if (focused) {
            fill_round(dc, box, radius, palette.active_text);
            InflateRect(&box, -px(2), -px(2));
            fill_round(dc, box, radius - px(2), palette.background);
            InflateRect(&box, -px(1), -px(1));
        }
        fill_round(dc, box, radius - (focused ? px(3) : 0), color);
    }

    // The launcher is taller than Setup so more patch notes fit.
    int extra_height() const { return setup ? 0 : 56; }
    int footer_y() const { return footer_top + extra_height(); }
    // How far the divider sits below its open position, in pixels.
    int status_drop() const {
        return setup ? 0 : static_cast<int>(std::lround(px(57) * (1 - status_reveal.value)));
    }

    void place_notes() const {
        // Without an immediate repaint, step_glides can draw the window first and leave no stale strip.
        MoveWindow(control(notes), px(24 - notes_pad), px(117), px(482 + 2 * notes_pad),
                   px(133 + extra_height()) + status_drop(), FALSE);
        InvalidateRect(control(notes), nullptr, FALSE);
    }

    void start_glide() {
        glide_time = std::chrono::steady_clock::now();
        SetTimer(hwnd, glide_frame, 16, nullptr);
    }

    void show_reveal() {
        if (control(notes)) place_notes();
        const RECT area{0, px(250), px(530), px(footer_y())};
        InvalidateRect(hwnd, &area, FALSE);
    }

    bool bar_active() const { return busy && !waiting && !waiting_for_aimval; }

    void sync_status() {
        if (setup) return;
        auto message = current_status();
        const bool open = bar_active() || !message.empty();
        if (open) {
            // Closing keeps the last content, so the notes cover it instead of it blinking out.
            shown_status = std::move(message);
            shown_error = error;
            shown_bar = bar_active();
        }
        if (status_ready && open == status_open) return;
        status_open = open;
        if (std::exchange(status_ready, true) && animate) {
            const bool running = status_reveal.moving() || notes_glide.moving();
            status_reveal.target = open;
            if (!running) start_glide();
        } else {
            status_reveal.set(open);
            show_reveal();
        }
    }

    void step_glides() {
        const auto now = std::chrono::steady_clock::now();
        const double seconds = std::min(std::chrono::duration<double>(now - glide_time).count(), .05);
        glide_time = now;
        if (status_reveal.moving()) {
            if (animate) status_reveal.step(seconds, .35, .004);
            else status_reveal.set(status_reveal.target);
            show_reveal();
        }
        if (notes_glide.moving()) {
            if (animate) notes_glide.step(seconds, .25, .5);
            else notes_glide.set(notes_glide.target);
            notes_scroll = static_cast<int>(std::lround(notes_glide.value));
            InvalidateRect(control(notes), nullptr, FALSE);
        }
        if (!status_reveal.moving() && !notes_glide.moving()) KillTimer(hwnd, glide_frame);
        UpdateWindow(hwnd);
        if (control(notes)) UpdateWindow(control(notes));
    }

    bool channel_picker() const {
        return dev_available || (!setup && options.channel == "dev");
    }

    LauncherHeaderLayout header_layout() const {
        const bool player = !setup && !options.uninstall && startup_error.empty();
        return launcher_header_layout(channel_picker(), player, player && !installed_version.empty());
    }

    void layout_header_actions() const {
        const auto header = header_layout();
        place(copy_logs, header.logs_left, header.logs_top, 96, field_height);
        place(account_button, header.account_left, header.account_top, header.account_width, field_height);
    }

    void layout() {
        const auto previous_body = body;
        const auto previous_heading = heading;
        body = CreateFontW(-px(theme::launcher_body), 0, 0, 0, FW_NORMAL, 0, 0, 0,
                           DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, theme::launcher_face);
        heading = CreateFontW(-px(theme::launcher_heading), 0, 0, 0, FW_BOLD, 0, 0, 0,
                              DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, theme::launcher_face);
        const auto previous_strong = strong;
        strong = CreateFontW(-px(theme::launcher_body), 0, 0, 0, FW_BOLD, 0, 0, 0,
                             DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, theme::launcher_face);
        for (const auto item : controls) if (item) SendMessageW(item, WM_SETFONT, WPARAM(body), 1);
        if (previous_body) DeleteObject(previous_body);
        if (previous_heading) DeleteObject(previous_heading);
        if (previous_strong) DeleteObject(previous_strong);
        if (const auto combo = control(channel); combo && channel_picker()) {
            SendMessageW(combo, CB_SETITEMHEIGHT, -1, px(30));
            SendMessageW(combo, CB_SETITEMHEIGHT, 0, px(44));
            place(channel, 410, 20, 96, 144);
            size_launcher_combo(combo, px(field_height));
        }
        const auto header = header_layout();
        layout_header_actions();
        if (!startup_error.empty()) {
            place(dev_cancel, 374, footer_y(), 132, field_height);
            return;
        }
        if (options.uninstall_complete) {
            place(dev_cancel, 374, footer_y(), 132, field_height);
            return;
        }
        if (!options.uninstall && setup) {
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
            place(desktop, 24, 169, 180, field_height);
            place(primary, 374, footer_y(), 132, field_height);
        } else if (!options.uninstall) {
            place_notes();
            place(check_on_play, 24, footer_y(), 218, field_height);
            place(repair, 254, footer_y(), 108, field_height);
            place(primary, 374, footer_y(), 132, field_height);
            place(discord_icon, header.discord_left, 20, field_height, field_height);
        }
        place(dev_hide, 24, footer_y(), 218, field_height);
        place(dev_cancel, 254, footer_y(), 108, field_height);
        place(dev_continue, 374, footer_y(), 132, field_height);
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

    COLORREF folder_color() const {
        if (!IsWindowEnabled(control(folder))) return palette.panel;
        if (folder_pressed) return palette.border;
        return hovered_control == control(folder) ? palette.hover : palette.button;
    }

    HBRUSH folder_brush() const {
        const auto edit = control(folder);
        if (!IsWindowEnabled(edit)) return panel;
        if (folder_pressed) return pressed;
        return hovered_control == edit ? hover : button;
    }

    void invalidate_folder() const {
        const RECT tile{px(24), px(folder_top), px(386), px(folder_top + field_height)};
        InvalidateRect(hwnd, &tile, FALSE);
        InvalidateRect(control(folder), nullptr, FALSE);
    }

    void folder_menu(HWND edit, LPARAM point) const {
        if (!IsWindowEnabled(edit)) return;
        POINT anchor{GET_X_LPARAM(point), GET_Y_LPARAM(point)};
        if (point == -1) {
            RECT bounds{};
            GetWindowRect(edit, &bounds);
            anchor = {bounds.left, bounds.bottom};
        }
        DWORD start{}, end{};
        SendMessageW(edit, EM_GETSEL, WPARAM(&start), LPARAM(&end));
        const bool selected = start != end;
        const bool enabled[]{SendMessageW(edit, EM_CANUNDO, 0, 0) != FALSE,
            selected, selected, IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE,
            selected, GetWindowTextLengthW(edit) > 0};
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        MENUINFO panel_fill{sizeof(panel_fill), MIM_BACKGROUND};
        panel_fill.hbrBack = panel;
        SetMenuInfo(menu, &panel_fill);
        for (UINT i = 0; i < std::size(folder_commands); ++i) {
            MENUITEMINFOW item{sizeof(item), MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_STRING};
            item.fType = MFT_OWNERDRAW;
            item.fState = enabled[i] ? MFS_ENABLED : MFS_DISABLED;
            item.wID = i + 1;
            item.dwTypeData = const_cast<PWSTR>(folder_commands[i].label);
            InsertMenuItemW(menu, i, TRUE, &item);
        }
        const auto id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                       anchor.x, anchor.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (id == std::size(folder_commands)) SendMessageW(edit, EM_SETSEL, 0, -1);
        else if (id > 0 && id < std::size(folder_commands)) {
            SendMessageW(edit, folder_commands[id - 1].message, 0, 0);
        }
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
        Installed state;
        try {
            state = installed(options);
        } catch (const std::exception& problem) {
            show_error(wide(problem.what()));
        }
        if (installed_version != state.version) {
            installed_version = state.version;
            layout_header_actions();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (!setup) {
            load_play_check();
            auto shown = state.version;
            if (options.notes_requested && !options.updates.empty()) shown = options.updates;
            auto primary = saved_notes(options, options.notes_requested ? options.updates : shown);
            notes_history.clear();
            if (!shown.empty() && primary.empty() && options.notes_requested &&
                !options.updates.empty()) {
                primary = "No patch notes are saved for version " + shown + ".";
            }
            if (!shown.empty() && !primary.empty()) notes_history.push_back({shown, primary});
            remaining_notes = pending_notes(options.root / L"notes", shown);
            notes_scroll = 0;
            notes_glide.set(0);
            load_more_notes(control(notes), notes_page);
        }
        playable = !state.slot.empty() && state.channel == options.channel;
        if (setup) EnableWindow(control(primary), !busy || waiting);
        else enable_play();
    }

    void enable_play() const {
        EnableWindow(control(primary), playable && !waiting_for_aimval &&
                     !(busy && update_control.shared_import));
    }

    void show_error(std::wstring problem, bool use_install_log = true) {
        last_error = std::move(problem);
        auto log_options = options;
        if (!use_install_log) log_options.root.clear();
        setup_log(log_options, "Error: " + utf8(last_error));
        auto message = player_error(last_error);
        if (!setup && playable && last_error != wide(dev_access_unavailable_message) &&
            !last_error.starts_with(L"Installed release signature") &&
            !last_error.starts_with(L"Installed game integrity check failed"))
            message += L"\nPlay opens your installed version.";
        error = true;
        SetWindowTextW(control(status), message.c_str());
        SetWindowTextW(control(setup ? primary : repair), L"Retry");
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void lose_dev_access() {
        dev_available = false;
        options.channel = "live";
        if (dev_warning) show_dev_warning(false);
        SendMessageW(control(channel), CB_SHOWDROPDOWN, FALSE, 0);
        channel_open = false;
        channel_pressed = false;
        channel_hot_row = -1;
        update_channel_picker();
        display();
    }

    void init_channel() {
        if (!control(channel)) {
            add(channel, L"COMBOBOX", L"Channel",
                WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS);
            add(dev_hide, L"BUTTON", L"Don't show again", WS_TABSTOP | BS_OWNERDRAW);
            add(dev_cancel, L"BUTTON", L"Cancel", WS_TABSTOP | BS_OWNERDRAW);
            add(dev_continue, L"BUTTON", L"Continue", WS_TABSTOP | BS_OWNERDRAW);
            for (const auto id : {dev_hide, dev_cancel, dev_continue}) ShowWindow(control(id), SW_HIDE);
            for (const auto id : {channel, dev_hide, dev_cancel, dev_continue})
                SetWindowSubclass(control(id), child, 1, reinterpret_cast<DWORD_PTR>(this));
            COMBOBOXINFO info{sizeof(info)};
            if (GetComboBoxInfo(control(channel), &info) && info.hwndList) {
                channel_list = info.hwndList;
                SetWindowSubclass(channel_list, channel_popup, 1, reinterpret_cast<DWORD_PTR>(this));
                SetWindowPos(channel_list, nullptr, 0, 0, 0, 0,
                             SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        SendMessageW(control(channel), CB_RESETCONTENT, 0, 0);
        SendMessageW(control(channel), CB_ADDSTRING, 0, LPARAM(L"Live"));
        if (dev_available) SendMessageW(control(channel), CB_ADDSTRING, 0, LPARAM(L"Dev"));
        SendMessageW(control(channel), CB_SETCURSEL, options.channel == "dev" ? (dev_available ? 1 : -1) : 0, 0);
        EnableWindow(control(channel), !busy);
        ShowWindow(control(channel), SW_SHOW);
    }

    void update_channel_picker() {
        if (channel_picker()) init_channel();
        else ShowWindow(control(channel), SW_HIDE);
        layout();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void start_visibility_check() {
        if (checking_access.valid()) return;
        checking_selection = selecting_dev.has_value();
        checked_access_at = GetTickCount64();
        try {
            checking_access = std::async(std::launch::async, [] { return !verified_dev_session(true).empty(); });
            SetTimer(hwnd, account_tick, 100, nullptr);
        } catch (const std::system_error&) {
            selecting_dev.reset();
            dev_available = false;
            update_channel_picker();
        }
    }

    void refresh_dev_visibility(bool force = false) {
        if (!account || !account->signed_in() || dev_warning ||
            (!force && checked_access_at && GetTickCount64() - checked_access_at < 3000)) return;
        start_visibility_check();
    }

    void refresh_account_button() {
        if (!account) return;
        const auto button = control(account_button);
        const auto caption = account->signing_in() ? L"Cancel sign-in" :
            account->signed_in() ? L"Sign out" : L"Sign in with Discord";
        if (value(button) != caption) SetWindowTextW(button, caption);
        EnableWindow(button, account->signing_in() ||
                     (!busy && !dev_warning && !account->busy() && !checking_access.valid()));
    }

    void account_action() {
        if (!account || !IsWindowEnabled(control(account_button))) return;
        if (account->signing_in()) account->cancel();
        else if (account->signed_in()) {
            account->logout();
            const bool return_to_live = options.channel == "dev";
            lose_dev_access();
            if (return_to_live && !setup) start(false);
        } else account->start();
        refresh_account_button();
        invalidate_progress(true);
        if (account->busy()) SetTimer(hwnd, account_tick, 100, nullptr);
    }

    void poll_account() {
        const auto previous_status = account->status();
        const bool signed_in = account->signed_in();
        account->tick();
        if (!signed_in && account->signed_in()) refresh_dev_visibility(true);
        if (checking_access.valid() && checking_access.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const bool visible = checking_access.get() && account->signed_in();
            if (selecting_dev && !checking_selection) {
                start_visibility_check();
            } else if (selecting_dev) {
                const auto selection = *selecting_dev;
                selecting_dev.reset();
                if (visible) {
                    EnableWindow(control(channel), TRUE);
                    SetWindowTextW(control(status), L"");
                    start(selection.fix, selection.play_after, true, true);
                } else {
                    dev_available = false;
                    update_channel_picker();
                    SetWindowTextW(control(status), L"Dev is currently unavailable.");
                    invalidate_progress(true);
                }
            } else if (!dev_warning && visible != dev_available) {
                if (channel_open) {
                    channel_selection = static_cast<int>(SendMessageW(control(channel), CB_GETCURSEL, 0, 0));
                    SendMessageW(control(channel), CB_SHOWDROPDOWN, FALSE, 0);
                }
                dev_available = visible;
                update_channel_picker();
            }
        }
        refresh_account_button();
        if (previous_status != account->status()) invalidate_progress(true);
        if (!account->busy() && !checking_access.valid()) KillTimer(hwnd, account_tick);
    }

    void start_pack_maintenance() {
        if (setup || options.test || saving_pack_space) return;
        saving_pack_space = true;
        try {
            pack_worker = std::jthread([this, installed_options = options](std::stop_token stop) {
                try {
                    save_pack_space(installed_options, stop);
                } catch (const std::exception&) {
                    // The next launcher session can retry optional maintenance.
                }
                saving_pack_space = false;
            });
        } catch (const std::system_error&) {
            saving_pack_space = false;
        }
    }

    bool confirm_unverified_dlls(const std::wstring& warning) const {
        const auto message = warning + L"\nPlay anyway?";
        return MessageBoxW(hwnd, message.c_str(), L"Unverified extra DLLs",
                           MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
    }

    void play_current() {
        if (saving_pack_space) {
            // Let the active WOF call finish without blocking the window.
            pack_worker.request_stop();
            SetTimer(hwnd, play_after_compression, 100, nullptr);
            return;
        }
        try {
            play(options, verification_key, [this](const std::wstring& warning) {
                return confirm_unverified_dlls(warning);
            });
            options.invite.clear();
            options.play = false;
            pending_join = false;
            if (!busy) start_pack_maintenance();
        } catch (const HttpAccessDenied&) {
            lose_dev_access();
            if (!busy) start(false, true);
        } catch (const std::exception& problem) {
            show_error(wide(problem.what()));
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
        if (options.uninstall || !startup_error.empty()) {
            const bool confirm = options.uninstall && !options.uninstall_complete;
            add(dev_cancel, L"BUTTON", confirm ? L"Cancel" : L"Close", WS_TABSTOP | BS_OWNERDRAW);
            if (confirm) add(dev_continue, L"BUTTON", L"Uninstall", WS_TABSTOP | BS_OWNERDRAW);
            if (!options.uninstall_complete) add(copy_logs, L"BUTTON", L"Copy logs", WS_TABSTOP | BS_OWNERDRAW);
            layout();
            return;
        }
        if (channel_picker()) init_channel();
        if (setup) {
            add(browse, L"BUTTON", L"Browse...", WS_TABSTOP | BS_OWNERDRAW);
            add(folder, L"EDIT", options.root.c_str(), WS_TABSTOP | ES_AUTOHSCROLL);
            add(desktop, L"BUTTON", L"Desktop shortcut", WS_TABSTOP | BS_OWNERDRAW);
        } else {
            add(notes, notes_class, L"", WS_TABSTOP);
            SetWindowLongPtrW(control(notes), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            add(repair, L"BUTTON", L"Repair", WS_TABSTOP | BS_OWNERDRAW);
            add(check_on_play, L"BUTTON", L"Check for updates on Play", WS_TABSTOP | BS_OWNERDRAW);
            add(discord_icon, L"BUTTON", L"Join the AimVal Discord", WS_TABSTOP | BS_OWNERDRAW);
        }
        add(primary, L"BUTTON", setup ? L"Install" : L"Play", WS_TABSTOP | BS_OWNERDRAW);
        add(status, L"STATIC", L"", SS_NOPREFIX);
        ShowWindow(control(status), SW_HIDE);
        add(copy_logs, L"BUTTON", L"Copy logs", WS_TABSTOP | BS_OWNERDRAW);
        if (account) {
            add(account_button, L"BUTTON", L"Sign in with Discord", WS_TABSTOP | BS_OWNERDRAW);
            refresh_account_button();
        }
#ifdef AIMVAL_DISTRIBUTION_TEST
        else if (options.test && (options.capture == L"player" || options.capture == L"player-signed-in" ||
                                  options.capture == L"access-outage")) {
            const bool signed_in = dev_available || options.capture != L"player";
            add(account_button, L"BUTTON", signed_in ? L"Sign out" : L"Sign in with Discord", WS_TABSTOP | BS_OWNERDRAW);
        }
#endif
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
                    fill_round(dc, {pad + px(2), top, pad + px(2) + dot, top + dot}, dot, palette.accent);
                }
                RECT target{box.left, y, width - pad, box.bottom};
                SetTextColor(dc, palette.text);
                DrawTextW(dc, line.c_str(), -1, &target, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
            }
            y = box.bottom;
        }
        if (first && draw) {
            RECT target{pad, y, width - pad, y + metrics.tmHeight};
            SetTextColor(dc, palette.muted);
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

    void load_more_notes(HWND item, std::size_t limit) {
        load_notes_page(options.root / L"notes", remaining_notes, notes_history, limit);
        notes_text = wide(notes_history_text(notes_history, 0, notes_history.size(), installed_version));
        InvalidateRect(item, nullptr, FALSE);
    }

    // Where the notes are heading, so quick wheel turns add up.
    int notes_heading() const {
        return notes_glide.moving() ? static_cast<int>(notes_glide.target) : notes_scroll;
    }

    void scroll_notes(HWND item, int to, bool glide = true) {
        auto bar = notes_bar(item);
        int clamped = std::clamp(to, 0, bar.max_scroll);
        if (!remaining_notes.empty() &&
            bar.max_scroll - clamped <= px(90)) {
            load_more_notes(item, notes_history.size() + notes_page);
            bar = notes_bar(item);
            clamped = std::clamp(to, 0, bar.max_scroll);
        }
        if (clamped == notes_heading()) return;
        if (glide && animate) {
            const bool running = status_reveal.moving() || notes_glide.moving();
            if (!notes_glide.moving()) notes_glide.set(notes_scroll);
            notes_glide.target = clamped;
            if (!running) start_glide();
            return;
        }
        notes_scroll = clamped;
        notes_glide.set(clamped);
        InvalidateRect(item, nullptr, FALSE);
    }

    void paint_notes(HWND item, HDC target) {
        RECT client{};
        GetClientRect(item, &client);
        const auto bar = notes_bar(item);
        // The notes area can grow past the end of the text while it is scrolled down.
        if (notes_scroll > bar.max_scroll) notes_scroll = bar.max_scroll;
        if (notes_glide.target > bar.max_scroll) notes_glide.set(bar.max_scroll);
        const auto buffer = CreateCompatibleDC(target);
        const auto bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
        const auto old = SelectObject(buffer, bitmap);
        fill(buffer, client, palette.background);
        render_notes(buffer, client.right, notes_scroll, true);
        // Lines dissolve at an edge only while more notes continue past it.
        const auto fade = [&](int top, bool downward, int hidden) {
            if (hidden <= 0) return;
            const int height = px(18);
            const auto strong_alpha = static_cast<BYTE>(std::min(255, 255 * hidden / px(18)));
            const auto ground = palette.background;
            const Gdiplus::Color solid(strong_alpha, GetRValue(ground), GetGValue(ground), GetBValue(ground));
            const Gdiplus::Color clear(0, GetRValue(ground), GetGValue(ground), GetBValue(ground));
            Gdiplus::LinearGradientBrush brush(Gdiplus::Point(0, top - 1), Gdiplus::Point(0, top + height),
                                               downward ? solid : clear, downward ? clear : solid);
            Gdiplus::Graphics(buffer).FillRectangle(&brush, 0, top, static_cast<int>(client.right), height);
        };
        fade(0, true, notes_scroll);
        fade(client.bottom - px(18), false, bar.max_scroll - notes_scroll);
        if (bar.max_scroll) {
            fill_round(buffer, bar.track, px(2), palette.raised);
            const auto thumb_fill = notes_drag >= 0 ? palette.active_text :
                notes_thumb_hot ? palette.muted : palette.border;
            fill_round(buffer, bar.thumb, px(2), thumb_fill);
        }
        if (focus_visible(item)) {
            const auto frame = CreateSolidBrush(palette.accent_hover);
            FrameRect(buffer, &client, frame);
            DeleteObject(frame);
        }
        BitBlt(target, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, old);
        DeleteObject(bitmap);
        DeleteDC(buffer);
    }

    void start(bool fix, bool play_after = false, bool choose_channel = false, bool dev_checked = false) {
        if (busy || dev_warning || selecting_dev) return;
        const auto previous_channel = options.channel;
        if ((setup || choose_channel) && channel_picker()) {
            const auto selected = SendMessageW(control(channel), CB_GETCURSEL, 0, 0);
            if (selected == 1 && (setup || previous_channel != "dev") && !dev_checked && !options.test) {
                selecting_dev = DevSelection{fix, play_after};
                EnableWindow(control(channel), FALSE);
                SetWindowTextW(control(status), L"Checking Dev availability");
                start_visibility_check();
                refresh_account_button();
                invalidate_progress(true);
                return;
            }
            if (selected == 0 && !dev_available && previous_channel == "dev" && !leaving_hidden_dev) {
                pending_channel = previous_channel;
                pending_fix = fix;
                pending_play = play_after;
                leaving_hidden_dev = true;
                show_dev_warning(true);
                return;
            }
            if (selected == 0) options.channel = "live";
            else if (selected == 1) options.channel = "dev";
        }
        options.repair = fix;
        options.play = play_after;
        if (setup && !options.test) {
            const auto path = value(control(folder));
            if (path.empty() || !std::filesystem::path(path).is_absolute()) {
                show_error(L"Enter a full install path, such as C:\\Games\\AimVal.", false);
                return;
            }
            options.root = std::filesystem::path(path).lexically_normal();
            options.desktop = shortcut;
        }
        std::error_code marker_error;
        if (options.channel == "dev" && !options.test && !dev_confirmed &&
            !std::filesystem::exists(options.root / L".skip-dev-warning", marker_error)) {
            pending_channel = previous_channel;
            pending_fix = fix;
            pending_play = play_after;
            show_dev_warning(true);
            return;
        }
        if (worker.joinable()) worker.join();
        busy = true;
        refresh_account_button();
        pending_join = !options.invite.empty();
        update_control.override_wait = false;
        pack_worker.request_stop();
        update_control.cancelled = false;
        update_control.waiting = false;
        update_control.coexistence_watch = options.coexistence_watch;
        error = false;
        progress = {};
        waiting_for_aimval = false;
        if (previous_channel != options.channel) {
            if (!channel_picker()) update_channel_picker();
            display();
        }
        SetWindowTextW(control(setup ? primary : repair), setup ? L"Install" : L"Repair");
        if (!setup) load_play_check();
        if (setup) EnableWindow(control(primary), FALSE);
        for (const auto id : {repair, channel, folder, browse, desktop, check_on_play}) {
            if (const auto item = control(id)) EnableWindow(item, FALSE);
        }
        SetWindowTextW(control(status), L"Checking for updates");
        SetTimer(hwnd, update_tick, 90, nullptr);
        if (animate) SetTimer(hwnd, progress_frame, 16, nullptr);
        InvalidateRect(hwnd, nullptr, FALSE);
        worker = std::thread([this, update_options = options] {
            auto result = std::make_unique<Result>();
            const auto report = [&](std::wstring text, int amount) {
                auto update = std::make_unique<Update>(std::move(text), amount);
                if (PostMessageW(hwnd, refresh, 0, LPARAM(update.get()))) update.release();
            };
            try {
                result->restart = apply_release(update_options, report, &update_control, verification_key);
                if (setup && !update_options.test && !update_control.cancelled) {
                    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                    if (FAILED(com)) throw std::runtime_error("Could not finish setting up AimVal.");
                    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
                    finish_setup(update_options, report);
                }
            } catch (const HttpAccessDenied& problem) {
                result->dev_denied = update_options.channel == "dev";
                result->error = wide(problem.what());
            } catch (const std::exception& problem) {
                result->error = wide(problem.what());
            }
            if (PostMessageW(hwnd, complete, 0, LPARAM(result.get()))) result.release();
        });
    }

    bool show_capture_state() {
#ifdef AIMVAL_DISTRIBUTION_TEST
        if (!options.test) return false;
        if (options.capture == L"player" || options.capture == L"player-signed-in" ||
            (options.capture == L"dev-warning" && !dev_available)) return true;
        if (options.capture == L"dev-warning") {
            SendMessageW(control(channel), CB_SETCURSEL, 1, 0);
            show_dev_warning(true);
        } else if (options.capture == L"waiting-for-aimval") {
            busy = true;
            waiting_for_aimval = true;
            for (const auto id : {repair, channel, folder, browse, desktop, check_on_play}) {
                if (const auto item = control(id)) EnableWindow(item, FALSE);
            }
            if (setup) EnableWindow(control(primary), FALSE);
            else enable_play();
        } else if (options.capture == L"update-ready") {
            SetWindowTextW(control(status), update_ready_text);
        } else {
            return false;
        }
        return true;
#else
        return false;
#endif
    }

    void show_dev_warning(bool shown) {
        dev_warning = shown;
        const auto covered = setup ? std::initializer_list<Id>{folder, browse, desktop, primary} :
                                     std::initializer_list<Id>{notes, check_on_play, repair, primary};
        for (const auto id : covered) ShowWindow(control(id), shown ? SW_HIDE : SW_SHOW);
        for (const auto id : {dev_cancel, dev_continue}) {
            ShowWindow(control(id), shown ? SW_SHOW : SW_HIDE);
        }
        ShowWindow(control(dev_hide), shown && !leaving_hidden_dev ? SW_SHOW : SW_HIDE);
        SetWindowTextW(control(dev_continue), leaving_hidden_dev ? L"Switch to Live" : L"Continue");
        EnableWindow(control(channel), !shown);
        refresh_account_button();
        if (shown && !options.test) SetFocus(control(dev_continue));
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void finish_dev_warning(bool accepted) {
        show_dev_warning(false);
        if (!accepted) {
            leaving_hidden_dev = false;
            options.channel = pending_channel;
            SendMessageW(control(channel), CB_SETCURSEL,
                         pending_channel == "dev" ? (dev_available ? 1 : -1) : 0, 0);
            if (!setup) load_play_check();
            return;
        }
        if (leaving_hidden_dev) {
            start(pending_fix, pending_play, true);
            leaving_hidden_dev = false;
            return;
        }
        dev_confirmed = true;
        std::error_code ignored;
        // Setup may not have created its folder yet; the launcher asks again there.
        if (dev_hide_checked && std::filesystem::is_directory(options.root, ignored)) {
            std::ofstream(options.root / L".skip-dev-warning").close();
        }
        options.channel = pending_channel;
        start(pending_fix, pending_play, true);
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
        refresh_account_button();
        if (closing) {
            DestroyWindow(hwnd);
            return;
        }
        show_waiting(false);
        waiting_for_aimval = false;
        KillTimer(hwnd, update_tick);
        KillTimer(hwnd, progress_frame);
        if (result.dev_denied && options.channel == "dev") {
            lose_dev_access();
            start(false, options.play || pending_join);
            return;
        }
        if (result.error.empty() && (setup || result.restart) && options.capture.empty()) {
            reopen = true;
            DestroyWindow(hwnd);
            return;
        }
        if (!setup && result.error.empty() && (pending_join || options.play)) {
            try {
                play(options, verification_key, [this](const std::wstring& warning) {
                    return confirm_unverified_dlls(warning);
                });
                options.invite.clear();
            } catch (const HttpAccessDenied&) {
                lose_dev_access();
                start(false, true);
                return;
            } catch (const std::exception& problem) {
                if (result.error.empty()) result.error = wide(problem.what());
            }
        }
        pending_join = false;
        options.play = false;
        SetWindowTextW(control(status), L"");
        for (const auto id : {repair, channel, folder, browse, desktop, check_on_play}) {
            if (const auto item = control(id)) EnableWindow(item, TRUE);
        }
        const auto previous_version = installed_version;
        display();
        if (!result.error.empty()) show_error(std::move(result.error));
        else if (!setup && !installed_version.empty() && previous_version != installed_version) {
            SetWindowTextW(control(status), update_ready_text);
        }
        if (result.error.empty() && !error) start_pack_maintenance();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void invalidate_progress(bool with_status) const {
        const RECT area{px(24), px(263 + extra_height()), px(506), px((with_status ? 326 : 281) + extra_height())};
        InvalidateRect(hwnd, &area, FALSE);
    }

    void paint(HDC dc) const {
        RECT rect{};
        GetClientRect(hwnd, &rect);
        fill(dc, rect, palette.background);
        SetBkMode(dc, TRANSPARENT);
        const auto label = [&](int x, int y, PCWSTR text, HFONT font, COLORREF color) {
            SelectObject(dc, font);
            SetTextColor(dc, color);
            TextOutW(dc, px(x), px(y), text, lstrlenW(text));
        };
        if (palette.light) fill_round(dc, {px(24), px(22), px(57), px(55)}, px(4), theme::launcher_palettes[0].panel);
        const int wordmark_right = draw_logo(dc, px(24), px(22), px(33), px(17), px(8), palette);
        if (!setup && !installed_version.empty()) {
            const auto text = wide(installed_version);
            RECT version_bounds{wordmark_right + px(8), px(22), px(header_layout().discord_left - 8), px(55)};
            SelectObject(dc, body);
            SetTextColor(dc, palette.muted);
            DrawTextW(dc, text.c_str(), -1, &version_bounds, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
        fill(dc, {px(24), px(71), px(506), px(72)}, palette.border);
        if (!startup_error.empty()) {
            label(24, 87, L"AimVal could not continue", heading, palette.text);
            RECT message{px(24), px(121), px(506), px(300)};
            SelectObject(dc, body);
            SetTextColor(dc, palette.danger);
            const auto details = player_error(std::wstring(startup_error));
            DrawTextW(dc, details.c_str(), -1, &message, DT_WORDBREAK | DT_NOPREFIX);
            return;
        }
        if (options.uninstall_complete) {
            label(24, 87, L"AimVal uninstalled", heading, palette.text);
        } else if (options.uninstall || dev_warning) {
            label(24, 87, options.uninstall ? L"Uninstall AimVal" : L"Dev channel", heading, palette.text);
            RECT message{px(24), px(121), px(506), px(245)};
            SelectObject(dc, body);
            SetTextColor(dc, palette.text);
            DrawTextW(dc, options.uninstall ? L"Remove AimVal from this PC?" :
                      leaving_hidden_dev ? L"Dev is currently hidden. If you switch to Live, you can return when Dev is visible again." :
                      dev_warning_text,
                      -1, &message, DT_WORDBREAK | DT_NOPREFIX);
        } else if (setup) {
            label(24, 87, L"Install folder", heading, palette.text);
            tile(dc, {px(24), px(folder_top), px(386), px(folder_top + field_height)}, folder_color(),
                 focus_visible(control(folder)));
        } else {
            label(24, 87, L"Patch notes", heading, palette.text);
        }
        const int divider = px(258 + extra_height()) + status_drop();
        fill(dc, {px(24), divider, px(506), divider + px(1)}, palette.border);
        if (!setup && !status_open && !status_reveal.moving()) return;
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, 0, divider + px(1), rect.right, px(footer_y()));
        SelectObject(dc, body);
        if (setup ? bar_active() : shown_bar) {
            const auto now = GetTickCount64();
            const int amount = progress.sample(now);
            const RECT track{px(24), px(274 + extra_height()), px(506), px(280 + extra_height())};
            fill_round(dc, track, px(3), palette.button);
            if (amount < 0) {
                const int phase = animate ? static_cast<int>((now / 6) % 772) : 0;
                const int left = std::min(phase, 772 - phase);
                fill_round(dc, {px(24 + left), track.top, px(120 + left), track.bottom}, px(3), palette.accent);
            } else if (amount > 0) {
                const int width = MulDiv(track.right - track.left, amount, 10000);
                fill_round(dc, {track.left, track.top, track.left + width, track.bottom}, px(3), palette.accent);
            }
        }
        const auto message = setup ? current_status() : shown_status;
        const bool failed = setup ? error : shown_error;
        if (!message.empty()) {
            RECT line{px(24), px((failed ? 264 : 287) + extra_height()), px(506), px(326 + extra_height())};
            SetTextColor(dc, failed ? palette.danger : palette.text);
            if (failed && message.find(L'\n') != message.npos) {
                // Keep the action and log visible even when Windows includes a long file path.
                const auto split = message.find(L'\n');
                RECT cause = line;
                cause.bottom -= px(message.find(L'\n', split + 1) == message.npos ? 20 : 40);
                const auto height = DrawTextW(dc, message.data(), static_cast<int>(split), &cause,
                    DT_NOPREFIX | DT_END_ELLIPSIS | DT_SINGLELINE);
                line.top = std::min(cause.bottom, cause.top + height + px(4));
                DrawTextW(dc, message.c_str() + split + 1, -1, &line, DT_NOPREFIX);
            } else {
                DrawTextW(dc, message.c_str(), -1, &line, DT_WORDBREAK | DT_NOPREFIX);
            }
        }
        RestoreDC(dc, saved);
    }

    std::wstring current_status() const {
        if (waiting) return update_wait_message;
        if (waiting_for_aimval) return aimval_wait_message;
        if (!busy && !error && !dev_warning && account && !account->status().empty()) return account->status();
        return value(control(status));
    }

    void draw(const DRAWITEMSTRUCT& item) const {
        auto rect = item.rcItem;
        const auto dc = item.hDC;
        const bool focused = (item.itemState & ODS_FOCUS) != 0 &&
                             (item.itemState & ODS_NOFOCUSRECT) == 0;
        const bool disabled = !IsWindowEnabled(item.hwndItem);
        const bool hovered = item.hwndItem == hovered_control || (item.itemState & ODS_HOTLIGHT) != 0;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        if (item.CtlType == ODT_MENU && item.itemID > 0 && item.itemID <= std::size(folder_commands)) {
            fill(dc, rect, palette.panel);
            InflateRect(&rect, -px(5), -px(2));
            if (pressed) fill_round(dc, rect, px(theme::launcher_radius), palette.hover);
            rect.left += px(10);
            SetBkMode(dc, TRANSPARENT);
            SelectObject(dc, body);
            SetTextColor(dc, item.itemState & ODS_DISABLED ? palette.muted : palette.text);
            DrawTextW(dc, folder_commands[item.itemID - 1].label, -1, &rect, DT_SINGLELINE | DT_VCENTER);
            return;
        }
        fill(dc, rect, palette.background);
        if (item.CtlID == discord_icon) {
            tile(dc, rect, disabled ? palette.panel : pressed ? palette.border :
                 hovered ? palette.hover : palette.background, focused);
            const int size = px(17);
            RECT glyph{rect.left + (rect.right - rect.left - size) / 2,
                       rect.top + (rect.bottom - rect.top - size) / 2,
                       rect.left + (rect.right - rect.left - size) / 2 + size,
                       rect.top + (rect.bottom - rect.top - size) / 2 + size};
            draw_discord(dc, glyph, hovered && !disabled ? palette.text : palette.muted);
            return;
        }
        const bool accent = (item.CtlID == primary || item.CtlID == dev_continue ||
            (options.uninstall_complete && item.CtlID == dev_cancel)) && !disabled;
        const auto color = disabled ? palette.panel : accent ?
            (pressed ? palette.pressed : hovered ? palette.accent_hover : palette.accent) :
            (pressed ? palette.border : hovered ? palette.hover : palette.button);
        const bool box = item.CtlID == desktop || item.CtlID == check_on_play || item.CtlID == dev_hide;
        if (!box) tile(dc, rect, color, focused);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, accent ? strong : body);
        SetTextColor(dc, disabled ? palette.muted : accent ? palette.on_accent : palette.text);
        std::wstring caption;
        if (box) {
            const bool checked = item.CtlID == desktop ? shortcut :
                                 item.CtlID == dev_hide ? dev_hide_checked : play_check;
            caption = value(item.hwndItem);
            const int size = px(18);
            const int top = (rect.bottom - rect.top - size) / 2;
            RECT check{rect.left + px(1), rect.top + top, rect.left + px(1) + size, rect.top + top + size};
            if (focused) {
                RECT ring = check;
                InflateRect(&ring, px(2), px(2));
                fill_round(dc, ring, px(5), palette.accent_hover);
                InflateRect(&ring, -px(1), -px(1));
                fill_round(dc, ring, px(4), palette.background);
            }
            if (checked) {
                fill_round(dc, check, px(3), disabled ? palette.border :
                           pressed ? palette.pressed : hovered ? palette.accent_hover : palette.accent);
                Gdiplus::Graphics graphics(dc);
                graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                Gdiplus::Pen pen(gdi_color(disabled ? palette.muted : palette.on_accent),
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
                fill_round(dc, check, px(3), hovered && !disabled ? palette.muted : palette.border);
                InflateRect(&check, -px(1), -px(1));
                fill_round(dc, check, px(2), disabled ? palette.panel :
                           pressed ? palette.border : hovered ? palette.hover : palette.raised);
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
        const bool hover = hovered_control == item;
        const bool open = SendMessageW(item, CB_GETDROPPEDSTATE, 0, 0) != 0;
        fill(dc, rect, palette.background);
        tile(dc, rect, !enabled ? palette.panel : channel_pressed ? palette.border :
             open || hover ? palette.hover : palette.button, enabled && focus_visible(item));
        const auto ink = !enabled ? palette.muted : open ? palette.active_text : palette.text;
        SetTextColor(dc, ink);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, body);
        rect.left += px(12);
        const auto selected = open ? channel_selection : SendMessageW(item, CB_GETCURSEL, 0, 0);
        const bool dev = selected == 1 || (selected == CB_ERR && options.channel == "dev");
        DrawTextW(dc, dev ? L"Dev" : L"Live", -1, &rect, DT_SINGLELINE | DT_VCENTER);
        const auto pen = CreatePen(PS_SOLID, px(1), ink);
        const auto old = SelectObject(dc, pen);
        const auto x = rect.right - px(16);
        const auto y = (rect.top + rect.bottom) / 2;
        const int tip = open ? -px(2) : px(2);
        MoveToEx(dc, x - px(4), y - tip, nullptr);
        LineTo(dc, x, y + tip);
        LineTo(dc, x + px(4), y - tip);
        SelectObject(dc, old);
        DeleteObject(pen);
    }

    void draw_channel_list(HWND list, HDC dc) const {
        RECT bounds{};
        GetClientRect(list, &bounds);
        const int radius = px(theme::launcher_radius);
        const int line = px(1);
        fill(dc, bounds, palette.background);
        fill_round(dc, bounds, radius, palette.border);
        InflateRect(&bounds, -line, -line);
        fill_round(dc, bounds, radius - line, palette.panel);
        const auto highlighted = channel_hot_row >= 0 ? channel_hot_row : SendMessageW(list, LB_GETCURSEL, 0, 0);
        const auto count = SendMessageW(list, LB_GETCOUNT, 0, 0);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, body);
        for (int i = 0; i < count; ++i) {
            RECT rect{};
            if (SendMessageW(list, LB_GETITEMRECT, i, LPARAM(&rect)) == LB_ERR) continue;
            const auto style = channel_row_style(palette, rect, dpi, i == channel_selection, i == highlighted,
                                                 !IsWindowEnabled(control(channel)));
            rect = style.bounds;
            if (style.stroke) {
                fill_round(dc, rect, radius, palette.accent);
                InflateRect(&rect, -line, -line);
            }
            fill_round(dc, rect, radius - (style.stroke ? line : 0), style.fill);
            SetTextColor(dc, style.text);
            rect.left = style.bounds.left + px(14);
            DrawTextW(dc, i == 1 ? L"Dev" : L"Live", -1, &rect, DT_SINGLELINE | DT_VCENTER);
        }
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

// Draws off screen first so a repaint never shows a cleared control.
template <typename Draw>
void paint_buffered(HDC dc, const RECT& rect, Draw draw) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    const auto buffer = CreateCompatibleDC(dc);
    const auto bitmap = CreateCompatibleBitmap(dc, width, height);
    if (buffer && bitmap) {
        const auto old = SelectObject(buffer, bitmap);
        SetViewportOrgEx(buffer, -rect.left, -rect.top, nullptr);
        const auto saved = SaveDC(buffer);
        draw(buffer);
        RestoreDC(buffer, saved);
        BitBlt(dc, rect.left, rect.top, width, height, buffer, rect.left, rect.top, SRCCOPY);
        SelectObject(buffer, old);
    } else {
        draw(dc);
    }
    if (bitmap) DeleteObject(bitmap);
    if (buffer) DeleteDC(buffer);
}

LRESULT CALLBACK channel_popup(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR state) {
    auto& window = *reinterpret_cast<Window*>(state);
    switch (msg) {
    case WM_SIZE: {
        RECT box{};
        GetWindowRect(hwnd, &box);
        const int diameter = window.px(2 * theme::launcher_radius);
        const auto region = CreateRoundRectRgn(0, 0, box.right - box.left + 1, box.bottom - box.top + 1,
                                               diameter, diameter);
        if (region && !SetWindowRgn(hwnd, region, FALSE)) DeleteObject(region);
        break;
    }
    case WM_WINDOWPOSCHANGING: {
        auto& position = *reinterpret_cast<WINDOWPOS*>(lp);
        if ((position.flags & SWP_NOMOVE) == 0) {
            RECT anchor{};
            GetWindowRect(window.control(channel), &anchor);
            RECT popup{};
            GetWindowRect(hwnd, &popup);
            MONITORINFO monitor{sizeof(monitor)};
            GetMonitorInfoW(MonitorFromWindow(window.control(channel), MONITOR_DEFAULTTONEAREST), &monitor);
            const int height = (position.flags & SWP_NOSIZE) ? popup.bottom - popup.top : position.cy;
            const int gap = window.px(6);
            const int above = anchor.top - height - gap;
            const int below = anchor.bottom + gap;
            if (below + height <= monitor.rcWork.bottom) position.y = below;
            else if (above >= monitor.rcWork.top) position.y = above;
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    case WM_NCCALCSIZE:
    case WM_NCPAINT:
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        RECT rect{};
        GetClientRect(hwnd, &rect);
        paint_buffered(dc, rect, [&](HDC target) { window.draw_channel_list(hwnd, target); });
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        window.draw_channel_list(hwnd, reinterpret_cast<HDC>(wp));
        return 0;
    case WM_MOUSEMOVE: {
        const auto hit = SendMessageW(hwnd, LB_ITEMFROMPOINT, 0, lp);
        const int item = HIWORD(hit) ? -1 : LOWORD(hit);
        if (window.channel_hot_row != item) {
            window.channel_hot_row = item;
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd};
            TrackMouseEvent(&tracking);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    }
    case WM_MOUSELEAVE:
        window.channel_hot_row = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK child(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR state) {
    auto& window = *reinterpret_cast<Window*>(state);
    if (hwnd == window.control(channel)) {
        if (msg == WM_PAINT) {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(hwnd, &paint);
            RECT rect{};
            GetClientRect(hwnd, &rect);
            paint_buffered(dc, rect, [&](HDC target) { window.draw_channel(hwnd, target); });
            EndPaint(hwnd, &paint);
            return 0;
        }
        if (msg == WM_PRINTCLIENT) {
            window.draw_channel(hwnd, reinterpret_cast<HDC>(wp));
            return 0;
        }
        if (msg == WM_NCPAINT) return 0;
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED) {
            window.channel_pressed = msg == WM_LBUTTONDOWN;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (msg == WM_ENABLE || msg == CB_SETCURSEL || msg == WM_UPDATEUISTATE ||
            msg == WM_SETFOCUS || msg == WM_KILLFOCUS) InvalidateRect(hwnd, nullptr, FALSE);
    }
    const bool edit = hwnd == window.control(folder);
    if (edit && msg == WM_CONTEXTMENU) {
        window.folder_menu(hwnd, lp);
        return 0;
    }
    if (edit && (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED)) {
        window.folder_pressed = msg == WM_LBUTTONDOWN;
        window.invalidate_folder();
    }
    if (msg == WM_MOUSEMOVE) {
        if (window.hovered_control != hwnd) {
            window.hovered_control = hwnd;
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd};
            TrackMouseEvent(&tracking);
            if (edit) window.invalidate_folder();
            else InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_MOUSELEAVE) {
        if (window.hovered_control == hwnd) window.hovered_control = nullptr;
        if (edit) window.invalidate_folder();
        else InvalidateRect(hwnd, nullptr, FALSE);
    } else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_ENABLE || msg == WM_UPDATEUISTATE) {
        if (edit) window.invalidate_folder();
        else InvalidateRect(hwnd, nullptr, FALSE);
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
        window->notes_glide.set(0);
        InvalidateRect(hwnd, nullptr, FALSE);
        return result;
    }
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_MOUSEWHEEL:
        window->scroll_notes(hwnd, window->notes_heading() -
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
        if (step) window->scroll_notes(hwnd, window->notes_heading() + step);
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
                top * bar.max_scroll / (length - thumb) : 0, false);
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
        window->sync_status();
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        RECT rect{};
        GetClientRect(hwnd, &rect);
        paint_buffered(dc, rect, [&](HDC target) { window->paint(target); });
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
    case WM_MEASUREITEM: {
        auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
        if (item.CtlType != ODT_MENU) break;
        item.itemWidth = window->px(136);
        item.itemHeight = window->px(31);
        return TRUE;
    }
    case WM_DRAWITEM: {
        auto item = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (item.CtlType == ODT_COMBOBOX) {
            if (window->channel_list) InvalidateRect(window->channel_list, nullptr, FALSE);
            return TRUE;
        }
        paint_buffered(item.hDC, item.rcItem, [&](HDC target) {
            item.hDC = target;
            window->draw(item);
        });
        return TRUE;
    }
    case WM_CTLCOLORLISTBOX:
        SetBkColor(reinterpret_cast<HDC>(wp), window->palette.panel);
        return reinterpret_cast<LRESULT>(window->panel);
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        const auto dc = reinterpret_cast<HDC>(wp);
        const auto item = reinterpret_cast<HWND>(lp);
        if (item == window->control(folder)) {
            SetBkColor(dc, window->folder_color());
            SetTextColor(dc, IsWindowEnabled(item) ? window->palette.text : window->palette.muted);
            return reinterpret_cast<LRESULT>(window->folder_brush());
        }
        SetBkColor(dc, window->palette.background);
        SetTextColor(dc, window->palette.text);
        return reinterpret_cast<LRESULT>(window->background);
    }
    case WM_COMMAND:
        if (LOWORD(wp) == copy_logs && HIWORD(wp) == BN_CLICKED) {
            auto options = window->options;
            if (window->control(folder)) options.root = value(window->control(folder));
            const auto step = !window->startup_error.empty() ? L"Could not start" :
                              window->error ? L"Update failed" : window->current_status();
            const auto error = window->startup_error.empty() ? std::wstring_view(window->last_error) : window->startup_error;
            bool copied = false;
            try {
                copied = copy_diagnostics(hwnd, options, step, error);
            } catch (const std::exception&) {
                // The report may be unavailable while the installer is changing slots.
            }
            SetWindowTextW(window->control(copy_logs), copied ? L"Copied" : L"Copy failed");
            SetTimer(hwnd, copy_feedback, 2200, nullptr);
        } else if (window->options.uninstall || !window->startup_error.empty()) {
            if (LOWORD(wp) == dev_continue || LOWORD(wp) == dev_cancel) {
                window->remove_confirmed = LOWORD(wp) == dev_continue;
                DestroyWindow(hwnd);
            }
        } else if (LOWORD(wp) == dev_hide && HIWORD(wp) == BN_CLICKED) {
            window->dev_hide_checked = !window->dev_hide_checked;
            InvalidateRect(window->control(dev_hide), nullptr, FALSE);
        } else if ((LOWORD(wp) == dev_continue || LOWORD(wp) == dev_cancel) && HIWORD(wp) == BN_CLICKED &&
                   window->dev_warning) {
            window->finish_dev_warning(LOWORD(wp) == dev_continue);
        } else if (LOWORD(wp) == channel && window->channel_picker()) {
            const auto combo = window->control(channel);
            const int selected = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
            switch (HIWORD(wp)) {
            case CBN_DROPDOWN:
                window->refresh_dev_visibility();
                window->channel_selection = selected;
                window->channel_open = true;
                break;
            case CBN_CLOSEUP:
                window->channel_open = false;
                window->channel_pressed = false;
                window->channel_hot_row = -1;
                if (!window->setup && selected != window->channel_selection) window->start(false, false, true);
                break;
            case CBN_SELCHANGE:
                if (!window->setup && !window->channel_open) window->start(false, false, true);
                break;
            }
            InvalidateRect(combo, nullptr, FALSE);
            if (window->channel_list) InvalidateRect(window->channel_list, nullptr, FALSE);
        } else if (window->waiting && LOWORD(wp) == (window->setup ? primary : repair)) {
            window->update_control.override_wait = true;
            window->show_waiting(false);
            window->invalidate_progress(true);
        } else if (LOWORD(wp) == repair && !window->busy) {
            window->start(!window->error || window->options.repair);
        } else if (LOWORD(wp) == browse && window->setup && !window->busy) {
            window->choose_folder();
        } else if (LOWORD(wp) == desktop) {
            window->shortcut = !window->shortcut;
            InvalidateRect(window->control(desktop), nullptr, FALSE);
        } else if (LOWORD(wp) == account_button && HIWORD(wp) == BN_CLICKED) {
            window->account_action();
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
                window->show_error(L"Could not save your update setting. Check your folder permissions.");
            }
        } else if (LOWORD(wp) == primary) {
            if (window->waiting_for_aimval || window->update_control.waiting_for_aimval) return 0;
            if (window->setup) {
                if (!window->busy) window->start(false);
            } else if (!window->busy && window->play_check && !window->error) {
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
        if (update->text == prepare_message) window->progress = {};
        window->progress.update(update->percent, GetTickCount64(), window->animate);
        if (value(window->control(status)) != update->text) {
            SetWindowTextW(window->control(status), update->text.c_str());
        }
        window->invalidate_progress(true);
        return 0;
    }
    case complete: {
        const std::unique_ptr<Result> result(reinterpret_cast<Result*>(lp));
        window->done(*result);
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) window->refresh_dev_visibility();
        break;
    case WM_TIMER:
        if (wp == play_after_compression) {
            if (!window->saving_pack_space) {
                KillTimer(hwnd, play_after_compression);
                window->play_current();
            }
            return 0;
        }
        if (wp == account_tick && window->account) {
            window->poll_account();
            return 0;
        }
        if (wp == glide_frame) {
            window->step_glides();
            return 0;
        }
        if (wp == copy_feedback) {
            SetWindowTextW(window->control(copy_logs), L"Copy logs");
            KillTimer(hwnd, copy_feedback);
            return 0;
        }
        if (wp == progress_frame) {
            if (!window->waiting && !window->waiting_for_aimval &&
                (window->progress.target() < 0 ||
                 window->progress.sample(GetTickCount64() - 16) < window->progress.target())) {
                window->invalidate_progress(false);
            }
            return 0;
        }
        if (wp == update_tick) {
            const bool show_wait = window->update_control.waiting && !window->update_control.override_wait;
            const bool show_aimval_wait = window->update_control.waiting_for_aimval;
            if (show_wait != window->waiting || show_aimval_wait != window->waiting_for_aimval) {
                window->show_waiting(show_wait);
                window->waiting_for_aimval = show_aimval_wait;
                window->invalidate_progress(true);
            }
            if (!window->setup) window->enable_play();
            return 0;
        }
        break;
    case WM_SETTINGCHANGE:
        window->animate = motion_enabled();
        if (window->busy) {
            if (window->animate) SetTimer(hwnd, progress_frame, 16, nullptr);
            else {
                KillTimer(hwnd, progress_frame);
                window->progress.finish();
            }
            window->invalidate_progress(false);
        }
        break;
    case WM_CLOSE:
        window->pack_worker.request_stop();
        if (window->busy && window->worker.joinable()) {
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

bool run_window(Options& options, bool setup, std::string_view verification_key, std::wstring_view startup_error) {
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
    const LauncherFonts fonts;
    const bool check_visibility = !options.uninstall && startup_error.empty();
    const bool dev_available = check_visibility && options.test && has_dev_access(options);
    if (!dev_available && options.channel == "dev" &&
        (setup || !check_visibility || installed(options).channel != "dev"))
        options.channel = "live";
    Window window{options, setup, verification_key, startup_error, dev_available};
    if (!options.uninstall && startup_error.empty() && !options.test) window.account.emplace();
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
    WNDCLASSW existing{};
    if (!GetClassInfoW(instance, style.lpszClassName, &existing) && !RegisterClassW(&style)) {
        throw std::runtime_error("Could not register the AimVal window.");
    }
    RECT area{};
    const bool hidden = window.options.test && window.options.capture == L"hidden";
    if (window.options.test && !hidden) {
        EnumDisplayMonitors(nullptr, nullptr, secondary, reinterpret_cast<LPARAM>(&area));
        if (IsRectEmpty(&area)) throw std::runtime_error("Secondary display is unavailable.");
    }
    constexpr DWORD flags = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
                            WS_CLIPCHILDREN;
    const auto hwnd = CreateWindowExW(window.options.test ? WS_EX_NOACTIVATE : 0,
        style.lpszClassName, window.options.uninstall ? L"AimVal Uninstall" : setup ? L"AimVal Setup" : L"AimVal", flags,
        window.options.test ? area.left + 36 : CW_USEDEFAULT,
        window.options.test ? area.top + 36 : CW_USEDEFAULT, 560, 405,
        nullptr, nullptr, instance, &window);
    if (!hwnd) throw std::runtime_error("Could not open the AimVal window.");
    for (const bool tiny : {true, false}) {
        const int cx = GetSystemMetricsForDpi(tiny ? SM_CXSMICON : SM_CXICON, GetDpiForWindow(hwnd));
        const auto icon = LoadImageW(instance, L"IDI_AIMVAL", IMAGE_ICON, cx, cx, LR_DEFAULTCOLOR);
        if (icon) SendMessageW(hwnd, WM_SETICON, tiny ? ICON_SMALL : ICON_BIG, reinterpret_cast<LPARAM>(icon));
    }
    const BOOL dark = !window.palette.light;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &window.palette.background, sizeof(COLORREF));
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &window.palette.text, sizeof(COLORREF));
    window.dpi = window.options.test && window.options.capture_dpi ?
        window.options.capture_dpi : GetDpiForWindow(hwnd);
    RECT size{0, 0, window.px(530), window.px(378 + window.extra_height())};
    AdjustWindowRectExForDpi(&size, flags, FALSE, 0, GetDpiForWindow(hwnd));
    SetWindowPos(hwnd, nullptr, 0, 0, size.right - size.left, size.bottom - size.top,
                 SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    window.init();
    window.refresh_dev_visibility(true);
    for (const auto item : window.controls) {
        if (item) SetWindowSubclass(item, child, 1, reinterpret_cast<DWORD_PTR>(&window));
    }
    if (!hidden) ShowWindow(hwnd, window.options.test ? SW_SHOWNOACTIVATE : SW_SHOW);
    // A notes-only protocol launch shows saved notes and must not check for, install or
    // restart an update. Channel changes and Repair still call start() explicitly.
    const bool notes_only = notes_only_launch(window.options, setup);
    if (!window.show_capture_state() && window.startup_error.empty() && !window.options.uninstall && !notes_only &&
        ((!setup && window.options.capture != L"idle") ||
         (setup && !window.options.capture.empty() && window.options.capture != L"idle"))) {
        const auto slot = _wgetenv(L"AIMVAL_UPDATED_SLOT");
        if (!setup && window.playable && slot && can_reuse_install(window.options, installed(window.options), utf8(slot), verification_key)) {
            window.update_control.verified_slot = utf8(slot);
            SetEnvironmentVariableW(L"AIMVAL_UPDATED_SLOT", nullptr);
            if (window.options.play || !window.options.invite.empty()) window.play_current();
        } else {
            window.start(false, window.options.play);
        }
    }
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (window.options.uninstall) return window.remove_confirmed;
    if (window.reopen) options = std::move(window.options);
    return window.reopen;
}
}
