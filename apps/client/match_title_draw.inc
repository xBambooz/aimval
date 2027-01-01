void draw_match_title(ImDrawList& draw, ImVec2 viewport, float scale, MatchTitleTime time,
                      const MatchTitle& current, ImFont* heading, ImFont* detail,
                      [[maybe_unused]] ImTextureID ornament,
                      [[maybe_unused]] HudLabelCache<std::string>& title_cache,
                      [[maybe_unused]] HudLabelCache<std::string>& detail_cache,
                      [[maybe_unused]] HudWorkStats& stats)
{
    const double exit_age = time.outro.value_or(0.);
    const double intro = (time.intro - exit_age) / MatchTitleTimeline::intro_seconds;
    const double outro = exit_age / MatchTitleTimeline::outro_seconds;
    const float opacity = static_cast<float>(std::clamp(intro, 0., 1.) * (1. - std::clamp(outro, 0., 1.)));
    if (opacity <= 0.f) return;
    const float limit = std::min(560.f * scale, viewport.x * .72f);
    const float padding = std::min(22.f * scale, limit * .12f);
    const float line_width = limit - 2.f * padding;
    const auto fit = [&](HudLabelCache<std::string>& cache, ImFont* font, float size, const std::string& text) {
        const auto& metric = cache.get(text, font, size, [](const auto& value) { return value; },
            [font, size](const std::string& value) {
                const auto extent = font->CalcTextSizeA(size, FLT_MAX, 0.f, value.c_str());
                return std::array{extent.x, extent.y};
            }, &stats);
        const float ratio = std::min(1.f, line_width / std::max(1.f, metric.extent[0]));
        return std::array{size * ratio, metric.extent[0] * ratio, metric.extent[1] * ratio};
    };
    const auto head = fit(title_cache, heading, 27.f * scale, current.title);
    const auto sub = fit(detail_cache, detail, 15.f * scale, current.detail);
    const float panel_w = std::clamp(std::max(head[1], sub[1]) + 2.f * padding,
                                     std::min(228.f * scale, limit), limit);
    const ImVec2 center{viewport.x * .5f, 126.f * scale};
    const bool has_detail = !current.detail.empty();
    const float panel_h = (has_detail ? 67.f : 48.f) * scale;
    const float half = panel_w * .5f;
    draw.AddRectFilled({center.x - half, center.y}, {center.x + half, center.y + panel_h},
                       hud_color(theme::panel, int(225.f * opacity)));
    const int ink = int(255.f * opacity);
    draw.AddText(heading, head[0], {center.x - head[1] * .5f, center.y + 24.f * scale - head[2] * .5f},
                 hud_color(theme::text, ink), current.title.c_str());
    if (has_detail) {
        draw.AddText(detail, sub[0], {center.x - sub[1] * .5f, center.y + 48.f * scale - sub[2] * .5f},
                     hud_color(theme::muted, ink), current.detail.c_str());
    }
}
