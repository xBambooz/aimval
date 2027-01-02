#include "drill_runtime.hpp"
#include "drill_preaim.hpp"
#include "weapon_model.hpp"

#include <av/sim/drill_shuffle.hpp>

#include <algorithm>
#include <numbers>
#include <stdexcept>
#include <av/core/json.hpp>
#include <glm/geometric.hpp>

namespace av::sim {
namespace {

using namespace drill_detail;
using nlohmann::json;

Settings settings(const json& drill, const json& movement)
{
    const auto& combat = drill.at("combat");
    const auto& bots = drill.at("bots");
    const auto& base = movement.at("base");
    const auto& jump = movement.at("jump");
    const auto& capsule = movement.at("capsule");
    const auto& eye = movement.at("eye");
    const auto& smoke = drill.at("copycatSmoke");
    const double halfJump = jump.at("duration").get<double>() / 2;
    return {
        combat.at("playerHealth"), combat.at("botHealth"), combat.at("regenDelay"),
        combat.at("regenRate"), eye.at("stand"), eye.at("crouch"),
        combat.at("minTargetDistance"), combat.at("headOrLegChance"), capsule.at("radius"),
        capsule.at("halfHeight"), base.at("accel"), base.at("friction"), base.at("frictionMin"),
        base.at("braking"), base.at("maxSpeed"), movement.at("aboveMaxDecay"),
        2 * jump.at("height").get<double>() / (halfJump * halfJump), bots.at("jumpGravity"),
        bots.at("spawnGroundUp"), bots.at("spawnGroundDown"), bots.at("groundFollow"),
        bots.at("stopEpsilon"), bots.at("movingThreshold"), bots.at("turnJump"),
        bots.at("turnEpsilon"), bots.at("engagedTurnRate"), bots.at("idleTurnRate"),
        bots.at("engagedTurnEase"), bots.at("idleTurnEase"), combat.at("resumeRunRatio"),
        combat.at("strafeFireRatio"), combat.at("rankRange"), combat.at("sightGraceTicks"),
        range(combat.at("fireInterval")), range(combat.at("resumeDelay")),
        movement.at("crouch").at("transitionSeconds"),
        movement.at("modes").at("crouch").at("maxSpeed"),
        smoke.at("radius"), smoke.at("expansion"), smoke.at("life"), smoke.at("fade"),
        smoke.at("growCurve"), smoke.at("fadeCurve"), bots.at("tagFarMeters"), bots.at("tag"),
        FlashRules::load(drill)
    };
}

// port: app/site/next/js/OkAdunfX.js (beautified 12893-12905) @f74986c
// A Studio drill may list extra starts. The round seed picks one and the scene keeps only it.
void pick_player_spawn(SceneDoc& doc, std::uint32_t seed)
{
    if (doc.playerSpawns.empty()) {
        return;
    }
    std::vector<PlayerSpawn> starts{doc.playerSpawn};
    starts.insert(starts.end(), doc.playerSpawns.begin(), doc.playerSpawns.end());
    std::uint32_t hash = seed ^ 2654435769u;
    hash = (hash ^ (hash >> 16)) * 73244475u;
    hash = (hash ^ (hash >> 16)) * 73244475u;
    hash ^= hash >> 16;
    doc.playerSpawn = starts[hash % starts.size()];
    doc.playerSpawns.clear();
}

// port: app/site/next/js/BPUvDycd.js (beautified 8-42) @f74986c
int moment_stars(const std::optional<double>& parSeconds, const DrillResult& result)
{
    const auto round2 = [](double value) { return std::round(value * 100) / 100; };
    if (result.endReason != "cleared") {
        return 0;
    }
    const double seconds = round2(std::max(0.0, result.time));
    const bool allDowned = result.targetsTotal && result.kills >= *result.targetsTotal;
    const bool unhurt = result.damageTaken <= 0;
    if (!parSeconds || *parSeconds <= 0) {
        return allDowned ? (unhurt ? 3 : 2) : 1;
    }
    const double par = round2(*parSeconds);
    if (seconds > round2(par * 1.5)) {
        return 1;
    }
    return seconds <= par && unhurt && allDowned ? 3 : 2;
}

Vec3 direction(ViewAngles view)
{
    const double cosine = std::cos(view.pitch);
    return {-std::sin(view.yaw) * cosine, std::sin(view.pitch), -std::cos(view.yaw) * cosine};
}

}

// A lethal enemy shot held back by lethal grace, applied a moment later.
struct HeldShot {
    std::uint32_t botId = 0;
    std::uint64_t bornTick = 0;
    std::int64_t tick = 0;
    DrillEnemyShot shot;
    std::int8_t tagType = 0;
};

// port: app/site/next/js/CnrSARj_.js:12-14 @91eb5be
struct WaveState {
    json config, plans = json::array();
    Random rng;
    int index = -1, started = 0;
    bool live = false, over = false;
    double nextAt = 0, startAt = 0;
    std::vector<int> bag;
    struct Entry {
        std::string id;
        double at = 0;
        int left = 1;
        bool armed = false, pending = true, came = false;
    };
    std::vector<Entry> entries;
};

struct ReplayAimGate {
    enum class Phase { aiming, delay, lead, released };
    Vec3 point{};
    double cone = 1.5, dwell = 0.2, lead = 0;
    bool requireHold = false, repeat = false;
    SceneRange delay{};
    Random random;
    Phase phase = Phase::aiming;
    double inside = 0, outside = 0, remaining = 0, rolledDelay = 0;
    bool sawTarget = false;
    std::int64_t pausedTicks = 0;

    void restart()
    {
        phase = Phase::aiming;
        sawTarget = false;
        inside = outside = 0;
        rolledDelay = delay.min == delay.max ? delay.min : random.range(delay);
    }

    bool step(Vec3 eye, ViewAngles view, std::span<const Bot> actors)
    {
        if (phase == Phase::released) {
            if (!repeat) return false;
            const bool alive = std::ranges::any_of(actors, [](const Bot& bot) {
                return bot.view.alive && !bot.relocate;
            });
            if (alive) sawTarget = true;
            if (alive || !sawTarget) return false;
            restart();
        }
        ++pausedTicks;
        if (phase == Phase::lead) {
            remaining -= tick_seconds;
            if (remaining <= 1e-9) phase = Phase::released;
            return phase != Phase::released;
        }
        const auto delta = point - eye;
        const double yaw = std::remainder(std::atan2(-delta.x, -delta.z) - view.yaw, 2 * std::numbers::pi);
        const double pitch = std::atan2(delta.y, std::hypot(delta.x, delta.z)) - view.pitch;
        const bool aligned = std::hypot(yaw, pitch) <= cone * std::numbers::pi / 180.0;
        inside = aligned ? inside + tick_seconds : 0;
        outside = aligned ? 0 : outside + tick_seconds;
        if (phase == Phase::aiming) {
            if (inside < dwell) return true;
            phase = Phase::delay;
            remaining = rolledDelay;
        } else if (requireHold && outside > 0.15) {
            restart();
            return true;
        } else {
            remaining -= tick_seconds;
        }
        if (remaining > 1e-9) return true;
        phase = lead > 0 ? Phase::lead : Phase::released;
        remaining = lead;
        return phase != Phase::released;
    }
};

struct DrillRound::State {
    const DrillBodies& bodies;
    std::optional<MovementRules> replayMovement;
    bool legacyAdsMovement = false;
    const MovementRules& movement;
    const WeaponRules& weapons;
    const CollisionWorld& collision;
    const ProjectileWorld& projectiles;
    const ProjectileWorld& botGround;
    DrillFile drill;
    Settings tuning;
    json rules;
    AbilityRules abilityRules;
    IsoDuelConfig isoDuelConfig;
    RazeConfig razeConfig;
    WeaponDefinition practiceAbilityWeapon;
    const WeaponDefinition* weapon;
    WeaponState gun;
    const WeaponDefinition* baseWeapon;
    WeaponState baseGun;
    AbilityState ability;
    AbilityView abilityView;
    std::vector<AbilityBotTarget> abilityBots;
    std::vector<HushBlast> hushBlasts;
    std::vector<AbilityEvent> abilityEvents;
    std::vector<AbilityEvent> pendingAbilityEvents;
    std::string abilityWeaponId;
    bool abilityWeaponActive = false;
    ShotRandom random;
    PlayerState player;
    DrillResult result;
    std::vector<Spawner> spawners;
    std::vector<Dispatcher> dispatchers;
    std::optional<WaveState> waves;
    // Fixed-tick scratch; populated only for active wave bookkeeping.
    std::vector<std::string> armedWaveScratch;
    std::vector<int> emittedWaveScratch;
    std::optional<ReplayAimGate> replayAimGate;
    std::vector<Bot> actors;
    struct WaitingRange {
        SceneActor target{.id = "target", .name = "Target", .health = 100., .armor = 0.};
        Random random;
        Vec3 origin{};
        Vec3 benchEye{};
        double yaw{};
        std::int64_t resetAt{};
        int scoreboardScore{};
    };
    std::optional<WaitingRange> waitingRange;
    std::vector<MovementBlocker> blockers;
    std::vector<DrillBot> views;
    std::vector<DrillSpawn> spawns;
    std::vector<DrillEnemyShot> enemyShots;
    std::vector<HeldShot> heldShots;
    std::vector<DrillHit> hits;
    std::vector<DrillFlash> flashes;
    std::vector<DrillFlashThrow> flashThrows;
    DrillBlind blind;
    bool nearsight = false; // agent-flash-v1
    ResolvedShot resolved;
    std::unique_ptr<preaim::Tracker> preaimTracker;
    DrillBodies::Shapes preaimShapes{};
    std::vector<DrillBodies::Shapes> shapes;
    std::vector<ShotTarget> targets;
    std::vector<DrillBot> replayTargetPoses;
    std::int64_t tick = 0, lastKill = -1, lastHurt = -1;
    bool timerPaused = false;
    double pausedSeconds = 0;
    std::uint32_t equipCount = 0;
    std::uint32_t lastId = 0;
    std::size_t misses = 0, expired = 0;
    double killScore = 0, reactionScore = 0, coverage = 0;
    double health, armor, armorMax, armorAbsorb, armorPool, armorReserve;
    bool tracking, trackingZones, trackPct, botSmokes;
    std::vector<PropSmoke> propSmokes;
    std::size_t sceneSmokeCount = 0;
    std::array<double, 3> killPoints;
    double reactionBonus, quickReaction, slowReaction, trackingPoints, trackingBody;
    double expiredPenalty;
    
    // port: app/site/next/js/CnrSARj_.js (beautified 10038-10220) @f74986c
    MoveDodgeState moveDodgeState;
    MoveDodgeRules moveDodgeRules;
    bool dashDodge = true;
    bool neonSlideAccuracy = true;
    MirrorHistory mirrorHistory;
    HunterSharedState hunterState;

