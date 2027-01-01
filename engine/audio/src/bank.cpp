#include "av/audio/bank.hpp"
#include "av/audio/ability_cues.hpp"
#include "av/audio/hush_cues.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/skin_family.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <exception>
#include <format>
#include <glm/geometric.hpp>
#include <numbers>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace av::audio {
namespace {

// QuietSneaker Run, Land and Jump share their respective Wwise bus trims.
// The mixer already applies -6 dB of the -20 dB first-person trim.
constexpr float own_foley_gain = .199526f;
constexpr float remote_foley_gain = .446684f; // FS_Enemies, -7 dB
constexpr float ally_foley_gain = .316228f; // FS_Allies, -10 dB

struct Skin {
    std::string_view weapon, id, directory, fire, kill_extension;
    float fire_gain, kill_gain;
    unsigned variants = 1;
};

Skin skin_view(const LocalSkin& skin)
{
    return {skin.weapon, skin.id, skin.directory, skin.fire, skin.kill_extension,
            skin.fire_gain, skin.kill_gain, skin.variants};
}

// Upstream app/local-customization.js:31-73,91-157 @ f74986c. Fire gains are a shared .8 trim
// on top of fire_level_gain, which matches each clip to its gun's VALORANT level.
constexpr Skin skins[] = {
    {"vandal", "rgx-vandal-", "rgx-vandal-yellow", "fire", ".wav", .8f, .46f},
    {"vandal", "gaia-vandal-", "gaia-vandal-orange", "fire", ".mp3", .8f, .65f},
    {"vandal", "champions-vandal", "champions-vandal", "fire", ".mp3", .8f, .65f},
    {"vandal", "primordium-vandal", "primordium-vandal", "fire", ".mp3", .8f, .65f},
    {"vandal", "kuronami-vandal-", "kuronami-vandal-white", "fire", ".mp3", .8f, .65f, 5},
    {"phantom", "blastx-phantom", "blastx-phantom", "fire", ".mp3", .8f, .65f},
    {"phantom", "recon-phantom", "recon-phantom", "", ".mp3", .8f, .65f},
    {"phantom", "recon-phantom-red", "recon-phantom", "", ".mp3", .8f, .65f},
    {"phantom", "helix-phantom-purple", "helix-phantom-purple", "fire", ".mp3", .8f, .65f},
    // app/local-customization.js (mystbloom-phantom-audio-v1) @e2f5531.
    {"phantom", "mystbloom-phantom", "mystbloom-phantom", "fire", ".mp3", .8f, .65f, 5},
    // app/local-customization.js (phaseguard-ghost-v1) @e2f5531. Default kill sounds.
    {"ghost", "phaseguard-ghost", "phaseguard-ghost", "fire", "", .8f, .65f, 5},
    {"sheriff", "arcane-sheriff", "arcane-sheriff-kills", "", ".mp3", .8f, .65f},
    {"sheriff", "singularity-sheriff", "singularity-sheriff", "fire", ".mp3", .8f, .65f},
    {"operator", "rogue-operator", "rogue-operator", "fire", ".mp3", .8f, .52f},
    {"guardian", "prime-guardian", "prime-guardian", "fire", ".mp3", .8f, .65f},
    {"tourdeforce", "", "tour-de-force", "fire-", "", .8f, 0, 5},
    {"bucky", "", "bucky-alt", "fire-", "", .8f, 0, 3},
};

constexpr Skin default_kills{"", "", "default-kills", "", ".mp3", 0, .65f};

// Upstream app/site/next/js/Dc2Dm9E6.js:2 @ f74986c (Ge, zl and cb).
constexpr std::array base_fire{
    "media/ares.BTWE41Th.ogg", "media/bucky.BwpOH9ii.ogg", "media/bulldog.DYyeePj8.ogg",
    "media/classic.C0xdLy3g.ogg", "media/frenzy.CPCCotj4.ogg", "media/ghost.bDsVUSsi.ogg",
    "media/guardian.B4hqXqQM.ogg", "media/judge.mTlsZNvz.ogg", "media/marshal.B5UVoP4O.ogg",
    "media/odin.DWFsc191.ogg", "media/operator.BQcYlBwz.ogg", "media/outlaw.CVtJL3l5.ogg",
    "media/phantom.DuBbxa-f.ogg", "media/sheriff.d3cDEaxR.ogg", "media/shorty.CN_gaLGI.ogg",
    "media/spectre.CC369F-w.ogg", "media/stinger.9Uplg-EB.ogg", "media/vandal.rgT5EY0P.ogg"
};
constexpr auto vandal_fallback = "aim-audio/default-weapons/vandal.ogg";
constexpr auto guardian_reload = "media/prime-guardian/reload.wav";
constexpr auto headhunter_equip = "media/headhunter/equip.wav";
constexpr auto classic_equip = "media/default-classic/equip.wav";
// Upstream app/fan-audio.js:4-5,41-49 @ f74986c.
constexpr std::array headhunter_fire{
    "media/headhunter/fire-1.wav", "media/headhunter/fire-2.wav",
    "media/headhunter/fire-3.wav", "media/headhunter/fire-4.wav"
};
// Upstream app/site/media/{warden,bandit}/fire-*.wav and Dc2Dm9E6.js @ 91eb5be.
constexpr std::array warden_fire{
    "media/warden/fire-1.wav", "media/warden/fire-2.wav",
    "media/warden/fire-3.wav", "media/warden/fire-4.wav", "media/warden/fire-5.wav"
};
constexpr std::array bandit_fire{
    "media/bandit/fire-1.wav", "media/bandit/fire-2.wav",
    "media/bandit/fire-3.wav", "media/bandit/fire-4.wav", "media/bandit/fire-5.wav"
};
// Upstream app/site/next/js/OkAdunfX.js:33 @ f74986c (Bl, Ap, Sp, Gl).
constexpr std::array footsteps{
    "media/step-01.BOutsWVR.ogg", "media/step-02.BnEdArmS.ogg", "media/step-03.BPvFd04g.ogg",
    "media/step-04.CrtjhW-m.ogg", "media/step-05.DMRjDcrI.ogg", "media/step-06.BfaGeNG6.ogg",
    "media/step-07.BtAXwPeT.ogg"
};
constexpr auto landing = "media/land-01.Bwh2_heJ.ogg";
// Upstream app/site/aim-audio/grid-targets.mjs:1-27 @ f74986c.
constexpr auto grid_hit = "aim-audio/grid-targets/01-saya-spawn.ogg";

// port: app/fan-audio.js:14-18,22,55-60 @91eb5be
constexpr float melee_ext_gain = .8f;
// port: app/fan-audio.js:20-28 @91eb5be. Every skin maps to one of these folders; the clip
// names are read from each folder's actions.json instead of a hard-coded list (app/fan-audio.js:33-35).
constexpr std::array melee_packs{
    "melee-tactical",        "melee-prime-axe",   "melee-soulstrife",  "melee-kuronami",
    "melee-prime-kunai",     "melee-xenohunter",  "melee-champions-2024",
    "melee-champions-2021",  "melee-vct-2025",    "melee-vct-2026",    "melee-naru-kami",
    "melee-phaseguard-splitter", "melee-ruined-king-blade", "melee-onimaru-kunitsuna",
    "melee-suit-of-aeris",
};

constexpr std::array rifle_folders{
    "default-vandal", "champions-vandal", "rgx-vandal-yellow", "gaia-vandal-orange",
    "primordium-vandal", "kuronami-vandal-white", "prime-vandal", "rogue-vandal",
    "evori-vandal", "solarstride-vandal", "vct-2025-vandal", "singularity-vandal",
    "prelude-vandal", "default-phantom", "blastx-phantom", "oni-phantom",
    "helix-phantom-purple", "recon-phantom", "default-operator", "rogue-operator",
    "mystbloom-phantom"
};

bool matches(std::string_view weapon, std::string_view id, std::string_view skin_weapon,
             std::string_view skin_id)
{
    return weapon == skin_weapon && !skin_id.empty() &&
           (id == skin_id || ((skin_id.ends_with('-') || skin_id == "primordium-vandal" ||
                               skin_id == "mystbloom-phantom")
                              && id.starts_with(skin_id)));
}

bool is_explicit_standard_audio(const LocalSkin& local, std::string_view weapon, std::string_view id)
{
    return weapon == local.weapon && id.ends_with(av::skin::standard_suffix) &&
        local.id.ends_with('-') && id == std::string_view(local.id).substr(0, local.id.size() - 1);
}

bool local_owns_selection(const LocalSkin* local, std::string_view weapon, std::string_view id)
{
    return local && (matches(weapon, id, local->weapon, local->id) ||
                     is_explicit_standard_audio(*local, weapon, id));
}

std::optional<Skin> find_skin(const LocalSkin* local, std::string_view weapon,
                              std::string_view id)
{
    const bool owns_selection = local_owns_selection(local, weapon, id);
    if (owns_selection && (!local->optional || !local->fire.empty())) return skin_view(*local);
    const auto family = id == "champions-vandal-mvp"
        ? std::string_view{"champions-vandal"} : av::skin::standard_stem(id);
    for (const auto& skin : skins) {
        if (matches(weapon, id, skin.weapon, skin.id) ||
            matches(weapon, family, skin.weapon, skin.id)) {
            return skin;
        }
    }
    return owns_selection ? std::optional{skin_view(*local)} : std::nullopt;
}

std::string media(const Skin& skin, const std::string& name)
{
    return "media/" + std::string(skin.directory) + "/" + name;
}

std::string media(const LocalSkin& skin, const std::string& name)
{
    return "media/" + skin.directory + "/" + name;
}

const LocalSkin* find_local(const std::vector<LocalSkin>& local, std::string_view weapon,
                            std::string_view id)
{
    if (id.ends_with(av::skin::standard_suffix)) {
        for (const auto& skin : local) {
            if (is_explicit_standard_audio(skin, weapon, id)) return &skin;
        }
    }
    for (const auto& skin : local) {
        // Older Standard selections store the bare family ID.
        if (matches(weapon, id, skin.weapon, skin.id) ||
            (skin.optional && weapon == skin.weapon && skin.id.ends_with('-') &&
             id == std::string_view(skin.id).substr(0, skin.id.size() - 1))) {
            return &skin;
        }
    }
    return nullptr;
}

std::string fire_path(const Skin& skin, unsigned variant)
{
    auto name = std::string(skin.fire);
    if (skin.variants > 1) {
        name += std::to_string(variant + 1);
    }
    return media(skin, name + ".wav");
}

std::string kill_path(const Skin& skin, unsigned variant, bool headshot = false)
{
    return media(skin, "kill" + std::to_string(variant + 1) +
                       (headshot ? "-headshot" : "") + std::string(skin.kill_extension));
}

std::string hit_path(bool head, unsigned variant)
{
    return std::string("aim-audio/hit-feedback/") + (head ? "head" : "body") +
           std::to_string(variant + 1) + ".wav";
}

std::string victim_hit_path(std::string_view prefix, unsigned variant)
{
    return std::string("media/hit-feedback/") + std::string(prefix) +
           std::to_string(variant + 1) + ".wav";
}

int pick_avoid_repeat(std::mt19937& random, int count, int& previous)
{
    auto index = std::uniform_int_distribution(0, count - (previous >= 0 ? 2 : 1))(random);
    if (previous >= 0 && index >= previous) {
        ++index;
    }
    previous = index;
    return index;
}

std::string ambient_key(std::string value)
{
    if (value.starts_with("Play_")) value.erase(0, 5);
    if (const auto suffix = value.find(" (SFX)"); suffix != std::string::npos) {
        value.erase(suffix);
    }
    if (const auto first = value.find_first_not_of("0123456789_"); first != std::string::npos) {
        value.erase(0, first);
    }
    std::string key;
    for (const unsigned char c : value) {
        if (std::isalnum(c)) key.push_back(static_cast<char>(std::tolower(c)));
    }
    return key;
}

std::set<std::string> ambient_tokens(std::string value, std::string_view map)
{
    if (value.starts_with("Play_")) value.erase(0, 5);
    if (const auto suffix = value.find(" (SFX)"); suffix != std::string::npos) {
        value.erase(suffix);
    }
    if (const auto first = value.find_first_not_of("0123456789_"); first != std::string::npos) {
        value.erase(0, first);
    }
    std::string lower;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto c = static_cast<unsigned char>(value[i]);
        const auto previous = i ? static_cast<unsigned char>(value[i - 1]) : 0;
        const auto next = i + 1 < value.size() ? static_cast<unsigned char>(value[i + 1]) : 0;
        if (i && std::isupper(c) && (std::islower(previous) || std::isdigit(previous) ||
            (std::isupper(previous) && std::islower(next)))) {
            lower.push_back(' ');
        }
        lower.push_back(std::isalnum(c) ? static_cast<char>(std::tolower(c)) : ' ');
    }
    std::set<std::string> result;
    std::istringstream words(lower);
    for (std::string word; words >> word;) {
        if (word != "play" && word != "bg" && word != "bgfx" && word != "amb" && word != "emitter" &&
            word != map) result.insert(std::move(word));
    }
    // Duality's portal bed is extracted under its Wwise event name, Ether Arc.
    if (result.contains("portal")) result.insert("ether");
    if (result.contains("ether")) result.insert("portal");
    return result;
}

glm::vec3 ambient_position(const nlohmann::json& value)
{
    const auto x = value.at("x").get<float>();
    const auto y = value.at("y").get<float>();
    const auto z = value.at("z").get<float>();
    // AimVal map lights use {UE Y, UE Z, -UE X} in meters, with Y up.
    return {y * .01f, z * .01f, -x * .01f};
}

bool ambient_loop_hint(std::string_view event, std::string_view file)
{
    const auto has_loop = [](std::string_view value) {
        std::string lower(value);
        std::ranges::transform(lower, lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return lower.find("_loop") != std::string::npos || lower.ends_with("loop") ||
            lower.find("_bed") != std::string::npos || lower.find("_drone") != std::string::npos ||
            lower.find("_hum") != std::string::npos || lower.find("_lp") != std::string::npos;
    };
    return has_loop(event) || has_loop(file);
}

std::optional<unsigned> cue_index(std::string_view name)
{
    for (unsigned i = 0; i < cue_names.size(); ++i) {
        if (cue_names[i] == name) return i;
    }
    return std::nullopt;
}

}

namespace {

std::vector<FalloffPoint> read_points(const nlohmann::json& rows)
{
    std::vector<FalloffPoint> points;
    for (const auto& point : rows) {
        if (!point.is_array() || point.size() < 2 || point.size() > 3) continue;
        points.push_back({point[0].get<float>(), point[1].get<float>(),
                          point.size() == 3 ? point[2].get<unsigned>() : 4u});
    }
    return points;
}

void read_curve(const nlohmann::json& entry, FalloffCurve& curve)
{
    curve.range_m = entry.at("range_m").get<float>();
    curve.points = read_points(entry.at("points"));
    if (const auto lpf = entry.find("low_pass"); lpf != entry.end()) {
        curve.low_pass = read_points(*lpf);
    }
}

float sample_falloff(std::span<const FalloffPoint> points, float distance)
{
    if (points.empty() || distance < 0) return 0;
    if (distance <= points.front().at_m) return points.front().value;
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (distance < points[i].at_m) {
            const auto& a = points[i - 1];
            const auto& b = points[i];
            auto t = (distance - a.at_m) / (b.at_m - a.at_m);
            switch (a.interpolation) {
            case 0: { // Wwise Log3
                const float remaining = 1.f - t;
                t = 1.f - remaining * remaining * remaining;
                break;
            }
            case 1: t = std::sin(std::numbers::pi_v<float> * .5f * t); break;
            case 2: t *= (3.f - t) * .5f; break; // Log1
            case 6: t *= (t + 1.f) * .5f; break; // Exp1
            case 8: t = t * t * t; break; // Exp3
            case 7: t = 1.f - std::cos(std::numbers::pi_v<float> * .5f * t); break;
            case 9: t = 0.f; break;
            }
            return std::lerp(a.value, b.value, t);
        }
    }
    return points.back().value;
}

}

