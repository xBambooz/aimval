#include "av/audio/mixer.hpp"
#include <glm/geometric.hpp>

#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>
#undef STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <map>
#include <atomic>
#include <numbers>
#include <vector>

namespace av::audio {
namespace {

constexpr float limiter_knee = .8f;
constexpr float head_radius_m = .0875f;
constexpr float speed_of_sound_mps = 343.f;
constexpr std::size_t hrtf_delay_size = 64;

struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1 = 0, z2 = 0;

    void set_high_shelf(float freq_hz, float gain_db, float sample_rate) noexcept
    {
        const float a = std::pow(10.f, gain_db / 40.f);
        const float w0 = 2.f * std::numbers::pi_v<float> * freq_hz / sample_rate;
        const float cos_w0 = std::cos(w0);
        const float sin_w0 = std::sin(w0);
        const float alpha = sin_w0 * .70710678f; // Q = 1/sqrt(2)
        const float two_sqrt_a_alpha = 2.f * std::sqrt(a) * alpha;
        const float a0 = (a + 1.f) - (a - 1.f) * cos_w0 + two_sqrt_a_alpha;
        const float inv_a0 = 1.f / a0;
        b0 = a * ((a + 1.f) + (a - 1.f) * cos_w0 + two_sqrt_a_alpha) * inv_a0;
        b1 = -2.f * a * ((a - 1.f) + (a + 1.f) * cos_w0) * inv_a0;
        b2 = a * ((a + 1.f) + (a - 1.f) * cos_w0 - two_sqrt_a_alpha) * inv_a0;
        a1 = 2.f * ((a - 1.f) - (a + 1.f) * cos_w0) * inv_a0;
        a2 = ((a + 1.f) - (a - 1.f) * cos_w0 - two_sqrt_a_alpha) * inv_a0;
    }

    float process(float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }

    void reset() noexcept { z1 = z2 = 0; }
};

// The render callback must never wait for a game thread updating a moving source.
struct AudioPoint {
    static_assert(std::atomic<float>::is_always_lock_free);
    std::atomic<float> x{}, y{}, z{};

    void store(glm::vec3 v) noexcept
    {
        x.store(v.x, std::memory_order_relaxed);
        y.store(v.y, std::memory_order_relaxed);
        z.store(v.z, std::memory_order_relaxed);
    }

    glm::vec3 load() const noexcept
    {
        return {x.load(std::memory_order_relaxed), y.load(std::memory_order_relaxed),
                z.load(std::memory_order_relaxed)};
    }
};

struct HrtfShared {
    AudioPoint listener_pos;
    AudioPoint listener_dir{0.f, 0.f, -1.f};
};

struct HrtfNode {
    ma_node_base base{};
    HrtfShared* shared{};
    AudioPoint source;
    VoiceGroup group{};
    std::array<float, hrtf_delay_size> delay_l{};
    std::array<float, hrtf_delay_size> delay_r{};
    std::size_t write_pos{};
    float cur_delay_l{}, cur_delay_r{};
    float cur_gain_l{1}, cur_gain_r{1};
    Biquad shadow_l, shadow_r;
    Biquad pinna_l, pinna_r;
    float last_x{0}, last_y{0}, last_z{-1};
    bool has_last{};

    void reset_dsp() noexcept
    {
        delay_l.fill(0);
        delay_r.fill(0);
        write_pos = 0;
        cur_delay_l = cur_delay_r = 0;
        cur_gain_l = cur_gain_r = 1;
        shadow_l.reset();
        shadow_r.reset();
        pinna_l.reset();
        pinna_r.reset();
        has_last = false;
    }
};

struct Voice {
    ma_sound sound{};
    HrtfNode hrtf{};
    bool hrtf_init{};
    std::uint64_t serial{};
    VoiceGroup group{};
    float gain = 1;

    void reset()
    {
        if (serial) {
            ma_sound_uninit(&sound);
            serial = 0;
        }
        if (hrtf_init) {
            ma_node_uninit(&hrtf.base, nullptr);
            hrtf_init = false;
        }
    }
};

}

