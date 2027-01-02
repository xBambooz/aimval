#include "drill_session.hpp"

#include <av/assets/pack.hpp>

#include <av/sim/drill_shuffle.hpp>
#include "hush_hud.hpp"
#include "map_session.hpp"
#include "practice_lineups.hpp"
#include "../../game/services/valorant_import.hpp"
#include "../../game/services/workshop.hpp"

#include "av/core/clock.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/skin_family.hpp"
#include "crouch_toggle.hpp"
#include "scroll_input.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <stdexcept>
#include <glm/geometric.hpp>

namespace aimval {
namespace {

namespace fs = std::filesystem;
using namespace av::sim;
constexpr double radians = std::numbers::pi / 180;
std::atomic<std::uint64_t> next_effects_epoch{1};

DrillFile load_practice_map(const fs::path& root, const Drill& drill, std::string_view catalog = "maps")
{
    const auto maps = av::read_json(root / "data/maps.json");
    const auto& entries = maps.at(catalog);
    DrillFile local;
    local.item.name = drill.name;
    local.item.shareCode = drill.id;
    local.item.mapId = drill.map;
    local.doc.meta.id = drill.id;
    local.doc.meta.name = drill.name;
    local.doc.environment.map = drill.map;
    const auto& spawn = entries.at(drill.map).at("defaultSpawn");
    const auto& p = spawn.at("position");
    local.doc.playerSpawn = {{p.at("x").get<double>(), p.at("y").get<double>(), p.at("z").get<double>()},
                             spawn.at("yaw").get<double>()};
    if (drill.practice_pose) {
        const auto& pose = *drill.practice_pose;
        local.doc.playerSpawn = {{pose.feet.x, pose.feet.y, pose.feet.z}, pose.view.yaw};
    }
    local.doc.rules.duration = drill.duration;
    local.doc.rules.weapon = drill.weapon;
    local.doc.rules.scoring = "clicking";
    local.doc.rules.fireMode = "hold";
    local.doc.rules.playerMovable = true;
    return local;
}

DrillFile load_client_scenario(const fs::path& root, const fs::path& name)
{
    std::error_code error;
    if (fs::is_regular_file(name, error)) {
        return load_drill(name);
    }
    if (name.has_parent_path() || name.extension() != ".json") {
        throw std::runtime_error("Invalid scenario filename");
    }
    // Creator exports are saved beside the player's settings and play through
    // the same drill loader as the shipped scenarios.
    if (const auto* appdata = _wgetenv(L"APPDATA"); appdata && *appdata) {
        const auto creator = fs::path(appdata) / "AimVal" / "creator" / name;
        std::error_code error;
        if (fs::is_regular_file(creator, error)) {
            return load_drill(creator);
        }
    }
    return load_shipped_drill(root / "data", name);
}

DrillFile load_client_drill(const fs::path& root, const Drill& drill)
{
    if (drill.id != "aimval-arena") {
        return load_client_scenario(root, drill.file);
    }
    DrillFile local;
    local.item.shareCode = drill.id;
    local.doc = parse_scene_doc(av::read_json(root / "data/drills/arena.json"), drill.file);
    local.warnings = validate_scene_doc(local.doc, drill.file);
    return local;
}

DrillFile apply_client_launch(DrillFile loaded, const DrillLaunchOptions& launch)
{
    if (launch.aim_rush) {
        apply_aim_rush_picks(loaded, *launch.aim_rush);
    }
    if (launch.tweaks) {
        apply_drill_tweaks(loaded, *launch.tweaks);
    }
    if (!launch.start_weapon.empty() && loaded.doc.rules.weapon != "melee") {
        loaded.doc.rules.weapon = launch.start_weapon;
    }
    return loaded;
}

av::sim::AgentId workshop_lock(const DrillFile& drill)
{
    const auto& extras = drill.doc.rules.extras;
    const auto lock = extras.find("lockAgent");
    return lock != extras.end() && lock->is_string()
        ? av::sim::agent_from_string(lock->get<std::string>()) : av::sim::AgentId::none;
}

std::optional<std::string> launch_rank(const DrillLaunchOptions& launch, int rank)
{
    if (((launch.workshop && !launch.workshop->builtin) || launch.creator) && !launch.rank_id) return std::nullopt;
    return (launch.rank_id && !launch.rank_id->empty())
        ? *launch.rank_id : std::string(rank_ids.at(rank));
}

DrillLaunchOptions with_drill_source(DrillLaunchOptions launch, const Drill& drill)
{
    launch.creator = drill.is_creator;
    launch.own_drill = drill.is_creator && !fs::path(drill.file).filename().string().starts_with("workshop-");
    if (launch.workshop && launch.workshop->ranked && !launch.workshop->replay)
        launch.ranked_dash_dodge = av::workshop::probe_replay_rules() >= 3;
    return launch;
}

std::optional<WorkshopOrigin> checked_workshop_origin(const DrillFile& played,
                                                       const DrillLaunchOptions& launch)
{
    if (!launch.workshop || launch.workshop->account_id.empty() || launch.tweaks ||
        launch.aim_rush) return std::nullopt;
    const auto& published = launch.workshop->published;
    if (launch.rank_id && *launch.rank_id != av::sim::drill_rank_info(
            published.doc, av::sim::to_string(published.item.type), published.item.name, {}).made) return std::nullopt;
    const auto& extras = played.doc.rules.extras;
    if (extras.contains("lockAgent")) {
        const auto agent = workshop_lock(played);
        if (agent == av::sim::AgentId::none ||
            (played.doc.rules.agent && av::sim::agent_from_string(*played.doc.rules.agent) != agent))
            return std::nullopt;
    }
    auto origin = *launch.workshop;
    if (origin.code.size() != 16) return std::nullopt;
    for (auto& ch : origin.code) {
        if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return std::nullopt;
    }
    auto matches_code = [&](std::string code) {
        for (auto& ch : code) if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
        return code == origin.code;
    };
    if (!matches_code(played.item.shareCode) || !matches_code(origin.published.item.shareCode))
        return std::nullopt;
    // openVaim counts any starting weapon, so only the rest of the scene has to match.
    auto expected = origin.published.doc;
    if (!launch.start_weapon.empty() && expected.rules.weapon != "melee") expected.rules.weapon = launch.start_weapon;
    if (av::sim::to_json(played.doc) != av::sim::to_json(expected)) return std::nullopt;
    return origin;
}

DrillFile prepare_client_drill(const fs::path& root, const Drill& drill,
                               const DrillLaunchOptions& launch)
{
    if (launch.workshop && launch.workshop->replay) {
        const auto& origin = *launch.workshop;
        return origin.replay->rules() != 0
            ? apply_client_launch(origin.published, launch) : origin.published;
    }
    if (drill.type == "practice") {
        auto local = load_practice_map(root, drill);
        local.warnings = validate_scene_doc(local.doc, drill.id);
        return local;
    }
    const bool recording = launch.creator_scene &&
        launch.creator_scene->doc.rules.extras.value("studioRecord", false);
    return apply_client_launch(recording ? *launch.creator_scene : load_client_drill(root, drill), launch);
}

ProjectileWorld projectile_world(const fs::path& collision, std::span<const Triangle> blocks)
{
    if (!collision.empty()) {
        return ProjectileWorld::load_map(collision, blocks);
    }
    std::vector<ProjectileTriangle> triangles;
    for (const auto& block : blocks) {
        triangles.push_back({block, ShotSurface::impenetrable});
    }
    return ProjectileWorld(triangles);
}

// port: app/site/next/js/Dc2Dm9E6.js:9 (default equip keybinds) @f74986c
constexpr const char* equip_action(DrillWeaponSlot slot)
{
    switch (slot) {
    case DrillWeaponSlot::primary: return "equipPrimary";
    case DrillWeaponSlot::secondary: return "equipSecondary";
    case DrillWeaponSlot::melee: return "equipMelee";
    }
    return "equipPrimary";
}

}

av::sim::DrillPlan build_loading_drill_plan(const std::filesystem::path& root,
    const Drill& drill, const DrillLaunchOptions& launch)
{
    auto loaded = prepare_client_drill(root, drill, launch);
    if (loaded.item.shareCode != drill.id ||
        loaded.doc.environment.map.value_or("") != drill.map) {
        throw std::runtime_error("Scenario differs from the drill catalog");
    }
    return av::sim::build_drill_plan(loaded.doc);
}

DrillSkin select_drill_skin(const fs::path& root, const std::wstring& weapon,
                            const std::wstring& selected)
{
    const auto find = [&](const std::wstring& id) -> fs::path {
        if (id.empty() || id.size() > 64 ||
            id.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789_-") != id.npos) {
            return {};
        }
        // Aliases are ASCII, so the narrow round trip is exact.
        const std::string narrow(id.begin(), id.end());
        const auto alias = av::skin::pack_alias(narrow);
        const std::wstring target(alias.begin(), alias.end());
        try {
            return viewmodel_pack(root, target);
        } catch (const std::runtime_error&) {
            const auto name = target == L"vandal" ? std::wstring(L"default-vandal") : target;
            const auto relative = fs::path("content/viewmodels") / (name + L".pack");
            for (auto dir = root; !dir.empty(); dir = dir.parent_path()) {
                std::error_code error;
                if (fs::is_regular_file(dir / relative, error)) {
                    return dir / relative;
                }
                if (auto local = av::FileLayers::from_content(dir).resolve(relative)) {
                    return *local;
                }
                if (dir == dir.root_path()) {
                    break;
                }
            }
            return {};
        }
    };
    auto pack = find(selected);
    if (pack.empty() && selected != weapon) {
        pack = find(weapon);
    }
    return {pack, pack.stem().string()};
}

DrillLoadout::DrillLoadout(const WeaponRules& weapons, const DrillLoadoutRules& rules,
                           const std::string& start, const std::string& secondary_override,
                           const std::string& primary_override)
    : weapons_(&weapons), rules_(rules)
{
    reset(start, secondary_override, primary_override);
}

void DrillLoadout::reset(const std::string& start, const std::string& secondary_override,
                         const std::string& primary_override)
{
    slots_ = {};
    last_ = -1;
    slots_[static_cast<int>(DrillWeaponSlot::secondary)].weapon =
        secondary_override.empty() ? rules_.secondaryWeapon : secondary_override;
    slots_[static_cast<int>(DrillWeaponSlot::melee)].weapon = rules_.meleeWeapon;
    const int slot = rules_.slot_for(start);
    if (!primary_override.empty()) {
        slots_[static_cast<int>(DrillWeaponSlot::primary)].weapon = primary_override;
    } else if (slot != static_cast<int>(DrillWeaponSlot::primary)) {
        // A sidearm start leaves the primary slot empty, as upstream fromDrill does.
        slots_[static_cast<int>(DrillWeaponSlot::primary)].weapon.clear();
    }
    slots_[slot].weapon = start;
    active_ = slot;
    for (auto& entry : slots_) {
        if (!entry.weapon.empty()) {
            entry.state = equip_weapon(weapons_->weapon(entry.weapon));
        }
    }
}

const std::string& DrillLoadout::active_weapon() const { return slots_[active_].weapon; }

const std::string& DrillLoadout::weapon(int slot) const
{
    if (slot < 0 || slot >= static_cast<int>(slots_.size())) {
        throw std::out_of_range("Drill weapon slot");
    }
    return slots_[slot].weapon;
}

std::string DrillLoadout::skin_key() const
{
    return skin_key(active_);
}

std::string DrillLoadout::skin_key(int slot) const
{
    return slot == static_cast<int>(DrillWeaponSlot::melee) ? rules_.meleeSkin : weapon(slot);
}

std::string DrillLoadout::viewmodel_weapon() const
{
    return viewmodel_weapon(active_);
}

std::string DrillLoadout::viewmodel_weapon(int slot) const
{
    return slot == static_cast<int>(DrillWeaponSlot::melee) ? rules_.meleeViewmodel : weapon(slot);
}

double DrillLoadout::ready_seconds() const
{
    return rules_.ready_seconds(active_, weapons_->weapon(active_weapon()));
}

int DrillLoadout::last_choice(bool strongest, bool skip_melee) const
{
    const auto usable = [&](int slot) {
        return slot >= 0 && slot < 3 && slot != active_ &&
            !(skip_melee && slot == 2) && !slots_[slot].weapon.empty();
    };
    if (strongest) {
        for (int slot = 0; slot < 3; ++slot) {
            if (!slots_[slot].weapon.empty()) {
                if (usable(slot)) return slot;
                break;
            }
        }
    }
    if (usable(last_)) return last_;
    for (int slot = 0; slot < 3; ++slot) if (usable(slot)) return slot;
    return active_;
}

int DrillLoadout::return_choice(bool strongest, bool skip_melee) const
{
    int choice = active_;
    if (strongest) {
        for (int slot = 0; slot < 3; ++slot) {
            if (!slots_[slot].weapon.empty()) { choice = slot; break; }
        }
    }
    if (skip_melee && choice == 2) {
        for (int slot = 0; slot < 2; ++slot) {
            if (!slots_[slot].weapon.empty()) return slot;
        }
    }
    return choice;
}

std::optional<DrillLoadout::Selection> DrillLoadout::select(int slot,
                                                           const WeaponState& live)
{
    if (slot < 0 || slot >= static_cast<int>(slots_.size())) {
        return std::nullopt;
    }
    slots_[active_].state = live;
    if (slot == active_ || slots_[slot].weapon.empty()) {
        return std::nullopt;
    }
    last_ = active_;
    active_ = slot;
    const auto& definition = weapons_->weapon(slots_[slot].weapon);
    return Selection{slot, slots_[slot].weapon, slots_[slot].state,
                     rules_.ready_seconds(slot, definition)};
}

DrillLoadout::Selection DrillLoadout::buy(const std::string& weapon, const WeaponState& live)
{
    slots_[active_].state = live;
    const int slot = static_cast<int>(av::sim::buy_is_sidearm(weapon)
        ? DrillWeaponSlot::secondary : DrillWeaponSlot::primary);
    const auto& definition = weapons_->weapon(weapon);
    if (slots_[slot].weapon != weapon) {
        slots_[slot] = {weapon, equip_weapon(definition)};
    }
    if (slot != active_) last_ = active_;
    active_ = slot;
    return {slot, weapon, slots_[slot].state, rules_.ready_seconds(slot, definition)};
}

bool DrillSession::buy_allowed() const
{
    return drill_.doc.rules.extras.value("buyMenu", true)
        && drill_.doc.rules.weapon != "melee";
}

av::sim::BuyOriginal DrillSession::buy_original() const
{
    const auto armor = drill_.doc.rules.extras.value("startArmor", std::string("heavy"));
    return {drill_.doc.rules.weapon, armor == "none" ? std::string{} : armor};
}

bool DrillSession::buy_weapon(const std::string& weapon)
{
    if (!buy_allowed() || !av::sim::buy_is_gun(weapon) || result().complete
        || result().playerDied) {
        return false;
    }
    if (playback_) return false;
    return purchase_weapon(weapon);
}

bool DrillSession::purchase_weapon(const std::string& weapon)
{
    round_.cancel_ability_weapon();
    recording_.reset();
    const auto selection = loadout_.buy(weapon, round_.weapon_state());
    round_.equip(selection.weapon, selection.state, selection.readySeconds);
    tour_de_force_.purchase(weapon, round_.equip_count());
    previous_weapon_ = round_.weapon_state();
    pending_slot_.reset();
    equip_start_ = result().time;
    equip_ready_ = equip_start_ + selection.readySeconds;
    inspect_start_.reset();
    return true;
}

void DrillSession::begin_recording()
{
    if (playback_ || recording_started_ || round_.tick() != 0) return;
    recording_started_ = true;
    recording_.emplace(static_cast<std::uint32_t>(drill_.doc.meta.seed));
    (void)recording_->enable_nominal_cadence();
    if (round_.dash_dodge_enabled()) (void)recording_->enable_dash_dodge();
    if (round_.neon_slide_accuracy_enabled()) (void)recording_->enable_neon_slide_accuracy();
    recording_->enable_live_clicks();
}

void DrillSession::enable_preaim_analysis()
{
    if (round_.tick() != 0 || playback_ || creator_take_ ||
        collision_path_.string().starts_with("synthetic:") ||
        !drill_.doc.environment.map || drill_.doc.environment.map->empty() ||
        !drill_.doc.rules.playerMovable) return;
    round_.enable_preaim_analysis();
}

void DrillSession::begin_ranked_recording(bool eligible)
{
    if (!eligible || !workshop_origin_ || !workshop_origin_->ranked || playback_ || recording_started_ || round_.tick() != 0) return;
    recording_started_ = true;
    recording_.emplace(static_cast<std::uint32_t>(drill_.doc.meta.seed),
                       std::string(av::sim::agent_name(round_.ability_state().agent)), recording_movement_ruleset_);
    (void)recording_->enable_nominal_cadence();
    if (round_.dash_dodge_enabled()) (void)recording_->enable_dash_dodge();
}

bool DrillSession::begin_playback(av::client::DrillRecording recording)
{
    if (round_.tick() != 0 || playback_ || recording_started_ ||
        recording.seed() != static_cast<std::uint32_t>(drill_.doc.meta.seed) || recording.inputs().empty()) return false;
    for (const auto& input : recording.inputs()) {
        if (!std::isfinite(input.movement.forward) || !std::isfinite(input.movement.strafe) ||
            !std::isfinite(input.movement.view.yaw) || !std::isfinite(input.movement.view.pitch) ||
            (input.shotView && (!std::isfinite(input.shotView->yaw) || !std::isfinite(input.shotView->pitch)))) return false;
    }
    round_.set_dash_dodge(recording.dash_dodge());
    round_.set_neon_slide_accuracy(recording.neon_slide_accuracy());
    save_playback_start();
    playback_ = std::move(recording);
    pending_slot_.reset();
    click_ = alternate_ = false;
    return playback_.has_value();
}

bool DrillSession::buy_armor(const std::string& kind)
{
    if (playback_ || !buy_allowed() || !av::sim::buy_is_armor(kind) || result().complete
        || result().playerDied) {
        return false;
    }
    round_.set_armor(kind);
    recording_.reset();
    armor_kind_ = kind;
    return true;
}

bool DrillSession::apply_carry(const nlohmann::json& carried)
{
    if (playback_ || !buy_allowed()) return false;
    if (const auto armor = carried.value("armor", std::string{}); !armor.empty()) {
        (void)buy_armor(armor);
    }
    bool changed = false;
    for (const auto* key : {"other", "gun"}) {
        const auto gun = carried.value(key, std::string{});
        if (!gun.empty()) changed = buy_weapon(gun) || changed;
    }
    if (const auto hold = carried.value("hold", std::string{}); !hold.empty()) {
        const int slot = static_cast<int>(hold == "secondary"
            ? DrillWeaponSlot::secondary : DrillWeaponSlot::primary);
        if (auto selection = loadout_.select(slot, round_.weapon_state())) {
            recording_.reset();
            round_.equip(selection->weapon, selection->state, selection->readySeconds);
            previous_weapon_ = round_.weapon_state();
            equip_ready_ = equip_start_ + selection->readySeconds;
        }
    }
    return changed;
}

DrillShotEffects::DrillShotEffects() : clear_epoch_(next_effects_epoch.fetch_add(1)) {}

void DrillShotEffects::load_tracers_from_root(const fs::path& root)
{
    load_tracers(root / "data/tracers/tracers.json");
}

void DrillShotEffects::configure(const nlohmann::json& headshot)
{
    burst_life_ = std::clamp(headshot.value("lifeSeconds", .18), .01, 2.);
    burst_variants_ = std::max(1u, static_cast<unsigned>(
        headshot.value("variants", nlohmann::json::array()).size()));
    max_bursts_ = std::max(1u, headshot.value("maxLive", 24u));
}

// openVaim OkAdunfX.js Ir/Zc: contrailBolt (Operator), contrailLever (Marshal), contrailDs
// (Outlaw). Seconds match contrail_lifetime in contrail_vfx.cpp.
static std::uint8_t contrail_class(std::string_view weapon)
{
    // Chamber's Tour de Force uses the bolt sniper trail (data/tracers/tracers.json).
    if (weapon == "operator" || weapon == "tourdeforce") return 1;
    if (weapon == "marshal") return 2;
    if (weapon == "outlaw") return 3;
    return 0;
}

// A private skin strip overrides the stock sniper contrail.
static std::uint8_t local_contrail(const TracerCatalog& catalog, const TracerStyle* style,
                                   std::string_view weapon)
{
    return style && style->id.starts_with("sniper-") && style == catalog.find(style->id)
        ? contrail_class(weapon) : std::uint8_t{0};
}

// Sniper trails look the same to the shooter and to everyone else.
static std::uint8_t remote_contrail(const TracerCatalog& catalog, std::string_view weapon)
{
    const auto* style = weapon.empty() ? nullptr : catalog.weapon_style(weapon);
    return style && style->id.starts_with("sniper-") ? contrail_class(weapon) : std::uint8_t{0};
}

static double contrail_life(std::uint8_t kind)
{
    return kind == 1 ? 1.5 : kind ? 1.0 : 0.0;
}

void DrillShotEffects::stop_tracers()
{
    tracers_.clear();
    predicted_world_sparks_.stop();
}

void DrillShotEffects::expire(double seconds)
{
    predicted_world_sparks_.expire(seconds);
    std::erase_if(decals_, [seconds](const DrillDecal& decal) {
        return seconds - decal.seconds >= decal.life();
    });
    std::erase_if(tracers_, [seconds](const DrillTracer& tracer) {
        const double lifetime = tracer.bladestorm ? .4
            : tracer.contrail ? contrail_life(tracer.contrail)
            : tracer.style ? tracer.style->lifetime
            : (tracer.look ? tracer.look->lifetime : tracer_lifetime);
        return seconds - tracer.seconds >= lifetime;
    });
    std::erase_if(bursts_, [this, seconds](const DrillHitBurst& burst) {
        return seconds - burst.seconds >= burst_life_;
    });
    std::erase_if(blood_impacts_, [seconds](const DrillBloodImpact& impact) {
        return seconds - impact.seconds >= 1.0;
    });
}

void DrillShotEffects::clear()
{
    tracers_.clear();
    tracer_counts_.clear();
    cycle_counts_.clear();
    shot_tracers_.clear();
    decals_.clear();
    replaced_.clear();
    bullet_runs_.clear();
    predicted_world_sparks_.clear();
    bursts_.clear();
    blood_impacts_.clear();
    damage_.reset();
    clear_epoch_ = next_effects_epoch.fetch_add(1);
}

void DrillShotEffects::set_tracer_settings(const TracerSettings& settings)
{
    if (settings.custom != tracer_settings_.custom || settings.enabled != tracer_settings_.enabled) {
        tracers_.clear();
        tracer_counts_.clear();
        cycle_counts_.clear();
    }
    // The cached per-shot decision belongs to the previous look.
    shot_tracers_.clear();
    tracer_settings_ = settings;
}

std::uint32_t DrillShotEffects::cycle_index(std::string key, double seconds)
{
    if (cycle_counts_.size() >= 256 && !cycle_counts_.contains(key))
        cycle_counts_.erase(cycle_counts_.begin());
    auto& entry = cycle_counts_[std::move(key)];
    // A pause longer than the fastest spray gap starts a new burst, like the recoil reset.
    if (!entry.second || seconds - entry.second > .35) entry.first = 0;
    entry.second = seconds;
    return entry.first++;
}

bool DrillShotEffects::tracer_selected(bool enemy, std::string key,
                                      std::optional<std::uint32_t> seed)
{
    if (!tracer_settings_.enabled) return false;
    if (!tracer_settings_.custom) return true;
    const auto& look = enemy ? tracer_settings_.enemy : tracer_settings_.player;
    if (!look.enabled) return false;
    if (tracer_counts_.size() >= 256 && !tracer_counts_.contains(key))
        tracer_counts_.erase(tracer_counts_.begin());
    auto& count = tracer_counts_[std::move(key)];
    const bool selected = select_tracer(look, count, seed.value_or(count));
    ++count;
    return selected;
}

void DrillShotEffects::inspect(std::string_view skin, std::optional<double> start, double seconds)
{
    (void)skin, (void)start, (void)seconds;
}

std::uint8_t DrillShotEffects::inspect_color(std::string_view skin) const
{
    (void)skin;
    return 0;
}

void DrillShotEffects::add_tracer(DrillTracer tracer)
{
    if (tracer.look && tracers_.size() >= 96) tracers_.erase(tracers_.begin());
    tracers_.push_back(std::move(tracer));
}

float DrillDecal::opacity(double now) const
{
    return static_cast<float>(std::clamp((life() - (now - seconds)) / (melee ? melee_fade : .25), 0., 1.));
}

void DrillShotEffects::add_decal(const WallImpact& impact, const Vec3& origin, double seconds,
                                std::optional<std::uint32_t> prediction, std::string_view skin,
                                std::uint64_t id, std::optional<MeleeSwing> melee)
{
    const double distance = glm::length(impact.point - origin);
    const double size = .22 * std::lerp(1., 2.5, std::clamp((distance - 7.) / 30., 0., 1.));
    decals_.push_back({impact, seconds, size, prediction, id ? id : next_decal_id_++, std::string(skin), melee});
}

void DrillShotEffects::mark_bullet(const BulletWalls& walls, const Vec3& direction, double distance,
                                   BulletRun& run)
{
    using Kind = BulletMark::Kind;
    if (!walls.world) return;
    auto& decal = decals_.back();
    auto kind = run.later ? Kind::stopped : Kind::blocked;
    if (decal.impact.exit) {
        kind = Kind::exit;
        // The wall this bullet entered turned out to let it through.
        const auto entry = std::ranges::find(decals_, run.entry, &DrillDecal::id);
        if (run.entry && entry != decals_.end() && entry->bullet) {
            const double stopping = walls.penetration.stopping;
            entry->bullet->kind = run.later ? Kind::reentry
                : stopping < 1 ? Kind::light : stopping > 1 ? Kind::heavy : Kind::medium;
        }
        run = {0, true};
    } else {
        run.entry = decal.id;
    }
    decal.bullet = BulletMark{kind, walls.world->material_at(decal.impact.point, decal.impact.normal),
                              direction, distance};
}

void DrillShotEffects::add(std::span<const PelletResult> pellets, ViewAngles aim, double seconds,
                           bool predicted, std::span<const DrillBot> bots,
                           std::string_view weapon, std::string_view skin, std::uint32_t shot_id,
                           std::uint32_t shot_index, bool blade_burst, MeleeSwing swing, BulletWalls walls)
{
    const Vec3 right{std::cos(aim.yaw), 0, -std::sin(aim.yaw)};
    const auto view = av::map_forward(float(aim.yaw), float(aim.pitch));
    const Vec3 forward{view[0], view[1], view[2]};
    const auto up = glm::cross(right, forward);
    const auto spawn_hit = [&](const ShotImpact& hit, const Vec3& direction) {
        if (!hit.actor || !hit.zone) {
            return;
        }
        bool human = false;
        if (!bots.empty()) {
            const auto bot = std::ranges::find(bots, *hit.actor, &DrillBot::id);
            if (bot != bots.end() && bot->body) {
                if (bot->body->shape == BodyShape::sphere) {
                    return;
                }
                human = bot->body->shape == BodyShape::humanoid;
            }
        }
        confirm_hit(hit.point, *hit.zone, direction, human, seconds, *hit.actor);
    };
    // Blade Storm knives and Tour de Force shots always draw their ability trail.
    const bool ability_trail = weapon == "bladestorm" || weapon == "tourdeforce";
    const bool draw_tracer = weapon != "melee" && !pellets.empty() &&
        (ability_trail || tracer_selected(false, std::string(weapon)));
    std::optional<TracerLook> look;
    const TracerStyle* style = nullptr;
    if (draw_tracer && tracer_settings_.custom && !ability_trail) {
        look = tracer_settings_.player_look(skin);
    } else if (draw_tracer) {
        style = tracer_catalog_.skin_style(skin, weapon);
    }
    // The default sniper trails (no skin tracer) draw as the VALORANT contrail.
    const auto contrail = local_contrail(tracer_catalog_, style, weapon);
    const bool bladestorm = weapon == "bladestorm";
    for (const auto& pellet : pellets) {
        const auto offset = forward * .42 + right * .17 - up * .18;
        // A contrail that misses runs 200 m (openVaim OkAdunfX.js B1.add).
        const auto end = pellet.first ? pellet.first->point
            : pellet.origin + pellet.direction *
                  (look || contrail ? 200.0 : std::min(pellet.range, 100.0));
        BulletRun run;
        // Keep the start on the player's side of surfaces hit at point-blank range.
        const auto scale = std::min(1.0, glm::length(end - pellet.origin) / .6);
        if (draw_tracer) {
            const auto id = next_tracer_id_++;
            const float alpha = style
                ? TracerCatalog::start_alpha(*style, id) *
                    static_cast<float>(TracerCatalog::intensity(*style, shot_index))
                : 1.f;
            add_tracer({id, pellet.origin + offset * scale, end, seconds, look, style, alpha, 0,
                        bladestorm ? std::uint8_t{0} : contrail, pellet.first.has_value(),
                        bladestorm, bladestorm && blade_burst, inspect_color(skin), false,
                        std::string(skin), std::string(weapon)});
        }
        for (const auto& impact : pellet.holes) {
            swing.direction = pellet.direction;
            add_decal(impact, pellets.front().origin, seconds, predicted ? std::optional{shot_id}
                                                                        : std::nullopt, skin, 0,
                      weapon == "melee" ? std::optional{swing} : std::nullopt);
            if (weapon != "melee" && !bladestorm)
                mark_bullet(walls, pellet.direction, glm::length(impact.point - pellets.front().origin), run);
        }
        if (!predicted && pellet.first) {
            spawn_hit(*pellet.first, pellet.direction);
        }
        if (!predicted) {
            for (const auto& impact : pellet.additional) {
                spawn_hit(impact, pellet.direction);
            }
        }
    }
}

void DrillShotEffects::add_authoritative(const av::net::ShotEvent& shot, double seconds,
                                         bool own_prediction, bool enemy, std::string_view weapon,
                                         std::string_view skin, MeleeSwing swing, BulletWalls walls,
                                         std::uint32_t remote_actor, std::uint64_t viewpoint_actor)
{
    const Vec3 origin{shot.origin[0], shot.origin[1], shot.origin[2]};
    const Vec3 direction{shot.direction[0], shot.direction[1], shot.direction[2]};
    const Vec3 impact{shot.impact[0], shot.impact[1], shot.impact[2]};
    const Vec3 normal{shot.normal[0], shot.normal[1], shot.normal[2]};
    if (!own_prediction && !shot.contactOnly && weapon != "melee") {
        // Every pellet of one shot arrives with the same id. Decide once, then reuse the decision
        // and cycle index so siblings keep their own endpoint and random start alpha.
        const auto key = "cycle:" + std::to_string(shot.shooter) + ":" + std::to_string(shot.slot);
        if (shot_tracers_.size() >= 256 && !shot_tracers_.contains(key))
            shot_tracers_.erase(shot_tracers_.begin());
        auto& decision = shot_tracers_[key];
        if (!shot.shot || decision.shot != shot.shot) {
            decision.shot = shot.shot;
            decision.selected = tracer_selected(enemy, enemy ? "enemy:" + std::to_string(shot.shooter)
                                                              : "slot:" + std::to_string(shot.slot),
                                                shot.shot);
            if (decision.selected) decision.index = cycle_index(key, seconds);
        }
        if (decision.selected &&
            (!enemy || tracer_settings_.custom || tracer_catalog_.enemy_visible(weapon))) {
            std::optional<TracerLook> look;
            std::uint8_t contrail{};
            const TracerStyle* style = nullptr;
            if (tracer_settings_.custom) {
                look = enemy ? tracer_settings_.enemy : tracer_settings_.player_look(skin);
            } else if (enemy) {
                // Every remote shot is seen in third person, so it uses the 3P tracer.
                style = tracer_catalog_.enemy_style();
                contrail = remote_contrail(tracer_catalog_, weapon);
            } else {
                style = tracer_catalog_.skin_style(skin, weapon);
                contrail = local_contrail(tracer_catalog_, style, weapon);
            }
            const auto end = shot.contact ? impact
                : origin + direction * (look || contrail ? 200.0 : 100.0);
            const auto id = next_tracer_id_++;
            const float alpha = style
                ? TracerCatalog::start_alpha(*style, id) * static_cast<float>(
                    enemy ? tracer_catalog_.enemy_intensity(weapon, decision.index)
                          : TracerCatalog::intensity(*style, decision.index))
                : 1.f;
            add_tracer({.id = id, .start = origin, .end = end, .seconds = seconds, .look = look,
                        .style = style, .alpha_scale = alpha, .shooter = enemy ? remote_actor : 0,
                        .contrail = contrail, .contrail_hit = shot.contact, .color = enemy ? std::uint8_t{0} : inspect_color(skin),
                        .world_origin = enemy && !remote_actor,
                        .viewmodel_skin = std::string(skin),
                        .weapon_id = std::string(weapon), .viewpoint_actor = viewpoint_actor});
        }
    }
    double born = seconds;
    std::uint64_t decal_id = 0;
    if (own_prediction) {
        const auto predicted = [&](const DrillDecal& decal) { return decal.prediction == shot.shot; };
        const bool first = std::ranges::any_of(decals_, predicted);
        if (first) {
            replaced_.clear();
            std::ranges::copy_if(decals_, std::back_inserter(replaced_), predicted);
            std::erase_if(decals_, predicted);
        }
        // Every wall hole of the shot arrives on its own. Each keeps the id and age of its own
        // prediction, so its effect goes on instead of starting again.
        auto same = std::ranges::find_if(replaced_, [&](const DrillDecal& decal) {
            return predicted(decal) && glm::length(decal.impact.point - impact) < .1 &&
                decal.impact.exit == (glm::dot(direction, normal) > 0);
        });
        if (same == replaced_.end() && first) same = replaced_.begin();
        if (same != replaced_.end()) {
            born = std::min(born, same->seconds);
            decal_id = same->id;
            replaced_.erase(same);
        }
    }
    if (shot.contact && glm::dot(normal, normal) > 1e-6) {
        const auto surface = shot.surface <= static_cast<std::uint8_t>(ShotSurface::impenetrable)
            ? static_cast<ShotSurface>(shot.surface) : ShotSurface::ignored;
        swing.direction = direction;
        // Network contacts carry the outward normal, including on the far face.
        const bool exit = weapon != "melee" && glm::dot(direction, normal) > 0;
        add_decal({impact, normal, surface, exit}, origin, born, {}, skin, decal_id,
                  weapon == "melee" ? std::optional{swing} : std::nullopt);
        if (weapon != "melee" && weapon != "bladestorm") {
            auto& run = bullet_runs_[shot.shooter];
            if (!shot.contactOnly) run = {};
            mark_bullet(walls, direction, glm::length(impact - origin), run);
        }
    }
}

void DrillShotEffects::add_remote(const PelletResult& shot, double seconds, std::uint32_t shooter,
                                  std::string_view weapon)
{
    if (tracer_selected(true, "enemy:" + std::to_string(shooter)) &&
        (tracer_settings_.custom || tracer_catalog_.enemy_visible(weapon))) {
        std::optional<TracerLook> look;
        std::uint8_t contrail{};
        const TracerStyle* style = nullptr;
        if (tracer_settings_.custom) {
            look = tracer_settings_.enemy;
        } else {
            style = tracer_catalog_.enemy_style();
            contrail = remote_contrail(tracer_catalog_, weapon);
        }
        const auto index = cycle_index("cycle:enemy:" + std::to_string(shooter), seconds);
        const auto end = shot.first ? shot.first->point :
            shot.origin + shot.direction * (look || contrail ? 200.0 : std::min(shot.range, 100.0));
        const auto id = next_tracer_id_++;
        const float alpha = style
            ? TracerCatalog::start_alpha(*style, id) *
                static_cast<float>(tracer_catalog_.enemy_intensity(weapon, index))
            : 1.f;
        add_tracer({id, shot.origin, end, seconds, look, style, alpha, shooter, contrail,
                    shot.first.has_value()});
    }
}

void DrillShotEffects::damage_from(Vec3 origin, double seconds)
{
    damage_ = std::pair{origin, seconds};
}

std::optional<DamageIndicator> DrillShotEffects::damage_indicator(
    const av::MapCamera& camera, double seconds) const
{
    // DirectionalIndicatorHUDElement spawns DirectionalIndicator_UpdateOwnerLocation with
    // DurationSeconds 0.75, a 0.15 s Intro and a 0.25 s Outro fade.
    if (!damage_ || seconds - damage_->second >= .75) return {};
    const auto offset = damage_->first - Vec3(camera.eye[0], camera.eye[1], camera.eye[2]);
    const auto angle = static_cast<float>(std::atan2(-offset.x, -offset.z) - camera.yaw);
    return DamageIndicator{angle, static_cast<float>(seconds - damage_->second)};
}

void DrillShotEffects::confirm_hit(Vec3 point, bool headshot, double seconds)
{
    confirm_hit(point, headshot ? HitZone::head : HitZone::body, std::nullopt, true, seconds);
}

void DrillShotEffects::confirm_hit(Vec3 point, HitZone zone, std::optional<Vec3> direction,
                                   bool human, double seconds, std::uint32_t actor,
                                   std::optional<ConfirmedHitAttachment> confirmed,
                                   std::optional<av::net::HitAnchorMetadata> exact)
{
    const ImpactRoute route = route_impact_effect(headshot_effect_, zone, human);
    if (route == ImpactRoute::spark || route == ImpactRoute::spark_body ||
        route == ImpactRoute::spark_leg) {
        if (blood_impacts_.size() >= 128) {
            blood_impacts_.erase(blood_impacts_.begin());
        }
        blood_impacts_.push_back(
            {next_blood_impact_id_++, point, direction, zone, seconds, actor, true, confirmed, exact});
        return;
    }
    if (route == ImpactRoute::blood_headshot || route == ImpactRoute::blood_body ||
        route == ImpactRoute::blood_leg) {
        if (blood_impacts_.size() >= 128) {
            blood_impacts_.erase(blood_impacts_.begin());
        }
        blood_impacts_.push_back({next_blood_impact_id_++, point, direction, zone, seconds, actor, false, confirmed, exact});
        return;
    }
    const bool headshot = route == ImpactRoute::headshot_flipbook;
    // Random variant without an immediate repeat, as upstream does.
    auto index = std::uniform_int_distribution<unsigned>(0, burst_variants_ - 1)(burst_random_);
    if (burst_variants_ > 1 && static_cast<int>(index) == previous_burst_) {
        index = (index + 1) % burst_variants_;
    }
    previous_burst_ = static_cast<int>(index);
    if (bursts_.size() >= max_bursts_) {
        bursts_.erase(bursts_.begin());
    }
    // A drill burst names its actor this way too, so it can follow.
    if (!confirmed && actor) confirmed = ConfirmedHitAttachment{actor};
    bursts_.push_back({point, index, seconds, headshot, zone, confirmed, exact});
}

struct DrillSession::InitState {
    fs::path rules;
    DrillFile drill;
    DrillBodies bodies;
    MovementRules movement;
    WeaponRules weapons;
    fs::path collision_path;
    std::vector<Triangle> blocks, projectile_blocks;
    CollisionWorld collision;
    ProjectileWorld projectiles, ground;
};

void DrillLaunchOptions::apply_replay(const av::client::DrillRecording& run)
{
    if (!run.rules()) return;
    tweaks.reset();
    aim_rush.reset();
    rank_id = run.rank();
    seed = run.seed();
    const auto& loadout = run.launch();
    start_weapon = loadout.at("start").get<std::string>();
    primary_weapon = loadout.at("primary").get<std::string>();
    secondary_weapon = loadout.at("secondary").get<std::string>();
}

void DrillSession::apply_playback_events()
{
    const auto& events = playback_->events();
    while (playback_event_ < events.size() && events[playback_event_].at("at") <= round_.tick()) {
        const auto& event = events[playback_event_++];
        const auto& kind = event.at("kind");
        if (kind == "timer") {
            round_.set_timer_paused(event.at("paused").get<bool>());
        } else if (kind == "armor") {
            const auto& armor = event.at("id").get_ref<const std::string&>();
            if (av::sim::buy_is_armor(armor)) {
                round_.set_armor(armor);
                armor_kind_ = armor;
            }
        } else {
            const auto& gun = event.at("weapon").get_ref<const std::string&>();
            if (kind == "equip") {
                for (int slot = 0; slot < 3; ++slot)
                    if (!gun.empty() && slot_weapon(slot) == gun) pending_slot_ = slot;
                if (pending_slot_) continue;
            }
            if (buy_allowed() && av::sim::buy_is_gun(gun) && !result().complete && !result().playerDied)
                purchase_weapon(gun);
        }
    }
}

void DrillSession::save_playback_start()
{
    playback_start_ = std::make_shared<InitState>(InitState{rules_, drill_, {}, movement_, weapons_,
        collision_path_, blocks_, projectile_blocks_, collision_, projectiles_, ground_});
}

void DrillSession::advance_playback(double elapsed, bool paused, double speed, DrillAudio* audio)
{
    if (paused || playback_finished()) {
        kill_events_.clear();
        previous_shots_ = result().shots;
        return;
    }
    advance(elapsed * speed, audio);
}

void DrillSession::seek_playback(std::optional<DrillSession>& session, std::size_t target, DrillAudio* audio)
{
    auto& old = *session;
    target = std::min(target, old.playback_size());
    if (target < old.round_.tick()) {
        auto snapshot = old.playback_start_;
        auto start = *snapshot;
        // Rig clips point into the body's own maps. Copying them leaves dangling pointers on rewind.
        start.bodies = std::move(old.bodies_);
        const auto root = start.rules.parent_path().parent_path();
        auto launch = std::move(old.build_launch_);
        auto recording = std::move(old.playback_);
        auto kills = std::move(old.playback_kills_);
        auto skins = std::move(old.tracer_skins_);
        auto clips = old.inspect_clips_;
        auto movement = std::move(old.recording_movement_ruleset_);
        session.emplace(std::move(start), root, int(old.build_rank_),
                        std::string(old.agent_), launch);
        session->playback_start_ = std::move(snapshot);
        session->playback_ = std::move(recording);
        session->round_.set_dash_dodge(session->playback_->dash_dodge());
        session->round_.set_neon_slide_accuracy(session->playback_->neon_slide_accuracy());
        session->playback_kills_ = std::move(kills);
        session->recording_movement_ruleset_ = std::move(movement);
        session->set_tracer_skins(std::move(skins));
        session->set_inspect_clips(clips);
    }
    session->tick_budget_ = 0;
    while (session->round_.tick() < target && !session->playback_finished())
        session->advance(tick_seconds, nullptr);
    session->kill_events_.clear();
    session->previous_shots_ = session->result().shots;
    if (audio) {
        audio->map_doors({});
        audio->sync_playback(session->round_);
    }
}

DrillSession::InitState DrillSession::make_client_init_state(
    const fs::path& root, const Drill& drill, const std::string& movement_ruleset,
    const DrillLaunchOptions& launch)
{
    auto loaded = prepare_client_drill(root, drill, launch);
    if (loaded.item.shareCode != drill.id ||
        loaded.doc.environment.map.value_or("") != drill.map) {
        throw std::runtime_error("Scenario differs from the drill catalog");
    }
    return make_map_init_state(root, std::move(loaded), movement_ruleset);
}

DrillSession::InitState DrillSession::make_map_init_state(
    const fs::path& root, DrillFile loaded, const std::string& movement_ruleset,
    fs::path collision_path)
{
    auto rules = root / "data/rulesets";
    auto bodies = DrillBodies::load(rules / "upstream-drills.json");
    auto movement = MovementRules::load_ruleset(rules, movement_ruleset);
    auto weapons = WeaponRules::load(rules / "upstream-weapons.json", rules / "upstream.json");
    if (collision_path.empty() && loaded.doc.environment.map)
        collision_path = map_collision_path(root, *loaded.doc.environment.map);
    auto blocks = drill_blocks(loaded.doc, false);
    auto projectile_blocks = drill_blocks(loaded.doc, true);
    if (collision_path.empty()) {
        auto collision = CollisionWorld(blocks);
        auto projectiles = projectile_world(collision_path, projectile_blocks);
        auto ground = drill_ground(collision_path, blocks, movement.capsule().walkableNormal);
        return {std::move(rules), std::move(loaded), std::move(bodies), std::move(movement),
                std::move(weapons), std::move(collision_path), std::move(blocks),
                std::move(projectile_blocks), std::move(collision), std::move(projectiles),
                std::move(ground)};
    }
    auto worlds = load_drill_map_worlds(
        collision_path, blocks, projectile_blocks, movement.capsule().walkableNormal,
        av::map_rope_sidecar(root, collision_path));
    return {std::move(rules), std::move(loaded), std::move(bodies), std::move(movement),
            std::move(weapons), std::move(collision_path), std::move(blocks),
            std::move(projectile_blocks), std::move(worlds.collision),
            std::move(worlds.projectiles), std::move(worlds.ground)};
}

std::pair<std::unique_ptr<DrillSession>, fs::path> DrillSession::start_waiting_range(
    const fs::path& root, std::string weapon, std::string secondary,
    const std::string& movement_ruleset, std::uint32_t seed)
{
    fs::path pack;
    const std::wstring map_id(waiting_range_map_id.begin(), waiting_range_map_id.end());
    try { pack = map_pack(root, map_id); }
    catch (const std::runtime_error&) { return {}; }

    Drill drill;
    drill.id = "duels-waiting-range";
    drill.map = waiting_range_map_id;
    drill.name = "Range";
    drill.weapon = std::move(weapon);
    drill.duration = 60;
    auto loaded = load_practice_map(root, drill, "waitingMaps");
    loaded.doc.rules.abilities = false;
    loaded.doc.rules.extras["startArmor"] = "none";
    DrillLaunchOptions launch;
    launch.seed = seed;
    launch.secondary_weapon = std::move(secondary);
    launch.waiting_range = PlayerSpawn{{-136., 13.40, -48.25}, 1.5707963};
    // An installed map pack carries collision even when its source sidecar is absent.
    fs::path collision;
    try { collision = map_collision_path(root, drill.map); }
    catch (const std::runtime_error&) {
        const auto content = av::assets::read_pack(pack);
        const auto blob = std::ranges::find(content.blobs, "aim-maps/" + drill.map + ".collision.json",
                                            &av::assets::PackedBlob::name);
        if (blob == content.blobs.end()) throw std::runtime_error("Range pack has no collision");
        const auto folder = fs::temp_directory_path() / ("aimval-range-" + std::to_string(av::monotonic_ns()));
        if (!fs::create_directory(folder)) throw std::runtime_error("Could not stage range collision");
        const auto staged = folder / (drill.map + ".collision.json");
        const struct StagedCollision {
            const fs::path& file;
            const fs::path& folder;
            ~StagedCollision() {
                std::error_code ignored;
                fs::remove(file, ignored);
                fs::remove(folder, ignored);
            }
        } cleanup{staged, folder};
        std::ofstream out(staged, std::ios::binary);
        out.write(reinterpret_cast<const char*>(blob->bytes.data()), static_cast<std::streamsize>(blob->bytes.size()));
        out.close();
        if (!out) throw std::runtime_error("Could not stage range collision");
        return {std::make_unique<DrillSession>(make_map_init_state(root, std::move(loaded), movement_ruleset, staged),
                                               root, 0, "", launch), std::move(pack)};
    }
    return {std::make_unique<DrillSession>(make_map_init_state(root, std::move(loaded), movement_ruleset, collision),
                                           root, 0, "", launch), std::move(pack)};
}

DrillSession::InitState DrillSession::make_synthetic_init_state(
    const fs::path& root, DrillFile drill, CollisionWorld collision,
    ProjectileWorld projectiles, ProjectileWorld ground,
    const std::string& movement_ruleset, const DrillLaunchOptions& launch)
{
    auto rules = root / "data/rulesets";
    auto loaded = apply_client_launch(std::move(drill), launch);
    auto bodies = DrillBodies::load(rules / "upstream-drills.json");
    auto movement = MovementRules::load_ruleset(rules, movement_ruleset);
    auto weapons = WeaponRules::load(rules / "upstream-weapons.json", rules / "upstream.json");
    auto collision_path = loaded.doc.environment.map
        ? fs::path("synthetic:" + *loaded.doc.environment.map) : fs::path{};
    auto blocks = drill_blocks(loaded.doc, false);
    auto projectile_blocks = drill_blocks(loaded.doc, true);
    return {std::move(rules), std::move(loaded), std::move(bodies), std::move(movement),
            std::move(weapons), std::move(collision_path), std::move(blocks),
            std::move(projectile_blocks), std::move(collision), std::move(projectiles),
            std::move(ground)};
}

DrillSession::DrillSession(const fs::path& root, const Drill& drill, int rank,
                           std::string agent, std::string movement_ruleset,
                           DrillLaunchOptions launch)
    : DrillSession(make_client_init_state(root, drill, movement_ruleset, launch),
                   root, rank, std::move(agent), with_drill_source(launch, drill))
{
    recording_movement_ruleset_ = std::move(movement_ruleset);
    if (drill.type == "practice") {
        practice_keys_.emplace();
        const auto tables = root / "data/practice";
        std::error_code error;
        practice_can_find_ = fs::is_regular_file(tables / (drill.map + ".stand.bin"), error) &&
                             fs::is_regular_file(tables / (drill.map + ".reach.bin"), error);
    }
}

DrillSession::DrillSession(const fs::path& root, DrillFile drill, int rank,
                           CollisionWorld collision, ProjectileWorld projectiles,
                           ProjectileWorld ground, std::string agent,
                           std::string movement_ruleset, DrillLaunchOptions launch)
    : DrillSession(make_synthetic_init_state(
                       root, std::move(drill), std::move(collision), std::move(projectiles),
                       std::move(ground), movement_ruleset, launch),
                   root, rank, std::move(agent), launch)
{
    recording_movement_ruleset_ = std::move(movement_ruleset);
}

DrillSession::DrillSession(InitState init, const fs::path& root, int rank,
                           std::string agent, const DrillLaunchOptions& launch)
    : build_rank_(rank), build_launch_(launch), rules_(std::move(init.rules)),
      drill_(std::move(init.drill)),
      workshop_origin_(checked_workshop_origin(drill_, launch)),
      bodies_(std::move(init.bodies)),
      // Compact openVaim replays need the recorded movement and eye height for camera and round.
      movement_(launch.workshop && launch.workshop->replay && launch.workshop->replay->rules() != 0
          ? init.movement.openvaim_rules2() : std::move(init.movement)),
      weapons_(std::move(init.weapons)),
      collision_path_(std::move(init.collision_path)),
      blocks_(std::move(init.blocks)),
      render_blocks_(drill_render_blocks(drill_.doc)),
      projectile_blocks_(std::move(init.projectile_blocks)),
      collision_(std::move(init.collision)),
      projectiles_(std::move(init.projectiles)),
      ground_(std::move(init.ground)),
      agent_(std::move(agent)),
      round_(drill_, rules_ / "upstream-drills.json", bodies_, movement_, weapons_,
             collision_, projectiles_,
             {.seed = launch.seed,
              .rank = launch_rank(launch, rank),
              .ownDrill = launch.own_drill,
              .botGround = &ground_,
              .agent = launch.workshop && workshop_lock(drill_) != av::sim::AgentId::none
                  ? workshop_lock(drill_) : av::sim::agent_from_string(agent_),
              .replayRules = launch.workshop && launch.workshop->replay ? launch.workshop->replay->rules() : 0,
              .waitingRange = launch.waiting_range}),
      loadout_(weapons_, DrillLoadoutRules::load(rules_ / "player-loadout.json"),
               drill_.doc.rules.weapon, launch.secondary_weapon, launch.primary_weapon),
      previous_time_(round_.result().time),
      previous_(round_.player()),
      previous_weapon_(round_.weapon_state())
{
    if (workshop_origin_ && workshop_origin_->ranked && !workshop_origin_->replay) {
        round_.set_dash_dodge(launch.ranked_dash_dodge);
        round_.set_neon_slide_accuracy(false); // Keep signed ranked replays compatible until the service supports v6.
    }
    if (launch.creator_scene && launch.creator_scene->doc.rules.extras.value("studioRecord", false) &&
        !collision_path_.string().starts_with("synthetic:")) creator_take_.emplace();
    if (!collision_path_.string().starts_with("synthetic:")) {
        map_doors_ = MapDoors::load(root / "data/map-doors.json",
                                   drill_.doc.environment.map.value_or(""), collision_path_);
        if (!map_doors_.empty()) map_doors_.write_collision(collision_, &projectiles_);
    }
    shot_effects_.load_tracers_from_root(root);
    if (const auto file = root / "data/render/hit-fx.json"; fs::is_regular_file(file)) {
        const auto fx = av::read_json(file);
        if (const auto it = fx.find("headshot"); it != fx.end()) {
            shot_effects_.configure(*it);
        }
        if (const auto it = fx.find("killBanner"); it != fx.end()) {
            multikill_seconds_ = std::clamp(it->value("multikillSeconds", 3.), .1, 60.);
        }
    }
    armor_kind_ = buy_original().armor;
    view_.yaw = previous_.view.yaw / radians;
    view_.pitch = previous_.view.pitch / radians;
    last_spring_yaw_ = view_.yaw;
    last_spring_pitch_ = view_.pitch;
}

void DrillSession::set_view_angles(double yaw, double pitch)
{
    view_.yaw = yaw;
    view_.pitch = pitch;
    last_spring_yaw_ = view_.yaw;
    last_spring_pitch_ = view_.pitch;
}

void DrillSession::reset_waiting_range(const std::string& weapon)
{
    loadout_.reset(weapon, build_launch_.secondary_weapon);
    round_.reset_waiting_range(loadout_.active_weapon());
    previous_ = round_.player();
    previous_weapon_ = round_.weapon_state();
    previous_before_borrow_.reset();
    previous_bot_poses_ = {};
    previous_shots_ = 0;
    tick_budget_ = previous_time_ = hit_feedback_ = equip_start_ = equip_ready_ = 0;
    last_kill_time_ = scope_opened_at_ = -1e9;
    kill_streak_ = 0;
    kill_events_.clear();
    shot_effects_.clear();
    intent_ = {};
    inspect_start_.reset();
    material_inspect_start_.reset();
    tour_de_force_ = {};
    hand_tracker_ = {};
    timeline_ = {};
    minimap_cache_ = {};
    movement_feedback_ = {};
    set_view_angles(previous_.view.yaw / radians, previous_.view.pitch / radians);
    resume();
}

void DrillSession::resume()
{
    recording_.reset();
    held_.reset();
    click_ = jump_ = reload_ = alternate_ = inspect_ = release_fire_ = false;
    click_view_.reset();
    ads_held_ = false;
    zoom2_held_ = false;
    crouch_last_pressed_ = crouch_toggled_ = false;
    ability_edge_.fill(false);
    movement_keys_ = {};
    movement_feedback_.clear_input();
    pending_slot_.reset();
    // The inspect clock stays: the drill stops advancing under the overlay, so the clip
    // continues from where it paused instead of being cancelled by the menu.
    intent_.inspectHeld = false;
    intent_.zoom = 0;
    pending_rescope_ = 0;
    aim_spring_.reset();
    land_shake_.reset();
    hit_roll_.reset();
    last_spring_yaw_ = view_.yaw;
    last_spring_pitch_ = view_.pitch;
}

bool DrillSession::ability_busy() const
{
    const auto& abilities = round_.abilities();
    return abilities.holstered || abilities.reynaHandsBusy || abilities.isoHandsBusy ||
        abilities.razeHandsBusy || abilities.razeLauncher || weapon().id != active_weapon();
}

double DrillSession::look_zoom(const PlayerSettings& player) const
{
    if (round_.neon_slide_accuracy_enabled() && (av::sim::neon_owns_alternate(round_.ability_state()) ||
        (round_.abilities().agent == av::sim::AgentId::neon && ability_edge_[2]))) return 1;
    const auto& gun = round_.weapon_state();
    auto zoom = intent_.zoom;
    // Auto-rescope reaches the next tick without an input edge.
    if (!zoom && pending_rescope_ > 0 && !reload_ && !gun.reloadEndTick && !pending_slot_) {
        zoom = pending_rescope_;
    }
    return av::sim::look_sensitivity(gun, weapon(), zoom, player.ads, player.scope);
}

void DrillSession::apply_input(const av::InputSample& sample, const PlayerSettings& player,
                               const Settings& settings)
{
    if (playback_) return;
    auto_equip_strongest_ = player.auto_equip_strongest;
    auto_equip_skip_melee_ = player.auto_equip_skip_melee;
    skip_death_cam_ = player.skip_death_cam;
    shot_effects_.set_headshot_effect(player.headshot_effect);
    shot_effects_.set_tracer_settings(player.tracers);
    // app/site/next/js/OkAdunfX.js:950 at 91eb5be.
    angle_aids_ = active_angle_aids(player);
    used_unranked_aids_ |= !drill_.source.ends_with("-easy.json") && angle_aids_.any();
    const bool movement_enabled = player.movement_hud != MovementHudMode::off;
    if (movement_feedback_enabled_ && !movement_enabled) {
        movement_feedback_.clear_input();
        movement_keys_ = {};
    }
    movement_feedback_enabled_ = movement_enabled;
    const auto& binds = player.binds;
    if (practice_keys_) {
        const auto update_key_label = [&](const char* action, unsigned& previous, std::string& label) {
            const auto keys = binds.find(action);
            unsigned code = 0;
            if (keys != binds.end() && keys->is_array()) {
                const auto first = std::ranges::find_if(*keys, [](const auto& key) {
                    return key.is_number_integer() && key > 0 && key <= 258;
                });
                if (first != keys->end()) code = first->get<unsigned>();
            }
            if (code != previous) {
                label = code ? format_keybind_code(code) : std::string{};
                previous = code;
            }
        };
        update_key_label("practiceSave", practice_key_codes_[0], practice_keys_->save);
        if (practice_can_find_) update_key_label("practiceFind", practice_key_codes_[1], practice_keys_->find);
        practice_keys_->can_hide = practice_tool_key_available(binds, practice_hud_key);
        practice_keys_->can_show_landing = practice_tool_key_available(binds, practice_landing_key);
        if (!practice_keys_->can_hide) practice_keys_hidden_ = false;
        if (!practice_keys_->can_show_landing) practice_keys_->showing_landing = false;
    }
    slot_keys_ = {
        hud_keybind_label(binds, "equipPrimary", "1"),
        hud_keybind_label(binds, "equipSecondary", "2"),
        hud_keybind_label(binds, "equipMelee", "3"),
    };
    constexpr const char* actions[]{"ability1", "ability2", "ability3", "ultimate"};
    for (unsigned i = 0; i < std::size(actions); ++i)
        ability_keys_[i] = hud_keybind_label(binds, actions[i], "");
    const auto bound = [&](const char* action, unsigned key) {
        return key && std::ranges::any_of(binds.at(action), [key](const auto& slot) {
            return slot == key;
        });
    };
    bool ads_down = false;
    const bool zoom2_bound = scope_zoom_key_bound(player);
    bool inspect_down = false;
    bool wheel_crouch = false;
    const auto pressed = [&](const char* action) {
        return std::ranges::any_of(binds.at(action), [&](const auto& slot) {
            const auto key = slot.template get<unsigned>();
            return key && key < held_.size() && held_[key];
        });
    };
    const auto& gun = round_.weapon_state();
    const auto& definition = weapon();
    const bool aim_toggle = aim_mode_toggles(player, definition.id);
    auto_rescope_ = aim_toggle && player.auto_rescope_sniper;
    if (!auto_rescope_ || gun.zoomUnlockTick == 0) pending_rescope_ = 0;
    // The zoom state ADS and scope keys leave behind, run once per ADS edge so that motion
    // after the edge uses the new sensitivity and motion before it uses the old one.
    const auto update_zoom = [&](bool ads_edge, bool zoom2_edge) {
        if (round_.neon_slide_accuracy_enabled() && av::sim::neon_owns_alternate(round_.ability_state())) {
            ads_held_ = zoom2_held_ = false;
            return;
        }
        if (aim_toggle) {
            ads_held_ = false;
            if (ads_edge && !definition.levels.empty()) {
                const int levels = static_cast<int>(definition.levels.size());
                const int current = intent_.zoom.value_or(std::max(gun.zoomLevel, pending_rescope_));
                intent_.zoom = scope_click_zoom(current, levels, player.scope_zoom_key_only && zoom2_bound,
                                                result().time, scope_opened_at_);
            }
            if (zoom2_edge && !definition.levels.empty()) {
                intent_.zoom = scope_second_zoom(intent_.zoom.value_or(std::max(gun.zoomLevel, pending_rescope_)),
                                                 static_cast<int>(definition.levels.size()), true);
            }
        } else {
            const bool ads = pressed("ads");
            const bool zoom2 = zoom2_bound && pressed("adsZoom2");
            if (ads_edge) {
                intent_.zoom = definition.levels.empty() ? 0 : 1;
                scope_opened_at_ = result().time;
            }
            if (zoom2_edge && !definition.levels.empty()) {
                const int current = intent_.zoom.value_or(gun.zoomLevel);
                intent_.zoom = scope_second_zoom(current, static_cast<int>(definition.levels.size()),
                                                 false);
            }
            if (ads_held_ && !ads) intent_.zoom = zoom2 ? std::min(2, static_cast<int>(definition.levels.size())) : 0;
            if (zoom2_held_ && !zoom2) intent_.zoom = ads && intent_.zoom.value_or(gun.zoomLevel) > 0 ? 1 : 0;
            ads_held_ = ads;
            zoom2_held_ = zoom2;
        }
    };
    const auto apply_motion = [&](std::int64_t dx, std::int64_t dy) {
        view_.apply_counts(dx, dy, settings.yaw_per_count * player.sensitivity,
                           settings.pitch_limit, look_zoom(player), player.invert_mouse_y);
    };
    const auto on_edge = [&](const av::KeyEdge& edge) {
        if (edge.key >= held_.size()) {
            return;
        }
        const bool fresh_down = edge.down && !held_[edge.key];
        const bool fire_down = fresh_down && bound("fire", edge.key) && !pressed("fire");
        const bool aim_down = fresh_down && bound("ads", edge.key) && !pressed("ads");
        if (practice_keys_ && practice_keys_->can_hide && fresh_down && edge.key == practice_hud_key)
            practice_keys_hidden_ = !practice_keys_hidden_;
        if (practice_keys_ && practice_keys_->can_show_landing && fresh_down && edge.key == practice_landing_key) {
            practice_keys_->showing_landing = !practice_keys_->showing_landing;
            practice_landing_refresh_ = 0;
        }
        held_.set(edge.key, edge.down);
        if (movement_feedback_enabled_) {
            movement_feedback_.movement(MovementFeedback::Side::left, pressed("moveLeft"), result().time);
            movement_feedback_.movement(MovementFeedback::Side::right, pressed("moveRight"), result().time);
            movement_feedback_.fire_edge(pressed("fire"), result().time);
        }
        if (edge.down) {
            if (fire_down) {
                // The camera as of this input event, after every earlier motion event.
                if (!click_) click_view_ = av::sim::ViewAngles{view_.yaw * radians, view_.pitch * radians};
                click_ = true;
            }
            inspect_down |= fresh_down && bound("inspect", edge.key);
            jump_ |= fresh_down && bound("jump", edge.key);
            reload_ |= bound("reload", edge.key);
            alternate_ |= aim_down;
            ads_down |= aim_down;
            // Ability edges latch for the next simulation tick. A render frame can
            // advance zero or several ticks, so a press must not be lost or repeated.
            if (fresh_down) {
                if (weapon().id == "melee" && bound("inspect", edge.key)) {
                    inspect_start_ = result().time;
                    material_inspect_start_ = inspect_start_;
                }
                ability_edge_[0] = ability_edge_[0] || bound("ability1", edge.key);
                ability_edge_[1] = ability_edge_[1] || bound("ability2", edge.key);
                ability_edge_[2] = ability_edge_[2] || bound("ability3", edge.key);
                ability_edge_[3] = ability_edge_[3] || bound("ultimate", edge.key);
                for (const auto slot : {DrillWeaponSlot::primary, DrillWeaponSlot::secondary,
                                        DrillWeaponSlot::melee}) {
                    ability_edge_[4] = ability_edge_[4] || bound(equip_action(slot), edge.key);
                }
            }
            // port: app/site/next/js/OkAdunfX.js (beautified 433, equip slot actions) @f74986c
            // An edge request, never a held-key repeat, keeps rebinding through player.binds.
            for (const auto slot : {DrillWeaponSlot::primary, DrillWeaponSlot::secondary,
                                    DrillWeaponSlot::melee}) {
                if (bound(equip_action(slot), edge.key)) {
                    pending_slot_ = static_cast<int>(slot);
                }
            }
            if (fresh_down && !pending_slot_ && binds.contains("equipLast") && bound("equipLast", edge.key)) {
                const bool busy = ability_busy();
                const int target = busy
                    ? loadout_.return_choice(player.auto_equip_strongest, player.auto_equip_skip_melee)
                    : loadout_.last_choice(player.auto_equip_strongest, player.auto_equip_skip_melee);
                if (busy || target != active_slot()) {
                    pending_slot_ = target;
                    ability_edge_[4] = true;
                }
            }
        }
        if (bound("ads", edge.key) || (zoom2_bound && bound("adsZoom2", edge.key))) {
            update_zoom(fresh_down && bound("ads", edge.key),
                        fresh_down && zoom2_bound && bound("adsZoom2", edge.key));
        }
    };
    const bool had_click_view = click_view_.has_value();
    if (sample.events.empty()) {
        for (const auto& edge : sample.edges) on_edge(edge);
    } else {
        for (const auto& event : sample.events) {
            if (event.kind == av::InputEvent::Kind::motion) {
                apply_motion(event.dx, event.dy);
            } else {
                on_edge({event.key, event.down, event.qpc});
            }
        }
    }
    // The wheel is reported apart from key edges. A notch presses the code the
    // keybind editor stores so a wheel bind behaves like any other key.
    if (const unsigned hwheel = hwheel_key(sample.hwheel); hwheel != 0) {
        on_edge({hwheel, true, 0});
        wheel_crouch |= bound("crouch", hwheel);
        held_.reset(hwheel);
    }
    const unsigned wheel = wheel_key(sample.wheel);
    if (wheel != 0 && sample.wheel_runs.empty()) {
        on_edge({wheel, true, 0});
        wheel_crouch |= bound("crouch", wheel);
        held_.reset(wheel);
    }
    const bool wheel_jump = wheel != 0 && bound("jump", wheel);
    const auto scroll = scroll_action(sample.wheel, player.scroll_jump,
                                      player.scroll_cycle && !wheel_jump);
    jump_ |= scroll.jump;
    const auto held = [&](int slot) { return !slot_weapon(slot).empty(); };
    for_each_wheel_run(sample, [&](int run) {
        const unsigned key = wheel_key(run);
        if (!sample.wheel_runs.empty()) {
            on_edge({key, true, 0});
            wheel_crouch |= bound("crouch", key);
            held_.reset(key);
        }
        const auto action = scroll_action(run, scroll.jump_mode,
            player.scroll_cycle && !wheel_is_bound(binds, key));
        jump_ |= action.jump;
        if (action.cycle == 0) return;
        const int requested = pending_slot_.value_or(active_slot());
        const int from = held(requested) ? requested : active_slot();
        const int to = cycle_slot(from, action.cycle, 3, held);
        if (to != from) {
            pending_slot_ = to;
            ability_edge_[4] = true;
        }
    });
    if (weapon().id != "melee") {
        if (click_ || reload_ || ads_down || pending_slot_ || gun.adsAmount > 0 || gun.zoomLevel > 0) {
            inspect_start_.reset();
            gun_inspect_audio_ = false;
        } else if (inspect_down && inspect_clips_[loadout_.active()] &&
                   gun.tick >= gun.equipReadyTick && !gun.reloadEndTick) {
            inspect_start_ = result().time;
            material_inspect_start_ = inspect_start_;
            gun_inspect_audio_ = true;
        }
    }
    // port: app/site/next/js/OkAdunfX.js:540 (inspectHeld) and 948 (inspect edge) @91eb5be
    if (weapon().id == "melee" || pending_slot_ == static_cast<int>(DrillWeaponSlot::melee)) {
        inspect_ |= inspect_down;
    }
    // port: openVaim 1.5.0 (crouchToggle) the toggle setting flips on each rising edge;
    // with it off the crouch key simply follows the held state.
    if (player.crouch_toggle) {
        intent_.movement.crouch = crouch_toggle_step(true, pressed("crouch"),
                                                    crouch_last_pressed_, crouch_toggled_, wheel_crouch);
    } else {
        crouch_last_pressed_ = pressed("crouch");
        crouch_toggled_ = false;
        intent_.movement.crouch = crouch_last_pressed_;
    }
    // Hold-release checks that no ADS edge of this frame triggered.
    update_zoom(false, false);
    if (!sample.events.empty()) {
        // Motion was applied in order above.
    } else {
        apply_motion(sample.dx, sample.dy);
        // A hand-built sample reads as motion after its edges, so its click aims at the end.
        if (!had_click_view && click_view_) {
            click_view_ = av::sim::ViewAngles{view_.yaw * radians, view_.pitch * radians};
        }
    }
    aim_spring_.configure(weapon().id);
    if (last_spring_yaw_ && last_spring_pitch_) {
        // Upstream feeds the spring -yaw (AdsSession yawDeg): a turn to the right is negative.
        const auto d_yaw = static_cast<float>(std::remainder(view_.yaw - *last_spring_yaw_, 360.0));
        const auto d_pitch = static_cast<float>(*last_spring_pitch_ - view_.pitch);
        aim_spring_.add_delta(d_yaw, d_pitch);
    }
    last_spring_yaw_ = view_.yaw;
    last_spring_pitch_ = view_.pitch;
    intent_.movement.view = {view_.yaw * radians, view_.pitch * radians};
    intent_.movement.forward = auto_move_[0] ? auto_move_[0]
        : int(pressed("moveForward")) - int(pressed("moveBack"));
    intent_.movement.strafe = auto_move_[1] ? auto_move_[1]
        : int(pressed("moveRight")) - int(pressed("moveLeft"));
    intent_.movement.walk = pressed("walk") != player.default_to_walk;
    intent_.movement.use = pressed("use");
    intent_.fire = auto_fire_ || pressed("fire");
    intent_.inspectHeld = pressed("inspect");
    intent_.glide = pressed("jump");
    intent_.ability1Held = pressed("ability1");
    if (movement_feedback_enabled_) movement_keys_ = {pressed("moveForward"), pressed("moveLeft"), pressed("moveBack"),
                      pressed("moveRight"), pressed("walk"), pressed("crouch"),
                      pressed("jump"), pressed("fire"), pressed("ads")};
}

void DrillSession::advance(double elapsed, DrillAudio* audio)
{
    if (death_age_) *death_age_ += elapsed;
    previous_shots_ = result().shots;
    hit_feedback_ = std::max(0.0, hit_feedback_ - elapsed);
    aim_spring_.step(elapsed);
    land_shake_.advance(static_cast<float>(elapsed));
    if (hit_roll_test_ < 2) hit_roll_.advance(static_cast<float>(elapsed));
    // Capture aid: AIMVAL_TEST_HITROLL plays a Vandal headshot roll on the local player after the "before" still
    // and holds it at its peak (0.05 s) for the second still. The roll goes through the same on_hit as a real hit.
    if (static const bool test_roll = std::getenv("AIMVAL_TEST_HITROLL") != nullptr; test_roll) {
        if (hit_roll_test_ == 0 && result().time > .8) {
            hit_roll_test_ = 1;
        } else if (hit_roll_test_ == 1 && result().time > 1.6) {
            hit_roll_.on_hit("vandal", true, 0.25f);
            hit_roll_.advance(0.05f);
            hit_roll_test_ = 2;
        }
    }
    kill_events_.clear();
    tick_budget_ += elapsed;
    // Borrow at most one fixed tick so a fresh click can use this frame's eye and aim.
    const bool urgent = (click_ || alternate_) && tick_budget_ >= 0;
    while (!result().complete && (tick_budget_ >= tick_seconds || urgent)) {
        if (playback_ && round_.tick() >= playback_->inputs().size()) break;
        if (playback_) apply_playback_events();
        // port: app/site/local/weapon-loadout.mjs (select) @f74986c
        // port: app/site/next/js/CnrSARj_.js (switch request at the tick boundary) @f74986c
        const bool picked = pending_slot_.has_value();
        if (const auto requested = std::exchange(pending_slot_, std::nullopt)) {
            recording_.reset();
            round_.cancel_ability_weapon();
            if (auto selection = loadout_.select(*requested, round_.weapon_state())) {
                pending_rescope_ = 0;
                round_.equip(selection->weapon, selection->state, selection->readySeconds);
                equip_start_ = result().time;
                equip_ready_ = equip_start_ + selection->readySeconds;
                inspect_start_.reset();
            }
        }
        auto input = intent_;
        const auto& gun = round_.weapon_state();
        if (gun.reloadEndTick || gun.zoomUnlockTick == 0 || input.zoom || reload_) pending_rescope_ = 0;
        if (!input.zoom && pending_rescope_ > 0) input.zoom = pending_rescope_;
        if (playback_) {
            input = playback_->inputs()[round_.tick()];
            view_.yaw = input.movement.view.yaw / radians;
            view_.pitch = input.movement.view.pitch / radians;
        }
        if (input.movement.use && !door_use_ && round_.player().ropeIndex < 0) {
            (void)map_doors_.use(round_.player().position, input.movement.view, &projectiles_);
        }
        door_use_ = input.movement.use;
        const auto feet = round_.player().position;
        map_doors_.update_proximity(tick_seconds, std::span{&feet, 1}, movement_.capsule());
        if (map_doors_.update(tick_seconds)) map_doors_.write_collision(collision_, &projectiles_);
        if (audio) audio->map_doors(map_doors_);
        const auto& melee_skin = tracer_skins_[static_cast<std::size_t>(DrillWeaponSlot::melee)];
        input.naruKami = av::melee::is_naru_kami(melee_skin);
        input.kuronamiMelee = av::melee::is_kuronami_no_yaiba(melee_skin);
        input.meleeSwingCount = av::melee::swing_count(
            melee_skin, round_.weapon_state().naru.form == av::melee::NaruForm::kunai);
        input.ability1 = std::exchange(ability_edge_[0], false);
        input.ability2 = std::exchange(ability_edge_[1], false);
        input.ability3 = std::exchange(ability_edge_[2], false);
        input.ultimate = std::exchange(ability_edge_[3], false);
        if (round_.is_iso_duel()) {
            input.ability1 = input.ability2 = input.ability3 = input.ultimate = input.ability1Held = false;
        }
        input.weaponSelect = std::exchange(ability_edge_[4], false);
        input.legacyClickCadence = workshop_origin_ && workshop_origin_->ranked;
        input.legacyPrimaryRefire = input.legacyClickCadence;
        input.fire = !release_fire_ && (click_ || intent_.fire);
        // Only a shot that this tick's click started aims at the click. Held fire follows the
        // view of the tick it fires in.
        if (click_ && click_view_ && !release_fire_) input.shotView = *click_view_;
        input.movement.jump = std::exchange(jump_, false);
        input.reload = std::exchange(reload_, false);
        input.alternate = std::exchange(alternate_, false);
        input.inspect = std::exchange(inspect_, false);
        // The gun inspect starts in apply_input; its sound starts with it.
        if (std::exchange(gun_inspect_audio_, false) && audio && !playback_) audio->gun_inspect(weapon().id);
        intent_.zoom.reset();
        if (release_fire_) {
            release_fire_ = false;
        } else {
            release_fire_ = std::exchange(click_, false) && input.legacyClickCadence && !intent_.fire;
        }
        if (!click_) click_view_.reset();
        if (playback_) input = playback_->inputs()[round_.tick()];
        else input.nominalCadence = true;
        const auto shot_count = result().shootingErrors.size();
        if (tick_budget_ < tick_seconds) previous_before_borrow_ = previous_;
        previous_ = round_.player();
        previous_weapon_ = round_.weapon_state();
        previous_time_ = result().time;
        previous_bot_poses_.begin_capture();
        for (const auto& bot : round_.bots()) {
            previous_bot_poses_.record(bot.id, av::sim::bot_pose(bot));
        }
        previous_bot_poses_.end_capture();
        const bool should_return = (auto_equip_strongest_ || auto_equip_skip_melee_) &&
            !picked && !input.weaponSelect && ability_busy();
        const auto kills = result().kills;
        const auto tick = round_.tick();
        const auto shots = result().shots;
        const auto previous_blades = round_.ability_state().blades;
        const auto& definition = weapon();
        const int shot_zoom = previous_weapon_.tick + 1 > previous_weapon_.zoomUnlockTick
            ? input.zoom.value_or(previous_weapon_.zoomLevel) : previous_weapon_.zoomLevel;
        const bool can_rescope = auto_rescope_ && !playback_ && definition.unscopeAfterShot &&
            shot_zoom > 0 && shot_zoom <= static_cast<int>(definition.levels.size()) &&
            definition.levels[shot_zoom - 1].scoped;
        const auto equips = round_.equip_count();
        round_.step(input, playback_ && playback_->legacy_ads_movement());
        if (result().shots != shots && map_doors_.damage(round_.pellets())) {
            map_doors_.write_collision(collision_, &projectiles_);
        }
        const auto& next_gun = round_.weapon_state();
        if (round_.equip_count() != equips) {
            equip_start_ = previous_time_;
            previous_weapon_ = next_gun;
            inspect_start_.reset();
            pending_rescope_ = 0;
        }
        if (can_rescope && result().shots != shots && next_gun.zoomLevel == 0 &&
            next_gun.zoomUnlockTick > next_gun.tick && !next_gun.reloadEndTick) {
            pending_rescope_ = shot_zoom;
        } else if (next_gun.zoomLevel > 0) {
            pending_rescope_ = 0;
        }
        if (round_.tick() != tick) {
            if (recording_ && !recording_->append(tick, input)) recording_.reset();
            timeline_.record(round_.tick(), round_.player().position, round_.player().view.yaw,
                             round_.bots(), result().shots != shots);
            if (creator_take_) creator_take_->append(round_.tick(), round_.player(), input.fire, round_.ability_state(), input.movement,
                                                    result().shots != shots, previous_blades);
        }
        if (walk_log_ && *walk_log_) {
            const auto& pos = round_.player().position;
            const auto eye = round_.pose().eye;
            *walk_log_ << nlohmann::json{
                {"tick", round_.tick()},
                {"time", result().time},
                {"x", pos.x},
                {"y", pos.y},
                {"z", pos.z},
                {"eye_y", eye.y},
                {"grounded", round_.player().grounded},
            }.dump() << '\n';
        }
        if (should_return && !ability_busy() && !pending_slot_) {
            const auto target = loadout_.return_choice(auto_equip_strongest_, auto_equip_skip_melee_);
            if (target != active_slot()) pending_slot_ = target;
        }
        const bool tagged = av::sim::tag_scale(round_.player()) < 1.0;
        if (movement_feedback_enabled_) for (std::size_t i = shot_count; i < result().shootingErrors.size(); ++i)
            movement_feedback_.shot(result().time, result().shootingErrors[i].movement,
                                    input.movement.crouch);
        const auto fall_distance = land_shake_.fall_distance(
            previous_.position.y, previous_.grounded,
            round_.player().position.y, round_.player().grounded);
        if (fall_distance > 0.0f) {
            land_shake_.trigger(fall_distance);
            if (tagged) {
                hit_roll_.on_land_tagged(fall_distance, hit_roll_.next_phase());
            }
        }
        hit_roll_.note_tag(tagged);
        if (const auto pellets = round_.pellets(); !pellets.empty()) {
            MeleeSwing swing;
            if (weapon().id == "melee") {
                const auto& melee = round_.weapon_state().melee;
                swing.combo = static_cast<std::uint8_t>(melee.combo);
                swing.heavy = melee.heavy;
                if (const auto& holes = pellets.front().holes; !holes.empty())
                    swing.surface = projectiles_.material_at(holes.front().point, holes.front().normal);
            }
            shot_effects_.add(pellets, round_.player().view, result().time, false, round_.bots(),
                              weapon().id, weapon().id == loadout_.active_weapon()
                                  ? std::string_view{tracer_skins_[loadout_.active()]} : std::string_view{},
                              0, round_.weapon_state().viewmodel_burst.index,
                              round_.ability_state().bladeBurst, swing,
                              {&projectiles_, weapon().penetration});
            if (audio && weapon().id == "melee") {
                if (const auto* wall = first_wall_impact(pellets.front()))
                    audio->melee_impact(wall->point, projectiles_.material_at(wall->point, wall->normal), true);
            } else if (audio) {
                // Each pellet that hits a wall first makes its own impact, up to four per shot.
                unsigned impacts = 0;
                for (const auto& pellet : pellets) {
                    const auto* wall = first_wall_impact(pellet);
                    if (!wall || impacts++ >= 4) continue;
                    audio->impact(wall->point, projectiles_.material_at(wall->point, wall->normal));
                }
            }
        }
        const auto participant = [&](std::uint32_t id) -> CombatParticipantReport& {
            auto [entry, inserted] = combat_participants_.try_emplace(id);
            auto& row = entry->second;
            if (inserted) {
                const auto bot = std::ranges::find(round_.bots(), id, &DrillBot::id);
                row.player_name = "Bot";
                if (bot != round_.bots().end()) {
                    const auto& actors = drill_.doc.actors;
                    const auto actor = std::ranges::find(actors, bot->templateId, &SceneActor::id);
                    if (actor != actors.end() && !actor->name.empty()) row.player_name = actor->name;
                    const auto& spawners = drill_.doc.spawners;
                    const auto spawner = std::ranges::find(spawners, bot->spawnerId, &SceneSpawner::id);
                    if (spawner != spawners.end() && spawner->name && !spawner->name->empty())
                        row.player_name = *spawner->name;
                    row.agent_id = display_look(*bot);
                    row.agent_name = combat_display_name(row.agent_id);
                    row.weapon_id = bot->body->weapon.value_or(bot->armed ? "vandal" : "");
                    row.weapon_name = combat_display_name(row.weapon_id);
                }
            }
            return row;
        };
        if (drill_.doc.rules.playerDeath == "endRound") {
            for (const auto& hit : round_.hits()) {
                auto& row = participant(hit.id);
                row.record(true, hit.zone, hit.damage);
                row.eliminated |= hit.eliminated;
            }
        }
        for (const auto& shot : round_.enemy_shots()) {
            if (shot.trace) {
                std::string_view weapon;
                if (const auto bot = std::ranges::find(round_.bots(), shot.id, &DrillBot::id);
                    bot != round_.bots().end()) {
                    weapon = bot->body->weapon.value_or(bot->armed ? "vandal" : "");
                }
                shot_effects_.add_remote(*shot.trace, result().time, shot.id, weapon);
            }
            if (!shot.hit || shot.damage <= 0) continue;
            if (shot.healthAfter > 0) hit_roll_.on_tag_hit();
            shot_effects_.damage_from(shot.origin, result().time);
            {
                const auto bot = std::ranges::find(round_.bots(), shot.id, &DrillBot::id);
                std::string shooter_weapon;
                if (bot != round_.bots().end()) shooter_weapon = bot->body->weapon.value_or(bot->armed ? "vandal" : "");
                hit_roll_.on_hit(shooter_weapon, shot.zone == av::sim::HitZone::head, hit_roll_.next_phase());
            }
            if (drill_.doc.rules.playerDeath == "endRound") {
                auto& row = participant(shot.id);
                row.record(false, shot.zone, shot.damage);
                if (shot.healthAfter <= 0 && !killer_id_) {
                    killer_id_ = shot.id;
                    row.is_killer = true;
                    const auto bot = std::ranges::find(round_.bots(), shot.id, &DrillBot::id);
                    combat_report_.set_killer(row, bot == round_.bots().end() ? 0 : bot->health,
                                              bot == round_.bots().end() ? 0 : bot->armor);
                }
            }
        }
        if (result().playerDied) {
            if (!skip_death_cam_) death_age_ = 0.0;
            combat_report_.active = true;
            if (!killer_id_) combat_report_.killer_player_name = "Environment";
            for (const auto& [id, row] : combat_participants_) combat_report_.opponents.push_back(row);
            std::ranges::stable_sort(combat_report_.opponents, std::greater{}, &CombatParticipantReport::is_killer);
        }
        tour_de_force_.observe(weapon().id, round_.equip_count());
        if (audio) {
            if (result().fell) audio->reset_movement();
            audio->set_local_agent(agent_);
            audio->step(
                round_, input.alternate,
                [this](av::sim::Vec3 feet) { return collision_.step_surface(feet); },
                [this](av::sim::Vec3 eye, av::sim::Vec3 target) {
                    const auto delta = target - eye;
                    const auto distance = glm::length(delta);
                    return distance > 1e-4 &&
                        projectiles_.raycast_solid(eye, delta / distance, distance).has_value();
                },
                input.movement.walk || input.movement.crouch,
                tour_de_force_.initial(weapon().id, round_.equip_count()));
        }
        tick_budget_ -= tick_seconds;
        if (result().fell) {
            previous_before_borrow_.reset();
            previous_ = round_.player();
            previous_weapon_ = round_.weapon_state();
            previous_time_ = result().time;
        }
        if (!round_.hits().empty() || result().kills != kills) {
            hit_feedback_ = .16;
        }
        if (result().kills > kills) {
            if (playback_ && playback_kills_.size() < result().kills)
                playback_kills_.resize(static_cast<std::size_t>(result().kills), round_.tick());
            const auto& log = result().killLog;
            for (auto i = static_cast<std::size_t>(kills); i < log.size(); ++i) {
                const auto& kill = log[i];
                const bool headshot = std::ranges::any_of(round_.hits(), [&](const DrillHit& hit) {
                    return hit.id == kill.id && hit.zone == HitZone::head;
                });
                kill_streak_ = result().time - last_kill_time_ <= multikill_seconds_
                    ? std::min(kill_streak_ + 1, 5u) : 1u;
                last_kill_time_ = result().time;
                kill_events_.push_back({result().time, headshot, kill_streak_});
            }
        }
        if (tick_budget_ < tick_seconds) {
            break;
        }
    }
    // Kill Contract: once the covers drop they stop blocking bullets too.
    if (!covers_dropped_) {
        const auto special = round_.special();
        if (special.isoDropped) {
            covers_dropped_ = true;
            projectile_blocks_ = drill_blocks(drill_.doc, true, false);
            projectiles_ = projectile_world(collision_path_, projectile_blocks_);
            if (!map_doors_.empty()) map_doors_.write_collision(collision_, &projectiles_);
        }
    }
    // A finished or dead drill freezes the simulation clock, so advance() would keep the
    // last beams forever. Drop them and leave the other effects on screen.
    if (result().complete || result().playerDied) shot_effects_.stop_tracers();
    shot_effects_.expire(result().time);
    shot_effects_.inspect(tracer_skins_[loadout_.active()], inspect_start_, result().time);
}

double DrillSession::alpha() const
{
    return std::clamp(tick_budget_ < 0 ? 1.0 + tick_budget_ / tick_seconds
                                       : tick_budget_ / tick_seconds,
                      0.0, 1.0);
}

av::sim::DrillBodies::Pose interpolate_bot_pose(const av::sim::DrillBodies::Pose& previous,
                                                const av::sim::DrillBodies::Pose& current,
                                                double alpha, double teleport_m)
{
    const double t = std::clamp(alpha, 0.0, 1.0);
    const auto delta = current.position - previous.position;
    if (glm::dot(delta, delta) > teleport_m * teleport_m) return current;
    auto pose = current;
    pose.position = previous.position + delta * t;
    pose.yaw = previous.yaw + std::remainder(current.yaw - previous.yaw, 2 * std::numbers::pi) * t;
    pose.crouch = std::lerp(previous.crouch, current.crouch, t);
    pose.pitch = std::lerp(previous.pitch, current.pitch, t);
    if (current.walkTime >= previous.walkTime) {
        pose.walkTime = std::lerp(previous.walkTime, current.walkTime, t);
    }
    return pose;
}

av::sim::DrillBodies::Pose DrillSession::bot_draw_pose(const av::sim::DrillBot& bot,
                                                       double alpha) const
{
    const auto current = av::sim::bot_pose(bot);
    // AIMVAL_BOT_TICK_POSE=1 draws bots at the tick pose again, to A/B the render time pose.
    static const bool tick_pose = std::getenv("AIMVAL_BOT_TICK_POSE") != nullptr;
    const auto* previous = previous_bot_poses_.find(bot.id);
    if (tick_pose || !previous) return current;
    return interpolate_bot_pose(*previous, current, alpha);
}

av::MapCamera DrillSession::camera(double fov) const
{
    return camera(fov, alpha());
}

av::sim::MovementPose DrillSession::render_pose(double a) const
{
    const double interp = std::clamp(a, 0.0, 1.0);
    // An urgent shot may simulate one tick ahead of the camera's elapsed time.
    if (tick_budget_ < 0 && previous_before_borrow_)
        return movement_.interpolate(*previous_before_borrow_, previous_, interp);
    return movement_.interpolate(previous_, round_.player(), interp);
}

av::MapCamera DrillSession::camera(double fov, double a) const
{
    const double interp = std::clamp(a, 0.0, 1.0);
    const auto pose = render_pose(interp);
    const auto& gun = round_.weapon_state();
    const double cam_yaw = std::lerp(previous_weapon_.cameraRecoil.yaw, gun.cameraRecoil.yaw, interp);
    const double cam_pitch = std::lerp(previous_weapon_.cameraRecoil.pitch, gun.cameraRecoil.pitch, interp);
    const double zoom_fov = zoomed_world_fov(fov,
        weapon_zoom_fov_scale(previous_weapon_, gun, weapon(), interp));
    const auto shake = land_shake_.sample();
    const auto roll = hit_roll_.sample();
    return {{float(pose.eye.x), float(pose.eye.y) + shake.eye_y_m, float(pose.eye.z)},
            float(std::remainder(view_.yaw * radians + cam_yaw + roll.yaw_rad, 2 * std::numbers::pi)),
            float(view_.pitch * radians + cam_pitch) + roll.pitch_rad, float(zoom_fov), shake.roll_rad + roll.roll_rad};
}

void set_viewmodel_fire(av::ViewmodelInput& view, const WeaponState& previous,
                       const WeaponState& current, double alpha, const WeaponDefinition& weapon)
{
    const auto render_tick = current.tick - 1 + alpha;
    if (weapon.id == "melee") {
        const auto& event = current.melee.tick > render_tick ? previous.melee : current.melee;
        if (event.tick >= 0) {
            if (event.inspect) {
                view.inspect_seconds = static_cast<float>((render_tick - event.tick) * tick_seconds);
                view.melee_transform = event.transform;
                view.melee_from_kunai = event.from == av::melee::NaruForm::kunai;
                view.melee_kunai = event.form == av::melee::NaruForm::kunai;
            } else {
                view.fire_tick = event.tick;
                view.fire_seconds = static_cast<float>((render_tick - event.tick) * tick_seconds);
                view.melee_combo = event.combo;
                view.melee_heavy = event.heavy;
                view.fire_heavy = event.heavy;
                view.melee_kunai = event.form == av::melee::NaruForm::kunai;
            }
        } else {
            view.melee_kunai = current.naru.form == av::melee::NaruForm::kunai;
        }
        return;
    }
    const auto& shots = current.viewmodel_burst;
    if (shots.last_tick < 0) {
        return;
    }
    view.fire_tick = shots.last_tick;
    view.fire_seconds = static_cast<float>((current.tick - shots.last_tick + alpha) * tick_seconds);
    view.fire_burst_span = static_cast<float>((shots.last_tick - shots.first_tick) * tick_seconds);
    view.fire_burst_index = shots.index;
    view.fire_cycle_seconds = shots.cycle_seconds;
    view.fire_heavy = shots.heavy;
    view.muzzle_zoomed = shots.zoomed;
    view.muzzle_spread = shots.spread_degrees;
    view.muzzle_firing_error = shots.firing_degrees;
    view.stability_index = static_cast<float>(stability_index(current, weapon));
    const double rate = current.zoomLevel > 0 ? weapon.zoomFireRate : weapon.fireRate;
    view.fire_interval_seconds = shots.interval_ticks > 0
        ? static_cast<float>(shots.interval_ticks * tick_seconds)
        : rate > 0 ? static_cast<float>(1.0 / rate) : 0.f;
}

av::ViewmodelInput DrillSession::weapon_view() const
{
    return weapon_view(alpha());
}

av::ViewmodelInput DrillSession::weapon_view(double a) const
{
    const double interp = std::clamp(a, 0.0, 1.0);
    const auto& gun = round_.weapon_state();
    const auto& current_player = round_.player();
    const Vec3 vel{
        std::lerp(previous_.velocity.x, current_player.velocity.x, interp),
        std::lerp(previous_.velocity.y, current_player.velocity.y, interp),
        std::lerp(previous_.velocity.z, current_player.velocity.z, interp),
    };
    av::ViewmodelInput model;
    const double seconds = std::lerp(previous_time_, result().time, interp);
    model.buddy_seconds = seconds;
    model.seconds = static_cast<float>(seconds);
    // Upstream publishes equipAt from equipTick; the clip age starts at the last switch.
    model.equip_seconds = static_cast<float>(std::max(0.0, seconds - equip_start_));
    tour_de_force_.observe(weapon().id, round_.equip_count());
    model.tourdeforce_initial_equip = tour_de_force_.initial(weapon().id, round_.equip_count());
    if (inspect_start_) model.inspect_seconds = static_cast<float>(seconds - *inspect_start_);
    if (material_inspect_start_ && *material_inspect_start_ >= equip_start_)
        model.inspect_start_seconds = static_cast<float>(seconds - *material_inspect_start_);
    model.round_start_seconds = model.seconds;
    model.kill_count = result().kills;
    model.gun_kill_count = static_cast<std::uint32_t>(result().kills);
    if (model.kill_count)
        model.kill_seconds = static_cast<float>(std::max(0.0, seconds - last_kill_time_));
    model.ads = static_cast<float>(std::lerp(previous_weapon_.adsAmount, gun.adsAmount, interp));
    model.moving = av::vm::movement_alpha(static_cast<float>(std::hypot(vel.x, vel.z)),
        static_cast<float>(weapon().runSpeed), intent_.movement.crouch, intent_.movement.walk,
        static_cast<float>(gun.zoomLevel > 0 ? weapon().zoomMoveRatio : 1.0));
    const auto fwd = av::map_forward(float(view_.yaw * radians), 0.f);
    const auto right = av::map_forward(float(view_.yaw * radians - std::numbers::pi / 2), 0.f);
    model.forward_speed = static_cast<float>(vel.x * fwd[0] + vel.z * fwd[2]);
    model.right_speed = static_cast<float>(vel.x * right[0] + vel.z * right[2]);
    model.vertical_speed = static_cast<float>(vel.y);
    model.grounded = current_player.grounded;
    model.crouch_alpha = static_cast<float>(
        std::lerp(previous_.crouchAmount, current_player.crouchAmount, interp));
    model.aim_yaw = aim_spring_.primary().aim_yaw();
    model.aim_pitch = aim_spring_.primary().aim_pitch();
    model.aim_yaw2 = aim_spring_.secondary().aim_yaw();
    model.aim_pitch2 = aim_spring_.secondary().aim_pitch();
    model.run_speed = static_cast<float>(weapon().runSpeed);
    model.zoomable = !weapon().levels.empty();
    model.is_melee = weapon().id == "melee";
    model.native_graph_frame = !model.is_melee;
    set_viewmodel_fire(model, previous_weapon_, gun, interp, weapon());
    if (const auto& kit = round().ability_state(); kit.enabled && kit.agent != av::sim::AgentId::none) {
        model.arms_agent = std::string(av::sim::agent_name(kit.agent));
        const double hand_time = (static_cast<double>(round().tick()) - 1 + interp) * av::sim::tick_seconds;
        [[maybe_unused]] const auto trigger = hand_tracker_.apply(round().abilities().hands, hand_time, model.ability,
                                                 model.equip_seconds, model.fire_seconds);
    }
    if (gun.reloadEndTick) {
        model.reload_seconds = static_cast<float>(std::max(0.0,
            weapon().reloadSeconds - (gun.reloadEndTick - (gun.tick - 1 + interp)) * tick_seconds));
    }
    // Upstream hands the viewmodel -recoilYaw, matching the spring's yaw sign.
    model.recoil_yaw = static_cast<float>(
        -std::lerp(previous_weapon_.shotRecoil.yaw, gun.shotRecoil.yaw, interp) / radians);
    model.recoil_pitch = static_cast<float>(
        std::lerp(previous_weapon_.shotRecoil.pitch, gun.shotRecoil.pitch, interp) / radians);
    model.cam_recoil_yaw = static_cast<float>(
        -std::lerp(previous_weapon_.cameraRecoil.yaw, gun.cameraRecoil.yaw, interp) / radians);
    model.cam_recoil_pitch = static_cast<float>(
        std::lerp(previous_weapon_.cameraRecoil.pitch, gun.cameraRecoil.pitch, interp) / radians);
    model.cam_follow_yaw = static_cast<float>(weapon().camFollowYaw);
    model.cam_follow_pitch = static_cast<float>(weapon().camFollowPitch);
    model.zoom_scale = static_cast<float>(
        weapon_zoom_fov_scale(previous_weapon_, gun, weapon(), interp));
    const auto& spray = gun.zoomLevel > 0 ? gun.zoom : gun.hip;
    const auto& spread = spray.spread;
    const double progress = spread.duration > 0 ? 1.0 - spread.remaining / spread.duration : 1.0;
    model.firing_error = static_cast<float>(std::lerp(spread.start, spread.target, progress));
    if (model.ads > 0.f && !weapon().levels.empty()) {
        const std::size_t idx = gun.zoomLevel > 0 ? static_cast<std::size_t>(gun.zoomLevel - 1) : 0;
        const auto fov = weapon().levels.at(idx).viewmodelFovDegrees;
        if (fov > 0) {
            model.fov_horizontal = std::lerp(model.fov_horizontal, float(fov), model.ads);
        }
    }
    return model;
}

double DrillSession::equip_seconds() const
{
    return std::max(0.0, result().time - equip_start_);
}

void DrillSession::set_walk_log(const std::filesystem::path& path)
{
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }
    walk_log_ = std::make_unique<std::ofstream>(path, std::ios::binary | std::ios::trunc);
    if (!*walk_log_) {
        throw std::runtime_error("Cannot open walk log: " + path.string());
    }
}

