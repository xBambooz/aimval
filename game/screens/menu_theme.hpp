#pragma once

// Menu themes. Stylesheets keep the openVaim palette; it is swapped for the chosen theme as they load.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace aimval {

struct Theme {
    std::string_view name;
    std::string_view ink, panel, raised, text, muted, accent, on_accent;
};

inline constexpr std::array<Theme, 12> themes{{
    {"AimVal Red", "#0e0d11", "#17151b", "#201c23", "#f5f0f2", "#bfb2bb", "#ff4655", "#0e0d11"},
    {"Matt", "#0f0d0c", "#171513", "#201d1a", "#f3efeb", "#b4ada6", "#f5975c", "#1a0e06"},
    {"Emerald", "#0c0d0f", "#141618", "#1b1e21", "#eef0f2", "#aab0b7", "#5dde89", "#07160e"},
    {"Violet", "#0e0c13", "#16141d", "#1f1c28", "#efedf7", "#afabc0", "#a78bfa", "#130b25"},
    {"Ice", "#0a0e11", "#121820", "#19212b", "#edf3f7", "#a6b2bd", "#67d8ff", "#06161d"},
    {"Ember", "#110c0a", "#1a1411", "#241c18", "#f6efeb", "#bbaca4", "#ff9b62", "#211006"},
    {"Mono", "#0d0d0e", "#161617", "#1f1f21", "#f1f1f3", "#ababb1", "#f1f1f3", "#09090b"},
    {"OLED", "#000000", "#090909", "#141414", "#f2f2f2", "#b8b8b8", "#eeeeee", "#000000"},
    {"Catppuccin Mocha", "#1e1e2e", "#181825", "#313244", "#cdd6f4", "#bac2de", "#cba6f7", "#1e1e2e"},
    {"Catppuccin Macchiato", "#24273a", "#1e2030", "#363a4f", "#cad3f5", "#b8c0e0", "#c6a0f6", "#24273a"},
    {"Catppuccin Frapp\xC3\xA9", "#303446", "#292c3c", "#414559", "#c6d0f5", "#b5bfe2", "#ca9ee6", "#303446"},
    {"Light", "#f2f2ef", "#ffffff", "#f6f6f3", "#17181a", "#45484e", "#c4581f", "#15110e"},
}};

// "System" follows the Windows app mode. An unknown saved name shows as AimVal Red.
inline const Theme& resolve_theme(std::string_view name, bool system_dark)
{
    if (name == "System") {
        return system_dark ? themes.front() : themes.back();
    }
    const auto it = std::find_if(themes.begin(), themes.end(),
                                 [&](const Theme& theme) { return theme.name == name; });
    return it != themes.end() ? *it : themes.front();
}

inline std::string mix_color(std::string_view from, std::string_view to, int percent)
{
    const auto channel = [](std::string_view hex, int i) {
        return int(std::strtol(std::string(hex.substr(1 + i * 2, 2)).c_str(), nullptr, 16));
    };
    char out[8];
    int rgb[3];
    for (int i = 0; i < 3; ++i) {
        rgb[i] = channel(from, i) + (channel(to, i) - channel(from, i)) * percent / 100;
    }
    std::snprintf(out, sizeof(out), "#%02x%02x%02x", rgb[0], rgb[1], rgb[2]);
    return out;
}

// The theme color that replaces a stylesheet color, or empty to keep it (rank, team and status colors).
inline std::string themed_color(std::string_view hex, const Theme& theme)
{
    const auto is = [hex](std::initializer_list<std::string_view> list) {
        return std::find(list.begin(), list.end(), hex) != list.end();
    };
    if (is({"#090b0f", "#0c0e13", "#0b0d12", "#0b0d11", "#0e1117"})) return std::string(theme.ink);
    if (is({"#10131a", "#12151b", "#12161d", "#161a21"})) return std::string(theme.panel);
    if (is({"#171b23", "#1a1f29", "#1c2027"})) return std::string(theme.raised);
    if (is({"#1e232d", "#252b36"})) return mix_color(theme.raised, theme.text, 8);
    if (is({"#272d39", "#2b3240"})) return mix_color(theme.panel, theme.text, 12);
    if (is({"#343b4a", "#4a5160"})) return mix_color(theme.panel, theme.text, 17);
    if (is({"#f4f5f7", "#d6d9df", "#c9ced8", "#ffffff", "#fff"})) return std::string(theme.text);
    if (is({"#9aa1ae", "#8b919d", "#6b7280", "#59606b", "#5b6270"})) return std::string(theme.muted);
    if (is({"#ff4655", "#c42f3c"})) return std::string(theme.accent);
    if (is({"#ff6b77", "#ff5964"})) return mix_color(theme.accent, theme.text, 20);
    if (hex == "#d93647") return mix_color(theme.accent, theme.ink, 18);
    // Text on an accent fill, marked in theme.rcss because plain white means page text.
    if (hex == "#fefefe") return std::string(theme.on_accent);
    return {};
}