float FalloffCurve::sample(float distance) const
{
    return distance <= range_m ? sample_falloff(points, distance) : 0.f;
}

float FalloffCurve::low_pass_hz(float distance, float at_least) const
{
    const float percent = std::max(sample_falloff(low_pass, distance), at_least);
    // shortcut: fits Audiokinetic's published LPF table, replace with the v145 response if verified.
    if (percent <= 0.f) return 0.f;
    if (percent <= 30.f) return 20000.f - (13000.f / 30.f) * percent;
    return 7000.f * std::pow(6422.f / 7000.f, percent - 30.f);
}

namespace {

void report_surface_fallback(std::string_view kind, std::size_t id)
{
    log_once(LogLevel::warning, "audio: no " + std::string(kind) + " clips for " +
             std::string(step_surface_names[id]) + ", using the " +
             std::string(default_step_surface_name) + " set or the generic clips");
}

std::uint64_t splitmix64(std::uint64_t x) noexcept
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

void shuffle_perm(std::uint64_t actor_id, std::uint64_t block, std::size_t count,
                  std::array<std::size_t, 64>& perm) noexcept
{
    for (std::size_t i = 0; i < count; ++i) perm[i] = i;
    std::uint64_t state = splitmix64(actor_id ^ (block * 0x9e3779b97f4a7c15ULL));
    for (std::size_t i = count - 1; i > 0; --i) {
        state = splitmix64(state);
        std::swap(perm[i], perm[state % (i + 1)]);
    }
}

// Stateless deterministic variant index from (actor_id, event_seq) that never repeats back-to-back.
std::size_t deterministic_variant_index(std::uint64_t actor_id, std::uint64_t event_seq,
                                        std::size_t count) noexcept
{
    if (count <= 1) return 0;
    if (count == 2) return static_cast<std::size_t>((splitmix64(actor_id) ^ event_seq) & 1ULL);
    if (count > 64) {
        std::size_t stride = 1 + static_cast<std::size_t>(splitmix64(actor_id) % (count - 1));
        while (std::gcd(stride, count) != 1) stride = (stride + 1) % count;
        if (stride == 0) stride = 1;
        return (static_cast<std::size_t>(splitmix64(actor_id) % count) +
                static_cast<std::size_t>(event_seq % count) * stride) % count;
    }
    std::array<std::size_t, 64> perm{};
    const auto block = event_seq / count;
    const auto pos = static_cast<std::size_t>(event_seq % count);
    shuffle_perm(actor_id, block, count, perm);
    if (block > 0) {
        std::array<std::size_t, 64> prev{};
        shuffle_perm(actor_id, block - 1, count, prev);
        if (perm[0] == prev[count - 1]) std::swap(perm[0], perm[1]);
    }
    return perm[pos];
}

float deterministic_unit(std::uint64_t actor_id, std::uint64_t event_seq) noexcept
{
    const auto h = splitmix64(actor_id ^ (event_seq * 0xbf58476d1ce4e5b9ULL) ^ 0x94d049bb133111ebULL);
    return static_cast<float>(h >> 40) * (1.f / 16777216.f);
}

std::string_view ascii_lower_stack(std::string_view input, std::array<char, 64>& buffer) noexcept
{
    if (input.size() > buffer.size()) return {};
    const auto len = input.size();
    for (std::size_t i = 0; i < len; ++i) {
        const auto c = static_cast<unsigned char>(input[i]);
        buffer[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    }
    return std::string_view(buffer.data(), len);
}

std::optional<std::size_t> parse_gait_index(std::string_view key) noexcept
{
    if (key == "walk") return static_cast<std::size_t>(av::StepGait::walk);
    if (key == "run") return static_cast<std::size_t>(av::StepGait::run);
    if (key == "crouch_walk") return static_cast<std::size_t>(av::StepGait::crouch_walk);
    if (key == "jump") return static_cast<std::size_t>(av::StepGait::jump);
    if (key == "land") return static_cast<std::size_t>(av::StepGait::land);
    return std::nullopt;
}

std::optional<std::size_t> parse_viewpoint_index(std::string_view key) noexcept
{
    if (key == "local_1p") return static_cast<std::size_t>(av::AudioViewpoint::local_1p);
    if (key == "spectator_1p") return static_cast<std::size_t>(av::AudioViewpoint::spectator_1p);
    if (key == "third_person_ally") return static_cast<std::size_t>(av::AudioViewpoint::third_person_ally);
    if (key == "third_person_enemy") return static_cast<std::size_t>(av::AudioViewpoint::third_person_enemy);
    if (key == "third_person_bot") return static_cast<std::size_t>(av::AudioViewpoint::third_person_bot);
    return std::nullopt;
}

bool first_person_step(std::size_t viewpoint)
{
    return viewpoint == static_cast<std::size_t>(AudioViewpoint::local_1p) ||
           viewpoint == static_cast<std::size_t>(AudioViewpoint::spectator_1p);
}

float stronger_low_pass(float a, float b)
{
    return a <= 0.f ? b : b <= 0.f ? a : std::min(a, b);
}

void check_route(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(reason);
}

void check_keys(const nlohmann::json& row, std::initializer_list<std::string_view> allowed)
{
    check_route(row.is_object(), "expected an object");
    for (const auto& [key, value] : row.items()) {
        check_route(std::ranges::find(allowed, key) != allowed.end(), "unsupported route field");
    }
}

std::uint32_t unsigned_value(const nlohmann::json& value)
{
    check_route(value.is_number_unsigned() && value.get<std::uint64_t>() <= UINT32_MAX,
                "expected an unsigned 32-bit integer");
    return value.get<std::uint32_t>();
}

float bounded_value(const nlohmann::json& value, float minimum, float maximum)
{
    check_route(value.is_number(), "expected a numeric route value");
    const auto number = value.get<float>();
    check_route(number >= minimum && number <= maximum, "route value out of range");
    return number;
}

std::vector<FalloffPoint> read_footstep_curve(const nlohmann::json& rows, float range,
                                              float minimum, float maximum)
{
    check_route(rows.is_array() && !rows.empty() && rows.size() <= 64, "invalid attenuation curve");
    std::vector<FalloffPoint> points;
    for (const auto& row : rows) {
        check_route(row.is_array() && row.size() == 3, "invalid attenuation point");
        const auto distance = bounded_value(row[0], 0.f, range);
        const auto value = bounded_value(row[1], minimum, maximum);
        const auto curve = unsigned_value(row[2]);
        check_route(curve == 0 || curve == 1 || curve == 4 || curve == 9,
                    "unsupported attenuation interpolation");
        check_route(points.empty() || distance > points.back().at_m, "unordered attenuation curve");
        points.push_back({distance, value, curve});
    }
    check_route(points.front().at_m == 0.f && points.back().at_m == range, "incomplete attenuation curve");
    return points;
}

}

void Bank::load_footstep_routes()
{
    const auto manifest_path = resolve("data/audio/footstep-routes.json");
    if (!manifest_path) return;
    const auto asset_root = manifest_path->parent_path().parent_path().parent_path();
    std::set<std::pair<std::string, FootstepRouteKey>> seen;
    try {
        const auto manifest = read_json(*manifest_path);
        check_keys(manifest, {"schema", "source_version", "routes"});
        check_route(unsigned_value(manifest.at("schema")) == 1 && manifest.at("source_version") == "VALORANT 13.09",
                    "unsupported footstep manifest version");
        const auto& rows = manifest.at("routes");
        check_route(rows.is_array(), "expected footstep routes");
        for (const auto& row : rows) {
            try {
                const auto agent = row.at("agent").get<std::string>();
                const auto view = parse_viewpoint_index(row.at("viewpoint").get<std::string_view>());
                const auto gait = parse_gait_index(row.at("gait").get<std::string_view>());
                const auto surface = step_surface_from_name(row.at("surface").get<std::string_view>());
                std::array<char, 64> buffer{};
                check_route(!agent.empty() && ascii_lower_stack(agent, buffer) == agent && view && gait &&
                            surface != unknown_step_surface, "invalid route key");
                const FootstepRouteKey key{*view, *gait, surface};
                if (!seen.emplace(agent, key).second) {
                    footstep_routes_[agent].erase(key);
                    throw std::runtime_error("duplicate route key");
                }
                check_keys(row, {"agent", "viewpoint", "gait", "surface", "state", "event_id",
                                 "boot_profile", "tree", "spatial", "silent"});
                check_route(row.at("state") == "normal", "unsupported footstep state");
                FootstepRoute route;
                route.silent = row.value("silent", false);
                if (route.silent) {
                    check_route(!row.contains("tree"), "silent route carries a tree");
                    footstep_routes_[agent].emplace(key, std::move(route));
                    continue;
                }
                route.event_id = row.at("event_id").get<std::string>();
                route.boot_profile = row.at("boot_profile").get<std::string>();
                check_route(!route.event_id.empty() && !route.boot_profile.empty(), "missing route identity");
                const auto& spatial = row.at("spatial");
                if (first_person_step(*view)) {
                    check_keys(spatial, {"mode"});
                    check_route(spatial.at("mode") == "2d", "first-person route must be 2D");
                } else {
                    check_keys(spatial, {"mode", "attenuation", "occlusion"});
                    check_route(spatial.at("mode") == "3d", "third-person route must be 3D");
                    const auto& curve = spatial.at("attenuation");
                    check_keys(curve, {"id", "range_m", "volume", "volume_scale", "low_pass_hz"});
                    check_route(curve.contains("id"), "missing attenuation identity");
                    auto& attenuation = route.attenuation;
                    attenuation.range_m = bounded_value(curve.at("range_m"), .01f, 256.f);
                    const auto scale = curve.value("volume_scale", std::string("db"));
                    check_route(scale == "db" || scale == "linear_offset", "unsupported attenuation volume scale");
                    route.linear_offset_volume = scale == "linear_offset";
                    const float volume_min = route.linear_offset_volume ? -1.f : -200.f;
                    const float volume_max = route.linear_offset_volume ? 1.f : 24.f;
                    attenuation.points = read_footstep_curve(curve.at("volume"), attenuation.range_m,
                                                             volume_min, volume_max);
                    if (curve.contains("low_pass_hz")) {
                        attenuation.low_pass = read_footstep_curve(curve.at("low_pass_hz"), attenuation.range_m,
                                                                   0.f, Mixer::sample_rate / 2.f);
                    }
                    if (spatial.contains("occlusion")) {
                        const auto& occ = spatial.at("occlusion");
                        check_keys(occ, {"gain_db", "low_pass_hz"});
                        route.occluded = SpatialMix{
                            .gain = std::pow(10.f, bounded_value(occ.at("gain_db"), -200.f, 0.f) / 20.f),
                            .low_pass_hz = bounded_value(occ.at("low_pass_hz"), 0.f, Mixer::sample_rate / 2.f),
                            .occluded = true};
                    }
                }
                std::set<unsigned> node_ids;
                const auto read_node = [&](auto&& self, FootstepNode& node, const nlohmann::json& source,
                                           unsigned level) -> std::size_t {
                    check_route(level < 16 && node_ids.size() < 512, "footstep tree exceeds limits");
                    check_keys(source, {"id", "kind", "gain_db", "pitch_cents", "delay_ms", "low_pass_hz",
                                        "media_id", "children", "avoid_repeat", "playlist_id", "random_mode", "scope",
                                        "high_pass_hz", "output_low_pass_hz", "output_high_pass_hz"});
                    node.id = unsigned_value(source.at("id"));
                    check_route(node_ids.insert(node.id).second, "duplicate footstep node id");
                    if (source.contains("gain_db")) {
                        const auto& gain = source.at("gain_db");
                        if (gain.is_array()) {
                            check_route(gain.size() == 2, "invalid gain interval");
                            node.gain_min = bounded_value(gain[0], -200.f, 24.f);
                            node.gain_max = bounded_value(gain[1], node.gain_min, 24.f);
                        } else {
                            node.gain_min = node.gain_max = bounded_value(gain, -200.f, 24.f);
                        }
                    }
                    if (source.contains("pitch_cents")) {
                        const auto& pitch = source.at("pitch_cents");
                        check_route(pitch.is_array() && pitch.size() == 2, "invalid pitch interval");
                        node.pitch_min = bounded_value(pitch[0], -2400.f, 2400.f);
                        node.pitch_max = bounded_value(pitch[1], node.pitch_min, 2400.f);
                    }
                    if (source.contains("delay_ms")) node.delay_ms = unsigned_value(source.at("delay_ms"));
                    check_route(node.delay_ms <= 10000, "unsupported footstep delay");
                    if (source.contains("low_pass_hz")) {
                        node.low_pass_hz = bounded_value(source.at("low_pass_hz"), 0.f, Mixer::sample_rate / 2.f);
                    }
                    const auto kind = source.at("kind").get<std::string_view>();
                    const auto cutoff = [&](const char* field) {
                        if (!source.contains(field)) return 0.f;
                        check_route(kind == "media", "resolved cutoffs belong on the media layer");
                        const float hz = bounded_value(source.at(field), 0.f, Mixer::sample_rate / 2.f);
                        check_route(hz < Mixer::sample_rate / 2.f, "cutoff at or above Nyquist");
                        return hz;
                    };
                    node.filters = {cutoff("high_pass_hz"), cutoff("output_low_pass_hz"), cutoff("output_high_pass_hz")};
                    const bool global = source.contains("playlist_id") || source.contains("scope") ||
                                        source.contains("random_mode");
                    if (kind == "media") {
                        check_route(!global && !source.contains("children") && !source.contains("avoid_repeat"),
                                    "invalid media node");
                        const auto id = source.at("media_id").get<std::string_view>();
                        check_route(!id.empty() && id.size() <= 10 && id.front() != '0' &&
                                    id.find_first_not_of("0123456789") == std::string_view::npos &&
                                    (id.size() < 10 || id <= "4294967295"), "invalid footstep media id");
                        auto path = "media/footsteps/authored/" + std::string(id) + ".wav";
                        auto actual = asset_root / path;
                        check_route(std::filesystem::is_regular_file(actual), "missing authored footstep media");
                        node.media = &*footstep_media_.try_emplace(std::move(path), std::move(actual)).first;
                        return 1;
                    }
                    check_route(!source.contains("media_id") && (kind == "layer" || kind == "random"),
                                "unsupported footstep selector");
                    const bool random = kind == "random";
                    check_route(random || (!global && !source.contains("avoid_repeat")), "unexpected playlist metadata");
                    const auto& children = source.at("children");
                    check_route(children.is_array() && !children.empty() && children.size() <= 64, "invalid selector children");
                    const auto repeat = source.contains("avoid_repeat") ? unsigned_value(source.at("avoid_repeat")) : 0u;
                    check_route(repeat < children.size() && (global || repeat == 0), "unsupported authored repeat history");
                    std::vector<unsigned> sources;
                    std::size_t layers = 0;
                    for (const auto& child : children) {
                        auto& child_node = node.children.emplace_back();
                        if (random) {
                            check_keys(child, {"weight", "node", "source_id"});
                            if (global) sources.push_back(unsigned_value(child.at("source_id")));
                            else check_route(!child.contains("source_id"), "playlist child lacks global scope");
                            const auto weight = unsigned_value(child.at("weight"));
                            check_route(weight > 0, "invalid playlist weight");
                            node.weights.push_back(weight);
                            node.weight_sum += weight;
                            layers = std::max(layers, self(self, child_node, child.at("node"), level + 1));
                        } else {
                            layers += self(self, child_node, child, level + 1);
                        }
                    }
                    check_route(layers <= Mixer::max_footstep_layers, "too many simultaneous footstep layers");
                    if (global) {
                        const auto& mode = source.at("random_mode");
                        check_route(source.at("scope") == "global" && (mode == "standard" || mode == "shuffle"),
                                    "unsupported playlist mode or scope");
                        check_route(std::set<unsigned>(sources.begin(), sources.end()).size() == sources.size(),
                                    "duplicate playlist child ShortID");
                        const auto id = unsigned_value(source.at("playlist_id"));
                        check_route(id != 0, "invalid playlist ShortID");
                        const bool shuffle = mode == "shuffle";
                        const auto [it, added] = footstep_playlists_.try_emplace(id);
                        auto& playlist = it->second;
                        if (added) {
                            playlist.sources = std::move(sources);
                            playlist.weights = node.weights;
                            playlist.avoid_repeat = repeat;
                            playlist.shuffle = shuffle;
                        } else if (playlist.sources != sources || playlist.weights != node.weights ||
                                   playlist.avoid_repeat != repeat || playlist.shuffle != shuffle) {
                            playlist.consistent = false;
                        }
                        node.playlist = &playlist;
                    }
                    return layers;
                };
                read_node(read_node, route.tree, row.at("tree"), 0);
                footstep_routes_[agent].emplace(key, std::move(route));
            } catch (const std::exception& ex) {
                log_once(LogLevel::warning, "audio: rejecting authored footstep route: " + std::string(ex.what()));
            }
        }
        const auto consistent = [](auto&& self, const FootstepNode& node) -> bool {
            return (!node.playlist || node.playlist->consistent) &&
                std::ranges::all_of(node.children, [&](const auto& child) { return self(self, child); });
        };
        for (auto& [agent, routes] : footstep_routes_) {
            std::erase_if(routes, [&](const auto& entry) { return !consistent(consistent, entry.second.tree); });
        }
        std::erase_if(footstep_routes_, [](const auto& entry) { return entry.second.empty(); });
    } catch (const std::exception& ex) {
        footstep_routes_.clear();
        footstep_media_.clear();
        footstep_playlists_.clear();
        log_once(LogLevel::warning, "audio: ignoring invalid footstep-routes.json: " + std::string(ex.what()));
    }
}

void Bank::preload_footsteps(Mixer& mixer, bool background) const
{
    if (footstep_routes_.empty()) return;
    mixer.prepare_footstep_layers();
    std::set<const std::filesystem::path*> media;
    const auto add = [&](auto&& self, const FootstepNode& node) -> void {
        if (node.media && media.insert(&node.media->second).second) {
            (void)mixer.preload(node.media->second, background);
        }
        for (const auto& child : node.children) self(self, child);
    };
    for (const auto& [agent, routes] : footstep_routes_) {
        for (const auto& [key, route] : routes) add(add, route.tree);
    }
}

const Bank::FootstepRoute* Bank::footstep_route(std::string_view agent, const FootstepRouteKey& key) const
{
    std::array<char, 64> buffer{};
    const auto profile = footstep_routes_.find(ascii_lower_stack(agent, buffer));
    if (profile == footstep_routes_.end()) return nullptr;
    const auto route = profile->second.find(key);
    return route == profile->second.end() ? nullptr : &route->second;
}

bool Bank::has_authored_footstep(std::string_view agent, AudioViewpoint viewpoint,
                                 StepGait gait, StepSurface surface) const
{
    const auto* route = footstep_route(agent, {static_cast<std::size_t>(viewpoint),
                                              static_cast<std::size_t>(gait), surface});
    return route && !route->silent;
}

Bank::Bank(const std::filesystem::path& root)
{
    for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
        layers_.push_back(FileLayers::from_content(dir));
        layers_.emplace_back(std::vector{pack_root(dir) / "audio",
                                         dir / "assets-local" / "content" / "audio"});
        if (dir == dir.root_path()) {
            break;
        }
    }
    if (const auto manifest = resolve(std::string(stock_audio_manifest))) {
        try {
            stock_audio_ = read_stock_audio(read_json(*manifest), [&](const std::string& path) {
                const auto [entry, inserted] = resolved_.try_emplace(path);
                if (inserted) entry->second = resolve(path);
                return entry->second.has_value();
            });
        } catch (const std::exception& ex) {
            log_once(LogLevel::warning, std::string("stock audio manifest: ") + ex.what());
        }
    }
    if (const auto levels_file = root / "data/audio/fire-levels.json";
        std::filesystem::is_regular_file(levels_file)) {
        const auto levels = read_json(levels_file);
        for (const auto& [folder, entry] : levels.at("skins").items()) {
            if (entry.contains("valorantDb")) fire_level_db_[folder] = entry.at("valorantDb").get<float>();
        }
        if (const auto reference = fire_level_db_.find(levels.at("reference").get<std::string>());
            reference != fire_level_db_.end()) {
            fire_reference_db_ = reference->second;
        }
    }
    const auto cues_file = root / "data/audio/duel-cues.json";
    if (std::filesystem::is_regular_file(cues_file)) {
        const auto cues = read_json(cues_file);
        const auto& spatial = cues.at("spatial");
        const auto& ranges = spatial.at("range_m");
        for (const auto& [weapon, range] : spatial.at("suppressed_fire_range_m").items()) {
            suppressed_fire_ranges_.emplace(weapon, range.get<float>());
        }
        elevation_ = spatial.at("elevation_m").get<float>();
        above_pitch_ = spatial.at("above_pitch").get<float>();
        below_pitch_ = spatial.at("below_pitch").get<float>();
        occluded_gain_ = spatial.at("occluded_gain").get<float>();
        occluded_low_pass_hz_ = spatial.value("occluded_low_pass_hz", 0.f);
        enemy_fire_gain_ = spatial.value("enemy_fire_gain", .5f);
        occlusion_enabled_ = spatial.at("occlusion_enabled").get<bool>();
        enemy_equip_enabled_ = spatial.at("enemy_equip_enabled").get<bool>();
        enemy_fire_linear_falloff_ = spatial.value("enemy_fire_linear_falloff", false);
        reference_falloff_ = spatial.value("reference_falloff", false);
        directional_gunfire_ = spatial.value("directional_gunfire", false);
        enemy_fire_spatial_ = spatial.value("enemy_fire_spatial", false);
        direction_angle_deg_ = spatial.value("direction_angle_deg", 45.f);
        if (const auto gains = spatial.find("direction_gain"); gains != spatial.end()) {
            for (unsigned i = 0; i < static_cast<unsigned>(GunfireAspect::count); ++i) {
                direction_gains_[i] = gains->value(std::string(gunfire_aspect_names[i]),
                                                   direction_gains_[i]);
            }
        }
        const auto& fallback = cues.at("fallback");
        stock_actions_enabled_ = fallback.at("stock_actions_enabled").get<bool>();
        const auto& rounds = cues.at("round_clips");
        for (unsigned i = 0; i < cue_names.size(); ++i) {
            const auto name = cue_names[i];
            if (const auto range = ranges.find(name); range != ranges.end()) {
                ranges_[i] = range->get<float>();
            }
            if (const auto clip = fallback.find(name); clip != fallback.end()) {
                extra_clips_[i] = {clip->at("path").get<std::string>(), clip->at("gain").get<float>()};
            }
            if (const auto clip = rounds.find(name); clip != rounds.end()) {
                extra_clips_[i].path = clip->get<std::string>();
            }
        }
    }
    const auto reference_file = root / "data/audio/spatial-reference.json";
    if (std::filesystem::is_regular_file(reference_file)) {
        const auto reference = read_json(reference_file);
        for (const auto& [name, entry] : reference.at("curves").items()) {
            FalloffCurve curve;
            read_curve(entry, curve);
            falloff_curves_.emplace(name, std::move(curve));
        }
        for (const auto& [cue, name] : reference.at("cues").items()) {
            const auto index = cue_index(cue);
            const auto curve = falloff_curves_.find(name.get<std::string>());
            if (index && curve != falloff_curves_.end()) cue_curves_[*index] = &curve->second;
        }
    }
    const auto surfaces_file = root / "data/audio/footstep-surfaces.json";
    if (std::filesystem::is_regular_file(surfaces_file)) {
        const auto manifest = read_json(surfaces_file);
        for (const auto& [name, entry] : manifest.at("surfaces").items()) {
            const auto id = av::step_surface_from_name(name);
            if (id == av::unknown_step_surface) {
                log_once(LogLevel::warning, "footstep-surfaces.json: unknown surface " + name + ", ignored");
                continue;
            }
            for (const auto& [kind, clips] : {std::pair{"run", &surface_clips_[id].run},
                                              std::pair{"land", &surface_clips_[id].land}}) {
                for (const auto& clip : entry.at(kind)) {
                    // Clips live in the git-ignored asset layer. A missing file drops out here
                    // so a partial extraction never selects silence.
                    const auto path = clip.at("path").get<std::string>();
                    if (auto resolved = resolve(path)) {
                        resolved_.try_emplace(path, std::move(*resolved));
                        clips->push_back(path);
                    } else {
                        log_once(LogLevel::warning, "audio: " + name + " " + kind + " footstep clip " +
                                 path + " not found, dropped");
                    }
                }
            }
        }
        for (std::size_t id = 1; id < surface_clips_.size(); ++id) {
            if (surface_clips_[id].run.empty()) report_surface_fallback("run", id);
            if (surface_clips_[id].land.empty()) report_surface_fallback("land", id);
        }
    }
    const auto jumps_file = root / "data/audio/jump-surfaces.json";
    if (std::filesystem::is_regular_file(jumps_file)) {
        const auto manifest = read_json(jumps_file);
        for (const auto& [name, layers] : manifest.at("surfaces").items()) {
            const auto id = av::step_surface_from_name(name);
            if (id == av::unknown_step_surface) continue;
            for (const auto& layer : layers) {
                std::vector<Clip> clips;
                for (const auto& row : layer) {
                    const auto path = row.at("path").get<std::string>();
                    if (auto resolved = resolve(path)) {
                        resolved_.try_emplace(path, std::move(*resolved));
                        clips.push_back({path, row.value("gain", 1.f)});
                    } else {
                        log_once(LogLevel::warning, "audio: " + name + " jump clip " + path + " not found");
                    }
                }
                if (!clips.empty()) surface_clips_[id].jump.push_back(std::move(clips));
            }
        }
    }
    load_footstep_routes();
    const auto impacts_file = root / "data/audio/impact-surfaces.json";
    if (std::filesystem::is_regular_file(impacts_file)) {
        const auto manifest = read_json(impacts_file);
        impact_gain_ = manifest.value("gain", impact_gain_);
        for (const auto& [name, entry] : manifest.at("surfaces").items()) {
            const auto id = av::step_surface_from_name(name);
            if (id == av::unknown_step_surface) {
                log_once(LogLevel::warning, "impact-surfaces.json: unknown surface " + name + ", ignored");
                continue;
            }
            for (const auto& layer : entry.at("layers")) {
                std::vector<std::string> clips;
                for (const auto& clip : layer) {
                    // A missing file drops out so a partial extraction never selects silence.
                    const auto path = clip.at("path").get<std::string>();
                    if (resolve(path)) clips.push_back(path);
                    else log_once(LogLevel::warning, "audio: " + name + " impact clip " + path +
                                  " not found, dropped");
                }
                if (!clips.empty()) impact_clips_[id].push_back(std::move(clips));
            }
            auto& knife = knife_clips_[id].emplace();
            if (const auto group = entry.value("knife", std::string{}); !group.empty()) {
                for (const auto& clip : manifest.at("knife").at(group)) {
                    if (const auto path = clip.get<std::string>(); resolve(path)) knife.push_back(path);
                    else log_once(LogLevel::warning, "audio: knife impact clip " + path + " not found, dropped");
                }
            }
        }
        for (std::size_t id = 1; id < impact_clips_.size(); ++id) {
            if (impact_clips_[id].empty()) report_surface_fallback("impact", id);
        }
    }
    const auto enemy_fire_file = root / "data/audio/enemy-fire.json";
    if (std::filesystem::is_regular_file(enemy_fire_file)) {
        const auto manifest = read_json(enemy_fire_file);
        enemy_fire_voices_ = manifest.value("voices_per_layer", enemy_fire_voices_);
        for (const auto& [weapon, gun] : manifest.at("guns").items()) {
            std::vector<EnemyFireLayer> layers;
            bool complete = true;
            for (const auto& row : gun.at("layers")) {
                EnemyFireLayer layer;
                layer.gain = row.at("gain").get<float>();
                layer.facing = read_points(row.at("facing"));
                layer.reach = read_points(row.at("reach"));
                const auto& attenuation = manifest.at("attenuation").at(row.at("attenuation").get<std::string>());
                read_curve(attenuation, layer.attenuation);
                if (const auto cone = attenuation.find("cone"); cone != attenuation.end()) {
                    layer.cone_inner = cone->at("inner").get<float>();
                    layer.cone_outer = cone->at("outer").get<float>();
                    layer.cone_db = cone->at("db").get<float>();
                    layer.cone_low_pass = cone->at("low_pass").get<float>();
                }
                layer.makeup_db_per_m = row.value("makeup_db_per_m", 0.f);
                layer.delay_ms = static_cast<unsigned>(std::lround(row.value("delay", 0.f) * 1000));
                layer.pitch_cents = row.value("pitch_cents", 0.f);
                for (const auto& clip : row.at("clips")) {
                    auto name = clip.get<std::string>();
                    if (auto path = resolve(name))
                        layer.clips.push_back({std::move(name), std::move(*path)});
                }
                complete &= !layer.clips.empty();
                layers.push_back(std::move(layer));
            }
            // A layer without clips would leave shots silent from one side, so the gun keeps its
            // base clip until every layer is staged.
            if (complete && !layers.empty()) enemy_fire_.emplace(weapon, std::move(layers));
            else log_once(LogLevel::warning, "audio: enemy fire layers for " + weapon +
                          " incomplete, using the base fire clip");
        }
    }
    const auto announcer_file = root / "data/audio/announcer.json";
    if (std::filesystem::is_regular_file(announcer_file)) {
        const auto announcer = read_json(announcer_file);
        announcer_gain_ = announcer.value("volume", 1.f);
        for (const auto& [event, entry] : announcer.at("events").items()) {
            AnnouncerLine line;
            line.event = event;
            line.source = entry.value("source", std::string{});
            line.media = entry.value("media", std::string{});
            if (const auto name = entry.value("line", std::string{}); !name.empty()) {
                line.clip = "media/announcer/" + event + ".wav";
            }
            announcer_.push_back(std::move(line));
        }
    }
    const auto ui_file = root / "data/audio/lobby-sfx.json";
    if (std::filesystem::is_regular_file(ui_file)) {
        const auto manifest = read_json(ui_file);
        ui_gain_ = manifest.value("volume", 1.f);
        for (const auto& [event, entry] : manifest.at("events").items()) {
            AnnouncerLine line;
            line.event = event;
            line.source = entry.value("event", std::string{});
            line.clip = "media/lobby/" + event + ".wav";
            line.gain = std::pow(10.f, entry.value("db", 0.f) / 20.f);
            line.cents = entry.value("cents", 0.f);
            line.cents_random = entry.value("cents_random", 0.f);
            ui_lines_.push_back(std::move(line));
        }
    }
    const auto ambience_file = root / "data" / "map-ambience.json";
    std::error_code ambience_error;
    if (std::filesystem::is_regular_file(ambience_file, ambience_error)) {
        const auto manifest = read_json(ambience_file);
        // Cache clip lookups (including .wav -> .ogg fallback and misses) across emitter x clip pairs.
        std::unordered_map<std::string, std::optional<std::filesystem::path>> resolved_clips;
        for (const auto& [map, entry] : manifest.at("maps").items()) {
            if (map.empty() || map.size() > 64 ||
                map.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos) {
                continue;
            }
            struct AmbienceClip {
                std::string candidate;
                std::string filename;
                std::string key;
                std::set<std::string> tokens;
            };
            std::vector<AmbienceClip> clips;
            for (const auto& clip : entry.at("clips")) {
                auto candidate = clip.at("path").get<std::string>();
                auto filename = std::filesystem::path(candidate).filename().string();
                auto key = ambient_key(filename);
                auto tokens = ambient_tokens(filename, map);
                clips.push_back({std::move(candidate), std::move(filename),
                                 std::move(key), std::move(tokens)});
            }
            std::set<std::string> global_events;
            std::set<std::string> spatial_emitters;
            for (const auto& emitter : entry.at("emitters")) {
                const auto event = emitter.at("event").get<std::string>();
                const bool spatial = emitter.value("mode", std::string{}) == "3d";
                if (!spatial && !global_events.insert(event).second) continue;
                std::string file;
                std::optional<std::filesystem::path> resolved;
                const auto event_key = ambient_key(event);
                const auto event_tokens = ambient_tokens(event, map);
                unsigned best_score{};
                for (const auto& clip : clips) {
                    unsigned score = 0;
                    if (clip.key == event_key) {
                        score = 1001;
                    } else if (clip.key.find(event_key) != std::string::npos ||
                               event_key.find(clip.key) != std::string::npos) {
                        score = 1000;
                    } else {
                        for (const auto& token : event_tokens) score += clip.tokens.contains(token);
                    }
                    if (score > best_score) {
                        auto cached = resolved_clips.find(clip.candidate);
                        if (cached == resolved_clips.end()) {
                            auto found = resolve(clip.candidate);
                            if (!found && clip.candidate.ends_with(".wav")) {
                                found = resolve(clip.candidate.substr(0, clip.candidate.size() - 4) + ".ogg");
                            }
                            cached = resolved_clips.emplace(clip.candidate, std::move(found)).first;
                        }
                        if (!cached->second) continue;
                        best_score = score;
                        resolved = cached->second;
                        file = clip.filename;
                    }
                }
                if (!resolved || !best_score) continue;
                const auto position = spatial ? ambient_position(emitter.at("position")) : glm::vec3{};
                if (spatial && !spatial_emitters.insert(event + emitter.at("position").dump()).second) {
                    continue;
                }
                const bool declared_loop = emitter.contains("loop") &&
                    emitter.at("loop").is_boolean() && emitter.at("loop").get<bool>();
                const bool looping = declared_loop ||
                    (emitter.value("kind", std::string{}) == "unknown" &&
                     ambient_loop_hint(event, file));
                ambience_[map].push_back({*resolved, spatial, looping, position});
            }
        }
    }
    if (const auto ads_file = root / "data/audio/ads.json"; std::filesystem::is_regular_file(ads_file)) {
        const auto ads = read_json(ads_file);
        const auto object = nlohmann::json::object();
        const auto parse_profile = [](const nlohmann::json& row) {
            const auto clip = [&](const char* name) -> std::optional<std::string> {
                const auto file = row.find(name);
                if (file == row.end() || !file->is_string()) return std::nullopt;
                return file->get<std::string>();
            };
            return ZoomProfile{clip("in"), clip("out"), row.value("openAt", 0.0)};
        };
        const auto profiles = ads.value("profiles", object);
        for (const auto& [id, row] : profiles.items())
            zoom_profiles_.emplace(id, parse_profile(row));
        zoom_fallback_ = parse_profile(ads.value("fallback", object));
        ads.value("attachments", object).get_to(zoom_attachments_);
        ads.value("stock", object).get_to(zoom_stock_);
        ads.value("variants", object).get_to(zoom_variants_);
        ads.value("families", object).get_to(zoom_families_);
    }
    // Skins that declare their sounds in data/skins/registry.json: the nearest registry wins.
    for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
        const auto registry = av::data_file(dir, "data/skins/registry.json");
        std::error_code error;
        if (std::filesystem::is_regular_file(registry, error)) {
            add_local_skins(read_json(registry));
            break;
        }
        if (dir == dir.root_path()) {
            break;
        }
    }
    if (const auto editor = resolve("aim-ui/editor-skins.json")) {
        add_local_skins(read_json(*editor));
    }
    // Upstream app/site/aim-audio/arcane-sheriff.mjs:1-35 @ f74986c.
    if (const auto path = resolve("aim-audio/arcane/manifest.json")) {
        const auto manifest = read_json(*path);
        const auto clip = [&](const auto& row, float gain, double seconds) {
            const auto& file = manifest.at("files").at(row.at("slot").template get<std::string>());
            return Clip{"aim-audio/arcane/" + file.template get<std::string>(), gain,
                        static_cast<unsigned>(std::lround(seconds * 1000))};
        };
        for (const auto& row : manifest.at("fire")) {
            arcane_fire_.push_back(clip(row, row.at("gain").get<float>(), 0));
        }
        for (auto [name, output] :
             {std::pair{"equip", &arcane_equip_}, std::pair{"reload", &arcane_reload_},
              std::pair{"inspect", &arcane_inspect_}}) {
            for (const auto& row : manifest.at("actions").at(name)) {
                output->push_back(clip(row, .4f, row.at("time").get<double>()));
            }
        }
    }
    // Upstream app/site/local/primordium-audio.mjs:6-29 @ f74986c.
    if (const auto path = resolve("aim-audio/primordium-vandal/timelines.json")) {
        const auto timelines = read_json(*path);
        for (auto [name, output] : {std::pair{"reload", &primordium_reload_},
                                    std::pair{"inspect", &primordium_inspect_}}) {
        const float row_gain = std::string_view(name) == "reload" ? .2f : 1.f;
        for (const auto& row : timelines.at(name)) {
            auto& variants = output->emplace_back();
            const auto delay = static_cast<unsigned>(std::lround(row.at("at").get<double>() * 1000));
            for (const auto& file : row.at("files")) {
                variants.push_back({"aim-audio/primordium-vandal/" + file.get<std::string>(),
                                    row_gain, delay});
            }
        }
        }
    }
}