    State(DrillFile file, const std::filesystem::path& drillRules,
          const DrillBodies& bodyRules, const MovementRules& movementRules,
          const WeaponRules& weaponRules, const CollisionWorld& pawn,
          const ProjectileWorld& bullets, const DrillOptions& options)
        : bodies(bodyRules),
          replayMovement(options.replayRules >= 2 ? std::optional{movementRules.openvaim_rules2()} : std::nullopt),
          movement(replayMovement ? *replayMovement : movementRules), weapons(weaponRules), collision(pawn),
          projectiles(bullets), botGround(options.botGround ? *options.botGround : bullets),
          drill(std::move(file)),
          rules(DrillBodies::load_round_rules(drillRules)),
          abilityRules(AbilityRules::load(
              av::read_json(drillRules.parent_path() / "upstream.json"))),
          weapon(&weapons.weapon(drill.doc.rules.weapon)),
          gun(equip_weapon(*weapon)), baseWeapon(weapon), baseGun(gun), random(seed(options))
    {
        tuning = settings(rules, movementRules.document());
        if (replayMovement) {
            const auto& eye = replayMovement->document().at("eye");
            tuning.eyeStand = eye.at("stand");
            tuning.eyeCrouch = eye.at("crouch");
        }
        drill_detail::parse_special_rules(drill.doc, isoDuelConfig, razeConfig);
        drill_detail::ensure_special_actors(drill.doc, isoDuelConfig, razeConfig);
        const auto scene = drill.doc.rules;
        const auto chosen = scene.agent ? agent_from_string(*scene.agent)
            : options.agent.value_or(AgentId::jett);
        ability.agent = chosen == AgentId::none ? AgentId::jett : chosen;
        // Without Hush rules in the ruleset, a Hush round plays as Jett instead of failing.
        if (ability.agent == AgentId::hush && !abilityRules.hush.available) ability.agent = AgentId::jett;
        // port: app/site/local/jett-kit.mjs, neon-kit.mjs, chamber-kit.mjs @f74986c
        // Jett and Neon need a movable, non-melee round or their own scene rules. Chamber
        // needs any non-melee weapon; upstream does not require a movable round for it.
        const bool melee = scene.weapon == "melee";
        const auto agentKey = agent_name(ability.agent);
        const bool sceneOptIn = !melee && scene.playerMovable
            || scene.extras.contains(agentKey) && !scene.extras.at(agentKey).is_null();
        const bool kitEnabled = ability.agent == AgentId::chamber ? !melee : sceneOptIn;
        ability.enabled = abilityRules.enabled && scene.abilities.value_or(true) && kitEnabled;
        const bool unlimitedNeon = options.neonUnlimited.value_or(
            abilityRules.neon.unlimited && !scene.limitedAmmo.value_or(false));
        ability.neonFuel = NeonFuel(unlimitedNeon ? NeonFuel::Mode::unlimitedPractice : NeonFuel::Mode::finite);
        ability.tailwindCharges = abilityRules.jett.tailwind.maxCharges;
        ability.updraftCharges = abilityRules.jett.updraft.maxCharges;
        ability.blades = abilityRules.jett.bladestormKnives;
        ability.cloudburst.charges = abilityRules.jett.cloudburst.maxCharges;
        ability.headhunterAmmo = weapons.weapon(
            abilityRules.chamber.headhunterWeapon).magazineSize;
        ability.tourdeforceAmmo = weapons.weapon(
            abilityRules.chamber.tourdeforceWeapon).magazineSize;
        ability.reyna.charges = abilityRules.reyna.devourCharges;
        ability.raze.charges = abilityRules.raze.charges;
        ability.raze.limited = scene.limitedAmmo.value_or(false);
        hush_refill(ability);
        apply_rank(drill, rules, options, result);
        // port: app/drill-shuffle.js (v1.5.0) Creator-to-lobby scene shuffle @f74986c
        const std::string* share = drill.item.shareCode.empty() ? nullptr : &drill.item.shareCode;
        Random shuffleRng{seed(options)};
        drill_detail::apply_scene_shuffle(drill.doc, shuffleRng, share);
        pick_player_spawn(drill.doc, seed(options));
        const Random round{seed(options)};
        spawners = make_spawners(drill.doc, round);
        dispatchers = make_dispatchers(drill.doc, round);
        if (const auto dot = scene.extras.find("holdDot");
            replayMovement && dot != scene.extras.end() && dot->is_object() &&
            dot->contains("x") && dot->at("x").is_number() &&
            dot->contains("y") && dot->at("y").is_number() &&
            dot->contains("z") && dot->at("z").is_number()) {
            const auto bounded = [&](const char* key, double fallback, double min, double max) {
                const auto field = dot->find(key);
                return field != dot->end() && field->is_number()
                    ? std::clamp(field->get<double>(), min, max) : fallback;
            };
            const auto enabled = [&](const char* key) {
                const auto field = dot->find(key);
                return field != dot->end() && field->is_boolean() && field->get<bool>();
            };
            auto& gate = replayAimGate.emplace();
            gate.point = {dot->at("x").get<double>(), dot->at("y").get<double>(), dot->at("z").get<double>()};
            gate.cone = bounded("deg", 1.5, 0.3, 10.0);
            gate.dwell = bounded("ready", 0.2, 0.0, 5.0);
            gate.lead = bounded("lead", 0.0, 0.0, 3.0);
            gate.requireHold = enabled("keep");
            gate.repeat = enabled("every");
            if (const auto wait = dot->find("wait"); wait != dot->end() && wait->is_array()
                && wait->size() >= 2 && wait->at(0).is_number() && wait->at(1).is_number()) {
                gate.delay.min = std::clamp(wait->at(0).get<double>(), 0.0, 10.0);
                gate.delay.max = std::clamp(wait->at(1).get<double>(), gate.delay.min, 10.0);
            }
            gate.random = round.fork(0x48444F54u);
            gate.restart();
        }
        if (const auto it = drill.doc.extras.find("waves"); it != drill.doc.extras.end()
            && it->is_object() && it->contains("plans") && (*it)["plans"].is_array()) {
            waves.emplace();
            waves->config = *it;
            waves->rng = round.fork(57005);
            waves->nextAt = std::max(0.0, it->value("first", 0.0));
            for (const auto& plan : (*it)["plans"]) {
                if (plan.is_object() && plan.contains("bots") && plan["bots"].is_array()
                    && !plan["bots"].empty()) waves->plans.push_back(plan);
            }
            waves->over = waves->plans.empty();
        }
        result.targetsTotal = targets_total(drill.doc, dispatchers);
        propSmokes = make_prop_smokes(drill.doc, rules);
        sceneSmokeCount = propSmokes.size();
        botSmokes = !propSmokes.empty()
            || std::ranges::any_of(drill.doc.actors, [](const SceneActor& actor) {
            return std::ranges::any_of(actor.behaviors, [](const Behavior& entry) {
                const auto* replay = entry.as<ReplayBehavior>();
                return replay && !replay->smokes.empty();
            });
        });
        reset_player();
        player.view.yaw = drill.doc.playerSpawn.yaw;
        if (options.waitingRange) {
            auto& range = waitingRange.emplace();
            range.random = round.fork(0x52414e47u);
            range.origin = point(options.waitingRange->position);
            range.yaw = options.waitingRange->yaw;
            range.benchEye = movement.interpolate(player, player, 1).eye;
            range.resetAt = 60 * tick_rate;
        }
        const auto& score = rules.at("scoring");
        tracking = drill.doc.rules.scoring == "tracking";
        trackingZones = drill.doc.rules.extras.value("trackingZones", false);
        trackPct = tracking && drill.doc.rules.extras.value("trackPct", false);
        result.trackingZones = trackingZones;
        result.trackPct = trackPct;
        killPoints = score.at("killPoints");
        reactionBonus = score.at("reactionBonus");
        quickReaction = score.at("quickReaction");
        slowReaction = score.at("slowReaction");
        trackingPoints = score.at("trackingPoints");
        trackingBody = score.at("trackingBody");
        expiredPenalty = std::max(0.0, drill.doc.rules.extras.value("expiredPenalty", 0.0));
        
        // port: app/site/next/js/CnrSARj_.js (beautified 10038-10220) @f74986c
        moveDodgeRules = move_dodge_rules(drill.doc.rules.extras);
        dashDodge = options.replayRules == 0 || options.replayRules >= 3;
        neonSlideAccuracy = options.replayRules == 0;
        const auto kind = drill.doc.rules.extras.value("startArmor", std::string("heavy"));
        const std::array<double, 3> armorSettings = kind == "none" ? std::array<double, 3>{}
            : rules.at("combat").at("armor").at(kind).get<std::array<double, 3>>();
        armor = armorMax = armorSettings[0];
        armorAbsorb = armorSettings[1];
        armorPool = armorReserve = armorSettings[2];
        health = tuning.health;
    }

    std::uint32_t seed(const DrillOptions& options) const
    {
        return options.seed.value_or(static_cast<std::uint32_t>(drill.doc.meta.seed));
    }

    bool noGun() const
    {
        return tracking && drill.doc.rules.extras.value("trackNoFire", false);
    }

    // port: app/site/next/js/BiMsX6Xn.js (v5 initial player) @f74986c
    void reset_player()
    {
        const auto& spawn = drill.doc.playerSpawn;
        player.position = point(spawn.position);
        player.velocity = {};
        player.grounded = true;
        player.stationaryTicks = 0;
        player.jumpStartY = player.position.y;
        player.jumpHighY = player.position.y;
        player.landSlowElapsed = 0;
        player.landSlowIntensity = 0;
        player.hitTagType = -1;
        player.hitTagElapsed = 0;
        player.hitTagPostJump = false;
    }

    // port: app/site/next/js/BiMsX6Xn.js (b5 fall respawn) @f74986c
    void respawn_player()
    {
        reset_player();
        player.grounded = false;
    }

    // Ability events emitted between ticks (weapon key, slot switch) survive the next clear.
    void stage_pending_events(std::size_t before)
    {
        if (abilityEvents.size() > before) {
            pendingAbilityEvents.insert(pendingAbilityEvents.end(),
                abilityEvents.begin() + static_cast<std::ptrdiff_t>(before), abilityEvents.end());
            abilityEvents.resize(before);
        }
    }

    // port: app/site/next/js/CnrSARj_.js (Blade Storm toggle, chamber-kit-v1) @f74986c
    void save_ability_ammo()
    {
        if (!abilityWeaponActive) {
            return;
        }
        if (abilityWeaponId == abilityRules.jett.bladestormWeapon) {
            ability.blades = gun.magazine;
        } else if (abilityWeaponId == abilityRules.chamber.headhunterWeapon) {
            ability.headhunterAmmo = gun.magazine;
        } else if (abilityWeaponId == abilityRules.chamber.tourdeforceWeapon) {
            ability.tourdeforceAmmo = gun.magazine;
        }
    }

    void end_ability_weapon()
    {
        if (!abilityWeaponActive) {
            return;
        }
        save_ability_ammo();
        const auto slot = abilityWeaponId == abilityRules.jett.bladestormWeapon ? AbilitySlot::x
            : abilityWeaponId == abilityRules.chamber.headhunterWeapon ? AbilitySlot::q
                                                                       : AbilitySlot::x;
        abilityEvents.push_back({AbilityEventType::end, slot, 0, "weapon"});
        abilityWeaponActive = false;
        abilityWeaponId.clear();
        ability.bladestormActive = false;
        ability.chamberActive = false;
        weapon = baseWeapon;
        gun = baseGun;
        gun.queuedEquipFire = EquipFire::none;
        if (weapon->id == "melee") {
            // port: app/site/next/js/OkAdunfX.js:852,948 (Ur clears melee events, reset to katana) @91eb5be
            gun.naru = {av::melee::NaruForm::katana, -1, true};
            gun.melee = {};
        }
        gun.tick = tick;
        gun.zoomLevel = 0;
        gun.adsAmount = 0;
        gun.adsLinear = 0;
        gun.zoomMagnification = gun.zoomFrom = gun.zoomTarget = 1;
        gun.zoomFovScale = gun.zoomFovFrom = 1;
        gun.zoomAmount = 1;
        gun.zoomDuration = 0;
        gun.zoomUnlockTick = 0;
        gun.equipReadyTick = tick + static_cast<std::int64_t>(
            std::ceil(baseWeapon->equipReadySeconds * tick_rate - 1e-9));
        ++equipCount;
    }

    void begin_ability_weapon(std::string_view id, int ammo)
    {
        if (abilityWeaponActive) {
            save_ability_ammo();
            if (abilityWeaponId == id) {
                end_ability_weapon();
                return;
            }
        } else {
            baseWeapon = weapon;
            baseGun = gun;
        }
        weapon = &weapons.weapon(id);
        if (id == abilityRules.chamber.tourdeforceWeapon) {
            practiceAbilityWeapon = *weapon;
            practiceAbilityWeapon.levels = {{2.5, 5, true}, {5, 5, true}};
            weapon = &practiceAbilityWeapon;
        }
        gun = equip_weapon(*weapon);
        gun.tick = tick;
        gun.equipReadyTick = tick + static_cast<std::int64_t>(
            std::ceil(weapon->equipReadySeconds * tick_rate - 1e-9));
        gun.magazine = ammo;
        abilityWeaponActive = true;
        abilityWeaponId = id;
        ability.bladestormActive = id == abilityRules.jett.bladestormWeapon;
        ability.chamberActive = !ability.bladestormActive;
        abilityEvents.push_back({AbilityEventType::swap,
            ability.bladestormActive ? AbilitySlot::x
                : id == abilityRules.chamber.headhunterWeapon ? AbilitySlot::q : AbilitySlot::x,
            0, "equip"});
        ++equipCount;
    }

    void apply_ability_weapon(AbilityWeaponRequest request)
    {
        switch (request) {
        case AbilityWeaponRequest::bladeStorm:
            if (!abilityRules.jett.bladestorm) {
                return;
            }
            if (!ability.bladestormActive && ability.blades <= 0) {
                return;
            }
            begin_ability_weapon(abilityRules.jett.bladestormWeapon, ability.blades);
            break;
        case AbilityWeaponRequest::chamberHeadhunter:
            if (!abilityRules.chamber.headhunter) {
                return;
            }
            begin_ability_weapon(abilityRules.chamber.headhunterWeapon,
                                 ability.headhunterAmmo);
            break;
        case AbilityWeaponRequest::chamberTourdeForce:
            if (!abilityRules.chamber.tourdeforce) {
                return;
            }
            begin_ability_weapon(abilityRules.chamber.tourdeforceWeapon,
                                 ability.tourdeforceAmmo);
            break;
        default:
            break;
        }
    }

    [[nodiscard]] double floor_distance() const
    {
        // port: app/site/next/js/CnrSARj_.js (wD pawn ray) and jett-kit.mjs @f74986c
        const auto& glide = abilityRules.jett.glide;
        const double reach = glide.floorRayMeters;
        const double hit = collision.floor_distance(
            player.position + Vec3{0, glide.floorRayOffset, 0}, reach,
            glide.floorRayMinNormal, movement.capsule().flatFoot);
        return hit < reach ? std::max(0.0, hit - glide.floorRayOffset)
                           : std::numeric_limits<double>::infinity();
    }

    // port: app/site/local/weapon-loadout.mjs (select) @f74986c
    // port: app/site/next/js/CnrSARj_.js (switch request and equipTick) @f74986c
    void equip(std::string_view id, WeaponState state, double readySeconds)
    {
        const auto before = abilityEvents.size();
        // A slot switch while an ability weapon is out returns the held gun and then
        // applies the requested slot, so the player's choice wins over the restore.
        if (abilityWeaponActive) {
            end_ability_weapon();
        }
        weapon = &weapons.weapon(id);
        state.tick = tick;
        state.zoomLevel = 0;
        state.adsAmount = 0;
        state.adsLinear = 0;
        state.zoomMagnification = state.zoomFrom = state.zoomTarget = 1;
        state.zoomFovScale = state.zoomFovFrom = 1;
        state.zoomAmount = 1;
        state.zoomDuration = 0;
        state.zoomUnlockTick = 0;
        state.reloadEndTick = 0;
        state.burstRemaining = 0;
        state.firedThisPress = false;
        state.queuedEquipFire = EquipFire::none;
        if (weapon->id == "melee") state.viewmodel_burst = {};
        state.equipReadyTick = tick + std::max<std::int64_t>(0,
            std::llround(readySeconds * tick_rate));
        if (weapon->id == "melee") {
            // port: app/site/next/js/OkAdunfX.js:852,948 (Ur clears melee events, reset to katana) @91eb5be
            state.naru = {av::melee::NaruForm::katana, -1, true};
            state.melee = {};
        } else {
            state.naru.was_melee = false;
        }
        gun = state;
        ++equipCount;
        stage_pending_events(before);
    }