static av::CrosshairInput weapon_crosshair(const WeaponDefinition& weapon, const WeaponState& gun,
                                           unsigned height, double ads_progress)
{
    av::CrosshairInput crosshair;
    const auto level = gun.zoomLevel;
    crosshair.ads = level > 0;
    // The scope housing and first-person weapon switch at CosmeticZoomInTriggerPercent.
    const double scope_open = weapon.id == "operator" || weapon.id == "tourdeforce" ? 0.85 : 0.75;
    crosshair.scope = crosshair.ads && weapon.levels.at(level - 1).scoped &&
        ads_progress >= scope_open ? 1.f : 0.f;
    crosshair.warden_scope = crosshair.scope > 0 && weapon.id == "warden";
    crosshair.tourdeforce_scope = crosshair.scope > 0 && weapon.id == "tourdeforce";
    const auto pixels = [height](double angle) {
        return static_cast<float>(height * std::tan(angle * radians));
    };
    crosshair.movement_error_px = pixels(gun.movementError);
    crosshair.fade = static_cast<float>(std::clamp(gun.shotRecoil.pitch / (3 * radians), 0., 1.));
    const auto& spray = crosshair.ads ? gun.zoom : gun.hip;
    const auto& spread = spray.spread;
    const double progress = spread.duration > 0 ? 1 - spread.remaining / spread.duration : 1;
    crosshair.firing_error_px = pixels(std::lerp(spread.start, spread.target, progress));
    return crosshair;
}