std::size_t Bank::play_ambience(Mixer& mixer, std::string_view map)
{
    mixer.stop(VoiceGroup::ambience);
    const auto entry = ambience_.find(map);
    if (entry == ambience_.end()) return 0;
    std::size_t played = 0;
    for (const auto& emitter : entry->second) {
        played += mixer.play(emitter.path, emitter.spatial ? .18f : .12f, 1,
                             emitter.spatial ? std::optional{emitter.position} : std::nullopt,
                             VoiceGroup::ambience, 0, emitter.looping);
    }
    return played;
}

void Bank::add_local_skins(const nlohmann::json& registry)
{
    for (const auto& entry : registry.value("skins", nlohmann::json::array())) {
        for (const auto& variant : entry.value("variants", nlohmann::json::array())) {
            if (!variant.contains("adsAttachment")) continue;
            const auto& attachment = variant.at("adsAttachment").get_ref<const std::string&>();
            if (zoom_attachments_.contains(attachment))
                zoom_variants_.insert_or_assign(variant.at("id").get<std::string>(), attachment);
        }
        const auto weapon = entry.value("weapon", std::string{});
        if (weapon == "melee" || weapon == "knife") {
            const auto directory = entry.contains("media") && entry.at("media").is_string()
                ? entry.at("media").get<std::string>() : std::string{};
            const auto valid = [](std::string_view name) {
                return !name.empty() && name.front() != '-' && name.back() != '-' &&
                    name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string_view::npos;
            };
            if (!directory.empty() && !valid(directory)) continue;
            const bool has_media = valid(directory) && resolve("media/" + directory + "/actions.json");
            const auto register_media = [&](const std::string& id) {
                if (!valid(id)) return;
                melee_skin_ids_.insert(id);
                if (has_media) melee_media_.try_emplace(id, directory);
            };
            const auto family = entry.value("family", std::string{});
            register_media(family);
            if (valid(family)) register_media(family + "-standard");
            for (const auto& variant : entry.value("variants", nlohmann::json::array()))
                register_media(variant.value("id", std::string{}));
        }
        if (!entry.contains("audio") && (!entry.contains("media") || !entry.at("media").is_string())) {
            continue;
        }
        LocalSkin skin;
        skin.weapon = entry.at("weapon").get<std::string>();
        skin.id = entry.at("family").get<std::string>() + "-";
        skin.directory = entry.value("media", entry.at("family").get<std::string>());
        auto acts = nlohmann::json::object();
        if (const auto path = resolve(media(skin, "actions.json"))) {
            const auto manifest = read_json(*path);
            acts = manifest.value("actions", nlohmann::json::object());
            if (!acts.is_object()) acts = nlohmann::json::object();
            if (const auto level = manifest.find("fireDb"); level != manifest.end() && level->is_number()) {
                fire_level_db_.emplace("media/" + skin.directory, level->get<float>());
            }
        }
        for (const auto cue : {Cue::ads_in, Cue::ads_out}) {
            const std::string name(cue_names[static_cast<unsigned>(cue)]);
            Clip clip{media(skin, name + ".wav")};
            std::string manifest;
            const nlohmann::json::json_pointer action("/audio/actions/" + name);
            if (entry.contains(action / "clips" / 0)) {
                clip.path = media(skin, entry.at(action / "clips" / 0).get<std::string>());
                clip.gain = entry.at(action).value("gain", 1.f);
            } else {
                if (acts.value(name, 0) <= 0) continue;
                manifest = media(skin, "actions.json");
            }
            if (resolve(clip.path))
                zoom_clips_.push_back({skin.weapon, skin.id, cue, std::move(clip), std::move(manifest)});
        }
        // A registry can supply fire and kill clips while the importer supplies individual actions.
        const auto add_actions = [&] {
            if (skin.equip.empty() && acts.value("equip", 0) > 0 && resolve(media(skin, "equip.wav")))
                skin.equip.push_back({media(skin, "equip.wav"), .5f, 0});
            if (skin.reload.empty() && acts.value("reload", 0) > 0 && resolve(media(skin, "reload.wav")))
                skin.reload.push_back({{media(skin, "reload.wav"), .5f, 0}});
            if (skin.inspect.empty() && acts.value("inspect", 0) > 0 && resolve(media(skin, "inspect.wav")))
                skin.inspect.push_back({{media(skin, "inspect.wav"), .5f, 0}});
        };
        if (!entry.contains("audio")) {
            skin.kill_extension = "";
            skin.fire_gain = .8f;
            skin.fire = "";
            skin.variants = 0;
            skin.optional = true;
            bool complete_kills = true;
            for (unsigned tier = 1; tier <= 5; ++tier) {
                complete_kills &= resolve(media(skin, "kill" + std::to_string(tier) + ".mp3")).has_value();
            }
            if (complete_kills) {
                skin.kill_extension = ".mp3";
                skin.kill_gain = .65f;
            }
            unsigned fire_count = 0;
            if (acts.value("fire1", 0) > 0) {
                while (fire_count < 5 &&
                       resolve(media(skin, "fire" + std::to_string(fire_count + 1) + ".wav")).has_value()) {
                    ++fire_count;
                }
            }
            if (fire_count > 0) {
                skin.fire = fire_count > 1 ? "fire" : "fire1";
                skin.variants = fire_count;
            }
            add_actions();
            const bool any = complete_kills || fire_count || !skin.equip.empty() ||
                             !skin.reload.empty() || !skin.inspect.empty();
            const bool duplicate = std::ranges::any_of(local_skins_, [&](const LocalSkin& existing) {
                return existing.weapon == skin.weapon && existing.id == skin.id;
            });
            if (any && !duplicate) {
                local_skins_.push_back(std::move(skin));
            }
            continue;
        }
        const auto& audio = entry.at("audio");
        skin.fire = audio.value("fire", std::string("fire"));
        skin.kill_extension = audio.value("killExtension", std::string(".mp3"));
        skin.fire_gain = audio.value("fireGain", 1.f);
        skin.kill_gain = audio.value("killGain", .65f);
        skin.variants = std::max(1u, audio.value("fireVariants", 1u));
        const Skin view{skin.weapon, skin.id, skin.directory, skin.fire, skin.kill_extension,
                        skin.fire_gain, skin.kill_gain, skin.variants};
        bool complete = true;
        for (unsigned i = 0; i < view.variants; ++i) {
            complete &= resolve(fire_path(view, i)).has_value();
        }
        for (unsigned i = 0; i < 5; ++i) {
            complete &= resolve(kill_path(view, i)).has_value();
        }
        // Optional weapon action metadata. Every declared equip clip and reload clip has to resolve
        // like the fire and kill files, so a machine without the assets layer leaves the skin out.
        if (const auto actions = audio.value("actions", nlohmann::json::object());
            actions.is_object()) {
            if (const auto equip = actions.value("equip", nlohmann::json::object());
                equip.is_object()) {
                const auto gain = equip.value("gain", .55f);
                for (const auto& file : equip.value("clips", nlohmann::json::array())) {
                    const auto path = media(skin, file.get<std::string>());
                    complete &= resolve(path).has_value();
                    skin.equip.push_back({path, gain, 0});
                }
            }
            if (const auto rows = actions.value("reload", nlohmann::json::array());
                rows.is_array()) {
                for (const auto& row : rows) {
                    if (!row.is_object()) {
                        continue;
                    }
                    auto& variants = skin.reload.emplace_back();
                    const auto gain = row.value("gain", .55f);
                    const auto at = row.value("at", 0u);
                    for (const auto& file : row.value("clips", nlohmann::json::array())) {
                        const auto path = media(skin, file.get<std::string>());
                        complete &= resolve(path).has_value();
                        variants.push_back({path, gain, at});
                    }
                }
            }
            if (const auto rows = actions.value("inspect", nlohmann::json::array()); rows.is_array()) {
                for (const auto& row : rows) {
                    if (!row.is_object()) continue;
                    auto& variants = skin.inspect.emplace_back();
                    for (const auto& file : row.value("clips", nlohmann::json::array())) {
                        const auto path = media(skin, file.get<std::string>());
                        complete &= resolve(path).has_value();
                        variants.push_back({path, row.value("gain", .55f), row.value("at", 0u)});
                    }
                }
            }
        }
        if (complete) {
            add_actions();
            local_skins_.push_back(std::move(skin));
        } else {
            log_once(LogLevel::warning, "audio: skin " + skin.directory +
                     " is missing a declared clip, using the stock sounds");
        }
    }
}