    void cancel_ability_weapon()
    {
        const auto before = abilityEvents.size();
        end_ability_weapon();
        stage_pending_events(before);
    }

    void make_targets()
    {
        shapes.resize(actors.size());
        targets.clear();
        for (std::size_t i = 0; i < actors.size(); ++i) {
            const auto& bot = actors[i].view;
            if (!bot.visible || !bot.alive) {
                continue;
            }
            const auto presented = std::ranges::find_if(replayTargetPoses, [&](const DrillBot& pose) {
                return pose.id == bot.id && pose.bornTick == bot.bornTick;
            });
            const auto& target = presented == replayTargetPoses.end() ? bot : *presented;
            const auto boxes = bodies.place(*target.body, bot_pose(target), shapes[i]);
            targets.push_back({bot.id, boxes, target.body->shape == BodyShape::humanoid,
                               target.position + target.offset, target.yaw + std::numbers::pi});
        }
    }

    // port: app/site/next/js/OkAdunfX.js (beautified 421-467, 9565-9627) @f74986c
    void killed(Bot& bot)
    {
        bot.view.alive = false;
        bot.view.blindFromTick = bot.view.blindUntilTick = -1;
        bot.tagType = -1;
        bot.killedTick = tick;
        ++result.kills;
        std::optional<std::int64_t> reactionTicks;
        killScore += killPoints[std::min<std::size_t>(misses, killPoints.size() - 1)];
        const auto killMisses = static_cast<std::uint64_t>(misses);
        misses = 0;
        if (drill.doc.empty_arena()) {
            auto reaction = tick - static_cast<std::int64_t>(bot.view.bornTick);
            if (lastKill >= 0) {
                reaction = std::min(reaction, tick - lastKill);
            }
            reactionTicks = reaction;
            reactionScore += reactionBonus * std::clamp(
                (slowReaction - reaction * tick_seconds) / (slowReaction - quickReaction),
                0.0, 1.0);
        }
        result.killLog.push_back({bot.view.id, killMisses, reactionTicks});
        lastKill = tick;
    }

    // Raze Blast Pack and Showstopper damage, falling off from inner to radius over the
    // distance to each bot's capsule (openVaim port of the PR 4 drill round hurt callback).
    void apply_ability_blasts(std::span<const AbilityBlast> blasts)
    {
        if (blasts.empty() || drill.doc.rules.extras.value("targetsInvincible", false)) {
            return;
        }
        const auto& rz = abilityRules.raze;
        for (const auto& blast : blasts) {
            for (auto& bot : actors) {
                if (!bot.view.alive || !bot.view.visible) continue;
                const Vec3 feet = bot.view.position + bot.view.offset;
                const double seg = rz.capsuleHalf - rz.capsuleRadius;
                const double cy = feet.y + rz.capsuleHalf;
                const double dy = std::max(0.0, std::abs(blast.position.y - cy) - seg);
                const double d = std::max(0.0, std::hypot(blast.position.x - feet.x, dy,
                                                          blast.position.z - feet.z)
                                                   - rz.capsuleRadius);
                if (d > blast.radius) continue;
                const double u = blast.radius > blast.inner
                    ? std::clamp((d - blast.inner) / (blast.radius - blast.inner), 0.0, 1.0)
                    : 0.0;
                const double dealt = blast.maxDamage + (blast.minDamage - blast.maxDamage) * u;
                if (dealt <= 0) continue;
                if (bot.view.isoShield) {
                    bot.view.isoShield = false;
                    bot.view.isoShieldBreakTick = static_cast<std::uint64_t>(tick);
                    continue;
                }
                bot.view.health -= dealt;
                if (bot.view.health <= 0) {
                    bot.view.deathTick = tick;
                    bot.view.deathZone = HitZone::body;
                    bot.view.deathDamage = dealt;
                    bot.view.deathFrom = blast.position;
                    killed(bot);
                }
            }
        }
    }

    // port: app/site/next/js/BiMsX6Xn.js T5 and CnrSARj_.js __aimKRFlush @91eb5be
    void apply_kill_refill()
    {
        const auto& scene = drill.doc.rules;
        const bool healOnKill = scene.healOnKill.value_or(false);
        const double ha = scene.extras.value("healAmount", 0.0);
        const bool part = ha > 0.0 && ha < tuning.health;
        const bool hp = healOnKill;
        const bool sh = scene.shieldOnKill.has_value()
            ? *scene.shieldOnKill
            : (hp && !part);
        if (hp) {
            health = part ? std::min(tuning.health, std::max(0.0, health) + ha)
                          : tuning.health;
        }
        if (sh && armorMax > 0) {
            const double sa = scene.shieldAmount.value_or(0.0);
            if (sa > 0.0 && sa < armorMax) {
                armor = std::min(armorMax, std::max(0.0, armor) + sa);
            } else {
                armor = armorMax;
                if (armorReserve > 0) {
                    armorPool = armorReserve;
                }
            }
        }
    }

    void flush_kill_refills(int count)
    {
        if (count <= 0) {
            return;
        }
        const auto& scene = drill.doc.rules;
        if (!scene.healOnKill.value_or(false) && !scene.shieldOnKill.value_or(false)) {
            return;
        }
        if (scene.playerDeath == "endRound" && health <= 0) {
            return;
        }
        for (int i = 0; i < count; ++i) {
            apply_kill_refill();
        }
    }

    // port: app/site/next/js/CnrSARj_.js:12-14 @91eb5be
    void step_waves(const Frame& frame)
    {
        if (!waves || waves->over) return;
        auto& w = *waves;
        const auto size = static_cast<int>(w.plans.size());
        const auto order = w.config.value("order", std::string{});
        if (!w.live) {
            if (frame.elapsed < w.nextAt) return;
            int pick = 0;
            if (size > 1 && order == "sequence") {
                pick = (w.index + 1) % size;
            } else if (size > 1 && order == "weighted") {
                double total = 0;
                for (const auto& plan : w.plans) total += std::max(0.0, plan.value("weight", 0.0));
                if (total <= 0) pick = static_cast<int>(w.rng.index(size));
                else {
                    double value = w.rng.next() * total;
                    pick = size - 1;
                    for (int i = 0; i < size; ++i) {
                        value -= std::max(0.0, w.plans[i].value("weight", 0.0));
                        if (value < 0) { pick = i; break; }
                    }
                }
            } else if (size > 1) {
                if (w.bag.empty()) {
                    for (int i = 0; i < size; ++i) w.bag.push_back(i);
                    for (int i = size - 1; i > 0; --i)
                        std::swap(w.bag[i], w.bag[w.rng.index(i + 1)]);
                    if (w.bag.front() == w.index)
                        std::swap(w.bag.front(), w.bag[1 + w.rng.index(size - 1)]);
                }
                pick = w.bag.front();
                w.bag.erase(w.bag.begin());
            }
            w.index = pick;
            ++w.started;
            w.live = true;
            w.startAt = frame.elapsed;
            w.entries.clear();
            const auto& plan = w.plans[pick];
            for (const auto& row : plan["bots"]) {
                if (!row.is_object() || !row.contains("d") || !row["d"].is_string()) continue;
                const auto id = row["d"].get<std::string>();
                w.entries.push_back({id, std::max(0.0, row.value("at", 0.0)),
                    std::max(1, row.value("n", 1))});
                const auto d = std::ranges::find(dispatchers, id, &Dispatcher::id);
                if (d != dispatchers.end() && !d->gate.afterKill.empty()) {
                    d->gate.killSeen = frame.tick;
                    d->gate.initialized = true;
                    d->gate.killWait = row.value("free", false) || row.value("first", false)
                        ? std::optional(frame.elapsed) : std::nullopt;
                }
            }
            if (w.started > 1 && plan.value("refill", true)) {
                if (w.config.value("hp", false)) {
                    const double amount = w.config.value("hpAmount", 0.0);
                    if (amount > 0 && amount < 100) health = std::min(tuning.health, std::max(0.0, health) + amount);
                    // port: app/site/next/js/BiMsX6Xn.js T5 @91eb5be, non-kill heal
                    else { health = tuning.health; armor = armorMax; }
                }
                if (w.config.value("ammo", false) && drill.doc.rules.limitedAmmo.value_or(false)) {
                    gun.magazine = weapon->magazineSize;
                    gun.reloadEndTick = 0;
                }
            }
        }
        for (auto& entry : w.entries) {
            if (entry.pending && frame.elapsed >= w.startAt + entry.at) {
                entry.pending = false;
                entry.armed = true;
            }
        }
        const auto belongs = [&](const Bot& bot) {
            return std::ranges::any_of(w.entries, [&](const auto& e) { return e.id == bot.view.spawnerId; });
        };
        const double limit = w.config.value("limit", 0.0);
        const bool timeout = limit > 0 && frame.elapsed >= w.startAt + limit;
        if (timeout) {
            for (auto& bot : actors) if (bot.view.alive && belongs(bot)) {
                bot.view.alive = bot.view.visible = false;
                bot.expiredTick = frame.tick;
                bot.leaveAt = -1;
            }
        }
        const bool pending = std::ranges::any_of(w.entries, [](const auto& e) { return e.pending || e.armed; });
        const bool alive = std::ranges::any_of(actors, [&](const auto& bot) { return bot.view.alive && belongs(bot); });
        if (!timeout && (pending || alive)) return;
        w.live = false;
        const int count = std::max(0, w.config.value("count", 0));
        if (count && w.started >= count) { w.over = true; return; }
        double lo = 0, hi = 0;
        const auto& next = w.plans[(w.index + 1) % size];
        if (order == "sequence" && next.contains("gap") && next["gap"].is_number()) {
            lo = hi = next["gap"].get<double>();
        } else if (w.config.contains("gap") && w.config["gap"].is_array() && w.config["gap"].size() >= 2) {
            lo = w.config["gap"][0].get<double>(); hi = w.config["gap"][1].get<double>();
        } else if (w.config.contains("gap") && w.config["gap"].is_number()) {
            lo = hi = w.config["gap"].get<double>();
        }
        lo = std::max(0.0, lo); hi = std::max(lo, hi);
        w.nextAt = frame.elapsed + (hi > lo ? w.rng.range({lo, hi}) : lo);
    }

    // port: app/site/next/js/CnrSARj_.js (beautified 2653-2678) @f74986c
    // reyna-eye-shot-v1: the nearest open Reyna eye on this pellet's line takes the bullet.
    // Returns the distance it stopped at (infinity when no eye was hit).
    double reyna_eye_shot(const PelletResult& pellet)
    {
        constexpr double radius = .6, health = 60, middle = .3;
        const double now = double(tick) * tick_seconds;
        Bot::FlashThrow* best = nullptr;
        double bestT = std::numeric_limits<double>::infinity();
        for (auto& bot : actors) {
            auto& c = bot.flashThrow;
            if (!c.active || c.agent != "reyna" || c.resolved || c.brokenAt >= 0) continue;
            if (now < c.detonateAt || now >= c.endAt) continue;
            const HitShape shape{HitShapeKind::sphere, HitZone::body, c.boom, {1, 0, 0, 0}, radius};
            const auto t = ray_hit_shape(pellet.origin, pellet.direction, shape);
            if (!t || *t >= pellet.range || *t >= bestT) continue;
            if (pellet.first && pellet.first->distance < *t) continue;
            best = &c;
            bestT = *t;
        }
        if (!best) return std::numeric_limits<double>::infinity();
        if (best->eyeHp < 0) best->eyeHp = health;
        const Vec3 toCenter = best->boom - pellet.origin;
        const double along = glm::dot(toCenter, pellet.direction);
        const double miss = glm::length(toCenter - pellet.direction * along);
        best->eyeHp = miss <= middle ? 0 : best->eyeHp - weapon_damage(*weapon, HitZone::body, bestT);
        if (!(best->eyeHp > 0)) best->brokenAt = now;
        return bestT;
    }