av::CrosshairInput DrillSession::crosshair(unsigned height) const
{
    const auto& gun = round_.weapon_state();
    return weapon_crosshair(weapon(), gun, height,
                            std::lerp(previous_weapon_.adsLinear, gun.adsLinear, alpha()));
}

SessionPresentation::SessionPresentation(const WeaponDefinition& weapon, const WeaponState& gun,
                                         int active_slot, std::optional<double> ads_progress)
    : crosshair(weapon_crosshair(weapon, gun, 1, ads_progress.value_or(gun.adsLinear))), slot(active_slot)
{
    hud.active = true;
    hud.show_scores = true;
    hud.is_melee = weapon.id == "melee" || slot == static_cast<int>(DrillWeaponSlot::melee);
    hud.magazine = gun.magazine;
    hud.magazine_size = weapon.magazineSize;
    hud.reserve = weapon.reserveAmmo;
    const std::array<std::string_view, 4> keys{"C", "Q", "E", "X"};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        hud.abilities[i].key = keys[i];
    }
}

void DrillSession::refresh_minimap_cache() const
{
    const bool has_map = drill_.doc.environment.map && !drill_.doc.environment.map->empty();
    minimap_cache_.refresh(round_.tick(), bots(), has_map);
}

std::string_view DrillSession::display_look(const av::sim::DrillBot& bot) const
{
    if (bot.body->look) return *bot.body->look;
    if (bot.body->shape == av::sim::BodyShape::sphere) return "bot";
    return av::sim::random_drill_agent(static_cast<std::uint32_t>(drill_.doc.meta.seed), bot.id);
}