std::optional<std::filesystem::path> Bank::resolve(const std::string& path) const
{
    for (const auto& layer : layers_) {
        if (auto found = layer.resolve(path)) {
            return found;
        }
    }
    return std::nullopt;
}

std::vector<std::string> Bank::references() const
{
    std::set<std::string> refs(base_fire.begin(), base_fire.end());
    for (const auto& path : ability_references()) refs.insert(path);
    for (const auto& path : hush_references()) {
        if (resolve(path)) refs.insert(path);
    }
    refs.insert({vandal_fallback, guardian_reload, headhunter_equip, landing, grid_hit});
    if (resolve(classic_equip)) refs.insert(classic_equip);
    for (const auto& clip : extra_clips_) {
        if (!clip.path.empty()) refs.insert(clip.path);
    }
    for (const auto& line : announcer_) {
        if (!line.clip.empty() && resolve(line.clip)) refs.insert(line.clip);
    }
    for (const auto& line : ui_lines_) {
        if (resolve(line.clip)) refs.insert(line.clip);
    }
    refs.insert(headhunter_fire.begin(), headhunter_fire.end());
    refs.insert(warden_fire.begin(), warden_fire.end());
    refs.insert(bandit_fire.begin(), bandit_fire.end());
    refs.insert(footsteps.begin(), footsteps.end());
    const auto add_zoom_references = [&](const ZoomProfile& profile) {
        for (const auto* clip : {&profile.open, &profile.close}) {
            if (!*clip || (*clip)->empty()) continue;
            const auto path = "media/ads/" + **clip;
            if (resolve(path)) refs.insert(path);
        }
    };
    for (const auto& [id, profile] : zoom_profiles_) add_zoom_references(profile);
    add_zoom_references(zoom_fallback_);
    for (const auto& row : zoom_clips_) {
        refs.insert(row.clip.path);
        if (!row.manifest.empty()) refs.insert(row.manifest);
    }
    // Keep the already-resolved per-weapon and legacy skin WAV fallbacks as well.
    const auto add_zoom_folder = [&](std::string_view folder) {
        for (const auto cue : {Cue::ads_in, Cue::ads_out}) {
            const auto path = "media/" + std::string(folder) + "/" +
                std::string(cue_names[static_cast<unsigned>(cue)]) + ".wav";
            if (resolve(path)) refs.insert(path);
        }
    };
    for (const std::string_view weapon : stock_weapon_ids)
        add_zoom_folder("default-" + std::string(weapon));
    for (const auto folder : rifle_folders) add_zoom_folder(folder);
    for (const auto& skin : local_skins_) add_zoom_folder(skin.directory);
    for (const auto& clips : surface_clips_) {
        refs.insert(clips.run.begin(), clips.run.end());
        refs.insert(clips.land.begin(), clips.land.end());
        for (const auto& layer : clips.jump) {
            for (const auto& clip : layer) refs.insert(clip.path);
        }
    }
    for (const auto& layers : impact_clips_) {
        for (const auto& clips : layers) refs.insert(clips.begin(), clips.end());
    }
    for (const auto& [weapon, layers] : enemy_fire_) {
        for (const auto& layer : layers)
            for (const auto& clip : layer.clips) refs.insert(clip.name);
    }
    for (const std::string_view folder : rifle_folders) {
        for (const auto* action : {"equip", "reload"}) {
            refs.insert("media/" + std::string(folder) + "/" + action + ".wav");
        }
    }
    for (const auto* name : {"equip", "inspect", "attack1", "attack1-recovery", "attack2-rightclick"})
        refs.insert(std::string("media/blackmarket-butterfly/") + name + ".wav");
    for (const auto* name : {"equip", "attack1", "attack2", "attack3"})
        refs.insert(std::string("media/prime-axe/") + name + ".wav");
    for (const std::string_view pack : melee_packs) {
        for (const auto& name : melee_clip_names(pack)) {
            refs.insert("media/" + std::string(pack) + "/" + name + ".wav");
        }
    }
    std::set<std::string> registered_melee_packs;
    for (const auto& skin : melee_skin_ids_) {
        auto pack = resolved_melee_pack(skin);
        if (!pack.empty()) registered_melee_packs.insert(std::move(pack));
    }
    for (const auto& pack : registered_melee_packs) {
        const auto prefix = "media/" + pack + "/";
        if (!resolve(prefix + "actions.json")) continue;
        refs.insert(prefix + "actions.json");
        for (const auto& name : melee_clip_names(pack))
            refs.insert(prefix + name + ".wav");
    }
    std::vector<Skin> all(std::begin(skins), std::end(skins));
    for (const auto& skin : local_skins_) {
        all.push_back({skin.weapon, skin.id, skin.directory, skin.fire, skin.kill_extension,
                       skin.fire_gain, skin.kill_gain, skin.variants});
    }
    all.push_back(default_kills);
    for (const auto& skin : all) {
        if (!skin.fire.empty()) {
            for (unsigned i = 0; i < skin.variants; ++i) {
                refs.insert(fire_path(skin, i));
            }
        }
        if (!skin.kill_extension.empty()) {
            for (unsigned i = 0; i < max_kill_tier; ++i) {
                const auto regular = kill_path(skin, i);
                if (i < max_kill_tier - 1 || resolve(regular)) refs.insert(regular);
                const auto headshot = kill_path(skin, i, true);
                if (resolve(headshot)) refs.insert(headshot);
            }
        }
    }
    for (const auto& skin : local_skins_) {
        for (const auto& clip : skin.equip) {
            refs.insert(clip.path);
        }
        for (const auto& variants : skin.reload) {
            for (const auto& clip : variants) {
                refs.insert(clip.path);
            }
        }
        for (const auto& variants : skin.inspect) for (const auto& clip : variants) refs.insert(clip.path);
    }
    for (unsigned i = 0; i < 5; ++i) {
        if (i < 4) {
            refs.insert(hit_path(false, i));
        }
        if (i < 3) {
            refs.insert(hit_path(true, i));
        }
    }
    refs.insert({"media/champions-vandal/inspect.wav", "media/champions-vandal/inspect-music.wav"});
    for (const auto* clips : {&arcane_fire_, &arcane_equip_, &arcane_reload_, &arcane_inspect_}) {
        for (const auto& clip : *clips) {
            refs.insert(clip.path);
        }
    }
    for (const auto& clips : primordium_reload_) {
        for (const auto& clip : clips) {
            refs.insert(clip.path);
        }
    }
    for (const auto& clips : primordium_inspect_) for (const auto& clip : clips) refs.insert(clip.path);
    if (!stock_audio_.empty()) refs.emplace(stock_audio_manifest);
    for (const auto& [weapon, profile] : stock_audio_)
        for (const auto& [name, timeline] : profile)
            for (const auto& row : timeline)
                for (const auto& clip : row) refs.insert(clip.path);
    return {refs.begin(), refs.end()};
}