    void player_shot(const WeaponShot& shot)
    {
        ++result.shots;
        result.shootingErrors.push_back(DrillResult::ErrorSample::from_shot(
            static_cast<std::uint64_t>(tick), shot));
        resolved = resolve_weapon_shot(projectiles, weapons, *weapon, shot, targets);
        const bool invincible = drill.doc.rules.extras.value("targetsInvincible", false);
        bool orbPopped = false;
        for (const auto& pellet : resolved.pellets) {
            const double eyeAt = reyna_eye_shot(pellet);
            const auto damage = [&](const ShotImpact& hit) {
                if (!hit.actor || !hit.zone || hit.distance > eyeAt) {
                    return;
                }
                // Ported from open-aim/app/site/next/js/index.uPZ7wDgX.js @ 91eb5be (rules.headshotOnly).
                if (drill.doc.rules.extras.value("headshotOnly", false) && *hit.zone != HitZone::head) {
                    return;
                }
                const auto bot = std::ranges::find_if(actors, [&](const Bot& item) {
                    return item.view.id == *hit.actor;
                });
                double dealt = hit.damage;
                if (shot.melee == MeleeAttack::none && bot != actors.end()
                    && bot->actor->dotBody.value_or(false)) {
                    if (shot.buckyAlternate && &pellet == &resolved.pellets.front()
                        && pellet.first && &hit == &*pellet.first && weapon->model) {
                        dealt = weapon->model->altDamage[static_cast<std::size_t>(HitZone::body)]
                            * hit.wallMultiplier;
                    } else {
                        dealt = weapon_damage(*weapon, HitZone::body, hit.distance)
                            * hit.wallMultiplier;
                    }
                }
                hits.push_back({*hit.actor, *hit.zone, dealt});
                if (bot == actors.end() || !bot->view.alive || invincible) {
                    return;
                }
                // iso-bot-shield-v1: the first hit breaks the shield, no damage.
                if (bot->view.isoShield) {
                    bot->view.isoShield = false;
                    bot->view.isoShieldBreakTick = static_cast<std::uint64_t>(tick);
                    return;
                }
                bot->view.health -= dealt;
                if (bot->view.health <= 0) {
                    hits.back().eliminated = true;
                    bot->view.deathTick = tick;
                    bot->view.deathZone = *hit.zone;
                    bot->view.deathDamage = dealt;
                    bot->view.deathFrom = shot.origin;
                    killed(*bot);
                    refill_weapon_on_kill(gun, *weapon, shot);
                } else if (shot.melee == MeleeAttack::none && bot->actor->hitSlow.value_or(false)) {
                    const int type = bullet_hit_tag_type(weapon->id, hit.wallMultiplier < 1.0,
                        hit.distance, static_cast<std::size_t>(&pellet - resolved.pellets.data()),
                        shot.buckyAlternate);
                    if (type >= 0 && tuning.tag[type][1] <= tag_scale(*bot, tuning)) {
                        bot->tagType = type;
                        bot->tagTime = 0;
                    }
                }
            };
            if (pellet.first) {
                damage(*pellet.first);
            }
            for (const auto& impact : pellet.additional) {
                damage(impact);
            }
            if (ability.enabled && ability.agent == AgentId::iso && !ability.iso.orbs.empty()) {
                // port: app/site/local/iso-kit.mjs (isoAfterTick shot ray) @c47634e6.
                // A wall the bullet hit first stops it; a hit bot does not (orbs float beside
                // bodies). The pop refreshes the shield and the full Focus duration.
                const bool hitBot = pellet.first && pellet.first->actor.has_value();
                double stop = std::numeric_limits<double>::infinity();
                if (!hitBot) {
                    if (const auto wall = projectiles.raycast_solid(
                            pellet.origin, pellet.direction, pellet.range)) {
                        stop = wall->distance;
                    } else {
                        stop = pellet.range;
                    }
                }
                orbPopped |= ability_iso_orb_hit(ability, abilityRules, tick, pellet.origin,
                                                 pellet.direction, stop, abilityEvents);
            }
        }
        if (!hits.empty()) {
            ++result.hits;
            const ShotImpact* primary = resolved.primary < resolved.pellets.size()
                && resolved.pellets[resolved.primary].first
                ? &*resolved.pellets[resolved.primary].first : nullptr;
            const auto first = primary && primary->actor ? std::ranges::find_if(
                actors, [&](const Bot& item) { return item.view.id == *primary->actor; })
                : actors.end();
            if (first != actors.end() && first->view.body->shape == BodyShape::humanoid) {
                ++result.humanoidHits;
                result.headshots += primary->zone == HitZone::head;
            }
        } else if (!targets.empty() && !orbPopped) {
            ++misses;
        }
    }

    // port: app/site/next/js/BiMsX6Xn.js (beautified 6821-6873) @f74986c
    // port: app/site/next/js/CnrSARj_.js (beautified 2713-2795) @f74986c
    // openVaim 1.5.0 post-kill-grace-v1: CnrSARj_.js __aimPKOn. A kill opens a window
    // (rules.postKillGrace seconds, default 1, false turns it off) where a shot that
    // would kill the player misses instead.
    [[nodiscard]] bool post_kill_grace() const
    {
        const auto& value = drill.doc.rules.extras.value("postKillGrace", nlohmann::json(1.0));
        if (!value.is_number() && !value.is_boolean()) return post_kill_window(1.0);
        if (value.is_boolean()) return value.get<bool>() && post_kill_window(1.0);
        return post_kill_window(value.get<double>());
    }

    [[nodiscard]] bool post_kill_window(double seconds) const
    {
        const auto window = static_cast<std::int64_t>(std::llround(seconds * 128));
        return window > 0 && lastKill >= 0 && tick >= lastKill && tick - lastKill <= window;
    }

    // port: app/site/next/js/CnrSARj_.js (reynaProtected damage gate) @c47634e6.
    // Dismiss is invulnerable: incoming damage reads zero while it is active.
    [[nodiscard]] bool dismissing() const { return ability_protected(ability, tick); }

    // port: app/site/local/iso-kit.mjs (isoAbsorb) @c47634e6.
    // Double Tap consumes its shield on one damage instance and blocks it entirely.
    double iso_absorb(double raw)
    {
        if (!(raw > 0) || !ability.enabled || ability.agent != AgentId::iso
            || !ability.iso.shield) {
            return raw;
        }
        ability.iso.shield = false;
        ability.iso.breakAt = tick;
        pendingAbilityEvents.push_back({AbilityEventType::end, AbilitySlot::e, 0,
                                        "isoShieldBreak"});
        return 0.0;
    }

    // Armor first, then health; returns the damage dealt.
    double take_damage(double raw, std::int8_t tagType = 0)
    {
        const double absorbed = std::min(armor, raw * armorAbsorb);
        const double lost = std::min(health, raw - absorbed);
        armor -= absorbed;
        health -= lost;
        if (health <= 0 && ability.agent == AgentId::iso) ability.iso.clear_active();
        if (absorbed + lost > 0) {
            lastHurt = tick;
            if (ability.agent == AgentId::reyna) {
                ability.reyna.overheal = std::max(0.0, health - 100.0);
                ability.reyna.overhealUntil =
                    tick + std::max(1, static_cast<int>(
                        std::llround(abilityRules.reyna.overhealSustainSeconds * tick_rate)));
            }
            if (health > 0) {
                apply_hit_tag(player, tagType);
            }
        }
        return absorbed + lost;
    }

    void record_enemy_shot(DrillEnemyShot shot, Bot* source = nullptr)
    {
        // Keep 3P firing and emitted shot/foley on the same tick; lethal grace
        // may postpone the event. A dead or respawned source cannot replay it.
        if (shot.weaponAction && source && source->view.alive)
            source->view.lastWeaponFireTick = tick;
        shot.healthAfter = health;
        ++result.enemyShotsFaced;
        if (shot.hit) {
            ++result.enemyShotsHit;
            result.damageTaken += shot.damage;
        }
        enemyShots.push_back(std::move(shot));
        if (health <= 0 && drill.doc.rules.playerDeath == "endRound") {
            result.playerDied = result.complete = true;
        }
    }

    // Rush mimic bots (replay copy 1) skip move-dodge and lethal grace upstream.
    static bool mimic(const Bot& bot)
    {
        return std::ranges::any_of(bot.actor->behaviors, [](const auto& behavior) {
            const auto* replay = behavior.template as<ReplayBehavior>();
            return replay && replay->extras.value("copy", 0) == 1;
        });
    }

    static DrillEnemyShot traded_miss(DrillEnemyShot shot, int traded)
    {
        shot.hit = false;
        shot.damage = 0;
        shot.traded = traded;
        return shot;
    }

    // openVaim 1.5.0 lethal-grace-v1: CnrSARj_.js hB queue. A held lethal shot lands
    // 0.15 s later unless its bot died or respawned, or post-kill grace started.
    void apply_held_shots()
    {
        const auto hold = static_cast<std::int64_t>(std::llround(0.15 * 128));
        std::vector<HeldShot> waiting;
        for (auto& held : heldShots) {
            if (held.tick > tick) continue;
            if (tick - held.tick < hold) {
                waiting.push_back(std::move(held));
                continue;
            }
            const auto bot = std::ranges::find_if(actors, [&](const Bot& b) {
                return b.view.id == held.botId;
            });
            if (bot == actors.end() || !bot->view.alive || bot->view.bornTick != held.bornTick) {
                record_enemy_shot(traded_miss(std::move(held.shot), 1));
            } else if (post_kill_grace()) {
                record_enemy_shot(traded_miss(std::move(held.shot), 2), &*bot);
            } else {
                held.shot.damage = take_damage(
                    iso_absorb(dismissing() ? 0.0 : held.shot.damage), held.tagType);
                record_enemy_shot(std::move(held.shot), &*bot);
            }
        }
        heldShots = std::move(waiting);
    }

    void apply_enemy_shots(Vec3 eye)
    {
        apply_held_shots();
        const auto lethalGrace = drill.doc.rules.extras.value("lethalGrace", nlohmann::json(true));
        const bool lethalGraceOn = !(lethalGrace.is_boolean() && !lethalGrace.get<bool>());
        for (auto& bot : actors) {
            if (!bot.pendingShot) {
                continue;
            }
            auto shot = *bot.pendingShot;
            bot.pendingShot.reset();
            if (!bot.view.alive) {
                continue;
            }
            const auto& botWeapon = weapons.weapon(bot.actor->body.weapon.value_or("vandal"));
            
            // port: app/site/next/js/CnrSARj_.js (beautified 3163-3180, 12030-12311, openVaim 1.5.0)
            // Move-dodge check before wall collision (skipped for rush mimic bots).
            if (shot.hit && moveDodgeRules.enabled && !mimic(bot)) {
                double aimErrorDeg = 2.8;
                for (const auto& behavior : bot.actor->behaviors) {
                    if (const auto* shooter = behavior.as<ShooterBehavior>()) {
                        aimErrorDeg = shooter->aimErrorDeg;
                        break;
                    }
                }
                // The shooter sets damage = hits x zone damage; recover hits to rebuild it.
                const double each = weapon_damage(botWeapon, shot.zone, shot.distance);
                const int hits = each > 0
                    ? std::max(1, static_cast<int>(std::llround(shot.damage / each))) : 1;
                const auto dodged = dashDodge && moveDodgeRules.adad && moveDodgeRules.dash
                    && ability.agent == AgentId::jett && ability.tailwindPhase == 3
                    ? aim_dash_dodge(moveDodgeState, moveDodgeRules, ability.tailwindSince, {true, shot.zone, hits})
                    : aim_move_dodge(moveDodgeState, moveDodgeRules, player.position,
                        tick, bot.view.id, {true, shot.zone, hits}, aimErrorDeg,
                        bot.view.position + bot.view.offset);
                shot.hit = dodged.hit;
                shot.zone = dodged.zone;
                shot.damage = dodged.hit
                    ? dodged.hits * weapon_damage(botWeapon, dodged.zone, shot.distance) : 0;
            }
            
            std::int8_t tagType = botWeapon.id == "melee"
                ? std::int8_t{-1}
                : bullet_hit_tag_type(botWeapon.id, false, shot.distance);
            if (shot.hit) {
                auto target = eye;
                if (shot.zone != HitZone::head) {
                    const auto& combat = rules.at("combat");
                    const double ratio = combat.at(
                        shot.zone == HitZone::body ? "bodyAimHeight" : "legAimHeight");
                    target.y = player.position.y + (eye.y - player.position.y) * ratio;
                }
                const auto origin = bot.view.position + bot.view.offset + Vec3{0, tuning.eyeStand, 0};
                const auto delta = target - origin;
                const double distance = glm::length(delta);
                if (distance > 0) {
                    const HitShape shape{HitShapeKind::sphere, shot.zone, target};
                    const ShotTarget probe{0, std::span(&shape, 1), false};
                    auto wall = hitscan(projectiles, weapons, botWeapon, origin,
                                        delta / distance, std::span(&probe, 1));
                    if (wall.first && !wall.first->actor && wall.first->distance < distance) {
                        shot.hit = false;
                        shot.damage = 0;
                    } else if (wall.first && wall.first->actor) {
                        shot.damage *= wall.first->wallMultiplier;
                        if (tagType >= 0) {
                            tagType = bullet_hit_tag_type(botWeapon.id,
                                wall.first->wallMultiplier < 1.0, wall.first->distance);
                        }
                    }
                    shot.trace = std::move(wall);
                }
            }
            if (!shot.trace) {
                shot.trace = hitscan(projectiles, weapons, botWeapon, shot.origin, shot.direction, {});
            }
            if (shot.hit) {
                shot.damage = iso_absorb(shot.damage);
            }
            if (shot.hit && shot.damage > 0 && !dismissing() && lethalGraceOn && health > 0
                && !mimic(bot)) {
                const double absorbed = std::min(armor, shot.damage * armorAbsorb);
                if (shot.damage - absorbed >= health) {
                    if (post_kill_grace()) {
                        record_enemy_shot(traded_miss(std::move(shot), 2), &bot);
                    } else {
                        heldShots.push_back({bot.view.id, bot.view.bornTick, tick,
                                             std::move(shot), tagType});
                    }
                    continue;
                }
            }
            if (shot.hit) {
                shot.damage = take_damage(dismissing() ? 0.0 : shot.damage, tagType);
            }
            record_enemy_shot(std::move(shot), &bot);
        }
        if (armorPool > 0 && lastHurt >= 0
            && (tick - lastHurt) * tick_seconds >= tuning.regenDelay) {
            const double restored = std::min({armorMax - armor, armorPool,
                                              tuning.regenRate * tick_seconds});
            armor += restored;
            armorPool -= restored;
        }
    }

    // The living bots as the ability kits see them (abilityBots).
    void collect_ability_bots()
    {
        abilityBots.clear();
        for (const auto& bot : actors) {
            if (!bot.view.alive || !bot.view.visible) continue;
            const double rawH = bot.view.body ? bot.view.body->bodyHeight.value_or(0.0) : 0.0;
            const double rawR = bot.view.body ? bot.view.body->radius.value_or(0.0) : 0.0;
            const double h = (rawH > 0.2 ? rawH : 1.8) * bot.view.scale;
            const double r = (rawR > 0.05 ? rawR : 0.42) * bot.view.scale;
            abilityBots.push_back({bot.view.id, bot.view.position + bot.view.offset, h, r});
        }
    }