struct Mixer::State {
    ma_engine engine{};
    bool ready{};
    float effects = 1, announcer = 1, ambience_gain = 1;
    HrtfShared spatial;
    std::uint64_t serial{};
    std::array<Voice, 64> voices;
    std::array<Voice, 64> ambience;
    std::map<std::filesystem::path, std::unique_ptr<ma_sound>> cached;
    std::vector<float> trace_samples;
    std::size_t trace_count{};
    std::filesystem::path trace_path;
    float bus_peak{};            // loudest mixed sample before the limiter
    std::uint64_t over_knee{};   // mixed samples above the limiter knee
    std::uint64_t over_full{};   // mixed samples at or above full scale

    float channel_gain(VoiceGroup group) const
    {
        if (group == VoiceGroup::announcer) return announcer;
        if (group == VoiceGroup::ambience) return effects * ambience_gain;
        return effects * (group == VoiceGroup::local_player || group == VoiceGroup::action
                              ? .501187f : 1.f);
    }

    ~State()
    {
        for (auto& voice : voices) {
            voice.reset();
        }
        for (auto& voice : ambience) {
            voice.reset();
        }
        for (auto& [path, sound] : cached) {
            ma_sound_uninit(sound.get());
        }
        if (ready) {
            ma_engine_uninit(&engine);
        }
        if (!trace_path.empty()) {
            write_wave(trace_path, std::span(trace_samples).first(trace_count));
            if (FILE* stats = std::fopen((trace_path.string() + ".txt").c_str(), "w")) {
                std::fprintf(stats, "bus peak before limiter %.6f, %llu samples above %.2f, %llu at or above 1.0\n",
                             bus_peak, static_cast<unsigned long long>(over_knee), limiter_knee,
                             static_cast<unsigned long long>(over_full));
                std::fclose(stats);
            }
        }
    }
};