void Bank::preload(Mixer& mixer, std::string_view weapon, std::string_view skin)
{
    const auto rotation = rotation_;
    const auto random = random_;
    // Cover every fire variant, kill tier and rotating action without emitting a voice.
    std::size_t variants = 5;
    if (const auto* local = find_local(local_skins_, weapon, skin)) {
        variants = std::max({variants, std::size_t(local->variants), local->equip.size()});
        for (const auto& row : local->reload) variants = std::max(variants, row.size());
        for (const auto& row : local->inspect) variants = std::max(variants, row.size());
    }
    for (const auto cue : {Cue::fire, Cue::alternate, Cue::equip, Cue::reload, Cue::inspect}) {
        for (std::size_t i = 0; i < variants; ++i) {
            rotation_ = static_cast<unsigned>(i);
            (void)play(mixer, cue, weapon, skin, static_cast<unsigned>(i + 1), {}, {}, true, true);
        }
    }
    if (weapon == "tourdeforce") {
        (void)play(mixer, Cue::equip, weapon, skin, 1, {}, {}, true, true, unknown_step_surface,
                   {.equip_initial = true});
    }
    for (unsigned tier = 1; tier <= max_kill_tier; ++tier)
        (void)play(mixer, Cue::kill, weapon, skin, tier, {}, {}, true);
    for (const auto cue : {Cue::ads_in, Cue::ads_out})
        (void)play(mixer, cue, weapon, skin, 1, {}, {}, true);
    if (weapon == "melee" || weapon == "knife") {
        if (const auto pack = resolved_melee_pack(skin); !pack.empty()) {
            for (const auto& name : melee_clip_names(pack)) {
                if (const auto path = resolve("media/" + pack + "/" + name + ".wav")) {
                    (void)mixer.preload(*path);
                }
            }
        }
    }
    rotation_ = rotation;
    random_ = random;
}

void Bank::preload_enemy_fire(Mixer& mixer, std::string_view weapon)
{
    if (enemy_fire_warm_.contains(weapon)) return;
    enemy_fire_warm_.emplace(weapon);
    for (const auto& [key, layers] : enemy_fire_) {
        if (std::string_view(key).substr(0, key.find('.')) != weapon) continue;
        for (const auto& layer : layers) {
            for (const auto& clip : layer.clips) (void)mixer.preload(clip.path, true);
        }
    }
}

bool Bank::play_enemy_fire(Mixer& mixer, std::string_view weapon, glm::vec3 listener,
                           glm::vec3 source, glm::vec3 direction, bool occluded)
{
    last_enemy_clips_.clear();
    auto gun = enemy_fire_.find(weapon);
    if (gun == enemy_fire_.end()) {
        weapon = weapon.substr(0, weapon.find('.'));
        gun = enemy_fire_.find(weapon);
    }
    if (gun == enemy_fire_.end()) {
        const auto mix = spatial_mix(Cue::enemy, listener, source, occluded, weapon, direction);
        if (!play(mixer, Cue::enemy, weapon, {}, 1, source, mix)) return false;
        last_enemy_clips_.push_back(last_clip_);
        return true;
    }
    const auto to_listener = listener - source;
    const float distance = glm::length(to_listener);
    const float reach = glm::length(direction) * distance;
    // A shot without a direction, or fired on top of the listener, counts as side on.
    const float facing = reach < 1e-6f ? 90.f : std::acos(std::clamp(
        glm::dot(direction, to_listener) / reach, -1.f, 1.f)) * 180.f / std::numbers::pi_v<float>;
    const float occlusion = occluded && occlusion_enabled_ ? occluded_gain_ : 1.f;
    for (std::size_t i = 0; i < gun->second.size(); ++i) {
        const auto& layer = gun->second[i];
        // shortcut: linear in dB between the cone angles, at most .6 dB from a linear gain ramp,
        // replace if Wwise's own ramp is verified.
        const float cone = layer.cone_outer > layer.cone_inner ? std::clamp(
            (facing - layer.cone_inner) / (layer.cone_outer - layer.cone_inner), 0.f, 1.f) : 0.f;
        const float decibels = layer.cone_db * cone + layer.makeup_db_per_m * distance;
        const float gain = layer.gain * occlusion * sample_falloff(layer.facing, facing) *
            sample_falloff(layer.reach, distance) * layer.attenuation.sample(distance) *
            std::pow(10.f, decibels / 20.f);
        if (gain < 1e-4f) continue;
        const auto& clip = layer.clips[std::uniform_int_distribution<std::size_t>(
            0, layer.clips.size() - 1)(random_)];
        // The clips ring for 2.7 s, longer than a whole spray, so each layer has a voice budget.
        const auto tag = static_cast<unsigned>(i) + 1;
        mixer.limit_remote_fire(tag, source, enemy_fire_voices_);
        const float pitch = layer.pitch_cents > 0 ? std::exp2(std::uniform_real_distribution<float>(
            -layer.pitch_cents, layer.pitch_cents)(random_) / 1200.f) : 1.f;
        // Thrown daggers share the gunfire bank but have their own delayed tail.
        const auto route = weapon.starts_with("bladestorm") ? Cue::count : Cue::enemy;
        if (!play_cue(mixer, route, clip.path, gain, pitch, source, VoiceGroup::remote_fire,
                      layer.delay_ms, layer.attenuation.low_pass_hz(distance, layer.cone_low_pass * cone),
                      occluded)) continue;
        mixer.tag_last_voice(tag);
        last_clip_ = {clip.name, gain, pitch, true};
        last_enemy_clips_.push_back(last_clip_);
    }
    return !last_enemy_clips_.empty();
}

// Every color of an imported skin shares the sounds in its family folder: <family>-<color>.
static std::string_view imported_family(std::string_view skin)
{
    const auto standard = av::skin::standard_stem(skin);
    if (av::skin::has_full_standard_pack(standard)) return standard;
    const auto end = skin.rfind('-');
    if (end == std::string_view::npos || end + 1 == skin.size()) return {};
    const auto family = skin.substr(0, end);
    return std::ranges::all_of(family, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    }) ? family : std::string_view{};
}

std::string Bank::resolved_melee_pack(std::string_view skin) const
{
    if (const auto found = melee_media_.find(skin); found != melee_media_.end() &&
        resolve("media/" + found->second + "/actions.json")) return found->second;
    const auto safe = [](std::string_view id) {
        return !id.empty() && id.front() != '-' && id.back() != '-' &&
            id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string_view::npos;
    };
    // A skin's own imported pack wins over the shared family one.
    if (const auto stem = av::skin::standard_stem(skin); safe(stem)) {
        const auto exact = "melee-" + std::string(stem);
        if (resolve("media/" + exact + "/actions.json")) return exact;
    }
    const auto legacy = melee_pack(skin);
    if (!legacy.empty() && (legacy == "blackmarket-butterfly" || legacy == "prime-axe" ||
        resolve("media/" + legacy + "/actions.json"))) return legacy;
    if (!safe(skin)) return legacy;
    for (const auto family : {skin, av::skin::standard_stem(skin), imported_family(skin)}) {
        if (!safe(family)) continue;
        // Prefer the selected skin's exact imported pack before a shared chroma family.
        const auto prefixed = "melee-" + std::string(family);
        if (resolve("media/" + prefixed + "/actions.json")) return prefixed;
        if (resolve("media/" + std::string(family) + "/actions.json")) return std::string(family);
    }
    return legacy;
}