    static constexpr double hush_body = 0.42; // body radius
    // hush-kit-v1: what Hush set off this tick, applied to the bots and to the player in reach and sight.
    void hush_blast(const HushBlast& blast, const Frame& frame, Vec3 eye)
    {
        const auto& r = abilityRules.hush;
        const auto ticks = [](double s) { return static_cast<std::int64_t>(std::llround(s / tick_seconds)); };
        const auto now = static_cast<std::int64_t>(tick);
        const Vec3 at = blast.position;
        if (blast.kind == HushBlastKind::flash) {
            const auto blinded = [&](Vec3 from, double yaw, double pitch) {
                const bool blocked = !projectiles.sight_clear(from, at) || smoke_blocks(from, at, frame);
                return blocked ? 0.0 : flash_blind_hush(r, from, yaw, pitch, at);
            };
            for (auto& bot : actors) {
                if (!bot.view.alive || !bot.view.visible) continue;
                const Vec3 head = bot.view.position + bot.view.offset + Vec3{0, 1.65 * bot.view.scale, 0};
                const double seconds = blinded(head, bot.view.yaw + std::numbers::pi, bot.view.pitch);
                if (seconds > 0) {
                    const auto until = now + ticks(seconds);
                    bot.hush.noFireUntil = std::max(bot.hush.noFireUntil, until);
                    if (bot.view.blindFromTick < static_cast<std::int64_t>(bot.view.bornTick) ||
                        until > bot.view.blindUntilTick) {
                        bot.view.blindFromTick = now;
                        bot.view.blindUntilTick = until;
                    }
                }
            }
            if (const double seconds = blinded(eye, player.view.yaw, player.view.pitch); seconds > 0) {
                blind = {at, frame.elapsed, frame.elapsed + seconds, seconds, "hush"};
                ability.huBlindUntil = now + ticks(seconds);
            }
            return;
        }
        const double radius = blast.kind == HushBlastKind::pull ? r.pullRadius : r.ultRadius;
        // The area is a ball: a body counts as soon as any part of it is inside.
        const auto caught = [&](Vec3 feet, double scale) {
            const Vec3 center = feet + Vec3{0, 0.98 * scale, 0};
            const Vec3 nearest{center.x, std::clamp(at.y, feet.y + hush_body * scale,
                                                    feet.y + (1.96 - hush_body) * scale), center.z};
            return glm::length(nearest - at) <= radius + hush_body * scale && projectiles.sight_clear(center, at);
        };
        for (auto& bot : actors) {
            if (!bot.view.alive || !bot.view.visible) continue;
            auto& h = bot.hush;
            if (h.born != bot.view.bornTick) {
                h = {};
                h.born = bot.view.bornTick;
            }
            const Vec3 feet = bot.view.position + bot.view.offset;
            if (!caught(feet, bot.view.scale)) continue;
            if (blast.kind == HushBlastKind::lift) {
                // Her body rises to ultLiftHeight above the floor below her, from wherever she is.
                const Vec3 center = feet + Vec3{0, 0.98 * bot.view.scale, 0};
                const auto ground = projectiles.raycast_solid(center, {0, -1, 0}, 10);
                double up = (ground ? center.y - ground->distance : feet.y) + r.ultLiftHeight - center.y;
                if (up > 0) {
                    const double half = 0.98 * bot.view.scale;
                    if (const auto roof = projectiles.raycast_solid(center, {0, 1, 0}, up + half)) {
                        up = std::max(0.0, roof->distance - half);
                    }
                }
                h.liftFrom = h.shift.y;
                h.liftHeight = h.shift.y + up;
                h.liftAt = now;
                h.liftUntil = now + ticks(r.ultLiftSeconds);
                h.fall = 0;
                h.pullUntil = -1;
                h.holdUntil = h.noFireUntil = h.liftUntil;
                ability.huLiftHitAt = now;
                continue;
            }
            h.pullTo = at;
            h.pullUntil = now + ticks(r.pullSeconds);
            h.pullDone = false;
            h.holdUntil = std::max(h.holdUntil, h.pullUntil);
            h.noFireUntil = std::max(h.noFireUntil, h.pullUntil);
        }
        if (blast.kind == HushBlastKind::pull && drill.doc.rules.playerMovable && caught(player.position, 1)) {
            ability.huPullTo = at;
            ability.huPullUntil = now + ticks(r.pullSeconds);
            ability.huPullDone = false;
        }
    }

    // Displacement at work, one tick: every caught body goes to the middle at a steady speed. It lets go in
    // the middle or against something. Only a wall right behind the body or another body it is thrown into
    // concusses: in the open nothing happens but a stumble.
    void hush_pull(bool playerIn)
    {
        const auto& r = abilityRules.hush;
        const auto now = static_cast<std::int64_t>(tick);
        const auto ticks = [](double s) { return static_cast<std::int64_t>(std::llround(s / tick_seconds)); };
        const auto let_go = [&](Bot& bot, bool concussed) {
            auto& h = bot.hush;
            h.holdUntil = h.noFireUntil = now;
            // An open pull does not replace an existing, stronger concuss.
            if (!concussed && now < h.concussUntil && h.fireScale < 1) return;
            h.concussUntil = concussed ? now + ticks(r.concussSeconds) : now + ticks(r.pullTagSeconds);
            h.fireScale = concussed ? sample_curve(r.concussRateCurve, 0) : 1;
        };
        struct Body {
            Bot* bot;
            Vec3 feet;
            double radius;
            bool done;
        };
        std::vector<Body> bodies;
        for (auto& bot : actors) {
            bot.view.hushPulled = now < bot.hush.pullUntil && !bot.hush.pullDone;
            bot.view.hushLifted = now < bot.hush.liftUntil;
            if (bot.view.alive && bot.view.visible && now == bot.hush.pullUntil && !bot.hush.pullDone) {
                bot.hush.pullDone = true;
                let_go(bot, false);
            }
            if (bot.view.alive && bot.view.visible && now < bot.hush.pullUntil) {
                bodies.push_back({&bot, bot.view.position + bot.view.offset,
                                  hush_body * bot.view.scale, bot.hush.pullDone});
            }
        }
        if (playerIn) bodies.push_back({nullptr, player.position, hush_body, ability.huPullDone});
        std::vector<std::pair<std::size_t, std::size_t>> bumps;
        std::vector<bool> freed(bodies.size()), slammed(bodies.size());
        for (std::size_t i = 0; i < bodies.size(); ++i) {
            auto& b = bodies[i];
            if (b.done) continue;
            const double pace = r.pullSpeed * tick_seconds;
            const Vec3 center = b.feet + Vec3{0, b.bot ? 0.98 * b.bot->view.scale : 0.98, 0};
            const Vec3 to = b.bot ? b.bot->hush.pullTo : ability.huPullTo;
            Vec3 way{to.x - center.x, 0, to.z - center.z};
            const double left = glm::length(way);
            way = left > 1e-6 ? way / left : Vec3{};
            bool blocked = false;
            for (std::size_t k = 0; k < bodies.size(); ++k) {
                if (k == i) continue;
                const auto& other = bodies[k];
                const double half = b.bot ? 0.98 * b.bot->view.scale : 0.98;
                const double otherHalf = other.bot ? 0.98 * other.bot->view.scale : 0.98;
                const Vec3 otherCenter = other.feet + Vec3{0, otherHalf, 0};
                if (hush_body_slam(r, center, to, b.radius, half, otherCenter, other.radius, otherHalf)
                    && projectiles.sight_clear(center, otherCenter)) {
                    bumps.push_back({i, k});
                    blocked = true;
                }
            }
            if (!b.bot) continue; // her own movement is in hush.cpp
            if (left <= r.pullCenterDistance) {
                b.done = freed[i] = true;
            } else if (!blocked) {
                double step = std::min(pace, left);
                if (const auto wall = projectiles.raycast_solid(center, way, step + b.radius)) {
                    step = std::clamp(wall->distance - b.radius, 0.0, step);
                    b.done = freed[i] = true;
                }
                b.bot->hush.shift += way * step;
                b.bot->view.offset += way * step;
                b.feet += way * step;
            }
            if (freed[i]) slammed[i] = hush_slammed(r, center, to, b.radius, 0.98 * b.bot->view.scale,
                                                    movement.capsule().walkableNormal, collision);
        }
        // Whoever hangs on a body that has arrived counts as arrived too.
        for (bool more = true; more;) {
            more = false;
            for (const auto& [a, b] : bumps) {
                if (bodies[a].done == bodies[b].done) continue;
                bodies[a].done = bodies[b].done = more = true;
            }
        }
        for (const auto& [a, b] : bumps) {
            if (bodies[a].done) slammed[a] = slammed[b] = true;
        }
        for (std::size_t i = 0; i < bodies.size(); ++i) {
            if (!freed[i] && !slammed[i]) continue;
            if (auto* bot = bodies[i].bot) {
                bot->hush.pullDone = true;
                let_go(*bot, slammed[i]);
            } else if (ability.huConcussUntil < now) {
                ability.huPullDone = true;
                hush_concuss(ability, r, now, abilityEvents);
            }
        }
    }

    // The shift comes off before the bot moves by itself and goes back on afterwards.
    void hush_unshift(Bot& bot)
    {
        if (bot.hush.born != bot.view.bornTick) {
            bot.hush = {};
            bot.hush.born = bot.view.bornTick;
        }
        bot.view.offset -= bot.hush.shift;
    }

    void hush_shift(Bot& bot)
    {
        auto& h = bot.hush;
        const auto now = static_cast<std::int64_t>(tick);
        if (bot.view.alive) {
            const auto& r = abilityRules.hush;
            if (now < h.concussUntil) {
                const double age = 1 - static_cast<double>(h.concussUntil - now) * tick_seconds / r.concussSeconds;
                const bool concussed = h.fireScale < 1;
                h.moveScale = concussed ? sample_curve(r.concussMoveCurve, age) : r.pullTagMoveScale;
                if (concussed) h.fireScale = std::min(0.99, sample_curve(r.concussRateCurve, age));
            } else {
                h.moveScale = h.fireScale = 1;
            }
            if (now >= h.holdUntil) {
                const double walk = 5.4 * h.moveScale * tick_seconds; // back onto its own route
                const double flat = std::hypot(h.shift.x, h.shift.z);
                const double keep = flat > walk ? 1 - walk / flat : 0;
                h.shift.x *= keep;
                h.shift.z *= keep;
            }
            if (now < h.liftUntil) {
                const double age = static_cast<double>(now - h.liftAt) * tick_seconds;
                const double want = h.liftFrom + (h.liftHeight - h.liftFrom) * sample_curve(r.ultLiftCurve, age);
                h.shift.y += std::clamp(want - h.shift.y, -r.ultLiftMaxStep, r.ultLiftMaxStep);
                bot.view.airPhase = 2;
                bot.view.airTime = age;
            } else if (h.shift.y > 0) {
                h.fall += tuning.gravity * tick_seconds;
                h.shift.y = std::max(0.0, h.shift.y - h.fall * tick_seconds);
                bot.view.airPhase = 2;
            } else {
                h.shift.y = 0;
            }
        }
        bot.view.offset += h.shift;
    }

    // port: app/site/next/js/CnrSARj_.js (beautified 61100-61240) @f74986c
    // A flash pops when its detonation tick arrives. The line from the eye to the boom is
    // blocked by walls and smokes; the blind then depends on the player's view angles.
    void resolve_flashes(const Frame& frame, Vec3 eye, const ProjectileWorld& walls)
    {
        // Web `ew`: walls (0.05 m short of the source) and smokes block the line.
        const auto sight_blocked = [&](Vec3 from, Vec3 to) {
            return !walls.sight_clear(from, to, tuning.flash.occlusionMargin)
                || smoke_blocks(from, to, frame);
        };
        bool near = false;
        for (auto& bot : actors) {
            auto& throw_ = bot.flashThrow;
            if (!throw_.active || throw_.resolved) {
                continue;
            }
            // agent-flash-v1 / kayo-sim-v1: the Kayo knife flies, bounces and pops on its path.
            if (throw_.agent == "kayo" && throw_.thrownAt >= 0 && !throw_.kayoFlown) {
                kayo_flight(throw_, walls);
            }
            // agent-flash-v1: a Reyna eye blinds while it is in view (web GE).
            if (throw_.agent == "reyna") {
                const double x = frame.elapsed;
                const double QA = throw_.detonateAt, j = throw_.endAt;
                const double wA = throw_.brokenAt >= 0 && throw_.brokenAt < j ? throw_.brokenAt : j;
                if (x >= QA && x < wA && reyna_in_view(eye, player.view.yaw, player.view.pitch, throw_.boom)
                    && !sight_blocked(eye, throw_.boom)) {
                    ++throw_.nearTicks;
                    near = true;
                }
                if (x >= wA) {
                    throw_.resolved = true;
                    const double seconds = throw_.nearTicks * tick_seconds;
                    const auto angles = flash_view_angles(eye, player.view.yaw, player.view.pitch, throw_.boom);
                    flashes.push_back({bot.view.id, throw_.boom, seconds, angles.yawDeg, angles.pitchDeg,
                                       angles.angleDeg, seconds > 0 ? 1.0 : 0.0,
                                       wA < j ? "destroyed" : seconds > 0 ? std::string_view{} : "turned-away",
                                       "reyna"});
                    throw_.flashed = seconds > .1;
                    count_flash();
                }
                continue;
            }
            if (throw_.detonateAt > frame.elapsed + 1e-9
                || throw_.detonateAt <= frame.elapsed - tick_seconds - 1e-9) {
                continue;
            }
            throw_.resolved = true;
            if (throw_.fizzle || throw_.brokenAt >= 0) {
                continue;
            }
            const Vec3 V = throw_.boom;
            Vec3 test = V;
            if (throw_.agent == "breach") {
                // aim-breach-blind: test sight 1 m (its max air gap) toward the eye.
                const Vec3 d = eye - V;
                const double L = glm::length(d);
                const double k = L > 1e-6 ? std::min(1.0, L * .9) / L : 0;
                test = V + d * k;
            }
            const bool blocked = sight_blocked(eye, test);
            if (throw_.agent == "phoenix") {
                const auto blindness = flash_blind(tuning.flash,
                    {eye, player.view.yaw, player.view.pitch, V, blocked});
                flashes.push_back({bot.view.id, V, blindness.seconds, blindness.yawDeg,
                                   blindness.pitchDeg, blindness.angleDeg, blindness.fraction,
                                   blindness.blocked, "phoenix"});
            } else {
                const auto blindness = flash_blind_agent(throw_.agent, eye, player.view.yaw,
                    player.view.pitch, V, blocked, throw_.maxBlind);
                flashes.push_back({bot.view.id, V, blindness.seconds, blindness.yawDeg,
                                   blindness.pitchDeg, blindness.angleDeg, blindness.fraction,
                                   blindness.blocked, throw_.agent});
            }
            const double seconds = flashes.back().seconds;
            throw_.flashed = seconds > .1;
            if (seconds > 0) {
                blind = {V, throw_.detonateAt, throw_.detonateAt + seconds, seconds, throw_.agent};
            }
            count_flash();
        }
        nearsight = near;
    }