void DrillSession::write_minimap_markers(std::vector<MinimapMarker>& markers, bool with_order) const
{
    refresh_minimap_cache();
    if (with_order && route_session_) {
        // Route numbers may change at render frequency even within one sim tick.
        minimap_cache_.write_ordered_markers(markers, [&](std::string_view spawner) {
            return route_session_->number_of(spawner);
        });
    } else {
        minimap_cache_.write_markers(markers);
    }
}

void DrillSession::write_minimap_pulses(std::vector<MinimapPulse>& pulses) const
{
    refresh_minimap_cache();
    minimap_cache_.write_pulses(pulses);
}

AngleAidSettings DrillSession::active_angle_aids(const PlayerSettings& player) const
{
    if (drill_.item.type != DrillType::aim) {
        return {};
    }
    const bool easy = drill_.source.ends_with("-easy.json");
    return easy ? player.easy_angle_aids : player.angle_aids;
}

bool DrillSession::advance_route_session(bool running)
{
    // port: app/site/next/js/OkAdunfX.js:948,950 (botOrderWanted = ds && ut !== null) @91eb5be
    const bool has_map = drill_.doc.environment.map.has_value() &&
        !drill_.doc.environment.map->empty();
    const bool bot_order_wanted = angle_aids_.any() && has_map;
    if (result().complete || result().playerDied || !bot_order_wanted) {
        return false;
    }

    if (!route_session_ && !route_session_attempted_) {
        route_session_attempted_ = true;
        if (auto planner = cached_route_planner(
                drill_.doc, collision_, projectiles_, bodies_, movement_, weapons_,
                collision_path_.string())) {
            route_session_.emplace(
                std::move(planner), select_route_spawners(drill_.doc),
                &collision_, &projectiles_);
        }
    }
    if (!route_session_) {
        return false;
    }

    // port: app/site/next/js/OkAdunfX.js:841,948 (Oy = 3 ms running, Dy = 8 ms otherwise) @91eb5be
    constexpr double kRouteBudgetRunningMs = 3.0;
    constexpr double kRouteBudgetIdleMs = 8.0;
    route_session_->advance(running ? kRouteBudgetRunningMs : kRouteBudgetIdleMs);
    return true;
}

