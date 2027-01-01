#include "av/sim/buy_menu.hpp"

#include <algorithm>
#include <array>

namespace av::sim {
namespace {

using namespace std::string_view_literals;

constexpr std::array sidearms{"classic"sv, "shorty"sv, "frenzy"sv, "ghost"sv, "bandit"sv,
                              "sheriff"sv, "headhunter"sv};
constexpr std::array smgs{"stinger"sv, "spectre"sv};
constexpr std::array shotguns{"bucky"sv, "judge"sv};
constexpr std::array rifles{"bulldog"sv, "guardian"sv, "warden"sv, "phantom"sv, "vandal"sv};
constexpr std::array snipers{"marshal"sv, "outlaw"sv, "operator"sv, "tourdeforce"sv};
constexpr std::array machineGuns{"ares"sv, "odin"sv};
constexpr std::array armors{"light"sv, "regen"sv, "heavy"sv};

const std::array<BuyGroup, 7> groups{{
    {0, "Sidearms", sidearms},
    {1, "SMGs", smgs},
    {1, "Shotguns", shotguns},
    {2, "Rifles", rifles},
    {3, "Snipers", snipers},
    {3, "Machine guns", machineGuns},
    {4, "Armor", armors},
}};

std::string text(const nlohmann::json& object, const char* key)
{
    const auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string{};
}

void trim(nlohmann::json& store)
{
    while (store.size() > maxDrillLoadouts) {
        auto oldest = store.begin();
        for (auto it = store.begin(); it != store.end(); ++it) {
            if (it->value("at", std::int64_t{}) < oldest->value("at", std::int64_t{})) oldest = it;
        }
        store.erase(oldest.key());
    }
}

}

std::span<const BuyGroup> buy_groups() { return groups; }

bool buy_is_armor(std::string_view id) { return std::ranges::find(armors, id) != armors.end(); }

bool buy_is_gun(std::string_view id)
{
    return std::ranges::any_of(groups, [&](const BuyGroup& group) {
        return group.column != 4 && std::ranges::find(group.items, id) != group.items.end();
    });
}

bool buy_is_deathmatch_gun(std::string_view id)
{
    // DeathmatchGameStore offers the standard guns without character abilities.
    return id != "headhunter" && id != "tourdeforce" && buy_is_gun(id);
}

bool buy_is_sidearm(std::string_view id)
{
    return std::ranges::find(sidearms, id) != sidearms.end();
}

std::string buy_name(std::string_view id)
{
    if (id == "tourdeforce") return "Tour de Force";
    std::string name(id);
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] -= 'a' - 'A';
    if (buy_is_armor(id)) name += " armor";
    return name;
}

std::string_view buy_category(std::string_view id)
{
    for (const auto& group : groups) {
        if (std::ranges::find(group.items, id) != group.items.end()) return group.title;
    }
    return "Rifles";
}

void remember_buy(nlohmann::json& store, const std::string& drill, std::string_view item,
                  const BuyOriginal& original, std::int64_t at)
{
    if (!store.is_object()) store = nlohmann::json::object();
    auto entry = store.contains(drill) && store[drill].is_object()
        ? store[drill] : nlohmann::json::object();
    if (buy_is_armor(item)) {
        if (item == original.armor) entry.erase("armor");
        else entry["armor"] = item;
    } else {
        const bool side = buy_is_sidearm(item);
        std::string keep;
        for (const auto* key : {"gun", "other"}) {
            const auto held = text(entry, key);
            if (keep.empty() && !held.empty() && buy_is_sidearm(held) != side) keep = held;
        }
        entry.erase("gun");
        entry.erase("other");
        entry.erase("hold");
        if (item == original.gun || (item == "classic" && !buy_is_sidearm(original.gun))) {
            if (!keep.empty()) {
                entry["gun"] = keep;
                entry["hold"] = side ? "secondary" : "primary";
            }
        } else {
            entry["gun"] = item;
            if (!keep.empty()) entry["other"] = keep;
        }
    }
    if (!entry.contains("gun") && !entry.contains("armor")) {
        store.erase(drill);
        return;
    }
    entry["at"] = at;
    store[drill] = std::move(entry);
    trim(store);
}

nlohmann::json carried_buy(const nlohmann::json& store, const std::string& drill,
                           const BuyOriginal& original)
{
    auto carried = nlohmann::json::object();
    if (!store.is_object() || !store.contains(drill) || !store[drill].is_object()) return carried;
    const auto& entry = store[drill];
    const auto usable = [&](const char* key) {
        const auto gun = text(entry, key);
        return buy_is_gun(gun) && gun != original.gun ? gun : std::string{};
    };
    const auto bought = usable("gun");
    const auto other = usable("other");
    if (!bought.empty()) {
        carried["gun"] = bought;
        if (!other.empty() && buy_is_sidearm(other) != buy_is_sidearm(bought)) {
            carried["other"] = other;
        }
        const auto hold = text(entry, "hold");
        if (hold == "primary" || hold == "secondary") carried["hold"] = hold;
    } else if (!other.empty()) {
        carried["gun"] = other;
    }
    const auto armor = text(entry, "armor");
    if (buy_is_armor(armor) && armor != original.armor) carried["armor"] = armor;
    return carried;
}

std::string buy_carry_text(const nlohmann::json& carried)
{
    if (carried.empty()) return "Guns and armor you buy here carry over to this task's next run";
    std::string items;
    for (const auto* key : {"gun", "other", "armor"}) {
        const auto id = text(carried, key);
        if (id.empty()) continue;
        if (!items.empty()) items += " \xC2\xB7 ";
        items += buy_name(id);
    }
    return "Next run starts with: " + items
        + ". Pick the items marked scene default to switch back";
}

}