    void count_flash()
    {
        ++this->result.flashesFaced;
        if (flash_counts_as_blind(tuning.flash, flashes.back())) {
            ++this->result.flashesBlinded;
            this->result.flashBlindSeconds += flashes.back().seconds;
        }
    }

    // port: BiMsX6Xn.js __aimKyoFlight (kayo-sim-v1): 1/120 s steps, gravity 2.94, bounces
    // keep 0.4 of the velocity, the fuse is cut to 0.5 s after the first bounce.
    void kayo_flight(Bot::FlashThrow& c, const ProjectileWorld& walls)
    {
        c.kayoFlown = true;
        c.kpath.clear();
        c.kBounce = -1;
        constexpr double fuseFull = 1.3, fuseUnder = .7, telegraph = .3, speed = 18, gravityReal = 9.8 * .3,
                         afterBounce = .5;
        const double fuse = c.kUnder ? fuseUnder : fuseFull;
        const Vec3 o = c.origin;
        const double floorY = o.y - 1.2;
        struct Hit { double t; Vec3 n; };
        const bool world = walls.triangle_count() > 0;
        const auto ray = [&](Vec3 p, Vec3 d, double L) -> std::optional<Hit> {
            if (world) {
                const auto h = walls.raycast_ability(p, d, L);
                if (!h) return std::nullopt;
                return Hit{h->distance, h->normal};
            }
            if (d.y >= 0) return std::nullopt;
            const double q = (p.y - floorY) / -d.y;
            return q >= 0 && q < L ? std::optional<Hit>{Hit{q, {0, 1, 0}}} : std::nullopt;
        };
        const Vec3 tgt = c.target;
        const Vec3 d0 = tgt - o;
        double L0 = glm::length(d0);
        if (L0 == 0) L0 = 1;
        Vec3 v = d0 / L0 * speed, p = o;
        double t = 0, end = fuse, bounce = -1, rec = .05;
        constexpr double st = 1.0 / 120;
        std::vector<double> pts{o.x, o.y, o.z};
        for (int k = 0; k < 4000 && t < end - 1e-9; ++k) {
            const double h = std::min(st, end - t);
            v.y -= gravityReal * h;
            double rem = h;
            int g = 0;
            while (rem > 1e-9 && g++ < 4) {
                const Vec3 m = v * rem;
                const double M = glm::length(m);
                if (M < 1e-7) break;
                const auto q = ray(p, m / M, M);
                if (!q || !(q->t < M)) {
                    p = p + m;
                    break;
                }
                const double f = std::max(0.0, q->t - .01) / M;
                p = p + m * f;
                rem *= 1 - f;
                Vec3 n = q->n;
                double vn = glm::dot(v, n);
                if (vn > 0) {
                    n = -n;
                    vn = -vn;
                }
                const Vec3 u = v - n * vn;
                v = u * .4 - n * (vn * .4);
                if (bounce < 0) {
                    bounce = t + h - rem;
                    end = std::min(fuse, bounce + afterBounce);
                }
                if (glm::length(v) < 1) {
                    v = {0, 0, 0};
                    break;
                }
            }
            t += h;
            for (; t >= rec - 1e-9; rec += .05) {
                pts.insert(pts.end(), {p.x, p.y, p.z});
            }
        }
        pts.insert(pts.end(), {p.x, p.y, p.z});
        for (auto& x : pts) x = std::round(x * 1e3) / 1e3;
        c.kpath = std::move(pts);
        c.kBounce = bounce < 0 ? -1 : std::round(bounce * 1e4) / 1e4;
        c.boom = p;
        c.detonateAt = c.thrownAt + end;
        c.teleAt = c.detonateAt - telegraph;
        c.endAt = c.detonateAt;
    }