void DrillSession::advance_angle_aids(const PlayerSettings& player, bool running)
{
    angle_aids_ = active_angle_aids(player);
    (void)advance_route_session(running);
}

void DrillSession::apply_angle_aids(
    IngameHudData& hud, const av::MapCamera& camera, float aspect)
{
    if (practice_keys_ && practice_keys_->showing_landing && !playback_ && !result().playerDied) {
        // A full flight can take hundreds of traces. Refresh at 10 Hz while help is visible.
        if (result().time >= practice_landing_refresh_) {
            const auto& player = round_.player();
            const auto eye = movement_.interpolate(player, player, 1.0).eye;
            practice_landing_ = incendiary_path(eye, player.view, projectiles_).landing;
            practice_landing_refresh_ = result().time + .1;
        }
        if (practice_landing_) {
            hud.practice_landing_xz = std::array{float(practice_landing_->x), float(practice_landing_->z)};
        }
    }
    auto reset_aids = [&] {
        hud.bot_order = {};
        hud.order_total = 0;
        hud.order_done = 0;
        hud.height_tick.reset();
        hud.guide_ndc.reset();
        hud.guide_alpha = 0.f;
        write_minimap_markers(hud.markers, false);
    };

    const bool has_map = drill_.doc.environment.map.has_value() &&
        !drill_.doc.environment.map->empty();
    const bool bot_order_wanted = angle_aids_.any() && has_map;
    if (result().complete || result().playerDied || !bot_order_wanted || !route_session_) {
        reset_aids();
        return;
    }

    const auto raw = av::map_forward(camera.yaw, camera.pitch);
    const Vec3 forward{raw[0], raw[1], raw[2]};
    const Vec3 eye{camera.eye[0], camera.eye[1], camera.eye[2]};
    const Vec3 right{std::cos(camera.yaw), 0, -std::sin(camera.yaw)};
    const auto up = glm::cross(right, forward);
    const auto tan_y = std::tan(camera.fov_16_9 * radians / 2) * 9 / 16;

    const auto& active_bots = bots();
    const std::size_t bot_count = active_bots.size();
    if (angle_aid_snapshots_.size() < bot_count) {
        angle_aid_snapshots_.resize(bot_count);
    }
    DrillBodies::Shapes buffer;
    for (std::size_t i = 0; i < bot_count; ++i) {
        const auto& bot = active_bots[i];
        auto& snap = angle_aid_snapshots_[i];
        snap.id = bot.id;
        snap.spawnerId.assign(bot.spawnerId);
        snap.head = {};
        snap.sightPoints.clear();
        snap.alive = bot.alive;
        snap.visible = bot.visible;
        if (bot.alive && bot.visible && bot.body) {
            // port: app/site/next/js/OkAdunfX.js:39 (da simple pose sight sample points) @91eb5be
            const auto shapes = bodies_.place(*bot.body,
                {bot.position + bot.offset, bot.yaw, bot.scale, av::sim::bot_pose(bot).crouch},
                buffer, body_scratch_);
            const auto head = std::ranges::find(shapes, HitZone::head, &HitShape::zone);
            if (head != shapes.end()) {
                snap.head = head->center;
                if (bot.body->shape == BodyShape::sphere) {
                    snap.sightPoints.push_back(head->center);
                } else {
                    const Vec3 feet = bot.position + bot.offset;
                    const double dy = head->center.y - feet.y;
                    const double chest_y = feet.y + dy * 0.72;
                    const double horiz = std::hypot(head->center.x - eye.x, head->center.z - eye.z);
                    const double sx = horiz > 1e-6 ? -(head->center.z - eye.z) / horiz : 1.0;
                    const double sz = horiz > 1e-6 ? (head->center.x - eye.x) / horiz : 0.0;
                    snap.sightPoints.push_back(head->center);
                    snap.sightPoints.push_back({feet.x, chest_y, feet.z});
                    snap.sightPoints.push_back({feet.x, feet.y + dy * 0.5, feet.z});
                    snap.sightPoints.push_back({feet.x, feet.y + dy * 0.2, feet.z});
                    snap.sightPoints.push_back({feet.x + sx * 0.22, chest_y, feet.z + sz * 0.22});
                    snap.sightPoints.push_back({feet.x - sx * 0.22, chest_y, feet.z - sz * 0.22});
                }
            } else {
                snap.visible = false;
            }
        }
    }

    const std::span<const RouteBotSnapshot> snapshots(angle_aid_snapshots_.data(), bot_count);
    const auto route_out = route_session_->update(
        result().time, round_.player().position, eye, forward, snapshots, projectiles_);

    if (!route_out.ready) {
        reset_aids();
        return;
    }

    hud.bot_order = {};
    hud.bot_order.ready = route_out.ready;
    hud.bot_order.numbers_on = angle_aids_.kill_order;
    hud.bot_order.total = route_out.total;
    hud.bot_order.left = route_out.left;
    hud.bot_order.next = route_out.nextOrder;
    hud.bot_order.next_id = route_out.nextActorId;

    // port: app/angle-aids.js:41-52 (drawPips) @91eb5be
    if (route_out.ready && angle_aids_.kill_order) {
        hud.order_total = kill_order_pips(
            static_cast<std::uint64_t>(std::max(0, route_out.total)));
        hud.order_done = hud.order_total > 0
            ? static_cast<unsigned>(std::clamp(route_out.total - route_out.left, 0,
                                               static_cast<int>(hud.order_total)))
            : 0;
    } else {
        hud.order_total = 0;
        hud.order_done = 0;
    }

    hud.height_tick.reset();
    hud.guide_ndc.reset();
    hud.guide_alpha = 0.f;
    // port: app/site/next/js/OkAdunfX.js:841,948 (y() + aimLine gate) @91eb5be
    if (route_out.ready && route_out.nextActorId && route_out.aim) {
        const auto next_it = std::ranges::find(
            snapshots, *route_out.nextActorId, &RouteBotSnapshot::id);
        if (next_it != snapshots.end()) {
            const Vec3 delta = next_it->head - eye;
            const double depth = glm::dot(delta, forward);
            const float safe_aspect = aspect > 0.f ? aspect : 1.f;
            if (depth > 1e-6 && tan_y > 1e-6) {
                const double x = glm::dot(delta, right);
                const double y = glm::dot(delta, up);
                const double cosine = std::cos(camera.roll);
                const double sine = std::sin(camera.roll);
                const float ndc_x = static_cast<float>(
                    (x * cosine - y * sine) / (depth * tan_y * safe_aspect));
                const float ndc_y = static_cast<float>((x * sine + y * cosine) / (depth * tan_y));
                hud.bot_order.aim.shown = angle_aids_.height_tick;
                hud.bot_order.aim.x = ndc_x;
                hud.bot_order.aim.y = ndc_y;
                hud.bot_order.aim.delta_m = route_out.aim->deltaM;
                hud.bot_order.aim.dist_h = route_out.aim->distH;
                if (angle_aids_.height_tick) {
                    hud.height_tick = head_height_tick(
                        route_out.aim->deltaM, route_out.aim->distH);
                    hud.guide_ndc = std::array{ndc_x, ndc_y};
                    hud.guide_alpha = static_cast<float>(
                        .15 + .7 * std::min(1.0, std::abs(route_out.aim->deltaM)));
                }
            }
        }
    }

    write_minimap_markers(hud.markers, route_out.ready && angle_aids_.kill_order);
}