void hrtf_process(ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn,
                  float** ppFramesOut, ma_uint32* pFrameCountOut)
{
    auto& node = *reinterpret_cast<HrtfNode*>(pNode);
    const ma_uint32 count = *pFrameCountOut;
    if (!ppFramesIn || !ppFramesIn[0] || !count || !node.shared) {
        std::fill_n(ppFramesOut[0], static_cast<std::size_t>(count) * Mixer::channels, 0.f);
        return;
    }
    *pFrameCountIn = count;
    const auto l_dir = node.shared->listener_dir.load();
    const float* in = ppFramesIn[0];
    float* out = ppFramesOut[0];
    const auto delta = node.source.load() - node.shared->listener_pos.load();
    const float dist = glm::length(delta);
    float dist_gain = 1.f;
    if (node.group == VoiceGroup::ambience) {
        constexpr float min_d = 3.f, max_d = 32.f;
        dist_gain = min_d / std::clamp(dist, min_d, max_d);
    }
    float x = 0, y = 0, z = 1;
    if (dist > 1e-4f) {
        const auto dir = delta / dist;
        const auto fwd_len = glm::length(l_dir);
        const auto fwd = fwd_len > 1e-4f ? l_dir / fwd_len : glm::vec3{0, 0, -1};
        constexpr glm::vec3 world_up{0, 1, 0};
        auto right_raw = glm::cross(fwd, world_up);
        if (glm::dot(right_raw, right_raw) < 1e-6f) right_raw = {1, 0, 0};
        const auto right = glm::normalize(right_raw);
        const auto up = glm::cross(right, fwd);
        x = std::clamp(glm::dot(dir, right), -1.f, 1.f);
        y = std::clamp(glm::dot(dir, up), -1.f, 1.f);
        z = std::clamp(glm::dot(dir, fwd), -1.f, 1.f);
    }
    // Woodworth spherical-head ITD: tau = (a / c) * (|theta| + sin(|theta|)).
    const float theta = std::asin(x);
    const float abs_theta = std::abs(theta);
    const float itd_samples =
        (head_radius_m / speed_of_sound_mps) * (abs_theta + std::sin(abs_theta)) *
        static_cast<float>(Mixer::sample_rate);
    const float target_delay_l = x > 0 ? itd_samples : 0.f;
    const float target_delay_r = x < 0 ? itd_samples : 0.f;
    // Keep the near ear at full level and let only the far ear drop. A constant floor
    // (previously .62 at every angle) made front gunfire 1.8 dB quieter than 1P.
    constexpr float far_ear_gain = .6f;
    const float target_gain_l = dist_gain * (1.f - (1.f - far_ear_gain) * (std::max)(0.f, x));
    const float target_gain_r = dist_gain * (1.f - (1.f - far_ear_gain) * (std::max)(0.f, -x));

    if (!node.has_last) {
        node.cur_delay_l = target_delay_l;
        node.cur_delay_r = target_delay_r;
        node.cur_gain_l = target_gain_l;
        node.cur_gain_r = target_gain_r;
    }
    if (!node.has_last || std::abs(x - node.last_x) + std::abs(y - node.last_y) +
                               std::abs(z - node.last_z) > .01f) {
        node.last_x = x;
        node.last_y = y;
        node.last_z = z;
        node.has_last = true;
        // Contralateral head shadow above 3.5 kHz only. A 1.8 kHz corner and -5.5 dB cut
        // removed the body and crack of remote gunfire and made 3P shots sound muffled.
        const float shadow_db_l = -4.5f * (std::max)(0.f, x);
        const float shadow_db_r = -4.5f * (std::max)(0.f, -x);
        node.shadow_l.set_high_shelf(3500.f, shadow_db_l, static_cast<float>(Mixer::sample_rate));
        node.shadow_r.set_high_shelf(3500.f, shadow_db_r, static_cast<float>(Mixer::sample_rate));
        // Pinna front/back & elevation spectral cue. Keep the tilt subtle so rear and below
        // sources stay open rather than losing up to 6.8 dB above 5 kHz on both ears.
        const float fb_db = z >= 0.f ? 1.0f * z : -2.0f * (-z);
        const float el_db = y >= 0.f ? 1.2f * y : -1.5f * (-y);
        const float pinna_db = fb_db + el_db;
        node.pinna_l.set_high_shelf(6000.f, pinna_db, static_cast<float>(Mixer::sample_rate));
        node.pinna_r.set_high_shelf(6000.f, pinna_db, static_cast<float>(Mixer::sample_rate));
    }

    constexpr float slew = .02f;
    for (ma_uint32 i = 0; i < count; ++i) {
        const float mono = .5f * (in[i * 2] + in[i * 2 + 1]);
        node.delay_l[node.write_pos] = mono;
        node.delay_r[node.write_pos] = mono;

        node.cur_delay_l += (target_delay_l - node.cur_delay_l) * slew;
        node.cur_delay_r += (target_delay_r - node.cur_delay_r) * slew;
        node.cur_gain_l += (target_gain_l - node.cur_gain_l) * slew;
        node.cur_gain_r += (target_gain_r - node.cur_gain_r) * slew;

        const auto read_frac = [&](const std::array<float, hrtf_delay_size>& buf, float d) {
            const float clamped = std::clamp(d, 0.f, static_cast<float>(hrtf_delay_size - 2));
            const auto d0 = static_cast<std::size_t>(clamped);
            const float frac = clamped - static_cast<float>(d0);
            const std::size_t idx0 = (node.write_pos + hrtf_delay_size - d0) % hrtf_delay_size;
            const std::size_t idx1 = (idx0 + hrtf_delay_size - 1) % hrtf_delay_size;
            return buf[idx0] * (1.f - frac) + buf[idx1] * frac;
        };

        const float sl = node.pinna_l.process(node.shadow_l.process(read_frac(node.delay_l, node.cur_delay_l)));
        const float sr = node.pinna_r.process(node.shadow_r.process(read_frac(node.delay_r, node.cur_delay_r)));
        out[i * 2] = sl * node.cur_gain_l;
        out[i * 2 + 1] = sr * node.cur_gain_r;
        node.write_pos = (node.write_pos + 1) % hrtf_delay_size;
    }
}

