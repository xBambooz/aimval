#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "replay_bar.hpp"
#include "ingame_hud.hpp"
#include "av/input/raw_input.hpp"
#include "av/sim/movement.hpp"
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <format>

namespace aimval {
namespace {
struct Layout {
    float scale, left, top;
    Layout(float w, float h)
        : scale(std::min({w / 820.f, h / 620.f, std::max(1.f, h / 1080.f)})),
          left((w - 760 * scale) / 2), top(h - 228 * scale) {}
    ImVec2 point(float x, float y) const { return {left + x * scale, top + y * scale}; }
    int hit(float x, float y) const
    {
        if (y >= 12 && y <= 44 && x >= 462 && x < 742) {
            const int index = int(x - 462) / 56;
            if (x - 462 - index * 56 < 52) return index + 1;
        }
        if (y >= 50 && y <= 86) {
            if (x >= 16 && x <= 56) return 0;
            if (x >= 66 && x <= 742) return 6;
        }
        return -1;
    }
};

std::string clock_text(std::size_t tick)
{
    const auto seconds = tick / av::sim::tick_rate;
    return std::format("{}:{:02}", seconds / 60, seconds % 60);
}
} // namespace

std::optional<std::size_t> ReplayControls::poll(bool active, float width, float height, float x, float y,
                                                const nlohmann::json& binds)
{
    bar.hover = -1;
    if (!active) {
        focused = bar.dragging = false;
        return {};
    }
    const Layout layout(width, height);
    x = (x - layout.left) / layout.scale;
    y = (y - layout.top) / layout.scale;
    bar.hover = layout.hit(x, y);
    const auto pressed = [&](unsigned key) {
        const bool down = av::physical_key_down(key);
        const bool edge = focused && down && !held[key];
        held[key] = down;
        return edge;
    };
    std::optional<std::size_t> seek;
    leave = pressed(VK_ESCAPE);
    const bool click = pressed(VK_LBUTTON);
    if (pressed(VK_SPACE) || (click && bar.hover == 0)) {
        if (bar.ended) seek = 0;
        bar.paused = !bar.paused;
    }
    if (pressed(VK_UP)) bar.speed = std::min(4, bar.speed + 1);
    if (pressed(VK_DOWN)) bar.speed = std::max(0, bar.speed - 1);
    constexpr std::size_t jump = 5 * av::sim::tick_rate;
    if (pressed(VK_LEFT)) seek = bar.tick > jump ? bar.tick - jump : 0;
    if (pressed(VK_RIGHT)) seek = std::min(bar.size, bar.tick + jump);
    for (unsigned i = 0; i < 10; ++i) {
        const bool digit = pressed('0' + i);
        if (pressed(VK_NUMPAD0 + i) || digit) seek = bar.size * i / 10;
    }
    if (binds.contains("restart")) {
        for (const auto& key : binds.at("restart")) {
            if (!key.is_number_integer()) continue;
            const auto vk = key.get<long long>();
            if (vk > VK_LBUTTON && vk < 256 && pressed(unsigned(vk))) seek = 0;
        }
    }
    if (click && bar.hover >= 1 && bar.hover <= 5) bar.speed = bar.hover - 1;
    if (click && bar.hover == 6) bar.dragging = true;
    if (bar.dragging) {
        seek = std::size_t(std::round(bar.size * std::clamp((x - 72.) / 664., 0., 1.)));
        bar.dragging = held[VK_LBUTTON];
    }
    focused = true;
    return seek;
}

void IngameHud::draw_replay(const ReplayBar& bar, unsigned width, unsigned height)
{
    auto* previous = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(imgui_);
    ImGui::GetIO().DisplaySize = {float(width), float(height)};
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    auto* dl = ImGui::GetForegroundDrawList();
    const Layout l{float(width), float(height)};
    const float s = l.scale;
    const auto p = [&](float x, float y) { return l.point(x, y); };
    constexpr auto white = IM_COL32(244, 245, 247, 255);
    constexpr auto accent = IM_COL32(255, 70, 85, 255);
    constexpr auto muted = IM_COL32(185, 193, 205, 255);
    constexpr auto hot = IM_COL32(67, 74, 85, 255);
    const auto text = [&](float x, float y, float size, const std::string& value, ImU32 color, bool center = false) {
        auto* font = font_med_ ? font_med_ : ImGui::GetFont();
        const auto dim = font->CalcTextSizeA(size * s, FLT_MAX, 0, value.c_str());
        auto at = p(x, y);
        if (center) at.x -= dim.x / 2;
        at.y -= dim.y / 2;
        dl->AddText(font, size * s, at, color, value.c_str());
    };
    const auto recorded = bar.recorded_score ? bar.recorded_score : bar.board_score;
    const bool scores = bar.ended && recorded;
    dl->AddRectFilled(p(0, scores ? -36.f : 0.f), p(760, 96), IM_COL32(15, 19, 26, 244), 10 * s);
    const float name_y = scores ? -12.f : 28.f;
    dl->PushClipRect(p(16, name_y - 16), p(302, name_y + 16), true);
    text(20, name_y, 20, bar.name, white);
    dl->PopClipRect();
    if (scores) {
        const bool mismatch = std::abs(bar.score - *recorded) > .0001 ||
            (bar.board_score && std::abs(bar.score - *bar.board_score) > .0001);
        text(524, -12, 16, std::format("Recorded {:.0f}     Simulated {:.0f}", *recorded, bar.score), white, true);
        if (mismatch) text(208, 28, 16, "Score differs", IM_COL32(255, 179, 112, 255), true);
    }
    text(378, 28, 17, clock_text(bar.tick) + " / " + clock_text(bar.size), muted, true);
    constexpr const char* labels[]{"0.25x", "0.5x", "1x", "2x", "4x"};
    for (int i = 0; i < 5; ++i) {
        const float x = 462.f + i * 56;
        const auto color = i == bar.speed ? accent : bar.hover == i + 1 ? hot : IM_COL32(40, 46, 56, 255);
        dl->AddRectFilled(p(x, 12), p(x + 52, 44), color, 5 * s);
        text(x + 26, 28, 16, labels[i], white, true);
    }
    if (bar.hover == 0) dl->AddRectFilled(p(16, 50), p(56, 86), hot, 5 * s);
    if (bar.paused) dl->AddTriangleFilled(p(30, 58), p(30, 78), p(46, 68), white);
    else {
        dl->AddRectFilled(p(29, 59), p(34, 77), white);
        dl->AddRectFilled(p(39, 59), p(44, 77), white);
    }
    const auto position = [&](std::size_t tick) { return 72.f + 664.f * float(tick) / float(bar.size); };
    const float now = position(bar.tick);
    dl->AddRectFilled(p(72, 65), p(736, 71), hot, 3 * s);
    dl->AddRectFilled(p(72, 65), p(now, 71), accent, 3 * s);
    for (auto tick : bar.kills) {
        const float x = position(tick);
        dl->AddLine(p(x, 59), p(x, 77), white, 2 * s);
    }
    dl->AddCircleFilled(p(now, 68), (bar.hover == 6 || bar.dragging ? 9 : 7) * s, white);
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ImGui::SetCurrentContext(previous);
}

} // namespace aimval