std::shared_ptr<const std::vector<HeadWallLine>> DrillSession::head_wall_lines()
{
    if (!angle_aids_.wall_lines || result().complete || result().playerDied) return {};
    const bool has_map = drill_.doc.environment.map.has_value() &&
        !drill_.doc.environment.map->empty();
    if (has_map) {
        return route_session_ ? route_session_->head_lines() : nullptr;
    }
    if (render_blocks_.empty()) return {};
    auto feet = local_feet();
    const Vec3 floor_probe{feet[0], feet[1] + .1, feet[2]};
    const double floor_drop = collision_.floor_distance(
        floor_probe, 4.0, movement_.capsule().walkableNormal);
    if (floor_drop < 4.0) feet[1] = float(floor_probe.y - floor_drop);
    const std::array<double, 3> view{std::floor(feet[0] / 8), feet[1], std::floor(feet[2] / 8)};
    if (head_wall_lines_ && view[0] == wall_lines_view_[0] && view[2] == wall_lines_view_[2] &&
        std::abs(view[1] - wall_lines_view_[1]) < .3) return head_wall_lines_;
    wall_lines_view_ = view;
    auto lines = std::make_shared<std::vector<HeadWallLine>>();
    DrillBodies::Shapes buffer;
    ActorBody reference;
    reference.weapon = "vandal";
    const auto shapes = bodies_.place(reference, {}, buffer, body_scratch_);
    const auto head = std::ranges::find(shapes, HitZone::head, &HitShape::zone);
    if (head == shapes.end()) return {};
    const double height = head->center.y;
    for (const auto& triangle : render_blocks_) {
        const Vec3 a = triangle[0], b = triangle[1], c = triangle[2];
        const auto center = (a + b + c) / 3.0;
        constexpr double cell = 32;
        constexpr double reach = 48 + cell * .71;
        const double cx = (std::floor(center.x / cell) + .5) * cell;
        const double cz = (std::floor(center.z / cell) + .5) * cell;
        if (std::hypot(cx - feet[0], cz - feet[2]) > reach) continue;
        const auto surface = glm::cross(b - a, c - a);
        const double length = glm::length(surface);
        if (length < 1e-6 || std::abs(surface.y) > length * .35) continue;
        const auto normal = glm::normalize(Vec3{surface.x, 0, surface.z});
        for (const auto side : {normal, -normal}) {
            const auto near_wall = center + side * .25;
            const Vec3 origin{near_wall.x, std::max(near_wall.y, feet[1] + height), near_wall.z};
            const double drop = collision_.floor_distance(origin, 6.0, movement_.capsule().walkableNormal);
            if (drop >= 6.0) continue;
            if (const auto line = slice_head_wall(triangle, origin.y - drop, height, side))
                lines->push_back(*line);
        }
    }
    head_wall_lines_ = std::move(lines);
    return head_wall_lines_;
}