const ma_node_vtable hrtf_vtable = {
    hrtf_process,
    nullptr,
    1,
    1,
    0
};

Mixer::Mixer(bool playback) : state_(std::make_unique<State>())
{
    auto config = ma_engine_config_init();
    config.channels = channels;
    config.sampleRate = sample_rate;
    config.noDevice = !playback;
    config.pProcessUserData = state_.get();
    config.onProcess = [](void* user, float* frames, ma_uint64 count) {
        auto& state = *static_cast<State*>(user);
        const auto samples = static_cast<std::size_t>(count) * channels;
        // The sum of many voices (a burst of impacts, a shot and the announcer) can pass full scale,
        // and the device then clips it flat. Samples under the knee pass unchanged; louder ones are
        // bent toward 1 so the bus never exceeds it.
        for (std::size_t i = 0; i < samples; ++i) {
            const float magnitude = std::abs(frames[i]);
            state.bus_peak = (std::max)(state.bus_peak, magnitude);
            if (magnitude > limiter_knee) {
                ++state.over_knee;
                state.over_full += magnitude >= 1.f;
                const float headroom = 1.f - limiter_knee;
                const float limited = limiter_knee + headroom * std::tanh((magnitude - limiter_knee) / headroom);
                frames[i] = std::copysign(limited, frames[i]);
            }
        }
        if (!state.trace_path.empty()) {
            const auto copy = (std::min)(samples, state.trace_samples.size() - state.trace_count);
            std::copy_n(frames, copy, state.trace_samples.data() + state.trace_count);
            state.trace_count += copy;
            std::fill_n(frames, samples, 0.f);
        }
    };
    if (playback) {
        if (const auto* path = std::getenv("AIMVAL_AUDIO_BUS")) {
            state_->trace_path = path;
            state_->trace_samples.resize(sample_rate * channels * 90);
        }
    }
    state_->ready = ma_engine_init(&config, &state_->engine) == MA_SUCCESS;
}

Mixer::~Mixer() = default;

bool Mixer::playback_device_open() const
{
    return state_->ready && ma_engine_get_device(&state_->engine) != nullptr;
}

void Mixer::volume(float gain)
{
    if (state_->ready) {
        ma_engine_set_volume(&state_->engine, std::clamp(gain, 0.f, 1.f));
    }
}

void Mixer::channel_gains(float effects, float announcer, float ambience)
{
    state_->effects = std::clamp(effects, 0.f, 1.f);
    state_->announcer = std::clamp(announcer, 0.f, 1.f);
    state_->ambience_gain = std::clamp(ambience, 0.f, 1.f);
    const auto apply = [this](auto& pool) {
        for (auto& voice : pool) {
            if (voice.serial)
                ma_sound_set_volume(&voice.sound, voice.gain * state_->channel_gain(voice.group));
        }
    };
    apply(state_->voices);
    apply(state_->ambience);
}

void Mixer::listener(glm::vec3 position, glm::vec3 direction)
{
    state_->spatial.listener_pos.store(position);
    state_->spatial.listener_dir.store(direction);
    if (state_->ready) {
        auto* engine = &state_->engine;
        ma_engine_listener_set_position(engine, 0, position.x, position.y, position.z);
        ma_engine_listener_set_direction(engine, 0, direction.x, direction.y, direction.z);
    }
}

bool Mixer::preload(const std::filesystem::path& path)
{
    if (!state_->ready) return false;
    if (state_->cached.contains(path)) return true;
    auto sound = std::make_unique<ma_sound>();
    if (ma_sound_init_from_file_w(&state_->engine, path.c_str(),
        MA_SOUND_FLAG_DECODE | MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, nullptr, sound.get())
        != MA_SUCCESS) return false;
    // Keep a reference to decoded PCM even when the last playing voice finishes.
    state_->cached.emplace(path, std::move(sound));
    return true;
}

