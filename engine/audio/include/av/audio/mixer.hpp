#pragma once

#include <filesystem>
#include <array>
#include <cstdint>
#include <glm/vec3.hpp>
#include <memory>
#include <optional>
#include <span>

namespace av::audio {

enum class VoiceGroup { general, local_player, feedback, kill, action, ambience, remote_action, announcer,
                        ability_loop, ability_slide, ability_air,
                        remote_ability_loop, remote_ability_slide, remote_ability_air,
                        cloud_flight, cloud_zone0, cloud_zone1, cloud_zone2, remote_fire,
                        // Hush, each in this order: two dice, her body, the orb, equip, status, the lift zone.
                        hush_die0, hush_die1, hush_body, hush_orb, hush_equip, hush_status, hush_zone,
                        remote_hush_die0, remote_hush_die1, remote_hush_body, remote_hush_orb,
                        remote_hush_equip, remote_hush_status, remote_hush_zone, mod_loop_first, mod_loop_last = mod_loop_first + 15 };

struct AmbienceDistance {
    float min_m{3};
    float max_m{32};
};

struct FootstepFilters {
    float high_pass_hz{}, output_low_pass_hz{}, output_high_pass_hz{};
};

struct FootstepVoice {
    const std::filesystem::path* path{};
    float gain{}, pitch{1.f}, low_pass_hz{};
    unsigned delay_ms{};
    FootstepFilters filters{};
};

enum class Cue;

class Mixer {
public:
    using VoiceId = std::uint64_t;
    static constexpr unsigned channels = 2;
    static constexpr unsigned sample_rate = 48000;

    explicit Mixer(bool playback = false);
    ~Mixer();
    void volume(float gain);
    void modulation(unsigned muted, std::array<float,3> filters);
    void channel_gains(float effects, float announcer, float ambience = 1.f);
    void listener(glm::vec3 position, glm::vec3 direction);
    [[nodiscard]] glm::vec3 listener_position() const;
    // background returns at once and decodes on the audio job thread.
    bool preload(const std::filesystem::path& path, bool background = false);
    static constexpr std::size_t max_footstep_layers = 16;
    void prepare_footstep_layers();
    bool play_footstep_layers(Cue cue, std::span<const FootstepVoice> layers,
                              std::optional<glm::vec3> position);
    bool play(const std::filesystem::path& path, float gain = 1, float pitch = 1,
              std::optional<glm::vec3> position = {}, VoiceGroup group = VoiceGroup::general,
              unsigned delay_ms = 0, bool looping = false, double offset_seconds = 0);
    unsigned active_voices() const;
    void stop(bool keep_ambience = false);
    void stop(VoiceGroup group);
    void fade(VoiceGroup group, unsigned milliseconds);
    void move(VoiceGroup group, glm::vec3 position, float gain,
              std::optional<float> low_pass_hz = {}, std::optional<float> pitch = {});
    bool render(std::span<float> samples);
    [[nodiscard]] VoiceId voices_started() const;
    [[nodiscard]] bool playback_device_open() const;
    bool play(const std::filesystem::path& path, float gain, float pitch,
              std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
              bool looping, double offset_seconds, float low_pass_hz);
    VoiceId play_one_shot(const std::filesystem::path& path, std::optional<glm::vec3> position,
                          float gain, float low_pass_hz = 0);
    VoiceId play_moving_ambience(const std::filesystem::path& path, glm::vec3 position,
                                 double offset_seconds, std::optional<AmbienceDistance> distance,
                                 float gain = 1.f, float low_pass_hz = 0.f);
    void stop(VoiceId id, unsigned fade_ms = 0);
    void move(VoiceId id, glm::vec3 position, float gain = 1.f, float low_pass_hz = 0.f);
    // Makes room for one more shot of a layer from this shooter: the oldest voice with the same
    // tag near the position fades out once `limit` of them are playing.
    void limit_remote_fire(unsigned tag, glm::vec3 position, unsigned limit);
    // Tags the voice the last play() started for limit_remote_fire.
    void tag_last_voice(unsigned tag);

private:
    VoiceId start_voice(const std::filesystem::path& path, float gain, float pitch,
                        std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
                        bool looping, double offset_seconds, float low_pass_hz,
                        std::optional<AmbienceDistance> distance, bool require_seek,
                        std::optional<std::size_t> footstep_gate = {}, FootstepFilters filters = {});
    struct State;
    std::unique_ptr<State> state_;
};

bool decodes(const std::filesystem::path& path);
// Sample peak and loudest 50 ms RMS window of a decoded clip, both linear.
struct Loudness { float peak{}, window_rms{}; };
std::optional<Loudness> measure_loudness(const std::filesystem::path& path);
bool write_wave(const std::filesystem::path& path, std::span<const float> samples);

}