std::string Bank::melee_pack(std::string_view skin)
{
    if (!skin.empty() && (skin.front() == '-' || skin.back() == '-' ||
        skin.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string_view::npos)) return {};
    skin = av::skin::standard_stem(skin);
    // port: app/fan-audio.js:19-30 @91eb5be
    if (skin.empty() || skin == "default" || skin == "melee" || skin == "knife") {
        return "melee-tactical";
    }
    if (skin == "blackmarket-butterfly" || skin == "orange-butterfly" ||
        skin == "black-market-butterfly-knife") return "blackmarket-butterfly";
    if (skin == "half-life-crowbar") return "prime-axe";
    if (skin == "soulstrife-scythe") return "melee-soulstrife";
    if (skin == "kuronami-no-yaiba") return "melee-kuronami";
    if (skin == "prime-axe" || skin == "soulstrife" || skin == "kuronami") {
        return "melee-" + std::string(skin);
    }
    if (av::melee::is_naru_kami(skin)) {
        return "melee-naru-kami";
    }
    if (skin.starts_with("prime-kunai")) {
        return "melee-prime-kunai";
    }
    if (skin.starts_with("phaseguard-splitter")) {
        return "melee-phaseguard-splitter";
    }
    if (skin == "onimaru-kunitsuna" || skin.starts_with("onimaru-kunitsuna-")) {
        return "melee-onimaru-kunitsuna";
    }
    if (skin == "ruined-king-blade" || skin.starts_with("ruined-king-blade-")) {
        return "melee-ruined-king-blade";
    }
    if (skin == "suit-of-aeris" || skin.starts_with("suit-of-aeris-")) {
        return "melee-suit-of-aeris";
    }
    if (skin == "xenohunter-knife") {
        return "melee-xenohunter";
    }
    if (skin == "champions-2024-blade" || skin == "champions-2024-jade-sword") {
        return "melee-champions-2024";
    }
    if (skin == "damascus-karambit" || skin == "champions-2021-karambit-mvp" ||
        skin == "champions-2021-karambit") {
        return "melee-champions-2021";
    }
    if (skin == "vct-2025-karambit" || skin.starts_with("vct-2025-karambit-")) {
        return "melee-vct-2025";
    }
    if (skin == "vct-2026-sigil" || skin.starts_with("vct-2026-sigil-")) {
        return "melee-vct-2026";
    }
    return {};
}

std::string Bank::rifle_folder(std::string_view weapon, std::string_view skin)
{
    const auto family = av::skin::standard_stem(skin);
    if (weapon == "phantom") {
        if (family == "blastx-phantom" || family == "oni-phantom" || family == "helix-phantom-purple")
            return std::string(family);
        if (skin.starts_with("mystbloom-phantom")) return "mystbloom-phantom";
        return skin.starts_with("recon-phantom") ? "recon-phantom" : "default-phantom";
    }
    if (weapon == "operator") return family == "rogue-operator" ? "rogue-operator" : "default-operator";
    if (weapon != "vandal") return {};
    if (family == "champions-vandal" || skin == "champions-vandal-mvp") return "champions-vandal";
    for (const auto& [prefix, folder] : std::array{
             std::pair{"rgx-vandal-", "rgx-vandal-yellow"}, std::pair{"gaia-vandal-", "gaia-vandal-orange"},
             std::pair{"primordium-vandal", "primordium-vandal"}, std::pair{"kuronami-vandal-", "kuronami-vandal-white"},
             std::pair{"prime-vandal", "prime-vandal"}, std::pair{"rogue-vandal", "rogue-vandal"},
             std::pair{"evori-vandal", "evori-vandal"}, std::pair{"solarstride-vandal-", "solarstride-vandal"}})
        if (skin.starts_with(prefix)) return folder;
    if (family == "vct-2025-vandal" || family == "singularity-vandal" || family == "prelude-vandal")
        return std::string(family);
    return "default-vandal";
}

std::vector<std::string> Bank::melee_clip_names(std::string_view pack) const
{
    std::vector<std::string> names;
    if (pack == "blackmarket-butterfly") return {"equip", "inspect", "attack1", "attack1-recovery", "attack2-rightclick"};
    if (pack == "prime-axe") return {"equip", "attack1", "attack2", "attack3"};
    if (pack.empty()) {
        return names;
    }
    const auto manifest = "media/" + std::string(pack) + "/actions.json";
    const auto path = resolve(manifest);
    if (!path) {
        return names;
    }
    try {
        // port: app/fan-audio.js:33-35 @91eb5be (Object.keys((await r.json()).actions)).
        const auto json = read_json(*path);
        const auto& actions = json.at("actions");
        if (!actions.is_object()) return names;
        for (const auto& [name, unused] : actions.items()) {
            if (!name.empty() && name.find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos)
                names.push_back(name);
        }
    } catch (const std::exception&) {
        names.clear();
    }
    return names;
}

unsigned Bank::melee_attack_count(std::string_view pack) const
{
    unsigned count = 0;
    for (const auto& name : melee_clip_names(pack)) {
        if (name.starts_with("attack") && name.size() > 6 &&
            std::all_of(name.begin() + 6, name.end(),
                        [](unsigned char c) { return std::isdigit(c); })) {
            ++count;
        }
    }
    return count;
}

std::vector<std::string> Bank::melee_manifests()
{
    std::vector<std::string> manifests;
    for (const std::string_view pack : melee_packs) {
        manifests.emplace_back("media/" + std::string(pack) + "/actions.json");
    }
    return manifests;
}

std::string Bank::melee_action_name(std::string_view pack, bool transform, bool inspect,
                                    bool heavy, unsigned combo, av::melee::NaruForm form,
                                    unsigned attack_count)
{
    // port: app/fan-audio.js:56-60 @91eb5be
    const bool kunai = pack == "melee-naru-kami" && form == av::melee::NaruForm::kunai;
    if (pack == "blackmarket-butterfly") return inspect ? "inspect" : heavy ? "attack2-rightclick" : "attack1";
    if (pack == "prime-axe") return inspect ? "inspect" : heavy ? "attack2" : "attack" + std::to_string(combo % 3 + 1);
    if (transform) {
        return form == av::melee::NaruForm::kunai ? "toKunai" : "toKatana";
    }
    if (inspect) {
        return kunai ? "kunaiInspect" : "inspect";
    }
    if (heavy) {
        return kunai ? "kunaiHeavy" : "heavy";
    }
    if (kunai) {
        return "kunaiAttack" + std::to_string(combo % 3 + 1);
    }
    const unsigned n = std::max(1u, attack_count);
    return "attack" + std::to_string(combo % n + 1);
}

bool Bank::play_melee(Mixer& mixer, std::string_view skin, bool transform, bool inspect,
                      bool heavy, unsigned combo, av::melee::NaruForm form,
                      bool preload, std::string* selected_clip)
{
    auto pack = resolved_melee_pack(skin);
    auto action = melee_action_name(
        pack, transform, inspect, heavy, combo, form, melee_attack_count(pack));
    auto relative = pack.empty() ? std::string{} : "media/" + pack + "/" + action + ".wav";
    const auto resolve_clip = [&](const std::string& name) -> std::optional<std::filesystem::path> {
        if (name.empty()) return {};
        const auto [entry, inserted] = resolved_.try_emplace(name);
        if (inserted) entry->second = resolve(name);
        return entry->second;
    };
    auto path = resolve_clip(relative);
    if (!path && !transform && !inspect) {
        // A missing skin-specific swing must not make an ordinary knife attack silent.
        pack = melee_pack("default");
        action = melee_action_name(pack, false, false, heavy, combo, {}, melee_attack_count(pack));
        relative = "media/" + pack + "/" + action + ".wav";
        path = resolve_clip(relative);
    }
    if (selected_clip) *selected_clip = relative;
    if (!path) return false;
    if (preload) return mixer.preload(*path);
    mixer.stop(VoiceGroup::action);
    const bool played = mixer.play(*path, melee_ext_gain, 1.f, {}, VoiceGroup::action);
    if (pack == "blackmarket-butterfly" && action == "attack1") {
        if (const auto recovery = resolve("media/blackmarket-butterfly/attack1-recovery.wav"))
            mixer.play(*recovery, melee_ext_gain, 1.f, {}, VoiceGroup::action, 580);
    }
    return played;
}

float Bank::elevation_pitch(float height_difference) const
{
    if (height_difference > elevation_) return above_pitch_;
    if (height_difference < -elevation_) return below_pitch_;
    return 1.f;
}

SpatialMix Bank::spatial_mix(Cue cue, glm::vec3 listener, glm::vec3 source, bool occluded,
                             std::string_view weapon,
                             std::optional<glm::vec3> shot_direction, std::string_view profile) const
{
    const auto delta = source - listener;
    const auto distance = glm::length(delta);
    if (cue == Cue::equip && !enemy_equip_enabled_) {
        return {0, 1};
    }
    if (cue == Cue::impact) profile = "bullet_impact";
    const bool movement = cue == Cue::step || cue == Cue::land || cue == Cue::jump;
    const auto* curve = movement || reference_falloff_
        ? cue_curves_[static_cast<unsigned>(cue)] : nullptr;
    float gain = 0;
    // Upstream OkAdunfX.js @ 91eb5be: jp(d) = .7 / (1 + max(0, d) / 14) for every enemy shot,
    // drills and Duels alike. The .7 is the enemy clip gain in play().
    if (cue == Cue::enemy && !enemy_fire_linear_falloff_ && !curve) {
        gain = 1.f / (1.f + distance / 14.f);
    } else if (curve) {
        gain = curve->sample(distance);
    } else if (!movement) {
        auto range = ranges_[static_cast<unsigned>(cue)];
        if (cue == Cue::enemy) {
            const auto suppressed = suppressed_fire_ranges_.find(weapon);
            if (suppressed != suppressed_fire_ranges_.end()) range = suppressed->second;
        }
        if (distance < range) gain = 1 - distance / range;
    }
    if (cue == Cue::enemy && directional_gunfire_ && shot_direction) {
        const auto aspect = gunfire_aspect(listener, source, *shot_direction);
        gain *= direction_gains_[static_cast<unsigned>(aspect)];
        // A silenced shot carries less to the side and away than toward the listener.
        if (aspect != GunfireAspect::toward && suppressed_fire_ranges_.contains(weapon)) {
            gain *= .8f;
        }
    }
    const float pitch = movement ? 1.f : elevation_pitch(delta.y);
    const float low_pass = curve && gain > 0.f ? curve->low_pass_hz(distance) : 0.f;
    auto mix = distance_mix(profile, distance, {gain, pitch, low_pass});
    if (mix.gain <= 0.f) return {0, 1};
    const bool apply_occ = occluded && occlusion_enabled_;
    mix.gain *= apply_occ ? occluded_gain_ : 1.f;
    if (apply_occ && occluded_low_pass_hz_ > 0.f) {
        mix.low_pass_hz = mix.low_pass_hz > 0.f
            ? (std::min)(mix.low_pass_hz, occluded_low_pass_hz_) : occluded_low_pass_hz_;
    }
    mix.occluded = occluded;
    return mix;
}

SpatialMix Bank::distance_mix(std::string_view profile, float distance, SpatialMix fallback) const
{
    if (const auto curve = falloff_curves_.find(profile); curve != falloff_curves_.end()) {
        float gain = curve->second.sample(distance);
        if (gain <= 0.f) return {0, fallback.pitch, 0.f, fallback.occluded};
        // A named curve replaces the incoming distance gain, including any previous occlusion trim.
        const bool apply_occ = fallback.occluded && occlusion_enabled_;
        if (apply_occ) gain *= occluded_gain_;
        float lpf = curve->second.low_pass_hz(distance);
        if (fallback.low_pass_hz > 0.f) {
            lpf = lpf > 0.f ? (std::min)(lpf, fallback.low_pass_hz) : fallback.low_pass_hz;
        }
        if (apply_occ && occluded_low_pass_hz_ > 0.f) {
            lpf = lpf > 0.f ? (std::min)(lpf, occluded_low_pass_hz_) : occluded_low_pass_hz_;
        }
        return {gain, fallback.pitch, lpf, fallback.occluded};
    }
    return fallback;
}

GunfireAspect Bank::gunfire_aspect(glm::vec3 listener, glm::vec3 source,
                                   glm::vec3 direction) const
{
    const auto to_listener = listener - source;
    if (glm::length(direction) < 1e-6f || glm::length(to_listener) < 1e-6f) {
        return GunfireAspect::beside;
    }
    const auto dot = glm::dot(glm::normalize(direction), glm::normalize(to_listener));
    const auto threshold = std::cos(direction_angle_deg_ * std::numbers::pi / 180.f);
    if (dot >= threshold) return GunfireAspect::toward;
    if (dot <= -threshold) return GunfireAspect::away;
    return GunfireAspect::beside;
}

float Bank::fire_level_gain(const std::string& clip)
{
    // Skin fire clips are exported at levels up to 23 dB apart. Match the loudest 50 ms window to
    // the level VALORANT plays that gun at (data/audio/fire-levels.json), anchored so the Blackthorn
    // Vandal clips (-9.6 dBFS) stay where they are, and keep the boosted peak at or under -1 dBFS.
    const auto [entry, inserted] = fire_levels_.try_emplace(clip, 1.f);
    if (inserted) {
        if (const auto path = resolve(clip)) {
            if (const auto loudness = measure_loudness(*path); loudness && loudness->window_rms > 0) {
                constexpr float reference_db = -9.6f, peak_ceiling = .891f;
                float target_db = reference_db;
                if (const auto level = fire_level_db_.find(clip.substr(0, clip.rfind('/')));
                    level != fire_level_db_.end()) {
                    target_db += level->second - fire_reference_db_;
                }
                entry->second = std::min(std::pow(10.f, target_db / 20.f) / loudness->window_rms,
                                         peak_ceiling / loudness->peak);
            }
        }
    }
    return entry->second;
}

std::vector<std::string> Bank::unmeasured_fire_folders() const
{
    std::vector<std::string> missing;
    const auto check = [&](std::string_view directory) {
        const auto folder = "media/" + std::string(directory);
        if (!fire_level_db_.contains(folder)) missing.push_back(folder);
    };
    for (const auto& skin : skins) {
        if (!skin.fire.empty()) check(skin.directory);
    }
    for (const auto& skin : local_skins_) {
        if (!skin.fire.empty() && !skin.optional) check(skin.directory);
    }
    return missing;
}

float Bank::gunfire_gain(GunfireAspect aspect) const
{
    return direction_gains_[static_cast<unsigned>(aspect)];
}

const AnnouncerLine* Bank::announcer_line(std::string_view event) const
{
    for (const auto& line : announcer_) {
        if (line.event == event) return &line;
    }
    return nullptr;
}

bool Bank::play_announcer(Mixer& mixer, std::string_view event, float volume)
{
    const auto* line = announcer_line(event);
    if (!line || line->clip.empty()) return false;
    const auto path = resolve(line->clip);
    if (!path) return false;
    return mixer.play(*path, announcer_gain_ * std::clamp(volume, 0.f, 1.f), 1, {},
                      VoiceGroup::announcer);
}

const AnnouncerLine* Bank::ui_line(std::string_view event) const
{
    for (const auto& line : ui_lines_) {
        if (line.event == event) return &line;
    }
    return nullptr;
}

bool Bank::play_ui(Mixer& mixer, std::string_view event, float volume)
{
    const auto* line = ui_line(event);
    if (!line) return false;
    const auto path = resolve(line->clip);
    if (!path) return false;
    float cents = line->cents;
    if (line->cents_random > 0) {
        cents += std::uniform_real_distribution(-line->cents_random, line->cents_random)(random_);
    }
    return mixer.play(*path, ui_gain_ * line->gain * std::clamp(volume, 0.f, 1.f),
                      std::pow(2.f, cents / 1200.f), {}, VoiceGroup::feedback);
}

bool Bank::play_agent_death(Mixer& mixer, std::string_view agent, std::uint64_t tick) const
{
    if (agent == "vulcan") agent = "kayo";
    const auto clip = std::format("agent-effects/death/{}-{}.wav", agent, tick % 3 + 1);
    if (const auto path = resolve(clip)) return mixer.play(*path, .5f);
    return false;
}

std::span<const std::string> Bank::step_clips(Cue cue, StepSurface surface) const
{
    const auto clips = [&](StepSurface id) -> const std::vector<std::string>& {
        return cue == Cue::land ? surface_clips_[id].land : surface_clips_[id].run;
    };
    if (surface < surface_clips_.size() && !clips(surface).empty()) return clips(surface);
    return clips(av::step_surface_from_name(av::default_step_surface_name));
}

