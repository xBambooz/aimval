#pragma once

#include "av/audio/mixer.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "av/core/melee_motion.hpp"
#include "av/core/step_surface.hpp"

#include <array>
#include <cstddef>
#include <map>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace av::audio {

enum class Cue {
    fire, alternate, enemy, equip, reload, body, head, kill, step, land, grid,
    inspect, jump, countdown, fight, win, loss, impact, count
};

inline constexpr std::array<std::string_view, static_cast<unsigned>(Cue::count)> cue_names{
    "fire", "alternate", "enemy", "equip", "reload", "body", "head", "kill", "step", "land", "grid",
    "inspect", "jump", "countdown", "fight", "win", "loss", "impact"
};

struct SpatialMix {
    float gain = 1;
    float pitch = 1;
};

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
    [[nodiscard]] bool mapped() const noexcept { return !clip.empty(); }
};

struct FalloffPoint {
    float at_m = 0;
    float gain = 1;
};

struct FalloffCurve {
    float range_m = 0;
    std::vector<FalloffPoint> points;
    [[nodiscard]] float sample(float distance) const;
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
    [[nodiscard]] std::vector<std::string> references() const;
    [[nodiscard]] std::optional<std::filesystem::path> resolve(const std::string& path) const;
    // Registry skins whose declared sounds were found when the bank was built.
    [[nodiscard]] const std::vector<LocalSkin>& local_skins() const noexcept { return local_skins_; }
    void preload(Mixer& mixer, std::string_view weapon, std::string_view skin);
    bool play(Mixer& mixer, Cue cue, std::string_view weapon, std::string_view skin = {},
              unsigned stage = 1, std::optional<glm::vec3> position = {}, SpatialMix mix = {},
              bool preload = false, bool stock_actions = false,
              StepSurface surface = unknown_step_surface);
    // The clip paths a footstep or landing on this surface chooses from, as data/audio/
    // footstep-surfaces.json lists them. An unknown surface, or one with no clips, yields the
    // default surface's clips, and an empty span means the manifest is missing.
    [[nodiscard]] std::span<const std::string> step_clips(Cue cue, StepSurface surface) const;
    // The layers of a bullet impact on this surface, as data/audio/impact-surfaces.json lists
    // them: a hit plays one random clip of every layer. An unknown surface, or one with no clips,
    // yields the default surface's layers, and an empty span means the manifest is missing.
    [[nodiscard]] std::span<const std::vector<std::string>> impact_layers(StepSurface surface) const;
    // The clips the last Cue::impact play() chose, one per layer, for audio traces and tests.
    [[nodiscard]] const std::vector<std::string>& last_impact_clips() const noexcept
    {
        return last_impact_clips_;
    }
    // The last clip play() started, for audio traces and tests.
    [[nodiscard]] const PlayedClip& last_clip() const noexcept { return last_clip_; }
    // port: app/fan-audio.js:19-30,56-60 @91eb5be
    [[nodiscard]] static std::string melee_pack(std::string_view skin);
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
    [[nodiscard]] bool occlusion_enabled() const { return occlusion_enabled_; }
    [[nodiscard]] SpatialMix spatial_mix(Cue cue, glm::vec3 listener, glm::vec3 source,
                                         bool occluded, std::string_view weapon = {},
                                         std::optional<glm::vec3> shot_direction = {}) const;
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
    // Out-of-game UI sounds mapped in data/audio/lobby-sfx.json (join, leave, chat, match_found).
    // They play on the effects channel, and a missing clip stays silent.
    [[nodiscard]] const AnnouncerLine* ui_line(std::string_view event) const;
    bool play_ui(Mixer& mixer, std::string_view event, float volume = 1);
    std::size_t play_ambience(Mixer& mixer, std::string_view map);

private:
    void add_local_skins(const nlohmann::json& registry);
    std::vector<FileLayers> layers_;
    std::map<std::string, std::optional<std::filesystem::path>, std::less<>> resolved_;
    std::vector<LocalSkin> local_skins_;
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
    };
    std::array<SurfaceClips, av::step_surface_names.size()> surface_clips_;
    std::array<std::vector<std::vector<std::string>>, av::step_surface_names.size()> impact_clips_;
    std::vector<std::string> last_impact_clips_;
    float impact_gain_{.8f};
    std::vector<AnnouncerLine> announcer_;
    std::vector<AnnouncerLine> ui_lines_;
    float ui_gain_{1};
    PlayedClip last_clip_;
    float announcer_gain_{1};
    float elevation_{}, above_pitch_{1}, below_pitch_{1}, occluded_gain_{1};
    float enemy_fire_gain_{.5f};
    float direction_angle_deg_{45}, direction_gains_[static_cast<unsigned>(GunfireAspect::count)]{
        1, .8f, .62f};
    bool occlusion_enabled_{}, enemy_equip_enabled_{}, stock_actions_enabled_{};
    bool enemy_fire_linear_falloff_{}, reference_falloff_{}, directional_gunfire_{};
    bool enemy_fire_spatial_{};
    std::mt19937 random_{1};
    unsigned rotation_{};
    int previous_body_{-1}, previous_head_{-1}, previous_step_{-1};
};

}