    void step(const DrillInput& input)
    {
        if (result.complete) {
            return;
        }
        ++tick;
        const auto& scene = drill.doc.rules;
        const bool movable = scene.playerMovable;
        const bool neon = neonSlideAccuracy && ability.enabled && ability.agent == AgentId::neon;
        if (!neon) update_weapon_zoom(gun, *weapon, input.zoom);
        auto move = input.movement;
        if (!movable) {
            move = {};
            move.view = input.movement.view;
        }
        abilityEvents.clear();
        abilityEvents.insert(abilityEvents.end(), pendingAbilityEvents.begin(),
                             pendingAbilityEvents.end());
        pendingAbilityEvents.clear();
        if (input.weaponSelect || (ability.bladestormActive && bladestorm_depleted(
                gun.magazine, ability.bladeBurst, gun.tick - gun.viewmodel_burst.last_tick))) {
            end_ability_weapon();
        }
        AbilityInput actions;
        actions.cPressed = input.ability1;
        actions.qPressed = input.ability2;
        actions.ePressed = input.ability3;
        actions.xPressed = input.ultimate;
        actions.alternatePressed = input.alternate;
        actions.alternateHeld = input.alternate;
        actions.glideHeld = input.glide;
        actions.weaponKeyPressed = input.weaponSelect;
        actions.fireHeld = input.fire;
        const bool previousGrounded = player.grounded;
        if (movable && player.grounded) {
            if (const auto it = scene.extras.find("jumpPads");
                it != scene.extras.end() && it->is_array()) {
                for (const auto& p : *it) {
                    const double px = p.value("x", 0.0);
                    const double py = p.value("y", 0.0);
                    const double pz = p.value("z", 0.0);
                    const double pr = p.value("r", 0.0);
                    if (std::hypot(player.position.x - px, player.position.z - pz) < pr
                        && player.position.y < py + 0.4) {
                        const double vx = player.velocity.x;
                        const double vz = player.velocity.z;
                        const double s = std::hypot(vx, vz);
                        const double push = p.value("push", 0.0);
                        const double k = s > 0.5 ? push / s : 0.0;
                        player.velocity.x = vx + vx * k;
                        player.velocity.y = p.value("vy", 0.0);
                        player.velocity.z = vz + vz * k;
                        player.grounded = false;
                        break;
                    }
                }
            }
        }
        // port: app/site/next/js/CnrSARj_.js (__aimGlideFloor) @f74986c
        // The ray runs only while glide is held, the player is airborne and falling. On the
        // first tick after walking off a ledge the vertical velocity is exactly 0, so the
        // distance is unlimited that tick.
        const bool glideFloorRay = actions.glideHeld && !player.grounded
            && player.velocity.y < 0;
        const Vec3 abilityEye = movement.interpolate(player, player, 1).eye;
        AbilityStep abilityStep;
        if (ability.enabled && ability.agent == AgentId::hush) {
            player.view = move.view;
            collect_ability_bots();
            step_hush(ability, abilityRules, tick, actions, move, weapon->runSpeed,
                      scene.limitedAmmo.value_or(false), player, abilityEye, projectiles, abilityBots,
                      hushBlasts, abilityStep, collision, movement.capsule());
        } else {
            abilityStep = ability_before_movement(ability, abilityRules, tick, actions, move,
                player, previousGrounded, player.hitWall, player.wallNormal,
                glideFloorRay ? floor_distance() : std::numeric_limits<double>::infinity(),
                weapon->runSpeed, abilityEye, &projectiles);
        }
        apply_ability_weapon(abilityStep.weapon);
        if (neon) update_weapon_zoom(gun, *weapon, abilityStep.blockAim ? std::optional<int>{0} : input.zoom);
        if (abilityStep.healthGain != 0 || ability.agent == AgentId::reyna) {
            const double cap = abilityStep.healthCap > 0 ? abilityStep.healthCap : tuning.health;
            health = std::clamp(health + abilityStep.healthGain, 0.0, std::max(cap, health));
            ability.reyna.overheal = std::max(0.0, health - 100.0);
        }
        for (const auto& event : abilityStep.events) {
            abilityEvents.push_back(event);
        }
        apply_ability_blasts(abilityStep.blasts);
        if (abilityStep.forceCrouch) {
            move.crouch = true;
        }
        if (abilityStep.blockJump) {
            move.jump = false;
        }
        MovementModifiers modifiers{weapon->runSpeed, weapon_movement_ratio(gun, *weapon)};
        if ((legacyAdsMovement || replayMovement) && gun.zoomLevel > 0 && weapon->id == "headhunter")
            modifiers.zoomMoveRatio = 0.75;
        if (abilityStep.runSpeedOverride > 0) {
            modifiers.weaponRunSpeed = abilityStep.runSpeedOverride;
        }
        modifiers.weaponRunSpeed *= abilityStep.runSpeedMultiplier;
        if (abilityStep.airborneRunSpeedOverride)
            modifiers.airborneRunSpeedOverride = *abilityStep.airborneRunSpeedOverride * abilityStep.runSpeedMultiplier;
        modifiers.accelMultiplier = abilityStep.accelMultiplier;
        modifiers.frictionMultiplier = abilityStep.frictionMultiplier;
        modifiers.brakingMultiplier = abilityStep.brakingMultiplier;
        modifiers.aboveMaxDecayOverride = abilityStep.aboveMaxDecay;
        modifiers.gravityScale = abilityStep.gravityScale;
        modifiers.forceVelocity = abilityStep.forceSlide;
        modifiers.glide = abilityStep.glide;
        // port: CnrSARj_.js:47 (bot-collision-v1) @91eb5be.
        blockers.clear();
        for (const auto& actor : actors) {
            const auto& bot = actor.view;
            if (bot.alive && bot.visible && bot.body && bot.body->shape == BodyShape::humanoid) {
                blockers.push_back({bot.position + bot.offset, bot.scale});
            }
        }
        modifiers.blockers = blockers;
        movement.step(player, move, collision, modifiers);
        
        // port: app/site/next/js/CnrSARj_.js (beautified 10038-10220) @f74986c
        // Record position history for move-dodge system.
        if (moveDodgeRules.enabled) {
            aim_pos_hist(moveDodgeState, player.position, static_cast<double>(tick), 
                         static_cast<int>(move.strafe), moveDodgeRules);
        }
        
        ability_after_movement(ability, abilityRules, tick, actions, player, player.hitWall,
                               player.wallNormal, abilityEvents);
        if (player.inKillVolume) {
            result.fell = true;
            if (ability.agent == AgentId::iso) ability.iso.clear_active();
            if (ability.bladestormActive) end_ability_weapon();
            if (scene.playerDeath == "endRound") {
                result.playerDied = result.complete = true;
            } else {
                respawn_player();
                if (ability.agent == AgentId::jett) ability.blades = abilityRules.jett.bladestormKnives;
            }
        }
        const auto eye = movement.interpolate(player, player, 1).eye;
        if (ability.enabled && ability.agent == AgentId::jett) {
            const auto& cb = abilityRules.jett.cloudburst;
            const auto sceneJett = scene.extras.value("jett", nlohmann::json::object());
            const bool defaultCloudburst = scene.playerMovable && scene.weapon != "melee";
            if (sceneJett.is_object() ? sceneJett.value("cloudburst", defaultCloudburst)
                                      : defaultCloudburst) {
                const int previousPhase = ability.cloudburst.phase;
                const ViewAngles cloudAim{player.view.yaw + gun.shotRecoil.yaw,
                                          player.view.pitch + gun.shotRecoil.pitch};
                step_cloudburst(ability.cloudburst, cb, abilityRules.jett.unlimited, tick,
                                input.ability1, input.ability1Held, eye, cloudAim,
                                tuning.gravity, projectiles);
                if (previousPhase == 0 && ability.cloudburst.phase == 1) {
                    abilityEvents.push_back({AbilityEventType::accepted, AbilitySlot::c, 0,
                                             "cloudburst"});
                }
                if (previousPhase == 2 && ability.cloudburst.phase == 0) {
                    abilityEvents.push_back({AbilityEventType::end, AbilitySlot::c, 0,
                                             "cloudburst"});
                }
                abilityStep.blockFire |= tick < ability.cloudburst.blockUntil;
            }
        }
        propSmokes.resize(sceneSmokeCount);
        const auto& cb = abilityRules.jett.cloudburst;
        for (const auto& zone : ability.cloudburst.zones) {
            if (zone.bornTick < 0 || tick - zone.bornTick >= cb.lifeTicks) continue;
            propSmokes.push_back({zone.position, zone.bornTick,
                {cb.expandTicks, cb.lifeTicks, 0, cb.telegraphTicks, cb.radius, true,
                 cb.expandCurve, cb.contractCurve}});
        }
        const bool hasSmokes = botSmokes || propSmokes.size() > sceneSmokeCount;
        mirrorHistory.write(player, tick);
        const bool waitingForAim = replayAimGate && replayAimGate->step(eye, player.view, actors);
        const auto drillTicks = tick - (replayAimGate ? replayAimGate->pausedTicks : 0);
        Frame frame{tick, drillTicks * tick_seconds, eye, tuning, collision,
                    projectiles, botGround, weapons, {}, hasSmokes, propSmokes,
                    &mirrorHistory, player.view.yaw, player.view.pitch, &hunterState,
                    isoDuelConfig.present ? &isoDuelConfig : nullptr,
                    razeConfig.present ? &razeConfig : nullptr};
        frame.bodies = &bodies;
        frame.openVaimReplay = replayMovement.has_value();
        if (razeConfig.present) {
            for (const auto& bot : actors) {
                if (bot.view.templateId == razeConfig.templateId) {
                    frame.holdDotState = bot.raze.holding ? 1 : 2;
                    break;
                }
            }
        }

        spawns.clear();
        enemyShots.clear();
        hits.clear();
        flashes.clear();
        flashThrows.clear();
        resolved.pellets.clear();
        if (!waitingForAim) step_waves(frame);
        auto& armedWaves = armedWaveScratch;
        armedWaves.clear();
        if (!waitingForAim && waves && waves->live && !waves->over) {
            auto& entries = waves->entries;
            const auto alive = [&](std::string_view id) {
                return std::ranges::any_of(actors, [&](const Bot& b) {
                    return b.view.alive && b.view.spawnerId == id;
                });
            };
            for (auto& e : entries) {
                if (!e.armed) continue;
                const auto d = std::ranges::find(dispatchers, e.id, &Dispatcher::id);
                if (d == dispatchers.end() || d->gate.afterKill.empty() || d->tradeDispatcher.empty()
                    || d->gate.killWait) continue;
                const auto target = std::ranges::find(entries, d->tradeDispatcher, &WaveState::Entry::id);
                if (target == entries.end() || target->armed || target->pending || alive(target->id)
                    || alive(e.id)) continue;
                const bool unseenKill = std::ranges::any_of(actors, [&](const Bot& b) {
                    return b.killedTick > d->gate.killSeen && std::ranges::find(
                        d->gate.afterKill, b.view.templateId) != d->gate.afterKill.end();
                });
                if (!unseenKill) e.armed = false;
            }
            const bool pending = std::ranges::any_of(entries, [](const auto& e) { return e.pending; });
            const bool anyAlive = std::ranges::any_of(entries, [&](const auto& e) { return alive(e.id); });
            if (!pending && !anyAlive) {
                Dispatcher* first = nullptr;
                Dispatcher* fresh = nullptr;
                bool stuck = true;
                for (const auto& e : entries) {
                    if (!e.armed) continue;
                    const auto d = std::ranges::find(dispatchers, e.id, &Dispatcher::id);
                    if (d == dispatchers.end() || d->gate.afterKill.empty() || d->gate.killWait
                        || std::ranges::any_of(actors, [&](const Bot& b) {
                            return std::ranges::find(d->gate.afterKill, b.view.templateId)
                                != d->gate.afterKill.end() && (b.view.alive || b.killedTick > d->gate.killSeen);
                        })) { stuck = false; break; }
                    if (!first) first = &*d;
                    if (!fresh && !e.came) fresh = &*d;
                }
                if (stuck && (fresh || first)) (fresh ? fresh : first)->gate.killWait = frame.elapsed;
            }
            for (const auto& e : entries) if (e.armed) armedWaves.push_back(e.id);
        }
        // spawn_bots cannot change wave state. Only live waves consume the
        // pre-spawn emission counts, so ordinary drills never allocate this.
        const bool trackWaveEmissions = waves && waves->live;
        auto& emitted = emittedWaveScratch;
        emitted.clear();
        if (trackWaveEmissions) {
            emitted.reserve(dispatchers.size());
            for (const auto& d : dispatchers) emitted.push_back(d.emitted);
        }
        if (waitingRange) {
            auto& range = *waitingRange;
            if (tick >= range.resetAt) {
                actors.clear();
                range.resetAt = tick + 60 * tick_rate;
                range.scoreboardScore = 0;
            }
            std::erase_if(actors, [](const Bot& bot) { return !bot.view.alive; });
            fill_waiting_range(range.target, actors, lastId, range.random, range.origin, range.yaw,
                               range.benchEye, movement.capsule(), frame);
        } else if (!waitingForAim) {
            spawn_bots(actors, spawners, dispatchers, lastId, spawns, frame, armedWaves);
        }
        if (trackWaveEmissions) {
            for (std::size_t i = 0; i < dispatchers.size(); ++i) {
                if (!dispatchers[i].wave || dispatchers[i].emitted == emitted[i]) continue;
                const auto e = std::ranges::find(waves->entries, dispatchers[i].id, &WaveState::Entry::id);
                if (e != waves->entries.end()) {
                    e->came = true;
                    if (--e->left <= 0) e->armed = false;
                }
            }
        }
        frame.actors = actors;
        replayTargetPoses.clear();
        if (replayMovement && (input.fire || input.alternate)) {
            // Recorded shots use the target pose visible before this tick moves the bots.
            for (const auto& bot : actors) {
                if (bot.view.visible && bot.view.alive) replayTargetPoses.push_back(bot.view);
            }
        }
        for (const auto& blast : hushBlasts) hush_blast(blast, frame, eye);
        hushBlasts.clear();
        const bool shifts = ability.enabled && ability.agent == AgentId::hush;
        for (auto& bot : actors) {
            if (shifts) hush_unshift(bot);
            update_bot(bot, frame);
            if (shifts) hush_shift(bot);
        }
        if (shifts) hush_pull(static_cast<std::int64_t>(tick) < ability.huPullUntil);
        resolve_flashes(frame, eye, projectiles);
        // port: app/site/next/js/CnrSARj_.js leave-after-v1 @91eb5be, after flash resolution
        // and before the expired events.
        for (auto& bot : actors) {
            const bool timed_out = bot.actor->leaveAfter && *bot.actor->leaveAfter > 0.0
                && (frame.tick - static_cast<std::int64_t>(bot.view.bornTick)) * tick_seconds
                    >= *bot.actor->leaveAfter - 1e-9;
            const bool left_early = bot.leaveAt >= 0.0 && frame.elapsed >= bot.leaveAt - 1e-9;
            if (bot.view.alive && (timed_out || left_early)) {
                bot.view.alive = bot.view.visible = false;
                bot.expiredTick = frame.tick;
                bot.leaveAt = -1;
            }
            expired += bot.expiredTick == tick;
        }
        for (const auto& bot : actors) {
            // agent-flash-v1: keep the shot while its effects play (web keeps the cross shot until
            // the next throw; the longest system, brc.action, lasts 2.5 s after the pop).
            const auto& throw_ = bot.flashThrow;
            if (throw_.active && std::max(throw_.detonateAt, throw_.endAt) + 3 > frame.elapsed) {
                DrillFlashThrow t{bot.view.id, throw_.origin, throw_.target, throw_.thrownAt,
                                  throw_.detonateAt, throw_.yaw, throw_.scale, throw_.right,
                                  throw_.agent};
                t.boom = throw_.boom;
                t.teleAt = throw_.teleAt;
                t.endAt = throw_.endAt;
                t.normal = throw_.normal;
                t.swing = throw_.swing;
                t.hasRebound = throw_.hasRebound;
                t.rebound = throw_.rebound;
                t.fizzle = throw_.fizzle;
                t.brokenAt = throw_.brokenAt;
                t.kUnder = throw_.kUnder;
                t.kBounce = throw_.kBounce;
                t.kpath = throw_.kpath;
                t.flashed = throw_.flashed;
                flashThrows.push_back(std::move(t));
            }
        }

        WeaponInput fire;
        fire.meleeSwingCount = input.meleeSwingCount;
        fire.fire = input.fire && !abilityStep.blockFire;
        fire.primaryHeld = input.fire;
        fire.reload = input.reload;
        fire.alternate = input.alternate && !abilityStep.blockFire && !(neon && abilityStep.blockAim);
        fire.inspect = input.inspect && !abilityStep.blockFire;
        fire.inspectHeld = input.inspectHeld;
        fire.naruKami = input.naruKami;
        fire.kuronamiMelee = input.kuronamiMelee;
        fire.holdFire = scene.fireMode == "hold";
        fire.limitedAmmo = scene.limitedAmmo.value_or(false)
            || (abilityWeaponActive && abilityWeaponId == abilityRules.jett.bladestormWeapon);
        fire.movable = movable;
        fire.suppressMovementError = neonSlideAccuracy && ability.enabled && ability.agent == AgentId::neon
            && abilityStep.forceSlide;
        fire.blocked = abilityStep.blockFire;
        fire.openVaimReplay = replayMovement.has_value();
        fire.nominalCadenceExperiment = input.nominalCadence;
        fire.legacyClickCadence = input.legacyClickCadence;
        fire.legacyPrimaryRefire = input.legacyPrimaryRefire;
        fire.primaryPressed = input.fire && input.shotView && !input.legacyClickCadence && !fire.openVaimReplay;
        fire.crouchHeld = move.crouch;
        const auto killsBefore = result.kills;
        if (noGun()) {
            fire.fire = false;
            fire.alternate = false;
            fire.inspect = false;
            fire.reload = false;
        }
        // A click that landed mid-frame aims where the camera pointed at that input event.
        const auto frameView = player.view;
        if (input.fire && input.shotView) player.view = *input.shotView;
        const auto shot = step_weapon(gun, *weapon, fire, player, eye, random);
        if ((tracking && input.fire) || shot) {
            make_targets();
        }
        if (tracking && input.fire) {
            const ViewAngles aim{player.view.yaw + gun.shotRecoil.yaw,
                                 player.view.pitch + gun.shotRecoil.pitch};
            const auto ray = direction(aim);
            double nearest = std::numeric_limits<double>::infinity();
            HitZone hitZone = HitZone::body;
            for (const auto& target : targets) {
                for (const auto& shape : target.shapes) {
                    const auto distance = ray_hit_shape(eye, ray, shape);
                    if (distance && *distance < nearest) {
                        nearest = *distance;
                        hitZone = shape.zone;
                    }
                }
            }
            if (std::isfinite(nearest)) {
                ++result.covered;
                if (trackingZones && hitZone == HitZone::head) {
                    ++result.coveredHead;
                }
                coverage += trackingZones && hitZone != HitZone::head ? trackingBody : 1;
            }
        }
        if (shot) {
            if (ability.bladestormActive) ability.bladeBurst = gun.alternateShot = shot->knifeBurst;
            hunterState.playerShotTick = tick;
            player_shot(*shot);
        }
        player.view = frameView;
        if (abilityWeaponActive) {
            save_ability_ammo();
        }
        if (ability.bladestormActive && abilityRules.jett.unlimited) {
            // The trainer's unlimited kit restores the stock after the shot is recorded.
            ability.blades = abilityRules.jett.bladestormKnives;
            gun.magazine = ability.blades;
        }
        const int tickKills = static_cast<int>(result.kills - killsBefore);
        if (tickKills > 0) {
            if (waitingRange) {
                auto& range = *waitingRange;
                range.resetAt = tick + 60 * tick_rate;
                range.scoreboardScore += tickKills;
                fill_waiting_range(range.target, actors, lastId, range.random, range.origin, range.yaw,
                                   range.benchEye, movement.capsule(), frame);
            }
            std::vector<AbilityKill> killed;
            if (ability.agent == AgentId::reyna || ability.agent == AgentId::iso) {
                for (std::size_t i = static_cast<std::size_t>(killsBefore);
                     i < result.killLog.size(); ++i) {
                    const auto id = result.killLog[i].id;
                    const auto found = std::ranges::find_if(
                        actors, [&](const Bot& bot) { return bot.view.id == id; });
                    if (found != actors.end()) {
                        const auto pose = bot_pose(found->view);
                        killed.push_back({id, pose.position,
                                          movement.capsule().half_height(pose.crouch) * pose.scale});
                    }
                }
            }
            ability_on_kill(ability, abilityRules, tick, tickKills, abilityEvents, killed, eye,
                            &projectiles);
            if (ability.bladestormActive && shot && !shot->knifeBurst) {
                abilityEvents.push_back({AbilityEventType::refill, AbilitySlot::x,
                                         ability.blades, "kill"});
            }
        }
        apply_enemy_shots(eye);
        if (result.playerDied) {
            if (ability.bladestormActive) end_ability_weapon();
            if (ability.agent == AgentId::jett) ability.blades = 0;
        }
        flush_kill_refills(static_cast<int>(result.kills - killsBefore));

        views.clear();
        for (const auto& bot : actors) {
            views.push_back(bot.view);
        }
        result.time = frame.elapsed;
        // Only the deadline pauses. Recorded event timestamps stay on the simulation clock.
        if (timerPaused) pausedSeconds += tick_seconds;
        frame.elapsed -= pausedSeconds;
        result.expired = expired;
        result.healthLeft = health;
        const bool waveAlive = waves && std::ranges::any_of(actors, [&](const Bot& b) {
            return b.view.alive && std::ranges::any_of(dispatchers, [&](const Dispatcher& d) {
                return d.wave && d.id == b.view.spawnerId;
            });
        });
        const bool cleared = waves
            ? (waves->over && !waveAlive && (waves->config.value("endRound", false)
                || targets_exhausted(actors, spawners, dispatchers, true)))
            : targets_exhausted(actors, spawners, dispatchers);
        result.complete |= !waitingRange && (frame.elapsed >= scene.duration || cleared);
        if (result.complete) {
            result.endReason = cleared ? "cleared" : result.playerDied ? "died" : "time";
            if (drill.doc.rules.moment) {
                result.stars = moment_stars(drill.doc.rules.moment->parSeconds, result);
            }
        }
        if (tracking) {
            if (trackPct) {
                result.score = std::min(100.0, std::round(
                    static_cast<double>(result.covered + result.coveredHead) * tick_seconds
                    / std::max(0.001, scene.duration) * 100.0));
            } else {
                result.score = std::round(
                    std::clamp(coverage * tick_seconds / scene.duration, 0.0, 1.0)
                    * trackingPoints);
            }
        } else {
            result.score = std::max(
                0.0, killScore + std::round(reactionScore) - expired * expiredPenalty);
        }
        abilityView = ability_view(ability, abilityRules, tick);
        abilityView.fireBlocked |= tick < ability.cloudburst.blockUntil;
        abilityView.abilityWeapon = abilityWeaponActive ? std::string_view(abilityWeaponId)
                                                       : std::string_view{};
        abilityView.chamberWeapon = ability.chamberActive ? abilityView.abilityWeapon
                                                          : std::string_view{};
    }
};

DrillRound::DrillRound(DrillFile file, const std::filesystem::path& drillRules,
                       const DrillBodies& bodies, const MovementRules& movement,
                       const WeaponRules& weapons, const CollisionWorld& collision,
                       const ProjectileWorld& projectiles, DrillOptions options)
    : state_(std::make_unique<State>(std::move(file), drillRules, bodies, movement, weapons,
                                     collision, projectiles, options))
{
}

DrillRound::~DrillRound() = default;
void DrillRound::set_dash_dodge(bool enabled)
{
    if (state_->tick == 0) state_->dashDodge = enabled;
}
bool DrillRound::dash_dodge_enabled() const { return state_->dashDodge; }

void DrillRound::set_neon_slide_accuracy(bool enabled)
{
    if (state_->tick == 0) state_->neonSlideAccuracy = enabled;
}
bool DrillRound::neon_slide_accuracy_enabled() const { return state_->neonSlideAccuracy; }
void DrillRound::step(const DrillInput& input, bool legacyAdsMovement)
{
    const auto previousTick = state_->tick;
    const bool wasDead = state_->health <= 0;
    state_->legacyAdsMovement = legacyAdsMovement;
    state_->step(input);
    if (!state_->preaimTracker || state_->tick == previousTick) return;
    const auto pose = state_->movement.interpolate(state_->player, state_->player, 1);
    preaim::Tick sample;
    sample.tick = state_->tick;
    sample.eye = pose.eye;
    sample.feet = state_->player.position;
    sample.view = {state_->player.view.yaw + state_->gun.cameraRecoil.yaw,
                   state_->player.view.pitch + state_->gun.cameraRecoil.pitch};
    sample.grounded = state_->player.grounded;
    sample.dead = state_->health <= 0;
    sample.blind = state_->blind.active(state_->tick * tick_seconds);
    sample.died = sample.dead && !wasDead;
    if (sample.died) {
        for (const auto& shot : state_->enemyShots) {
            if (shot.damage > 0 && shot.healthAfter <= 0) sample.killer = shot.id;
        }
    }
    for (const auto& pellet : state_->resolved.pellets) {
        if (pellet.first && pellet.first->actor) {
            sample.hitActor = pellet.first->actor;
            break;
        }
    }
    sample.bots = state_->views;
    state_->preaimTracker->observe(sample);
}
void DrillRound::enable_preaim_analysis()
{
    if (state_->tick != 0) throw std::logic_error("Pre-aim analysis must be enabled before the first tick");
    if (state_->preaimTracker) return;
    state_->preaimTracker = std::make_unique<preaim::Tracker>();
    state_->preaimTracker->pawn = &state_->collision;
    state_->preaimTracker->sight = &state_->projectiles;
    state_->preaimTracker->head = [state = state_.get()](const DrillBot& bot) {
        preaim::Head head{bot.position + bot.offset + Vec3{0, 1.6 * bot.scale, 0}, 0.12 * bot.scale};
        if (!bot.body) return head;
        const auto shapes = state->bodies.place(*bot.body, bot_pose(bot), state->preaimShapes);
        bool found = false;
        for (const auto& shape : shapes) {
            if (shape.zone == HitZone::head && (!found || shape.radius > head.radius)) {
                head = {shape.center, shape.radius};
                found = true;
            }
        }
        if (!found && !shapes.empty()) head = {shapes.front().center, shapes.front().radius};
        return head;
    };
}
nlohmann::json DrillRound::preaim_analysis() const
{
    return state_->preaimTracker ? state_->preaimTracker->result() : nlohmann::json(nullptr);
}
void DrillRound::equip(std::string_view weapon, WeaponState state, double readySeconds)
{
    state_->equip(weapon, state, readySeconds);
}
void DrillRound::cancel_ability_weapon() { state_->cancel_ability_weapon(); }
void DrillRound::set_armor(std::string_view kind)
{
    const auto values = state_->rules.at("combat").at("armor")
        .at(std::string(kind)).get<std::array<double, 3>>();
    state_->armor = state_->armorMax = values[0];
    state_->armorAbsorb = values[1];
    state_->armorPool = state_->armorReserve = values[2];
}
std::uint64_t DrillRound::tick() const { return state_->tick; }
void DrillRound::reset_waiting_range(std::string_view weapon)
{
    auto& s = *state_;
    auto& range = s.waitingRange.value();
    s.actors.clear();
    s.views.clear();
    s.spawns.clear();
    s.hits.clear();
    s.resolved = {};
    s.lastId = 0;
    s.tick = 0;
    range.resetAt = 60 * tick_rate;
    range.scoreboardScore = 0;
    s.player = {};
    s.reset_player();
    s.player.view.yaw = s.drill.doc.playerSpawn.yaw;
    s.health = s.tuning.health;
    s.weapon = s.baseWeapon = &s.weapons.weapon(weapon);
    s.gun = s.baseGun = equip_weapon(*s.weapon);
    s.equipCount = 0;
    s.result = {.targetsTotal = s.result.targetsTotal,
                .trackingZones = s.trackingZones, .trackPct = s.trackPct};
    s.misses = s.expired = 0;
    s.killScore = s.reactionScore = s.coverage = 0;
    s.lastKill = s.lastHurt = -1;
    s.mirrorHistory = {};
    s.hunterState = {};
}

int DrillRound::waiting_range_score() const
{
    return state_->waitingRange ? state_->waitingRange->scoreboardScore : 0;
}

void DrillRound::set_timer_paused(bool paused) { state_->timerPaused = paused; }
double DrillRound::paused_seconds() const { return state_->pausedSeconds; }
bool DrillRound::is_iso_duel() const { return state_->isoDuelConfig.present; }
const PlayerState& DrillRound::player() const { return state_->player; }
const WeaponState& DrillRound::weapon_state() const { return state_->gun; }
const WeaponDefinition& DrillRound::weapon() const { return *state_->weapon; }
std::uint32_t DrillRound::equip_count() const { return state_->equipCount; }
MovementPose DrillRound::pose() const
{
    return state_->movement.interpolate(state_->player, state_->player, 1);
}
const DrillResult& DrillRound::result() const { return state_->result; }
std::optional<DrillWaves> DrillRound::wave_state() const
{
    if (!state_->waves || state_->waves->plans.empty()) return std::nullopt;
    const auto& w = *state_->waves;
    const auto size = static_cast<int>(w.plans.size());
    const bool nextSequence = !w.live && !w.over && w.config.value("order", std::string{}) == "sequence";
    const int index = nextSequence ? (w.index + 1) % size : std::max(0, w.index);
    const auto& p = w.plans[index];
    DrillWaves result;
    result.phase = w.over ? DrillWaves::Phase::done : w.live ? DrillWaves::Phase::live : DrillWaves::Phase::gap;
    result.next = w.live || w.over ? 0 : std::max(0.0, std::round((w.nextAt - state_->result.time) * 10) / 10);
    result.wave = p.value("w", 1); result.waves = w.config.value("total", 1);
    result.group = p.value("g", 1); result.groups = p.value("gs", 1);
    result.play = p.value("pl", 1); result.plays = p.value("pls", 1);
    result.round = std::max(0, w.started - 1) / size + 1;
    result.first = w.started == 0;
    return result;
}
std::span<const DrillBot> DrillRound::bots() const { return state_->views; }
std::span<const DrillSpawn> DrillRound::spawns() const { return state_->spawns; }
std::span<const DrillEnemyShot> DrillRound::enemy_shots() const { return state_->enemyShots; }
double DrillRound::health() const { return state_->health; }
std::optional<double> DrillRound::armor() const
{
    return state_->armorMax > 0 ? std::optional(state_->armor) : std::nullopt;
}
double DrillRound::armor_max() const { return state_->armorMax; }
std::span<const PelletResult> DrillRound::pellets() const { return state_->resolved.pellets; }
std::span<const DrillHit> DrillRound::hits() const { return state_->hits; }
std::span<const DrillFlash> DrillRound::flashes() const { return state_->flashes; }
std::span<const DrillFlashThrow> DrillRound::flash_throws() const { return state_->flashThrows; }
const DrillBlind& DrillRound::blind() const { return state_->blind; }
bool DrillRound::nearsight() const { return state_->nearsight; }
const FlashRules& DrillRound::flash_rules() const { return state_->tuning.flash; }
const AbilityView& DrillRound::abilities() const { return state_->abilityView; }
const AbilityState& DrillRound::ability_state() const { return state_->ability; }
std::optional<std::int64_t> DrillRound::hush_concuss_started() const
{
    const auto until = state_->ability.huConcussUntil;
    if (until <= static_cast<std::int64_t>(state_->tick)) return std::nullopt;
    return until - static_cast<std::int64_t>(
        std::llround(state_->abilityRules.hush.concussSeconds / tick_seconds));
}
const CloudburstRules& DrillRound::cloudburst_rules() const { return state_->abilityRules.jett.cloudburst; }
std::span<const AbilityEvent> DrillRound::ability_events() const
{
    return state_->abilityEvents;
}

DrillSpecialView DrillRound::special() const
{
    const auto& s = *state_;
    DrillSpecialView view;
    view.isoDuel = s.isoDuelConfig.present;
    view.isoDropAt = s.isoDuelConfig.dropAt;
    view.isoTimeout = s.isoDuelConfig.timeout;
    for (const auto& bot : s.actors) {
        if (bot.iso.active) {
            view.isoSeconds = bot.iso.t;
            view.isoDropped = bot.iso.t >= s.isoDuelConfig.dropAt;
            view.isoShield = bot.view.isoShield;
            break;
        }
    }
    view.razeIntercept = s.razeConfig.present;
    // razeHold centre from raze-intercept.mjs, drawn as the red/green hold dot.
    view.holdPoint = {s.razeConfig.holdX, s.razeConfig.holdY, s.razeConfig.holdZ};
    view.holdDeg = s.razeConfig.holdDeg;
    for (const auto& bot : s.actors) {
        if (bot.view.templateId != s.razeConfig.templateId) {
            continue;
        }
        view.razeHolding = bot.raze.holding;
        view.razeOnDot = bot.raze.holdOn;
        view.razeGreen = bot.raze.holdGreen;
        view.razeAttempt = bot.raze.attempt;
        view.razeRocket = bot.raze.rocketLive;
        view.razeRocketPosition = bot.raze.rocketPosition;
        view.razeResult = bot.raze.result;
        if (bot.raze.active && !bot.raze.holding && bot.raze.run >= 0
            && static_cast<std::size_t>(bot.raze.run) < s.razeConfig.runs.size()) {
            const auto& events = s.razeConfig.runs[bot.raze.run].events;
            const RazeEvent* thrown = nullptr;
            const RazeEvent* stuck = nullptr;
            unsigned index = 0;
            for (const auto& event : events) {
                if (event.kind == "razeSatchelThrow") {
                    thrown = &event;
                    stuck = nullptr;
                } else if (event.kind == "razeSatchelStick" && thrown) {
                    if (stuck || event.t < thrown->t) thrown = nullptr;
                    else stuck = &event;
                } else if (event.kind == "razeSatchelBoom" && thrown) {
                    const auto currentIndex = index++;
                    if (event.t < thrown->t || (stuck && event.t < stuck->t)) {
                        thrown = nullptr;
                        continue;
                    }
                    const double elapsed = bot.raze.t - event.t;
                    if (bot.raze.t >= thrown->t && elapsed < 40 * tick_seconds) {
                        const auto& end = stuck ? *stuck : event;
                        const double duration = std::max(0.01, end.t - thrown->t);
                        const double u = std::clamp((bot.raze.t - thrown->t) / duration, 0.0, 1.0);
                        auto position = thrown->position + (end.position - thrown->position) * u;
                        position.y += 0.5 * 17.5 * duration * duration * u * (1.0 - u);
                        if (elapsed >= 0) position = event.position;
                        position.x *= bot.raze.mirror;
                        view.razeSatchels.push_back({position, currentIndex,
                            stuck && std::min(bot.raze.t, event.t) >= stuck->t + 1.5,
                            stuck && bot.raze.t >= stuck->t,
                            elapsed >= 0 ? s.tick - static_cast<std::int64_t>(std::floor(elapsed * tick_rate + 1e-9)) : -1});
                    }
                    thrown = nullptr;
                    stuck = nullptr;
                }
            }
        }
        break;
    }
    view.holdDotState = view.razeIntercept ? (view.razeGreen ? 2 : 1) : 0;
    return view;
}

}