std::span<const std::vector<std::string>> Bank::impact_layers(StepSurface surface) const
{
    if (surface < impact_clips_.size() && !impact_clips_[surface].empty()) {
        return impact_clips_[surface];
    }
    return impact_clips_[av::step_surface_from_name(av::default_step_surface_name)];
}

std::span<const std::string> Bank::knife_impacts(StepSurface surface) const
{
    const auto& found = surface < knife_clips_.size() && knife_clips_[surface]
        ? knife_clips_[surface] : knife_clips_[av::step_surface_from_name(av::default_step_surface_name)];
    return found ? std::span<const std::string>(*found) : std::span<const std::string>{};
}

const Bank::ZoomProfile* Bank::zoom_profile(std::string_view weapon, std::string_view skin) const
{
    const auto profile = [&](std::string_view attachment) -> const ZoomProfile* {
        const auto entry = zoom_attachments_.find(attachment);
        if (entry == zoom_attachments_.end()) return nullptr;
        const auto route = zoom_profiles_.find(entry->second);
        return route == zoom_profiles_.end() ? nullptr : &route->second;
    };
    if (const auto variant = zoom_variants_.find(skin); variant != zoom_variants_.end())
        return profile(variant->second);
    for (const auto& [family, attachment] : zoom_families_) {
        if (family.ends_with(weapon) &&
            (skin == family || (skin.starts_with(family) && skin.substr(family.size()).starts_with('-'))))
            return profile(attachment);
    }
    const auto stock = zoom_stock_.find(weapon);
    return stock == zoom_stock_.end() ? nullptr : profile(stock->second);
}

std::optional<Cue> Bank::zoom_transition(int level, bool reset, std::string_view weapon,
                                        std::string_view skin, double progress)
{
    // Gun_Zoomable toggles attachment visibility at CosmeticZoomInTriggerPercent.
    if (level > 0 && zoom_level_ == 0) {
        if (const auto* profile = zoom_profile(weapon, skin); profile && progress < profile->open_at)
            return {};
    }
    const int previous = zoom_level_;
    zoom_level_ = level;
    if (reset || previous == level) return {};
    return level > previous ? Cue::ads_in : Cue::ads_out;
}

bool Bank::play(Mixer& mixer, Cue cue, std::string_view weapon, std::string_view skin,
                unsigned stage, std::optional<glm::vec3> position, SpatialMix mix, bool preload,
                bool stock_actions, StepSurface surface, StockActionContext stock_context)
{
    // Upstream OkAdunfX.js:72 @ 91eb5be (playEnemyFire) connects the shot straight to the
    // master bus, so enemy fire plays centered unless enemy_fire_spatial opts into panning.
    if (cue == Cue::enemy && !enemy_fire_spatial_) position.reset();
    const bool zoom = cue == Cue::ads_in || cue == Cue::ads_out;
    if ((zoom || cue == Cue::low_ammo) && (position || mix.gain <= 0)) return false;
    const bool feedback = cue == Cue::head || cue == Cue::body ||
                          cue == Cue::victim_head || cue == Cue::victim_body;
    const bool action = cue == Cue::equip || cue == Cue::reload || cue == Cue::inspect;
    const auto group = feedback ? VoiceGroup::feedback : cue == Cue::kill ? VoiceGroup::kill :
        action ? (position ? VoiceGroup::remote_action : VoiceGroup::action) :
        !position && (zoom || cue == Cue::fire || cue == Cue::alternate || cue == Cue::step ||
                      cue == Cue::land || cue == Cue::jump) ? VoiceGroup::local_player :
        VoiceGroup::general;
    const auto emit = [&](const Clip& clip, float pitch = 1) {
        if (clip.path.empty() || mix.gain <= 0) return false;
        const auto [entry, inserted] = resolved_.try_emplace(clip.path);
        if (inserted) entry->second = resolve(clip.path);
        const auto& path = entry->second;
        if (!path) return false;
        if (preload) return mixer.preload(*path);
        const auto gain = clip.gain * mix.gain;
        const bool melee = (weapon == "melee" || weapon == "knife") &&
                           (cue == Cue::fire || cue == Cue::alternate);
        if (!play_cue(mixer, melee ? Cue::count : cue, *path, gain, pitch * mix.pitch, position, group, clip.delay_ms,
                      mix.low_pass_hz, mix.occluded)) {
            return false;
        }
        last_clip_ = {clip.path, gain, pitch * mix.pitch, position.has_value()};
        return true;
    };
    if (zoom || cue == Cue::low_ammo) {
        const std::string name(cue_names[static_cast<unsigned>(cue)]);
        if (zoom) {
            for (const auto& row : zoom_clips_)
                if (row.cue == cue && matches(weapon, skin, row.weapon, row.id) && emit(row.clip))
                    return true;
            const auto file = "/" + name + ".wav";
            const auto stock = "default-" + std::string(weapon);
            const auto selected = find_skin(find_local(local_skins_, weapon, skin), weapon, skin);
            const auto folder = selected ? std::string(selected->directory) : rifle_folder(weapon, skin);
            if (!folder.empty() && folder != stock && emit({"media/" + folder + file})) return true;
            if (const auto family = imported_family(skin); !family.empty()) {
                const auto path = "media/" + std::string(family);
                if (resolve(path + "/actions.json") && emit({path + file})) return true;
            }
            const auto* profile = zoom_profile(weapon, skin);
            const Clip stock_clip{"media/" + stock + file};
            if (!profile && emit(stock_clip)) return true;
            const auto& route = profile ? *profile : zoom_fallback_;
            const auto& clip = cue == Cue::ads_in ? route.open : route.close;
            if (clip) {
                if (clip->empty()) return false;
                if (emit({"media/ads/" + *clip})) return true;
            }
            if (profile && emit(stock_clip)) return true;
        }
        if (preload) return false;
        const float pitch = cue == Cue::ads_out ? .8f : cue == Cue::ads_in ? 1.f : 1.4f;
        const float gain = mix.gain * (cue == Cue::low_ammo ? .16f : .1f);
        if (!play_cue(mixer, cue, {}, gain, pitch, {}, VoiceGroup::local_player,
                      cue == Cue::low_ammo ? 45 : 0, 0, false)) return false;
        last_clip_ = {name, gain, pitch, false};
        return true;
    }
    // Exact authored source rows precede only stock weapon audio; never override a skin.
    // Positioned shots keep the existing source-attested distance/cone layers when present.
    if ((cue != Cue::enemy || !enemy_fire_.contains(weapon)) && mix.gain > 0 &&
        (!position || stock_actions || cue == Cue::enemy)) {
        if (const auto profile = stock_audio_.find(weapon); profile != stock_audio_.end()) {
            const auto* timeline = choose_stock_timeline(profile->second, weapon, skin,
                cue_names[static_cast<unsigned>(cue)], position.has_value() || cue == Cue::enemy, stock_context);
            if (timeline) {
                if (preload) {
                    bool ready = true;
                    for (const auto& row : *timeline)
                        for (const auto& clip : row)
                            ready &= emit({clip.path, clip.gain, clip.delay_ms});
                    return ready;
                }
                std::vector<Clip> chosen;
                chosen.reserve(timeline->size());
                bool ready = true;
                unsigned rotation = rotation_;
                for (const auto& row : *timeline) {
                    const auto& clip = row[rotation++ % row.size()];
                    chosen.push_back({clip.path, clip.gain, clip.delay_ms});
                    const auto found = resolved_.find(clip.path);
                    ready &= found != resolved_.end() && found->second &&
                        mixer.preload(*found->second);
                }
                if (ready) {
                    if (action) mixer.stop(group);
                    rotation_ = rotation;
                    bool played = false;
                    for (const auto& clip : chosen) played |= emit(clip);
                    if (played) return true;
                }
            }
        }
    }
    const auto missing = [&](std::string_view path) {
        const auto found = resolved_.find(path);
        return found != resolved_.end() && !found->second;
    };
    if ((weapon == "melee" || weapon == "knife") && (position || melee_pack(skin).empty()) &&
        (cue == Cue::inspect || cue == Cue::fire || cue == Cue::alternate)) {
        if (const auto pack = resolved_melee_pack(skin); !pack.empty()) {
            const auto name = melee_action_name(pack, false, cue == Cue::inspect,
                                                cue == Cue::alternate, stage ? stage - 1 : 0,
                                                av::melee::NaruForm{}, melee_attack_count(pack));
            return emit({"media/" + pack + "/" + name + ".wav", melee_ext_gain});
        }
        if (position) return false;
    }
    if (cue == Cue::impact) {
        // VALORANT plays every layer of the surface value together, one random wem per layer.
        last_impact_clips_.clear();
        bool started = false;
        for (const auto& layer : impact_layers(surface)) {
            const auto index = std::uniform_int_distribution<std::size_t>(0, layer.size() - 1)(random_);
            if (emit({layer[index], impact_gain_},
                     std::uniform_real_distribution(.97f, 1.03f)(random_))) {
                last_impact_clips_.push_back(layer[index]);
                started = true;
            }
        }
        return started;
    }
    if (feedback) {
        // Wwise Play_Hit_Confirm_{Head,Body} anchored to AimVal's -5.2382 dB mix offset:
        // Shooter Body: SC p6=+8, bus p5=-9 (-1 dB Wwise -> -6.238 dB -> 0.4876), 30 ms, [-100..100]c.
        // Shooter Head: SC p0=-3 p6=-3, bus p5=-9 (-15 dB Wwise -> -20.238 dB -> 0.0973), 50 ms.
        // Victim Body: layer A p0=-2 (-3 dB Wwise -> 0.3873) + layer B p0=-15 (-16 dB -> 0.0867), 30 ms.
        // Victim Head: -15 dB Wwise -> 0.0973, 50 ms, [-50..0]c.
        if (cue == Cue::head) {
            return emit({hit_path(true, pick_avoid_repeat(random_, 3, previous_head_)), .0973f, 50});
        }
        if (cue == Cue::body) {
            const float cents = std::uniform_real_distribution(-100.f, 100.f)(random_);
            return emit({hit_path(false, pick_avoid_repeat(random_, 4, previous_body_)), .4876f, 30},
                        std::pow(2.f, cents / 1200.f));
        }
        if (cue == Cue::victim_head) {
            const float cents = std::uniform_real_distribution(-50.f, 0.f)(random_);
            return emit({victim_hit_path("victim-head",
                         pick_avoid_repeat(random_, 3, previous_victim_head_)), .0973f, 50},
                        std::pow(2.f, cents / 1200.f));
        }
        const auto a = victim_hit_path("victim-body-a",
            pick_avoid_repeat(random_, 4, previous_victim_body_a_));
        const auto b = victim_hit_path("victim-body-b",
            pick_avoid_repeat(random_, 4, previous_victim_body_b_));
        bool played = emit({a, .3873f, 30});
        played |= emit({b, .0867f, 30});
        return played;
    }
    const auto& fallback = extra_clips_[static_cast<unsigned>(cue)];
    if (cue == Cue::jump) {
        const auto default_id = av::step_surface_from_name(av::default_step_surface_name);
        const auto& layers = surface < surface_clips_.size() && !surface_clips_[surface].jump.empty()
            ? surface_clips_[surface].jump : surface_clips_[default_id].jump;
        if (!layers.empty()) {
            const float gain = position ? remote_foley_gain : own_foley_gain;
            bool played = false;
            for (const auto& layer : layers) {
                const auto index = std::uniform_int_distribution<std::size_t>(0, layer.size() - 1)(random_);
                const auto& clip = layer[index];
                played |= emit({clip.path, clip.gain * gain});
            }
            return played;
        }
    }
    const bool takeoff = cue == Cue::jump && !position;
    if (cue >= Cue::jump && !takeoff) return emit(fallback);
    if (cue == Cue::step || cue == Cue::land || takeoff) {
        // VALORANT picks a random wem of the surface under the pawn. Without extracted
        // surface clips the upstream generic set plays, as before.
        const auto surface_set = step_clips(cue, surface);
        if (cue == Cue::step || takeoff) {
            const auto count = static_cast<int>(surface_set.empty() ? footsteps.size()
                                                                    : surface_set.size());
            auto index = std::uniform_int_distribution(0, count - 1)(random_);
            if (index == previous_step_) {
                index = (index + 1) % count;
            }
            previous_step_ = index;
            const float step_gain = position ? remote_foley_gain : own_foley_gain;
            return emit({surface_set.empty() ? std::string(footsteps[index]) : surface_set[index],
                         takeoff ? .25f : step_gain}, 1.f);
        }
        const auto index = surface_set.empty()
            ? 0 : std::uniform_int_distribution<std::size_t>(0, surface_set.size() - 1)(random_);
        return emit({surface_set.empty() ? std::string(landing) : surface_set[index],
                     position ? remote_foley_gain : own_foley_gain}, 1.f);
    }
    if (cue == Cue::grid) {
        return emit({grid_hit});
    }
    const auto* local = find_local(local_skins_, weapon, skin);
    auto selected = find_skin(local, weapon, skin);
    if (cue == Cue::kill) {
        if (weapon.empty() || weapon == "melee" || weapon == "knife") {
            return false;
        }
        const auto bank = local && !local->kill_extension.empty() &&
            local_owns_selection(local, weapon, skin) ? skin_view(*local) :
            selected && !selected->kill_extension.empty() ? *selected : default_kills;
        // SelectKillBannerSound caps the count at six. Older AIMVAL packs fall back to five.
        const auto variant = std::clamp(stage % headshot_kill, 1u, max_kill_tier) - 1;
        const auto play_variant = [&](unsigned index) {
            const bool head = (preload || stage >= headshot_kill) &&
                emit({kill_path(bank, index, true), bank.kill_gain});
            if (head && !preload) return true;
            return emit({kill_path(bank, index), bank.kill_gain}) || head;
        };
        return play_variant(variant) ||
            (variant == max_kill_tier - 1 && play_variant(variant - 1));
    }
    if (!preload && action && mix.gain > 0) {
        mixer.stop(group);
    }
    const bool kill_only = local && local->optional && local->fire.empty() &&
        local->equip.empty() && local->reload.empty() && local->inspect.empty() &&
        selected && selected->id == local->id;
    // Built-in fire packs can have a separate imported action pack for the chroma family.
    const auto family = av::skin::standard_stem(skin);
    const bool family_action = action && !local && selected && selected->id.ends_with('-');
    if ((!selected || kill_only || family_action) && weapon != "melee" && weapon != "knife") {
        if (const auto family = imported_family(skin); !family.empty()) {
            const auto folder = "media/" + std::string(family) + "/";
            const char* name = cue == Cue::equip ? "equip.wav" : cue == Cue::reload ? "reload.wav" :
                               cue == Cue::inspect ? "inspect.wav" : cue == Cue::fire ? "fire1.wav" : nullptr;
            if (name && resolve(folder + "actions.json") &&
                emit({folder + name, family_action ? .5f : 1.f})) return true;
        }
    }
    if (selected && selected->id == "arcane-sheriff") {
        const auto& clips = cue == Cue::equip ? arcane_equip_ :
                            cue == Cue::reload ? arcane_reload_ :
                            cue == Cue::inspect ? arcane_inspect_ : arcane_fire_;
        bool played = false;
        for (const auto& clip : clips) {
            played |= emit(clip);
        }
        if (played) {
            return true;
        }
    }
    if (cue == Cue::inspect) {
        const bool primordium = selected && selected->id == "primordium-vandal";
        bool played = false;
        if (local) for (const auto& variants : local->inspect)
            if (!variants.empty()) played |= emit(variants[rotation_++ % variants.size()]);
        // An imported inspect is the complete mix for the bare Primordium ID too.
        if (played && (primordium || local_owns_selection(local, weapon, skin))) return true;
        if (primordium)
            for (const auto& variants : primordium_inspect_)
                if (!variants.empty()) played |= emit(variants[rotation_++ % variants.size()]);
        if (weapon == "vandal" && (family == "champions-vandal" || skin == "champions-vandal-mvp")) {
            played |= emit({"media/champions-vandal/inspect.wav", .75f});
            played |= emit({"media/champions-vandal/inspect-music.wav", .32f});
        }
        return played;
    }
    if (cue == Cue::equip) {
        // A registry skin that ships action sounds plays them before the built in weapon cases.
        if (local && !local->equip.empty()) {
            if (emit(local->equip[rotation_++ % local->equip.size()])) {
                return true;
            }
        }
        if (weapon == "melee" || weapon == "knife") {
            if (const auto pack = resolved_melee_pack(skin); !pack.empty() &&
                emit({"media/" + pack + "/equip.wav", melee_ext_gain})) {
                return true;
            }
        }
        if (const auto folder = rifle_folder(weapon, skin); !position && !folder.empty())
            return emit({"media/" + folder + "/equip.wav", .8f});
        if (weapon == "classic" && !position) return emit({classic_equip, .8f});
        return weapon == "headhunter" && emit({headhunter_equip});
    }
    if (cue == Cue::reload) {
        if (local && !local->reload.empty()) {
            bool played = false;
            for (const auto& variants : local->reload) {
                if (!variants.empty()) {
                    played |= emit(variants[rotation_++ % variants.size()]);
                }
            }
            if (played) {
                return true;
            }
        }
        if (selected && selected->id == "prime-guardian") {
            return emit({guardian_reload, 1.5f});
        }
        bool played = false;
        if (selected && selected->id == "primordium-vandal") {
            for (const auto& variants : primordium_reload_) {
                if (!variants.empty()) {
                    played |= emit(variants[rotation_++ % variants.size()]);
                }
            }
        }
        if (!played && !(selected && selected->id == "primordium-vandal")) {
            if (const auto folder = rifle_folder(weapon, skin); !folder.empty()) {
                if (emit({"media/" + folder + "/reload.wav", .8f})) return true;
                if (!position) return false;
                const auto stock_folder = rifle_folder(weapon, {});
                if (stock_folder != folder && emit({"media/" + stock_folder + "/reload.wav", .8f})) return true;
            }
        }
        return played || (stock_actions && stock_actions_enabled_ && emit(fallback));
    }
    if ((cue == Cue::fire || cue == Cue::alternate) &&
        (!selected || selected->fire.empty()) && local && !local->fire.empty()) {
        selected = skin_view(*local);
    }
    if (cue == Cue::alternate && weapon == "bucky") {
        selected = skins[std::size(skins) - 1];
    } else if (weapon == "tourdeforce" && (!selected || selected->fire.empty())) {
        selected = skins[std::size(skins) - 2];
    }
    if (selected && !selected->fire.empty()) {
        auto path = fire_path(*selected, rotation_++ % selected->variants);
        const auto level = fire_level_gain(path);
        if (emit({path, selected->fire_gain * level})) return true;
        if (missing(path)) {
            log_once(LogLevel::warning, "audio: fire clip " + path + " for " + std::string(weapon) +
                     "/" + std::string(skin) + " not found, using the stock gun sound");
        }
    }
    // Upstream app/site/next/js/OkAdunfX.js:33 @ f74986c (playEnemyFire). Enemy fire keeps the
    // full .5 clip level: extracted third-person layers (TP_CU and TP_Dist) measure about 3 dB
    // hotter than the shared base clips, so the old .7 trim put remote shots under local fire.
    const float gain = cue == Cue::enemy ? enemy_fire_gain_ : .5f;
    const float pitch = std::uniform_real_distribution(.97f, 1.03f)(random_);
    const auto emit_variants = [&](const auto& variants, bool pitch_player) {
        return cue == Cue::enemy ? emit({variants.front(), gain}, pitch) :
            emit({variants[rotation_++ % variants.size()], .5f}, pitch_player ? pitch : 1.f);
    };
    if (weapon == "headhunter") {
        return emit_variants(headhunter_fire, false);
    }
    if (weapon == "warden") {
        return emit_variants(warden_fire, true);
    }
    if (weapon == "bandit") {
        return emit_variants(bandit_fire, true);
    }
    for (std::string_view path : base_fire) {
        if (path.substr(6, path.find('.') - 6) != weapon) continue;
        if (emit({std::string(path), gain}, pitch)) return true;
        if (missing(path)) {
            log_once(LogLevel::warning, "audio: fire clip " + std::string(path) + " not found, using " +
                     (weapon == "vandal" ? vandal_fallback : "no sound"));
        }
    }
    return weapon == "vandal" && emit({vandal_fallback, gain}, pitch);
}