bool Mixer::play(const std::filesystem::path& path, float gain, float pitch,
                 std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
                 bool looping, double offset_seconds)
{
    if (!state_->ready) {
        return false;
    }
    if (group == VoiceGroup::kill || group == VoiceGroup::announcer) {
        stop(group);
    }
    auto& pool = group == VoiceGroup::ambience ? state_->ambience : state_->voices;
    Voice* free = nullptr;
    Voice* oldest = nullptr;
    Voice* oldest_feedback = nullptr;
    unsigned active_feedback = 0;
    for (auto& voice : pool) {
        if (voice.serial && ma_sound_at_end(&voice.sound)) {
            voice.reset();
        }
        if (!voice.serial) {
            free = &voice;
        } else if (voice.group == VoiceGroup::feedback) {
            ++active_feedback;
            if (!oldest_feedback || voice.serial < oldest_feedback->serial) {
                oldest_feedback = &voice;
            }
        }
        if (!oldest || voice.serial < oldest->serial) {
            oldest = &voice;
        }
    }
    // Upstream app/site/aim-audio/hit-feedback.mjs:41-66 @ f74986c.
    auto& voice = *(group == VoiceGroup::feedback && active_feedback >= 16 ? oldest_feedback :
                    free ? free : oldest);
    voice.reset();
    auto* engine = &state_->engine;
    auto* sound = &voice.sound;
    // Positioned voices always use the HRTF node; the miniaudio spatializer is only a fallback
    // if the custom node cannot be attached.
    bool use_hrtf = position.has_value();
    if (ma_sound_init_from_file_w(engine, path.c_str(),
        MA_SOUND_FLAG_DECODE | MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, nullptr, sound)
        != MA_SUCCESS) {
        return false;
    }
    if (use_hrtf) {
        voice.hrtf.reset_dsp();
        voice.hrtf.shared = &state_->spatial;
        voice.hrtf.source.store(*position);
        voice.hrtf.group = group;
        ma_uint32 ch_in[1] = {channels};
        ma_uint32 ch_out[1] = {channels};
        auto node_cfg = ma_node_config_init();
        node_cfg.vtable = &hrtf_vtable;
        node_cfg.pInputChannels = ch_in;
        node_cfg.pOutputChannels = ch_out;
        if (ma_node_init(ma_engine_get_node_graph(engine), &node_cfg, nullptr, &voice.hrtf.base) == MA_SUCCESS) {
            voice.hrtf_init = true;
            use_hrtf = ma_node_attach_output_bus(&voice.hrtf.base, 0, ma_engine_get_endpoint(engine), 0) == MA_SUCCESS &&
                       ma_node_attach_output_bus(sound, 0, &voice.hrtf.base, 0) == MA_SUCCESS;
        } else {
            use_hrtf = false;
        }
        if (!use_hrtf) ma_sound_set_spatialization_enabled(sound, MA_TRUE);
    }
    voice.serial = ++state_->serial;
    voice.group = group;
    voice.gain = gain;
    ma_sound_set_volume(sound, gain * state_->channel_gain(group));
    ma_sound_set_pitch(sound, pitch);
    ma_sound_set_looping(sound, looping ? MA_TRUE : MA_FALSE);
    if (offset_seconds > 0) {
        ma_uint32 rate = 0;
        ma_uint64 length = 0;
        if (ma_sound_get_data_format(sound, nullptr, nullptr, &rate, nullptr, 0) == MA_SUCCESS
            && ma_sound_get_length_in_pcm_frames(sound, &length) == MA_SUCCESS && length) {
            ma_sound_seek_to_pcm_frame(sound, static_cast<ma_uint64>(offset_seconds * rate) % length);
        }
    }
    if (position && !use_hrtf) {
        ma_sound_set_position(sound, position->x, position->y, position->z);
        if (group == VoiceGroup::ambience) {
            ma_sound_set_min_distance(sound, 3.f);
            ma_sound_set_max_distance(sound, 32.f);
            ma_sound_set_rolloff(sound, 1.f);
        } else {
            ma_sound_set_rolloff(sound, 0);
            // Upstream places these with an HRTF panner at rolloffFactor 0, which keeps a side or
            // rear source audible in both ears. miniaudio's default floor of 0.2 does not.
            sound->engineNode.spatializer.minSpatializationChannelGain = .5f;
        }
    }
    if (delay_ms) {
        ma_sound_set_start_time_in_milliseconds(sound,
            ma_engine_get_time_in_milliseconds(engine) + delay_ms);
    }
    return ma_sound_start(sound) == MA_SUCCESS;
}