// Rewrites #rgb, #rrggbb(aa) and rgba() colors in a stylesheet.
inline std::string recolor(std::string_view css, const Theme& theme)
{
    const auto is_hex = [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; };
    std::string out;
    out.reserve(css.size());
    for (std::size_t i = 0; i < css.size();) {
        if (css[i] == '#') {
            std::size_t end = i + 1;
            while (end < css.size() && is_hex(css[end])) ++end;
            const std::size_t length = end - i - 1;
            if (length == 3 || length == 6 || length == 8) {
                std::string hex(css.substr(i, length == 8 ? 7 : end - i));
                for (char& c : hex) c = char(std::tolower(static_cast<unsigned char>(c)));
                if (const auto color = themed_color(hex, theme); !color.empty()) {
                    out += color;
                    if (length == 8) out += css.substr(end - 2, 2);
                    i = end;
                    continue;
                }
            }
        } else if (css.substr(i, 5) == "rgba(") {
            const std::size_t end = css.find(')', i);
            int r{}, g{}, b{};
            float a{};
            if (end != std::string_view::npos &&
                std::sscanf(std::string(css.substr(i, end - i)).c_str(), "rgba(%d, %d, %d, %f", &r, &g, &b, &a) == 4) {
                char hex[8];
                std::snprintf(hex, sizeof(hex), "#%02x%02x%02x", r, g, b);
                if (const auto color = themed_color(hex, theme); !color.empty()) {
                    char alpha[3];
                    std::snprintf(alpha, sizeof(alpha), "%02x",
                                  int(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f));
                    out += color;
                    out += alpha;
                    i = end + 1;
                    continue;
                }
            }
        }
        out += css[i++];
    }
    return out;
}

// The browser brightens the full preview on hover. Apply its filter to the flat paint colors.
inline std::string theme_preview_styles()
{
    const auto bright = [](std::string_view hex) {
        const auto rgb = std::strtoul(hex.data() + 1, nullptr, 16);
        const auto channel = [rgb](unsigned shift) {
            return std::min(255ul, (((rgb >> shift) & 255ul) * 112 + 50) / 100);
        };
        return std::format("#{:02x}{:02x}{:02x}", channel(16), channel(8), channel(0));
    };
    std::string css;
    for (std::size_t i = 0; i < themes.size(); ++i) {
        const auto& theme = themes[i];
        const auto selector = std::format(".theme-preview-{}", i);
        for (const bool hover : {false, true}) {
            const auto scope = hover ? "button.theme-card:hover " + selector : selector;
            const auto color = [&](std::string_view hex) { return hover ? bright(hex) : std::string(hex); };
            css += std::format("\n{} {{ background-color: {}; color: {}; }}", scope, color(theme.ink), color(theme.text));
            for (const auto& [part, hex] : {std::pair{".theme-block", theme.raised}, std::pair{".theme-text", theme.text},
                                           std::pair{".theme-muted", theme.muted}, std::pair{".theme-accent", theme.accent}}) {
                css += std::format("\n{} {} {{ background-color: {}; }}", scope, part, color(hex));
            }
        }
    }
    return css;
}

// Menu assets as the chosen theme shows them.
inline std::string themed_asset(std::string_view name, std::string content, const Theme& theme)
{
    const auto replace = [&content](std::string_view from, std::string_view to) {
        for (auto at = content.find(from); at != std::string::npos; at = content.find(from, at + to.size())) {
            content.replace(at, from.size(), to);
        }
    };
    if (name.ends_with(".rcss")) {
        content = recolor(content, theme);
        // Loading hero photos are on a fixed dark cinematic scrim. Never tint
        // their texels with the chosen menu text color (especially Light).
        if (name.ends_with("player.rcss"))
            content += "\n.loading-photo { image-color: #ffffffff; }\n";
        if (name.ends_with("pause.rcss")) {
            content += std::format("\n.pause-panel .pause-actions button.es-primary:hover, "
                                   ".pause-panel .pause-actions button.es-primary:focus-visible {{ background-color: {}; }}\n",
                                   mix_color(theme.accent, "#ffffff", 17));
        }
        if (name.ends_with("screens.rcss")) {
            content += theme_preview_styles();
            if (theme.name == "Light") {
                content += "\n.st-lab-page .st-tab.es-red-wash .st-tab-name { color: #9b4019; }\n";
            }
        }
        // The logo keeps a white V, so Light puts it on a dark tile.
        if (theme.name == "Light" && name.ends_with("theme.rcss")) {
            content += "\n#brand-logo { background-color: #17151b; border-radius: 4px; }"
                       "\n#lab-header button.on { color: #9b4019; }"
                       "\n#lab-header button.on .lab-icon { image-color: #9b4019; }\n";
        }
        // These labels sit on the dark scrim over map photos in every theme.
        if (theme.name == "Light" && name.ends_with("lobby.rcss")) {
            content += "\n.ml-fanhead, .ml-band-nm.es-text, .ml-scene-title, .ml-banner-name { color: #f4f5f7; }"
                       "\n.ml-band-n, .ml-band-nm.es-soft, .ml-scene-count, .ml-banner-ch, .ml-banner-count { color: #c9ced8; }"
                       "\n.ml-picker .es-line { border-color: #272d39; }\n";
        }
    } else if (name.ends_with("aimval-logo.svg")) {
        replace("#ff0000", theme.accent);
    } else if (name.ends_with("aimval-text-logo-white.svg")) {
        replace("#ffffff", theme.text);
    }
    return content;
}

}