ScoreboardHud DrillSession::scoreboard_hud(
    std::string_view player_name, int agent_color, std::string_view drill_name) const
{
    const auto& r = result();
    const auto& df = drill_file();
    DrillScoreboardInput in;
    in.player_name = player_name.empty() ? std::string("Player") : std::string(player_name);
    in.agent = scoreboard_agent_name(round_.abilities().agent, "jett");
    in.agent_color = agent_color;
    const auto& wid = active_weapon();
    in.weapon = wid.empty() ? std::string("-") : combat_display_name(wid);
    if (const auto armor = round_.armor()) in.armor = static_cast<int>(std::ceil(*armor));
    in.drill_name = !drill_name.empty() ? std::string(drill_name)
        : !df.item.name.empty() ? df.item.name
        : !df.source.empty() ? df.source
        : !df.item.shareCode.empty() ? combat_display_name(df.item.shareCode)
        : std::string("Drill");
    in.rank = r.rank.empty() ? std::string("Unranked") : combat_display_name(r.rank);
    in.map = df.doc.environment.map.value_or("Empty arena");
    in.stats = {r.kills, r.playerDied ? 1u : 0u, 0, r.hits, r.headshots};
    in.score = r.score;
    in.time = r.time;
    in.targets = r.kills;
    in.targets_total = r.targetsTotal;
    in.expired = r.expired;
    in.shots = r.shots;
    const auto active_bots = bots();
    for (std::size_t i = 0; i < active_bots.size(); ++i) {
        const auto& bot = active_bots[i];
        std::string name;
        if (!bot.spawnerId.empty()) name = combat_display_name(bot.spawnerId);
        else if (!bot.templateId.empty()) name = combat_display_name(bot.templateId);
        else name = std::format("Bot {}", i + 1);
        in.bots.push_back({std::move(name), bot.alive, std::string(display_look(bot))});
    }
    return make_drill_scoreboard(in);
}