bool Bank::play_footstep(Mixer& mixer, const av::FootstepRequest& request,
                         av::FootstepSelection* out)
{
    if (out) *out = {};
    const auto gait = static_cast<std::size_t>(request.gait);
    const auto view = static_cast<std::size_t>(request.viewpoint);
    if (gait >= 5 || view >= 5) return false;
    const bool first_person = first_person_step(view);
    const auto position = first_person ? std::nullopt : request.position;
    if (!first_person && !position) return false;

    const bool jump = request.gait == StepGait::jump;
    const bool land = request.gait == StepGait::land;
    const auto cue = jump ? Cue::jump : land ? Cue::land : Cue::step;
    const auto group = first_person ? VoiceGroup::local_player : VoiceGroup::general;
    const auto get_mix = [&] {
        SpatialMix mix{request.mix.gain, request.mix.pitch, request.mix.low_pass_hz,
                       request.mix.occluded && occlusion_enabled_};
        if (position && request.mix.listener) {
            const auto spatial = spatial_mix(cue, *request.mix.listener, *position, mix.occluded);
            mix.gain *= spatial.gain;
            if (spatial.low_pass_hz > 0.f) {
                mix.low_pass_hz = mix.low_pass_hz > 0.f
                    ? (std::min)(mix.low_pass_hz, spatial.low_pass_hz) : spatial.low_pass_hz;
            }
        }
        return mix;
    };
    const auto play_clip = [&](const std::string& path, float gain, float pitch, unsigned delay,
                               const SpatialMix& mix) {
        if (gain <= 0.f) return false;
        const auto [entry, inserted] = resolved_.try_emplace(path);
        if (inserted) entry->second = resolve(path);
        if (!entry->second) {
            if (inserted) log_once(LogLevel::warning, "audio: unavailable footstep clip " + path);
            return false;
        }
        if (!play_cue(mixer, cue, *entry->second, gain, pitch, position, group, delay,
                      mix.low_pass_hz, mix.occluded)) {
            log_once(LogLevel::warning, "audio: could not start footstep clip " + path);
            return false;
        }
        last_clip_.path.assign(path);
        last_clip_.gain = gain;
        last_clip_.pitch = pitch;
        last_clip_.spatial = position.has_value();
        return true;
    };
    const auto selected = [&](const std::string& path, std::size_t index, float gain, float pitch) {
        if (!out || !out->clip_path.empty()) return;
        out->clip_path = path;
        out->variant_index = static_cast<std::uint32_t>(index);
        out->gain = gain;
        out->pitch = pitch;
        out->spatial = position.has_value();
        if (position) out->position = *position;
    };

    if (request.state == FootstepState::normal) {
        if (const auto* found = footstep_route(request.agent_id, {view, gait, request.surface})) {
            const auto& route = *found;
            if (route.silent) return false;
            const bool spatial_ready = request.mix.listener && request.occlusion_known &&
                                       (!request.mix.occluded || route.occluded);
            const float distance = spatial_ready && position ? glm::length(*position - *request.mix.listener) : 0.f;
            if (first_person || (spatial_ready && std::isfinite(distance))) {
                if (position && distance > route.attenuation.range_m) return false;
                // The mixer applies a local-player trim. Authored gain already includes the source bus.
                float base_gain = request.mix.gain / (first_person ? .501187f : 1.f);
                float low_pass = request.mix.low_pass_hz;
                if (position) {
                    const float volume = sample_falloff(route.attenuation.points, distance);
                    if (route.linear_offset_volume) base_gain *= 1.f + volume;
                    else if (volume <= -200.f) return false;
                    else base_gain *= std::pow(10.f, volume / 20.f);
                    low_pass = stronger_low_pass(low_pass, sample_falloff(route.attenuation.low_pass, distance));
                    if (request.mix.occluded) {
                        base_gain *= route.occluded->gain;
                        low_pass = stronger_low_pass(low_pass, route.occluded->low_pass_hz);
                    }
                }
                if (base_gain <= 0.f) return false;
                std::array<FootstepVoice, Mixer::max_footstep_layers> voices{};
                std::array<const std::string*, Mixer::max_footstep_layers> names{};
                std::array<FootstepPlaylist*, 512> touched;
                std::size_t count = 0, touched_count = 0;
                const auto event = splitmix64(request.actor_id ^ 0x6163746f72ULL) ^ splitmix64(request.event_seq);
                const auto choose = [&](auto&& self, const FootstepNode& node, float db, float cents,
                                        float lpf, unsigned delay) -> void {
                    const auto seed = splitmix64(event ^ node.id);
                    db += std::lerp(node.gain_min, node.gain_max, deterministic_unit(seed, 0x6761696eULL));
                    cents += std::lerp(node.pitch_min, node.pitch_max, deterministic_unit(seed, 0x7069746368ULL));
                    lpf = stronger_low_pass(lpf, node.low_pass_hz);
                    delay += node.delay_ms;
                    if (node.media) {
                        names[count] = &node.media->first;
                        voices[count++] = {&node.media->second, base_gain * std::pow(10.f, db / 20.f),
                            request.mix.pitch * std::exp2(cents / 1200.f), lpf, delay, node.filters};
                    } else if (!node.weights.empty()) {
                        auto eligible = UINT64_MAX >> (64 - node.children.size());
                        auto total = node.weight_sum;
                        if (auto* playlist = node.playlist) {
                            if (!playlist->staged) {
                                touched[touched_count++] = playlist;
                                playlist->pending = playlist->committed;
                                playlist->staged = true;
                            }
                            auto& history = playlist->pending;
                            if (playlist->shuffle && history.played == eligible) history.played = 0;
                            eligible &= ~history.played;
                            for (std::size_t i = 0; i < history.count; ++i) {
                                eligible &= ~(std::uint64_t{1} << history.recent[i]);
                            }
                            total = 0;
                            for (std::size_t i = 0; i < node.weights.size(); ++i) {
                                if (eligible & (std::uint64_t{1} << i)) total += node.weights[i];
                            }
                        }
                        auto pick = splitmix64(seed ^ 0x706c61796c697374ULL) % total;
                        for (std::size_t i = 0; i < node.children.size(); ++i) {
                            const auto bit = std::uint64_t{1} << i;
                            if (!(eligible & bit)) continue;
                            if (pick < node.weights[i]) {
                                if (auto* playlist = node.playlist) {
                                    auto& history = playlist->pending;
                                    if (playlist->shuffle) history.played |= bit;
                                    if (playlist->avoid_repeat) {
                                        history.recent[history.cursor] = static_cast<std::uint8_t>(i);
                                        history.cursor = (history.cursor + 1) % playlist->avoid_repeat;
                                        history.count = std::min(history.count + 1, std::size_t(playlist->avoid_repeat));
                                    }
                                }
                                self(self, node.children[i], db, cents, lpf, delay);
                                break;
                            }
                            pick -= node.weights[i];
                        }
                    } else {
                        for (const auto& child : node.children) self(self, child, db, cents, lpf, delay);
                    }
                };
                choose(choose, route.tree, 0.f, 0.f, low_pass, 0);
                const bool started = mixer.play_footstep_layers(cue, std::span(voices).first(count), position);
                for (std::size_t i = 0; i < touched_count; ++i) {
                    auto& playlist = *touched[i];
                    if (started) playlist.committed = playlist.pending;
                    playlist.staged = false;
                }
                if (started) {
                    if (out) {
                        const auto& first = voices[0];
                        selected(*names[0], 0, first.gain, first.pitch);
                        out->event_id = route.event_id;
                        out->boot_profile = route.boot_profile;
                        out->layers.reserve(count);
                        for (std::size_t i = 0; i < count; ++i) {
                            const auto& voice = voices[i];
                            out->layers.push_back({*names[i], voice.gain, voice.pitch, voice.low_pass_hz, voice.delay_ms,
                                voice.filters.high_pass_hz, voice.filters.output_low_pass_hz, voice.filters.output_high_pass_hz});
                        }
                    }
                    return true;
                }
            }
        }
    }

    if (request.gait == StepGait::walk || request.gait == StepGait::crouch_walk) return false;
    const auto mix = get_mix();
    if (mix.gain <= 0.f) return false;
    const float gain = first_person ? own_foley_gain
        : request.viewpoint == AudioViewpoint::third_person_ally ? ally_foley_gain : remote_foley_gain;
    const auto submit_fallback = [&](const std::string& path, std::size_t index, float gain,
                                     unsigned delay = 0) {
        const float final_gain = gain * mix.gain;
        if (!play_clip(path, final_gain, mix.pitch, delay, mix)) return false;
        selected(path, index, final_gain, mix.pitch);
        if (out) out->boot_profile = "generic_fallback";
        return true;
    };
    if (jump) {
        const auto default_id = step_surface_from_name(default_step_surface_name);
        const auto& layers = request.surface < surface_clips_.size() && !surface_clips_[request.surface].jump.empty()
            ? surface_clips_[request.surface].jump : surface_clips_[default_id].jump;
        bool played = false;
        for (std::size_t i = 0; i < layers.size(); ++i) {
            const auto& layer = layers[i];
            const auto actor = request.actor_id ^ (i * 0x9e3779b97f4a7c15ULL);
            const auto first = deterministic_variant_index(actor, request.event_seq, layer.size());
            for (std::size_t offset = 0; offset < layer.size(); ++offset) {
                const auto index = (first + offset) % layer.size();
                const auto& clip = layer[index];
                if (submit_fallback(clip.path, index, clip.gain * gain, clip.delay_ms)) {
                    played = true;
                    break;
                }
            }
        }
        if (played) return true;
    }
    const auto clips = step_clips(land ? Cue::land : Cue::step, request.surface);
    if (!clips.empty()) {
        const auto first = deterministic_variant_index(request.actor_id, request.event_seq, clips.size());
        for (std::size_t offset = 0; offset < clips.size(); ++offset) {
            const auto index = (first + offset) % clips.size();
            if (submit_fallback(clips[index], index, gain)) return true;
        }
    }
    if (land) return submit_fallback(landing, 0, gain);
    const auto first = deterministic_variant_index(request.actor_id, request.event_seq, footsteps.size());
    for (std::size_t offset = 0; offset < footsteps.size(); ++offset) {
        const auto index = (first + offset) % footsteps.size();
        if (submit_fallback(footsteps[index], index, gain)) return true;
    }
    return false;
}

}
