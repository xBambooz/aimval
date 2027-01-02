#pragma once

#include "av/net/deathmatch_phase.hpp"
#include "av/sim/buy_menu.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// RML for the buy menu. Header only so tests can render it offscreen without the client.
namespace aimval {

// The game sounds a tile when the mouse enters it: once per entry, never for a redraw under a
// resting pointer, and never because the menu opened under one.
struct BuyHoverSound {
    std::string tile;
    std::optional<std::pair<int, int>> rest;
    bool moved{};
    void pointer(int x, int y)
    {
        if (!rest) rest.emplace(x, y);
        else if (*rest != std::pair{x, y}) moved = true;
    }
    // Takes the element under the mouse and says whether to play the sound.
    // A template so this header needs no RmlUi include, which clashes with windows.h macros.
    template <class Element> bool over(Element* element)
    {
        while (element && !element->HasAttribute("item")) element = element->GetParentNode();
        auto id = element ? element->template GetAttribute<std::string>("item", {}) : std::string{};
        if (id == tile) return false;
        tile = std::move(id);
        return moved && !tile.empty();
    }
};

namespace buy_view {

inline std::string escape(std::string_view value)
{
    std::string out;
    for (const char c : value) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '\'') out += "&#39;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

inline std::string number(double value)
{
    auto text = std::format("{:.2f}", value);
    while (text.back() == '0') text.pop_back();
    if (text.back() == '.') text.pop_back();
    return text;
}

// A negative fill leaves the bar out: AimVal has no scale for that stat.
inline std::string card(std::string_view title, const std::string& value, std::string_view unit, double fill)
{
    const auto bar = fill < 0 ? std::string{} : std::format(
        "<div class='buy-track'><div style='width: {:.1f}%;'></div></div>", std::clamp(fill, 0.0, 1.0) * 100);
    return std::format("<div class='buy-card'><div class='buy-card-head'>{}</div><div class='buy-value'>{}</div>"
                       "<div class='buy-unit'>{}</div>{}</div>", title, value, unit, bar);
}

}

// Stretched 4:3 is narrower than the game's columns plus stats panel, so width can set the scale.
inline float buy_menu_ratio(unsigned width, unsigned height)
{
    return std::min(height / 1080.f, width / 1536.f);
}

// State is Menus' BuyState. icon(id) returns the texture path or an empty string.
template <typename State, typename Icon>
std::string buy_detail_html(const std::string& id, const State& state, const nlohmann::json& data,
                            const Icon& icon)
{
    using buy_view::card;
    using buy_view::number;
    const bool armor = av::sim::buy_is_armor(id);
    auto html = std::format("<div class='buy-dhead'><div class='buy-dname'>{}</div><div class='buy-dcat'>{}</div></div>",
                            buy_view::escape(av::sim::buy_name(id)), av::sim::buy_category(id));
    if (armor) {
        const auto& values = data.at("armor").at(id);
        const double points = values.at(0), absorb = values.at(1), pool = values.at(2);
        if (const auto path = icon(id); !path.empty()) {
            html += std::format("<div class='buy-dicon' style='decorator:image({} contain)'></div>",
                                buy_view::escape(path));
        }
        html += "<div class='buy-cards'>"
            + card("Armor value", number(points), "points", points / 50)
            + card("Damage absorbed", std::format("{}%", std::lround(absorb * 100)), "of each hit", absorb)
            + "</div>";
        html += std::format("<div class='buy-note'>{}</div>", pool > 0
            ? std::format("Armor takes damage first; 3 s after leaving combat it refills from a "
                          "{}-point regeneration pool.", number(pool))
            : std::format("Armor absorbs {}% of each hit and breaks after absorbing {} points.",
                          std::lround(absorb * 100), number(points)));
    } else if (data.at("weapons").contains(id)) {
        const auto& stats = data.at("weapons").at(id);
        const double rate = stats.at("fireRatePerSecond"), magazine = stats.at("magazineSize");
        const double run = stats.at("baseRunSpeedMetersPerSecond");
        const int pellets = stats.at("pelletsPerShot");
        const auto& ranges = stats.at("damageByDistance");
        html += "<div class='buy-cards'>"
            + card("Fire rate", number(rate), "rds/sec", rate / 16)
            + card("Run speed", number(run), "m/sec", run / 5.74)
            + card("Reload speed", number(stats.at("reloadSeconds")), "sec", -1)
            + card("Magazine", number(magazine), "rds", magazine / 50)
            + "</div>";
        html += "<div class='buy-table'><div class='buy-row buy-rowhead'><span class='buy-part'>Damage</span>";
        for (const auto& band : ranges) {
            html += std::format("<span>{}-{}m</span>", number(band.at("startMeters")), number(band.at("endMeters")));
        }
        html += "</div>";
        for (const auto& [part, title] : std::array<std::array<const char*, 2>, 3>{
                 {{"head", "Head"}, {"body", "Body"}, {"legs", "Legs"}}}) {
            html += std::format("<div class='buy-row'><span class='buy-part'>{}</span>", title);
            for (const auto& band : ranges) {
                html += std::format("<span>{}</span>", std::lround(band.at(part).template get<double>()));
            }
            html += "</div>";
        }
        html += "</div>";
        if (pellets > 1) {
            html += std::format("<div class='buy-note'>Damage per pellet; {} pellets per shot</div>", pellets);
        }
    }
    const bool owned = id == (armor ? state.armor : state.gun);
    html += std::format("<div class='buy-dfoot{}'>{}</div>", owned ? " es-owned" : "",
        owned ? (armor ? "Already equipped" : "Using this one")
              : (armor ? "Click a slot to equip" : "Click a slot to switch"));
    return html;
}

// bought and refused name the tile that plays the purchase or refusal animation.
template <typename State, typename Icon>
std::string buy_menu_html(const State& state, const nlohmann::json& data, const std::string& hovered,
                          const Icon& icon, std::string_view bought = {}, std::string_view refused = {},
                          av::net::DeathmatchPhase phase = av::net::DeathmatchPhase::any)
{
    std::array<std::string, 5> columns;
    const auto available = [&](std::string_view id) {
        return !state.deathmatch || (av::sim::buy_is_deathmatch_gun(id) && av::net::deathmatch_can_equip(phase, id));
    };
    for (const auto& group : av::sim::buy_groups()) {
        const bool armor = group.column == 4;
        if ((state.deathmatch || state.guns_only) && armor) continue;
        const auto count = std::ranges::count_if(group.items, available);
        if (!count) continue;
        auto& column = columns[static_cast<std::size_t>(group.column)];
        column += std::format("<section class='buy-group' style='flex-grow: {};'><h2>{}</h2>",
                              count, buy_view::escape(group.title));
        for (const auto item : group.items) {
            if (!available(item)) continue;
            const std::string id(item);
            const bool owned = id == (armor ? state.armor : state.gun);
            const bool original = id == (armor ? state.original.armor : state.original.gun);
            const auto path = icon(id);
            const auto art = path.empty() ? std::string{} : std::format(
                "<div class='buy-art' style='decorator:image({} contain)'></div>", buy_view::escape(path));
            column += std::format("<button action='{}' item='{}' class='buy-tile{}{}{}' aria-pressed='{}'>"
                "{}<div class='buy-wipe'></div><div class='buy-label'>{}<div class='buy-name'>{}</div></div></button>",
                armor ? "buy-armor" : "buy-weapon", id, id == bought ? " buy-bought" : "",
                id == refused ? " buy-refused" : "", owned || original ? " buy-chipped" : "",
                owned ? "true" : "false", art,
                owned ? "<div class='buy-chips'>In use</div>" : original ? "<div class='buy-chips'>Default</div>" : "",
                buy_view::escape(av::sim::buy_name(id)));
        }
        column += "</section>";
    }
    std::string html = "<div class='buy-grid'>";
    for (std::size_t index = 0; index < columns.size(); ++index) {
        if (!columns[index].empty())
            html += std::format("<div class='buy-column buy-col-{}'>{}</div>", index, columns[index]);
    }
    const auto shown = !hovered.empty() && available(hovered) ? hovered
        : av::sim::buy_is_gun(state.gun) ? std::string(state.gun) : std::string("vandal");
    html += "</div><div id='buy-detail'>" + buy_detail_html(shown, state, data, icon) + "</div>";
    if (!state.notice.empty()) html += "<div class='buy-foot es-red'>" + buy_view::escape(state.notice) + "</div>";
    else if (!state.carry.empty()) html += "<div class='buy-foot'>" + buy_view::escape(state.carry) + "</div>";
    return html;
}

} // namespace aimval
