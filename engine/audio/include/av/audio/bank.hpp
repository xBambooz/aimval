#pragma once

#include "av/audio/mixer.hpp"
#include "av/audio/stock_cues.hpp"
#include "av/core/footstep_contract.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/step_surface.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace av::audio {

enum class Cue {
    fire, alternate, enemy, equip, reload, body, head, kill, step, land, grid,
    inspect, jump, countdown, fight, win, loss, victim_body, victim_head, impact,
    ads_in, ads_out, low_ammo, count
};

inline constexpr std::array<std::string_view, static_cast<unsigned>(Cue::count)> cue_names{
    "fire", "alternate", "enemy", "equip", "reload", "body", "head", "kill", "step", "land", "grid",
    "inspect", "jump", "countdown", "fight", "win", "loss", "victim_body", "victim_head", "impact",
    "ads_in", "ads_out", "low_ammo"
};

struct SpatialMix {
    float gain = 1;
    float pitch = 1;
    float low_pass_hz = 0;
    bool occluded = false;
};

bool play_cue(Mixer& mixer, Cue cue, const std::filesystem::path& path, float gain, float pitch,
              std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
              float low_pass_hz, bool occluded);

// The voice play() last started: bank path, final gain and pitch, and whether the mixer
// placed it with the spatializer (false plays it centered in both ears).
struct PlayedClip {
    std::string path;
    float gain = 0;
    float pitch = 1;
    bool spatial = false;
};

struct Clip {
    std::string path;
    float gain = 1;
    unsigned delay_ms = 0;
};

enum class GunfireAspect : unsigned { toward, beside, away, count };
inline constexpr std::array<std::string_view, static_cast<unsigned>(GunfireAspect::count)>
    gunfire_aspect_names{"toward", "beside", "away"};

// A local announcer line. The manifest names the Wwise event and media only for the staging
// tool; the audio file itself is resolved through the local asset layer and is never shipped.
struct AnnouncerLine {
    std::string event;
    std::string source;
    std::string media;
    std::string clip;
    float gain{1};
    float cents{};
    float cents_random{};
    [[nodiscard]] bool mapped() const noexcept { return !clip.empty(); }
};

struct FalloffPoint {
    float at_m = 0;
    float value = 1;
    unsigned interpolation = 4;
};

struct FalloffCurve {
    float range_m = 0;
    std::vector<FalloffPoint> points;
    std::vector<FalloffPoint> low_pass;
    [[nodiscard]] float sample(float distance) const;
    // Uses the stronger of the distance curve and `at_least`, both in Wwise percent.
    [[nodiscard]] float low_pass_hz(float distance, float at_least = 0) const;
};

// A skin that declares its own sounds in data/skins/registry.json ("audio" object) instead of a row
// in the built in table. Local skins ship their files only on machines that have the assets layer,
// so the bank adds one only when every file it names resolves through the content layers.
struct LocalSkin {
    std::string weapon;
    std::string id;           // variant ids start with this prefix
    std::string directory;    // media/<directory>/
    std::string fire;         // fire file stem, numbered 1..variants when variants > 1
    std::string kill_extension;
    float fire_gain = 1;
    float kill_gain = .65f;
    unsigned variants = 1;
    bool optional = false; // editor-imported skins excluded from shipped loudness coverage
    // Optional "actions" metadata. Equip clips are picked in rotation. Reload rows keep their
    // offset in Clip::delay_ms and play one of their variants per reload, like the Primordium
    // timeline (upstream app/site/local/primordium-audio.mjs:11-16 @ f74986c).
    std::vector<Clip> equip;
    std::vector<std::vector<Clip>> reload;
    std::vector<std::vector<Clip>> inspect;
};