void Mixer::stop()
{
    for (auto& voice : state_->voices) {
        voice.reset();
    }
    for (auto& voice : state_->ambience) {
        voice.reset();
    }
}

void Mixer::stop(VoiceGroup group)
{
    auto& pool = group == VoiceGroup::ambience ? state_->ambience : state_->voices;
    for (auto& voice : pool) {
        if (voice.group == group) {
            voice.reset();
        }
    }
}

void Mixer::fade(VoiceGroup group, unsigned milliseconds)
{
    if (!state_->ready) return;
    for (auto& voice : state_->voices) {
        if (voice.serial && voice.group == group) {
            ma_sound_set_fade_in_milliseconds(&voice.sound, -1, 0, milliseconds);
            ma_sound_set_stop_time_in_milliseconds(&voice.sound,
                ma_engine_get_time_in_milliseconds(&state_->engine) + milliseconds + 20);
        }
    }
}

void Mixer::move(VoiceGroup group, glm::vec3 position, float gain)
{
    for (auto& voice : state_->voices) {
        if (voice.serial && voice.group == group) {
            if (voice.hrtf_init) {
                voice.hrtf.source.store(position);
            } else {
                ma_sound_set_position(&voice.sound, position.x, position.y, position.z);
            }
            voice.gain = gain;
            ma_sound_set_volume(&voice.sound, gain * state_->channel_gain(group));
        }
    }
}

bool Mixer::render(std::span<float> samples)
{
    if (!state_->ready || playback_device_open() || samples.size() % channels) {
        return false;
    }
    const auto frames = samples.size() / channels;
    ma_uint64 read{};
    return ma_engine_read_pcm_frames(&state_->engine, samples.data(), frames, &read)
        == MA_SUCCESS && read == frames;
}

bool decodes(const std::filesystem::path& path)
{
    ma_decoder decoder{};
    auto config = ma_decoder_config_init(ma_format_f32, Mixer::channels, Mixer::sample_rate);
    if (ma_decoder_init_file_w(path.c_str(), &config, &decoder) != MA_SUCCESS) {
        return false;
    }
    std::array<float, 4096> samples;
    ma_uint64 read{}, total{};
    ma_result result;
    do {
        result = ma_decoder_read_pcm_frames(&decoder, samples.data(),
                                            samples.size() / Mixer::channels, &read);
        total += read;
    } while (result == MA_SUCCESS && read);
    ma_decoder_uninit(&decoder);
    return total && (result == MA_AT_END || result == MA_SUCCESS);
}

bool write_wave(const std::filesystem::path& path, std::span<const float> samples)
{
    ma_encoder encoder{};
    const auto config = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32,
                                               Mixer::channels, Mixer::sample_rate);
    if (samples.size() % Mixer::channels ||
        ma_encoder_init_file_w(path.c_str(), &config, &encoder) != MA_SUCCESS) {
        return false;
    }
    const auto frames = samples.size() / Mixer::channels;
    ma_uint64 written{};
    const auto result = ma_encoder_write_pcm_frames(&encoder, samples.data(), frames, &written);
    ma_encoder_uninit(&encoder);
    return result == MA_SUCCESS && written == frames;
}

}