SessionPresentation DrillSession::presentation() const
{
    const auto& gun = round_.weapon_state();
    SessionPresentation out(weapon(), gun, active_slot(),
                            std::lerp(previous_weapon_.adsLinear, gun.adsLinear, alpha()));
    if (weapon().id != active_weapon()) {
        out.viewmodel_override = weapon().id;
        out.hud.is_melee = false;
    }
    out.crosshair.hit = hit_feedback();
    out.effects = &shot_effects_;
    out.damage_indicator = shot_effects_.damage_indicator(camera(103), result().time);
    out.kills = kill_events_;
    if (!playback_) out.result.emplace(id(), result());
    if (!playback_ && death_age_) {
        out.death_age = death_age_;
        out.fade = std::clamp((*death_age_ - 1.2) / .8, 0., 1.);
        out.killer_id = killer_id_;
        out.combat_report = combat_report_;
    }
    auto& h = out.hud;
    if (practice_keys_ && !practice_keys_hidden_ && !playback_) h.practice_keys = practice_keys_;
    h.movement_feedback = movement_feedback_;
    h.movement_keys = movement_keys_;
    const auto errors = std::span(result().shootingErrors);
    for (const auto& shot : errors.last(std::min(errors.size(), ShotErrorGraph::capacity)))
        h.shot_errors.push(shot);
    const auto& r = round();
    const auto& p = r.player();
    const auto& av = r.abilities();
    const auto& as = r.ability_state();
    const auto& df = drill_file();
    h.map_id = df.doc.environment.map.value_or("");
    h.player_x = static_cast<float>(p.position.x);
    h.player_z = static_cast<float>(p.position.z);
    h.player_yaw = static_cast<float>(p.view.yaw);
    h.health = static_cast<int>(std::ceil(r.health()));
    if (const auto armor = r.armor()) {
        h.armor = static_cast<int>(std::ceil(*armor));
        h.armor_max = static_cast<float>(r.armor_max());
        h.armor_type = r.armor_max() >= 50.0 ? IngameHudData::ArmorType::heavy
                     : r.armor_max() > 0.0   ? IngameHudData::ArmorType::light
                                             : IngameHudData::ArmorType::none;
    }
    const double dur = df.doc.rules.duration;
    h.timer_seconds = dur > 0.0 ? std::max(0.0, dur - r.result().time + r.paused_seconds()) : r.result().time;
    h.waves = r.wave_state();
    h.left_score = static_cast<int>(r.result().kills);
    h.right_score = r.result().targetsTotal
        ? static_cast<int>(*r.result().targetsTotal)
        : static_cast<int>(r.result().expired);
    const auto player_portrait = portrait_for_agent(
        av.agent == av::sim::AgentId::none ? av::sim::AgentId::jett : av.agent);
    h.ally_portraits.push_back({player_portrait, !r.result().playerDied && r.health() > 0.0});
    refresh_minimap_cache();
    const int alive_bots = minimap_cache_.alive();
    const bool has_bots = !r.bots().empty();
    const bool unlimited_spawns = !r.result().targetsTotal.has_value();
    const bool any_target_remains = !r.result().complete &&
        (!r.result().targetsTotal || (r.result().kills + r.result().expired) < *r.result().targetsTotal);
    const int enemy_count = drill_enemy_portrait_count(
        alive_bots, has_bots, unlimited_spawns, any_target_remains);
    h.enemy_portraits.assign(static_cast<std::size_t>(enemy_count),
                             {HudPortraitKind::bot, true});
    auto portrait = h.enemy_portraits.begin();
    for (const auto& bot : r.bots()) {
        if (portrait == h.enemy_portraits.end()) break;
        if (!bot.alive) continue;
        if (const auto look = display_look(bot); look != "bot") portrait->agent_id = look;
        ++portrait;
    }
    h.agent = av.agent;
    h.abilities_enabled = av.enabled;
    h.hud_time_seconds = r.result().time;
    h.last_slot_change_seconds = equip_start_;
    for (const int slot : {2, 1, 0}) {
        const auto& wid = slot_weapon(slot);
        if (wid.empty()) continue;
        h.weapons.push_back({
            wid,
            combat_display_name(wid),
            {},
            slot_keys_[static_cast<std::size_t>(slot)],
            slot == active_slot(),
        });
    }
    if (av.agent == av::sim::AgentId::jett) {
        h.abilities[0] = {0, 1, false, false, false, "C"};
        h.abilities[1] = {as.updraftCharges, 1, av.enabled && as.updraftCharges > 0,
                          av.updraftActive, false, "Q"};
        h.abilities[2] = {as.tailwindCharges, 1, av.enabled && as.tailwindCharges > 0,
                          av.tailwindDashing, av.tailwindPrimed, "E"};
        h.abilities[3] = {av.blades, 5, av.enabled && av.blades > 0,
                          av.bladestormActive, false, "X"};
    } else if (av.agent == av::sim::AgentId::neon) {
        h.abilities[0] = {0, 1, false, false, false, "C"};
        h.abilities[1] = {0, 1, false, false, false, "Q"};
        h.abilities[2] = {av.neonFuelUnits ? 1 : 0, 1, av.enabled && av.neonFuelUnits != 0,
            av.highGear || av.sprinting, av.sliding, "E"};
        h.abilities[3] = {0, 1, false, false, false, "X"};
    } else if (av.agent == av::sim::AgentId::chamber) {
        h.abilities[0] = {0, 1, false, false, false, "C"};
        h.abilities[1] = {as.headhunterAmmo, 8, av.enabled && as.headhunterAmmo > 0,
                          av.chamberWeapon == "headhunter", false, "Q"};
        h.abilities[2] = {0, 1, false, false, false, "E"};
        h.abilities[3] = {as.tourdeforceAmmo, 5, av.enabled && as.tourdeforceAmmo > 0,
                          av.chamberWeapon == "tourdeforce", false, "X"};
    } else if (av.agent == av::sim::AgentId::reyna) {
        // port: app/site/local/reyna-hud.mjs (Devour Q, Dismiss E, soul orbs, overheal).
        // Empress was removed upstream, so C and X stay empty.
        const bool hasOrb = !as.reyna.orbs.empty();
        h.abilities[0] = {0, 1, false, false, false, "C"};
        h.abilities[1] = {as.reyna.charges, 2,
                          av.enabled && as.reyna.charges > 0 && hasOrb,
                          as.reyna.devourAt >= 0, false, "Q"};
        h.abilities[2] = {as.reyna.charges, 2,
                          av.enabled && as.reyna.charges > 0 && hasOrb && !av.reynaDismissing,
                          av.reynaDismissing, false, "E"};
        h.abilities[3] = {0, 1, false, false, false, "X"};
        h.soul_orbs = as.reyna.charges > 0 ? static_cast<int>(as.reyna.orbs.size()) : 0;
        if (h.soul_orbs > 0) {
            double soonest = 1e9;
            for (const auto& orb : as.reyna.orbs) {
                soonest = std::min(soonest, static_cast<double>(orb.until) * av::sim::tick_seconds
                                               - r.result().time);
            }
            h.soul_soonest_seconds = std::max(0.0, soonest);
        }
        h.overheal = static_cast<float>(av.reynaOverheal);
    } else if (av.agent == av::sim::AgentId::iso) {
        // port: app/site/local/iso-hud.mjs (Double Tap E, Focus and shield).
        // C, Q and X stay empty; Double Tap is Iso's only kit slot in the trainer.
        h.abilities[0] = {0, 1, false, false, false, "C"};
        h.abilities[1] = {0, 1, false, false, false, "Q"};
        h.abilities[2] = {as.iso.charges, 1, av.enabled && as.iso.charges > 0,
                          av.isoFocused || av.isoShield, false, "E"};
        h.abilities[3] = {0, 1, false, false, false, "X"};
        h.iso_orbs = static_cast<int>(as.iso.orbs.size());
        h.iso_shield = av.isoShield;
        if (!as.iso.orbs.empty()) {
            double soonest = 1e9;
            for (const auto& orb : as.iso.orbs) {
                soonest = std::min(soonest, static_cast<double>(orb.until) * av::sim::tick_seconds
                                               - r.result().time);
            }
            h.iso_orb_soonest_seconds = std::max(0.0, soonest);
        }
    } else if (av.agent == av::sim::AgentId::raze) {
        // port: app/site/local/raze-kit.mjs (Q Blast Pack, X Showstopper), via openVaim.
        h.abilities[0] = {0, 1, false, false, false, "C"};
        h.abilities[1] = {av.razeCharges, 2, av.enabled && (av.razeCharges > 0 || av.razeSatchelActive),
                          av.razeSatchelActive, av.razeSatchelArmed, "Q"};
        h.abilities[2] = {0, 1, false, false, false, "E"};
        h.abilities[3] = {av.razeUltUsed ? 0 : 1, 1, av.enabled && !av.razeUltUsed,
                          av.razeLauncher || av.razeUltSeconds > 0, false, "X"};
    } else if (is_hush_agent(av.agent)) {
        populate_hush_abilities(h.abilities, av);
    }
    if (h.abilities_enabled) {
        for (unsigned i = 0; i < ability_keys_.size(); ++i)
            if (!ability_keys_[i].empty()) h.abilities[i].key = ability_keys_[i];
    }
    {
        // Ability screen edges (openVaim screen-fx-v1, reyna-display.mjs and iso-display.mjs).
        auto& fx = h.screen_fx;
        const auto now_tick = static_cast<std::int64_t>(r.tick());
        const auto since = [now_tick](std::int64_t at) {
            return at < 0 ? -1.f
                          : static_cast<float>(static_cast<double>(now_tick - at) * av::sim::tick_seconds);
        };
        fx.enabled = av.enabled;
        fx.time = static_cast<float>(r.result().time);
        if (av.agent == av::sim::AgentId::jett) {
            fx.jett_phase = as.tailwindPhase;
            fx.jett_phase_seconds = std::max(0.f, since(as.tailwindSince));
            fx.jett_dir_x = static_cast<float>(as.tailwindDirX);
            fx.jett_dir_z = static_cast<float>(as.tailwindDirZ);
            fx.jett_yaw = static_cast<float>(r.player().view.yaw);
        } else if (av.agent == av::sim::AgentId::reyna) {
            if (av.reynaDismissing && as.reyna.dismissAt >= 0) {
                fx.reyna_dismiss = std::min(1.f, std::max(0.f, since(as.reyna.dismissAt)) / .08f) *
                                   std::min(1.f, static_cast<float>(av.reynaDismissSeconds) / .15f);
            }
            if (as.reyna.healUntil > now_tick) {
                fx.reyna_devour = std::clamp(
                    static_cast<float>(static_cast<double>(as.reyna.healUntil - now_tick) *
                                       av::sim::tick_seconds) / .2f, 0.f, 1.f);
            }
        } else if (av.agent == av::sim::AgentId::iso) {
            fx.iso_shield = av.isoShield ? 1.f : 0.f;
            if (const float t = since(as.iso.shieldAt); t >= 0.f && t < .45f) {
                fx.iso_form = (1.f - t / .45f) * (1.f - t / .45f);
            }
            if (const float t = since(as.iso.breakAt); t >= 0.f && t < .35f) {
                fx.iso_break = (1.f - t / .35f) * (1.f - t / .35f);
            }
        }
    }
    const bool show_minimap_order = route_session_ && route_session_->ready() &&
        angle_aids_.kill_order && !result().complete && !result().playerDied;
    write_minimap_markers(h.markers, show_minimap_order);
    write_minimap_pulses(h.pulses);
    // Kill Contract countdown and Counter Raze hold dot.
    const auto special = round_.special();
    if (special.isoDuel || special.razeIntercept) {
        h.special = special;
    }
    if (special.razeIntercept) {
        const auto cam = camera(103);
        const Vec3 eye{cam.eye[0], cam.eye[1], cam.eye[2]};
        const auto raw = av::map_forward(cam.yaw, cam.pitch);
        const Vec3 forward{raw[0], raw[1], raw[2]};
        const Vec3 right{std::cos(cam.yaw), 0, -std::sin(cam.yaw)};
        const Vec3 up = glm::cross(right, forward);
        const Vec3 delta = special.holdPoint - eye;
        const double depth = glm::dot(delta, forward);
        const double tan_y = std::tan(cam.fov_16_9 * radians / 2) * 9 / 16;
        if (depth > 0.05 && tan_y > 1e-4) {
            h.hold_offset = {static_cast<float>(glm::dot(delta, right) / (depth * tan_y)),
                             static_cast<float>(glm::dot(delta, up) / (depth * tan_y))};
            h.hold_radius = static_cast<float>(
                std::tan(special.holdDeg * radians) / tan_y);
        }
    }
    return out;
}

av::InputSample DrillSession::scripted_input(const PlayerSettings& player,
                                             const Settings& settings)
{
    av::InputSample sample;
    const auto edge = [&](const char* action, bool down, bool& previous) {
        if (down != previous) {
            sample.edges.push_back({player.binds.at(action).at(0).get<unsigned>(), down, 0});
            previous = down;
        }
    };
    if (std::getenv("AIMVAL_TEST_HITROLL")) return sample;
    // Capture aid: AIMVAL_TEST_SPRAY=ads or hip holds the aim where it is and fires one spray of
    // spray_shots shots (docs/PARITY_SPECS_2026-12-09.md, ADS spray).
    if (const char* spray = std::getenv("AIMVAL_TEST_SPRAY"); spray && *spray) {
        edge("ads", std::string_view(spray) == "ads" && result().time > .3, script_ads_);
        edge("fire", result().time > 1.6 && result().shots < spray_shots, script_fire_);
        return sample;
    }
    const auto eye = round_.pose().eye;
    std::optional<Vec3> target;
    auto closest = std::numeric_limits<double>::infinity();
    for (const auto& bot : bots()) {
        if (!bot.alive || !bot.visible) {
            continue;
        }
        DrillBodies::Shapes buffer;
        const auto shapes = bodies_.place(*bot.body, av::sim::bot_pose(bot), buffer);
        for (const auto& shape : shapes) {
            if (shape.zone != HitZone::head) {
                continue;
            }
            const auto delta = shape.center - eye;
            const auto distance = glm::length(delta);
            if (distance >= closest || distance <= 0) {
                continue;
            }
            const auto crossings = projectiles_.crossings(eye, delta / distance, distance);
            if (std::ranges::none_of(crossings, [](const auto& hit) {
                    return hit.surface != ShotSurface::ignored && hit.surface != ShotSurface::free;
                })) {
                closest = distance;
                target = delta;
            }
        }
    }
    const auto& gun = round_.weapon_state();
    if (target) {
        if (!script_target_since_) {
            script_target_since_ = result().time;
        }
        const double scale = settings.yaw_per_count * player.sensitivity * radians;
        const double yaw = std::atan2(-target->x, -target->z) - gun.shotRecoil.yaw;
        const double pitch = std::atan2(target->y, std::hypot(target->x, target->z)) -
                             gun.shotRecoil.pitch;
        sample.dx = std::llround(std::remainder(view_.yaw * radians - yaw,
                                               2 * std::numbers::pi) / scale);
        sample.dy = std::llround((view_.pitch * radians - pitch) / scale);
    } else {
        script_target_since_.reset();
    }
    const bool walk = result().time < .23 || (!target && result().hits == 0);
    edge("moveForward", walk, script_walk_);
    const auto velocity = round_.player().velocity;
    const bool ready = gun.tick - gun.lastFireTick > av::sim::tick_rate / 4;
    const bool framed = script_target_since_ && result().time - *script_target_since_ > .35;
    edge("fire", framed && !walk && !script_fire_ && ready && result().time > 1.1 &&
         std::hypot(velocity.x, velocity.z) < .5, script_fire_);
    return sample;
}

void preload_drill_map(const fs::path& root, std::string_view map, const std::string& movement_ruleset)
{
    const auto path = map_collision_path(root, std::string(map));
    if (path.empty()) return;
    const auto movement = av::sim::MovementRules::load_ruleset(root / "data/rulesets", movement_ruleset);
    (void)av::sim::load_drill_map_worlds(path, {}, {}, movement.capsule().walkableNormal,
                                      av::map_rope_sidecar(root, path));
}

DrillResult save_drill_result(std::string_view id, const av::sim::DrillResult& result,
                              const fs::path& history_dir, bool timed)
{
    DrillResult summary{result.time, result.score, result.hit_rate()};
    summary.kills = result.kills;
    summary.shots = result.shots;
    summary.hits = result.hits;
    summary.headshots = result.headshots;
    summary.end_reason = result.endReason;
    for (std::size_t i = 0; i < rank_ids.size(); ++i) {
        if (rank_ids[i] == result.rank) {
            summary.rank = static_cast<int>(i);
            break;
        }
    }
    DrillHistory history(history_dir);
    fs::path profile_dir = history_dir;
    if (profile_dir.empty()) {
        if (const auto* base = _wgetenv(L"APPDATA"); base && *base) {
            profile_dir = fs::path(base) / "AimVal";
        }
    }
    const auto hours_file = profile_dir.empty() ? fs::path{} : profile_dir / "hours-played.json";
    HoursPlayed hours = hours_file.empty() ? HoursPlayed{} : load_or_seed_hours_played(hours_file, &history);
    if (result.complete) {
        history.append(id, result);
        const auto recent = history.drill_runs(id, 1);
        if (!recent.empty()) summary.saved_run = recent.front();
        if (!hours_file.empty()) {
            const auto run_id = recent.empty() ? std::int64_t{0} : recent.front().id;
            std::string day;
            if (!recent.empty() && recent.front().playedAt.size() >= 10) {
                day = recent.front().playedAt.substr(0, 10);
            }
            add_round_hours(hours, id, result.time, day, result.complete, run_id);
            save_hours_played(hours_file, hours);
        }
    }
    summary.timed_records = timed;
    const auto records = history.rank_bests(id, timed);
    for (std::size_t i = 0; i < rank_ids.size(); ++i) {
        if (const auto it = records.find(rank_ids[i]); it != records.end()) {
            summary.best_scores[i] = it->second;
        }
    }
    return summary;
}

}