class Bank {
public:
    explicit Bank(const std::filesystem::path& root);
    std::optional<Cue> zoom_transition(int level, bool reset, std::string_view weapon = {},
                                      std::string_view skin = {}, double progress = 1.0);
    [[nodiscard]] std::vector<std::string> references() const;
    [[nodiscard]] std::optional<std::filesystem::path> resolve(const std::string& path) const;
    // Registry skins whose declared sounds were found when the bank was built.
    [[nodiscard]] const std::vector<LocalSkin>& local_skins() const noexcept { return local_skins_; }
    void preload(Mixer& mixer, std::string_view weapon, std::string_view skin);
    // Added to the stage of Cue::kill: a skin with headshot kill clips plays those instead.
    static constexpr unsigned headshot_kill = 1u << 16;
    static constexpr unsigned max_kill_tier = 6;
    bool play(Mixer& mixer, Cue cue, std::string_view weapon, std::string_view skin = {},
              unsigned stage = 1, std::optional<glm::vec3> position = {}, SpatialMix mix = {},
              bool preload = false, bool stock_actions = false,
              StepSurface surface = unknown_step_surface,
              StockActionContext action = {});
    bool play_footstep(Mixer& mixer, const av::FootstepRequest& request,
                       av::FootstepSelection* out = nullptr);
    void preload_footsteps(Mixer& mixer, bool background = false) const;
    [[nodiscard]] bool has_authored_footstep(std::string_view agent, AudioViewpoint viewpoint,
                                            StepGait gait, StepSurface surface) const;
    // The clip paths a footstep or landing on this surface chooses from, as data/audio/
    // footstep-surfaces.json lists them. An unknown surface, or one with no clips, yields the
    // default surface's clips, and an empty span means the manifest is missing.
    [[nodiscard]] std::span<const std::string> step_clips(Cue cue, StepSurface surface) const;
    // The layers of a bullet impact on this surface, as data/audio/impact-surfaces.json lists
    // them: a hit plays one random clip of every layer. An unknown surface, or one with no clips,
    // yields the default surface's layers, and an empty span means the manifest is missing.
    [[nodiscard]] std::span<const std::vector<std::string>> impact_layers(StepSurface surface) const;
    // The knife's own layer on top of the bullet impact. Empty: the game plays none there.
    [[nodiscard]] std::span<const std::string> knife_impacts(StepSurface surface) const;
    // The clips the last Cue::impact play() chose, one per layer, for audio traces and tests.
    [[nodiscard]] const std::vector<std::string>& last_impact_clips() const noexcept
    {
        return last_impact_clips_;
    }
    // The last clip play() started, for audio traces and tests.
    [[nodiscard]] const PlayedClip& last_clip() const noexcept { return last_clip_; }
    // Media folders of skins with fire clips but no VALORANT level in data/audio/fire-levels.json.
    [[nodiscard]] std::vector<std::string> unmeasured_fire_folders() const;
    // port: app/fan-audio.js:19-30,56-60 @91eb5be
    [[nodiscard]] static std::string melee_pack(std::string_view skin);
    [[nodiscard]] std::string resolved_melee_pack(std::string_view skin) const;
    [[nodiscard]] static std::string rifle_folder(std::string_view weapon, std::string_view skin);
    // Clip names for a melee pack, read from media/<pack>/actions.json (app/fan-audio.js:33-35).
    [[nodiscard]] std::vector<std::string> melee_clip_names(std::string_view pack) const;
    // The actions.json manifest paths the audio importer must copy beside each pack's clips.
    [[nodiscard]] static std::vector<std::string> melee_manifests();
    [[nodiscard]] unsigned melee_attack_count(std::string_view pack) const;
    [[nodiscard]] static std::string melee_action_name(std::string_view pack, bool transform,
                                                       bool inspect, bool heavy, unsigned combo,
                                                       av::melee::NaruForm form,
                                                       unsigned attack_count = 1);
    bool play_melee(Mixer& mixer, std::string_view skin, bool transform, bool inspect,
                    bool heavy, unsigned combo, av::melee::NaruForm form,
                    bool preload = false, std::string* selected_clip = nullptr);
    // A shot another player fires, always with the stock gun's sound like VALORANT. Guns listed in
    // data/audio/enemy-fire.json play every layer audible at this distance and barrel direction,
    // other guns play their base clip through play(Cue::enemy).
    bool play_enemy_fire(Mixer& mixer, std::string_view weapon, glm::vec3 listener,
                         glm::vec3 source, glm::vec3 direction, bool occluded);
    // Decodes that gun's layers in the background, once per gun. Call it for each gun an opponent
    // carries: every gun together would hold about 240 MB of decoded audio.
    // Loads the weapon's own shots and all of its fire modes.
    void preload_enemy_fire(Mixer& mixer, std::string_view weapon);
    // The voices the last play_enemy_fire() started, for audio traces and tests.
    [[nodiscard]] const std::vector<PlayedClip>& last_enemy_clips() const noexcept
    {
        return last_enemy_clips_;
    }
    [[nodiscard]] bool occlusion_enabled() const { return occlusion_enabled_; }
    [[nodiscard]] float elevation_pitch(float height_difference) const;
    [[nodiscard]] SpatialMix spatial_mix(Cue cue, glm::vec3 listener, glm::vec3 source,
                                         bool occluded, std::string_view weapon = {},
                                         std::optional<glm::vec3> shot_direction = {},
                                         std::string_view profile = {}) const;
    [[nodiscard]] SpatialMix distance_mix(std::string_view profile, float distance,
                                          SpatialMix fallback) const;
    [[nodiscard]] GunfireAspect gunfire_aspect(glm::vec3 listener, glm::vec3 source,
                                               glm::vec3 direction) const;
    [[nodiscard]] float gunfire_gain(GunfireAspect aspect) const;
    // Local announcer lines mapped in data/audio/announcer.json. Missing clips stay silent.
    [[nodiscard]] const std::vector<AnnouncerLine>& announcer_lines() const noexcept
    {
        return announcer_;
    }
    [[nodiscard]] const AnnouncerLine* announcer_line(std::string_view event) const;
    bool play_announcer(Mixer& mixer, std::string_view event, float volume = 1);
    // Lobby and buy menu sounds mapped in data/audio/lobby-sfx.json.
    // They play on the effects channel, and a missing clip stays silent.
    [[nodiscard]] const AnnouncerLine* ui_line(std::string_view event) const;
    bool play_ui(Mixer& mixer, std::string_view event, float volume = 1);
    bool play_agent_death(Mixer& mixer, std::string_view agent, std::uint64_t tick) const;
    std::size_t play_ambience(Mixer& mixer, std::string_view map);

private:
    void add_local_skins(const nlohmann::json& registry);
    float fire_level_gain(const std::string& clip);
    std::vector<FileLayers> layers_;
    std::map<std::string, std::optional<std::filesystem::path>, std::less<>> resolved_;
    std::vector<LocalSkin> local_skins_;
    std::map<std::string, std::string, std::less<>> melee_media_;
    std::set<std::string> melee_skin_ids_;
    StockAudio stock_audio_;
    // An ADS-only pack must not replace the skin's fire or kill sounds.
    struct ZoomClip {
        std::string weapon, id;
        Cue cue;
        Clip clip;
        std::string manifest;
    };
    std::vector<ZoomClip> zoom_clips_;
    struct ZoomProfile {
        std::optional<std::string> open, close;
        double open_at{};
    };
    ZoomProfile zoom_fallback_;
    [[nodiscard]] const ZoomProfile* zoom_profile(std::string_view weapon, std::string_view skin) const;
    std::map<std::string, ZoomProfile, std::less<>> zoom_profiles_;
    std::map<std::string, std::string, std::less<>> zoom_attachments_, zoom_stock_, zoom_variants_, zoom_families_;
    std::map<std::string, float, std::less<>> fire_levels_;
    std::map<std::string, float, std::less<>> fire_level_db_;
    float fire_reference_db_{};
    struct AmbientEmitter {
        std::filesystem::path path;
        bool spatial{};
        bool looping{};
        glm::vec3 position{};
    };
    std::map<std::string, std::vector<AmbientEmitter>, std::less<>> ambience_;
    std::vector<Clip> arcane_fire_, arcane_equip_, arcane_reload_, arcane_inspect_;
    std::vector<std::vector<Clip>> primordium_reload_, primordium_inspect_;
    std::array<Clip, cue_names.size()> extra_clips_;
    std::array<float, cue_names.size()> ranges_{};
    std::map<std::string, float, std::less<>> suppressed_fire_ranges_;
    std::map<std::string, FalloffCurve, std::less<>> falloff_curves_;
    std::array<const FalloffCurve*, cue_names.size()> cue_curves_{};
    struct SurfaceClips {
        std::vector<std::string> run, land;
        std::vector<std::vector<Clip>> jump;
    };
    std::array<SurfaceClips, av::step_surface_names.size()> surface_clips_;
    struct FootstepPlaylist {
        struct History {
            std::uint64_t played{};
            std::array<std::uint8_t, 64> recent{};
            std::size_t count{}, cursor{};
        } committed, pending;
        std::vector<unsigned> sources;
        std::vector<std::uint32_t> weights;
        unsigned avoid_repeat{};
        bool shuffle{}, staged{}, consistent{true};
    };
    struct FootstepNode {
        unsigned id{}, delay_ms{};
        float gain_min{}, gain_max{}, pitch_min{}, pitch_max{}, low_pass_hz{};
        FootstepFilters filters{};
        const std::pair<const std::string, std::filesystem::path>* media{};
        std::vector<FootstepNode> children;
        std::vector<std::uint32_t> weights;
        std::uint64_t weight_sum{};
        FootstepPlaylist* playlist{};
    };
    struct FootstepRoute {
        std::string event_id, boot_profile;
        FootstepNode tree;
        FalloffCurve attenuation;
        std::optional<SpatialMix> occluded;
        bool silent{}, linear_offset_volume{};
    };
    using FootstepRouteKey = std::tuple<std::size_t, std::size_t, StepSurface>;
    std::map<std::string, std::map<FootstepRouteKey, FootstepRoute>, std::less<>> footstep_routes_;
    std::map<std::string, std::filesystem::path, std::less<>> footstep_media_;
    std::map<unsigned, FootstepPlaylist> footstep_playlists_;
    void load_footstep_routes();
    [[nodiscard]] const FootstepRoute* footstep_route(std::string_view agent, const FootstepRouteKey& key) const;
    std::array<std::vector<std::vector<std::string>>, av::step_surface_names.size()> impact_clips_;
    std::vector<std::string> last_impact_clips_;
    std::array<std::optional<std::vector<std::string>>, av::step_surface_names.size()> knife_clips_;
    float impact_gain_{.8f};
    struct EnemyFireClip {
        std::string name;
        std::filesystem::path path;
    };
    struct EnemyFireLayer {
        float gain{};
        std::vector<FalloffPoint> facing, reach;
        FalloffCurve attenuation;
        // The drop for a barrel turned away, from nothing at inner to all of it at outer degrees.
        float cone_inner{}, cone_outer{}, cone_db{}, cone_low_pass{};
        float makeup_db_per_m{};
        unsigned delay_ms{};
        float pitch_cents{}; // Random to both sides.
        std::vector<EnemyFireClip> clips;
    };
    std::map<std::string, std::vector<EnemyFireLayer>, std::less<>> enemy_fire_;
    std::set<std::string, std::less<>> enemy_fire_warm_;
    std::vector<PlayedClip> last_enemy_clips_;
    unsigned enemy_fire_voices_{5};
    std::vector<AnnouncerLine> announcer_;
    std::vector<AnnouncerLine> ui_lines_;
    float ui_gain_{1};
    PlayedClip last_clip_;
    float announcer_gain_{1};
    float elevation_{}, above_pitch_{1}, below_pitch_{1}, occluded_gain_{1}, occluded_low_pass_hz_{};
    float enemy_fire_gain_{.5f};
    float direction_angle_deg_{45}, direction_gains_[static_cast<unsigned>(GunfireAspect::count)]{
        1, .8f, .62f};
    bool occlusion_enabled_{}, enemy_equip_enabled_{}, stock_actions_enabled_{};
    bool enemy_fire_linear_falloff_{}, reference_falloff_{}, directional_gunfire_{};
    bool enemy_fire_spatial_{};
    std::mt19937 random_{1};
    unsigned rotation_{};
    int zoom_level_{};
    int previous_body_{-1}, previous_head_{-1}, previous_victim_body_a_{-1},
        previous_victim_body_b_{-1}, previous_victim_head_{-1}, previous_step_{-1};
};

}
