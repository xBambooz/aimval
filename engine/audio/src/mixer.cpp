#include "av/audio/bank.hpp"
#include <glm/geometric.hpp>
#include <DirectXMath.h>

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
#include <utility>
#include <vector>

#ifndef _WIN32
// Paths are char here.
#define ma_resource_manager_register_file_w ma_resource_manager_register_file
#define ma_resource_manager_unregister_file_w ma_resource_manager_unregister_file
#define ma_resource_manager_data_buffer_init_w ma_resource_manager_data_buffer_init
#define ma_decoder_init_file_w ma_decoder_init_file
#define ma_encoder_init_file_w ma_encoder_init_file
#endif

namespace av::audio {
namespace {

constexpr float limiter_knee = .8f;
constexpr float head_radius_m = .0875f;
constexpr float speed_of_sound_mps = 343.f;
constexpr unsigned hrtf_delay_size = 64;

bool valid_point(glm::vec3 point)
{
    return std::isfinite(glm::dot(point, point));
}

bool valid_voice(float gain, float pitch, float low_pass_hz)
{
    return std::isfinite(gain) && std::isfinite(pitch) && pitch > 0 && std::isfinite(low_pass_hz);
}

struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1 = 0, z2 = 0;

    void set_low_pass(float freq_hz) noexcept
    {
        const float angle = 2.f * std::numbers::pi_v<float> * freq_hz / Mixer::sample_rate;
        const float cosine = std::cos(angle);
        const float alpha = std::sin(angle) * .70710678f;
        const float norm = 1.f / (1.f + alpha);
        b0 = b2 = .5f * (1.f - cosine) * norm;
        b1 = 2.f * b0;
        a1 = -2.f * cosine * norm;
        a2 = (1.f - alpha) * norm;
    }

    void set_high_pass(float freq_hz) noexcept
    {
        set_low_pass(freq_hz);
        b0 = b2 = (1.f - a1 + a2) * .25f;
        b1 = -2.f * b0;
    }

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

// The ears have separate filter histories but always advance together.
struct StereoShelf {
    DirectX::XMVECTOR b0{}, b1{}, b2{}, a1{}, a2{}, z1{}, z2{};

    void set(float hz, float left, float right) noexcept
    {
        using namespace DirectX;
        Biquad l, r;
        l.set_high_shelf(hz, left, Mixer::sample_rate);
        r.set_high_shelf(hz, right, Mixer::sample_rate);
        b0 = XMVectorSet(l.b0, r.b0, 0, 0);
        b1 = XMVectorSet(l.b1, r.b1, 0, 0);
        b2 = XMVectorSet(l.b2, r.b2, 0, 0);
        a1 = XMVectorSet(l.a1, r.a1, 0, 0);
        a2 = XMVectorSet(l.a2, r.a2, 0, 0);
    }

    DirectX::XMVECTOR process(DirectX::FXMVECTOR x) noexcept
    {
        using namespace DirectX;
        const auto y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct StereoCutoff {
    Biquad left{}, right{};
    bool enabled{};

    void configure(float hz, bool high_pass) noexcept
    {
        enabled = hz > 0.f;
        left = {};
        if (enabled) {
            if (high_pass) left.set_high_pass(hz);
            else left.set_low_pass(hz);
        }
        right = left;
    }

    void process(float& l, float& r) noexcept
    {
        if (!enabled) return;
        l = left.process(l);
        r = right.process(r);
    }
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
    std::array<float, hrtf_delay_size> delay{};
    unsigned write_pos{};
    DirectX::XMVECTOR current{}; // left and right delays, then left and right gains
    StereoShelf shadow, pinna;
    Biquad distance_filter, right_filter;
    StereoCutoff authored_high_pass, output_low_pass, output_high_pass;
    std::atomic<float> target_low_pass{};
    float current_low_pass{};
    std::optional<AmbienceDistance> ambience_distance;
    float last_x{0}, last_y{0}, last_z{-1};
    bool has_last{};
    bool centered{};

    void reset_dsp() noexcept
    {
        delay.fill(0);
        write_pos = 0;
        shadow = pinna = {};
        distance_filter.reset();
        right_filter.reset();
        has_last = false;
    }
};

struct Room {
    ma_node_base base{};
    bool ready{};
    float wet{};
    std::atomic<bool> clear{};
    std::array<float, 1493> left{};
    std::array<float, 1867> right{};
    unsigned l{}, r{};

    static void process(ma_node* node, const float** input, ma_uint32*, float** output, ma_uint32* count)
    {
        auto& room = *static_cast<Room*>(node);
        if (room.clear.exchange(false)) {
            room.left.fill(0);
            room.right.fill(0);
        }
        for (ma_uint32 i = 0; i < *count * 2; i += 2) {
            const float a = room.left[room.l], b = room.right[room.r];
            const float x = input[0][i], y = input[0][i + 1];
            const float u = x + .25f * (a + b), v = y + .25f * (a - b);
            room.left[room.l] = std::abs(u) < 1e-8f ? 0.f : u;
            room.right[room.r] = std::abs(v) < 1e-8f ? 0.f : v;
            if (++room.l == room.left.size()) room.l = 0;
            if (++room.r == room.right.size()) room.r = 0;
            output[0][i] = x + room.wet * a;
            output[0][i + 1] = y + room.wet * b;
        }
    }

    void init(ma_engine& engine, float amount)
    {
        static const ma_node_vtable table{process, nullptr, 1, 1, MA_NODE_FLAG_CONTINUOUS_PROCESSING};
        ma_uint32 channels = Mixer::channels;
        auto config = ma_node_config_init();
        config.vtable = &table;
        config.pInputChannels = config.pOutputChannels = &channels;
        wet = amount;
        if (ma_node_init(ma_engine_get_node_graph(&engine), &config, nullptr, &base) != MA_SUCCESS) return;
        ready = ma_node_attach_output_bus(&base, 0, ma_engine_get_endpoint(&engine), 0) == MA_SUCCESS;
        if (!ready) ma_node_uninit(&base, nullptr);
    }
};

struct CueRoute { Cue cue = Cue::count; bool occluded{}; };
// Consumed synchronously at play entry. Device callbacks only see the attached nodes.
thread_local CueRoute next_route;

const ma_node_vtable footstep_gate_vtable{
    [](ma_node*, const float**, ma_uint32*, float**, ma_uint32*) {},
    nullptr, 1, 1, MA_NODE_FLAG_PASSTHROUGH};

struct FootstepGate {
    ma_node_base node{};
    unsigned users{};
    bool ready{};
};

struct Voice {
    ma_sound sound{};
    ma_resource_manager_data_buffer file{};
    bool file_init{};
    ma_audio_buffer_ref click{};
    bool click_init{};
    HrtfNode hrtf{};
    bool hrtf_init{};
    std::uint64_t serial{};
    VoiceGroup group{};
    unsigned category{};
    float gain = 1;
    unsigned tag{};   // remote_fire layer, 0 for every other voice
    bool retiring{};  // fading out, free once it stops
    bool staged{};
    FootstepGate* gate{};

    void reset()
    {
        tag = 0;
        retiring = false;
        staged = false;
        if (serial) {
            ma_sound_uninit(&sound);
            serial = 0;
        }
        if (file_init) {
            ma_resource_manager_data_buffer_uninit(&file);
            file_init = false;
        }
        if (click_init) {
            ma_audio_buffer_ref_uninit(&click);
            click_init = false;
        }
        if (hrtf_init) {
            ma_node_uninit(&hrtf.base, nullptr);
            hrtf_init = false;
        }
        if (gate && --gate->users == 0) ma_node_detach_output_bus(&gate->node, 0);
        gate = nullptr;
    }
};

}

struct Mixer::State {
    ma_engine engine{};
    bool ready{};
    float effects = 1, announcer = 1, ambience_gain = 1;
    unsigned muted{};
    std::array<std::atomic<float>,3> filters{};
    float low[2]{}, phase{};
    HrtfShared spatial;
    Room outdoor, enclosed;
    std::array<float, sample_rate / 32> click{};
    std::uint64_t serial{};
    std::array<Voice, 64> voices;
    std::array<Voice, 64> ambience;
    std::array<FootstepGate, 64> footstep_gates;
    std::map<std::filesystem::path, std::unique_ptr<ma_resource_manager_data_buffer>> cached;
    std::array<std::filesystem::path, 16> recent;
    std::size_t next_recent{};
    std::vector<float> trace_samples;
    std::size_t trace_count{};
    std::filesystem::path trace_path;
    float bus_peak{};            // loudest mixed sample before the limiter
    std::uint64_t over_knee{};   // mixed samples above the limiter knee
    std::uint64_t over_full{};   // mixed samples at or above full scale

    ma_result preload_status(const std::filesystem::path& path)
    {
        const auto entry = cached.find(path);
        if (entry == cached.end()) return MA_DOES_NOT_EXIST;
        const auto result = ma_resource_manager_data_buffer_result(entry->second.get());
        if (result != MA_SUCCESS && result != MA_BUSY) {
            ma_resource_manager_data_buffer_uninit(entry->second.get());
            cached.erase(entry);
        }
        return result;
    }

    void retain_short_clip(const std::filesystem::path& path, ma_sound& sound)
    {
        if (path.empty() || cached.contains(path) || std::ranges::find(recent, path) != recent.end())
            return;
        ma_format format = ma_format_unknown;
        ma_uint32 channel_count = 0;
        ma_uint64 frames = 0;
        if (ma_sound_get_data_format(&sound, &format, &channel_count, nullptr, nullptr, 0) != MA_SUCCESS ||
            ma_sound_get_length_in_pcm_frames(&sound, &frames) != MA_SUCCESS)
            return;
        const auto frame_bytes = ma_get_bytes_per_frame(format, channel_count);
        // Retain up to 8 MiB of on-demand PCM after voices end, apart from explicit preloads.
        if (!frame_bytes || frames > 512 * 1024 / frame_bytes) return;
        auto retained = path;
        auto* resources = ma_engine_get_resource_manager(&engine);
        if (ma_resource_manager_register_file_w(resources, retained.c_str(),
                                                MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_DECODE) != MA_SUCCESS)
            return;
        auto& slot = recent[next_recent];
        if (!slot.empty()) ma_resource_manager_unregister_file_w(resources, slot.c_str());
        slot = std::move(retained);
        next_recent = (next_recent + 1) % recent.size();
    }

    float channel_gain(VoiceGroup group, unsigned category) const
    {
        if ((category | 32u) & muted) return 0.f;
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
        for (auto& gate : footstep_gates) {
            if (gate.ready) ma_node_uninit(&gate.node, nullptr);
        }
        for (auto& [path, file] : cached) {
            ma_resource_manager_data_buffer_uninit(file.get());
        }
        if (ready) {
            auto* resources = ma_engine_get_resource_manager(&engine);
            for (const auto& path : recent) {
                if (!path.empty()) ma_resource_manager_unregister_file_w(resources, path.c_str());
            }
            if (outdoor.ready) ma_node_uninit(&outdoor.base, nullptr);
            if (enclosed.ready) ma_node_uninit(&enclosed.base, nullptr);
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
    if (node.centered) {
        const auto cutoff = node.target_low_pass.load(std::memory_order_relaxed);
        const bool filter_voice = cutoff > 0.f && cutoff < Mixer::sample_rate / 2.f;
        if (node.current_low_pass != cutoff) {
            node.current_low_pass = cutoff;
            if (filter_voice) {
                node.distance_filter.set_low_pass(cutoff);
                node.right_filter.set_low_pass(cutoff);
            }
        }
        for (ma_uint32 i = 0; i < count; ++i) {
            float left = in[2 * i], right = in[2 * i + 1];
            node.authored_high_pass.process(left, right);
            if (filter_voice) {
                left = node.distance_filter.process(left);
                right = node.right_filter.process(right);
            }
            node.output_low_pass.process(left, right);
            node.output_high_pass.process(left, right);
            out[2 * i] = left;
            out[2 * i + 1] = right;
        }
        return;
    }
    const auto delta = node.source.load() - node.shared->listener_pos.load();
    const float dist = glm::length(delta);
    float dist_gain = 1.f;
    if (node.group == VoiceGroup::ambience && node.ambience_distance) {
        const auto [min_d, max_d] = *node.ambience_distance;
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

    using namespace DirectX;
    const auto target = XMVectorSet(target_delay_l, target_delay_r, target_gain_l, target_gain_r);
    auto current = node.has_last ? node.current : target;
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
        node.shadow.set(3500.f, shadow_db_l, shadow_db_r);
        // Pinna front/back & elevation spectral cue. Keep the tilt subtle so rear and below
        // sources stay open rather than losing up to 6.8 dB above 5 kHz on both ears.
        const float fb_db = z >= 0.f ? 1.0f * z : -2.0f * (-z);
        const float el_db = y >= 0.f ? 1.2f * y : -1.5f * (-y);
        const float pinna_db = fb_db + el_db;
        node.pinna.set(6000.f, pinna_db, pinna_db);
    }

    constexpr float slew = .02f;
    const auto low_pass = node.target_low_pass.load(std::memory_order_relaxed);
    const bool filter_distance = low_pass > 0.f && low_pass < Mixer::sample_rate / 2;
    if (low_pass != node.current_low_pass) {
        if (filter_distance) node.distance_filter.set_low_pass(low_pass);
        else node.distance_filter.reset();
        node.current_low_pass = low_pass;
    }
    auto shadow = node.shadow;
    auto pinna = node.pinna;
    for (ma_uint32 i = 0; i < count; ++i) {
        float mono = .5f * (in[i * 2] + in[i * 2 + 1]);
        if (node.authored_high_pass.enabled) mono = node.authored_high_pass.left.process(mono);
        if (filter_distance) mono = node.distance_filter.process(mono);
        node.delay[node.write_pos] = mono;

        current += (target - current) * slew;

        const auto read_frac = [&](float d) {
            const float clamped = std::clamp(d, 0.f, static_cast<float>(hrtf_delay_size - 2));
            const auto d0 = static_cast<int>(clamped);
            const float frac = clamped - static_cast<float>(d0);
            const auto idx0 = (node.write_pos + hrtf_delay_size - d0) % hrtf_delay_size;
            const auto idx1 = (idx0 + hrtf_delay_size - 1) % hrtf_delay_size;
            return node.delay[idx0] * (1.f - frac) + node.delay[idx1] * frac;
        };

        const auto ears = XMVectorSet(read_frac(XMVectorGetX(current)), read_frac(XMVectorGetY(current)), 0, 0);
        const auto filtered = pinna.process(shadow.process(ears));
        const auto stereo = filtered * XMVectorSwizzle<2, 3, 2, 3>(current);
        float left = XMVectorGetX(stereo), right = XMVectorGetY(stereo);
        node.output_low_pass.process(left, right);
        node.output_high_pass.process(left, right);
        out[i * 2] = left;
        out[i * 2 + 1] = right;
        node.write_pos = (node.write_pos + 1) % hrtf_delay_size;
    }
    node.current = current;
    node.shadow = shadow;
    node.pinna = pinna;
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
        const auto cutoff=state.filters[0].load(std::memory_order_relaxed);
        const auto muffled=state.filters[1].load(std::memory_order_relaxed);
        const auto ringing=state.filters[2].load(std::memory_order_relaxed);
        if (cutoff>0 || muffled>0 || ringing>0) {
            const auto alpha=1.f-.97f*(std::max)(cutoff,muffled);
            for (std::size_t i=0;i<samples;i+=2) {
                const float ring = ringing > 0 ? std::sin(state.phase) * .035f * ringing : 0.f;
                for (unsigned k=0;k<2;++k) {
                    state.low[k]+=alpha*(frames[i+k]-state.low[k]);
                    frames[i+k]=state.low[k]*(1.f-.7f*muffled)+ring*(std::min)(1.f,std::abs(state.low[k])*10.f);
                }
                state.phase+=2.f*std::numbers::pi_v<float>*3200.f/sample_rate;
                if (state.phase>2.f*std::numbers::pi_v<float>) state.phase-=2.f*std::numbers::pi_v<float>;
            }
        } else {
            state.low[0]=state.low[1]=state.phase=0;
        }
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
    if (state_->ready) {
        state_->outdoor.init(state_->engine, .08f);
        state_->enclosed.init(state_->engine, .15f);
        for (std::size_t i = 0; i < state_->click.size(); ++i) {
            const float t = float(i) / sample_rate;
            state_->click[i] = std::exp(-230.f * t) *
                (.6f * std::sin(10400.f * t) + .4f * std::sin(23700.f * t));
        }
    }
}

Mixer::~Mixer() = default;

bool Mixer::playback_device_open() const
{
    return state_->ready && ma_engine_get_device(&state_->engine) != nullptr;
}

void Mixer::volume(float gain)
{
    if (state_->ready && std::isfinite(gain)) {
        ma_engine_set_volume(&state_->engine, std::clamp(gain, 0.f, 1.f));
    }
}

void Mixer::modulation(unsigned muted, std::array<float,3> filters)
{
    for (unsigned i = 0; i < filters.size(); ++i)
        if (std::isfinite(filters[i]))
            state_->filters[i].store(std::clamp(filters[i], 0.f, 1.f), std::memory_order_relaxed);
    if (state_->muted==muted) return;
    state_->muted=muted;
    channel_gains(state_->effects,state_->announcer,state_->ambience_gain);
}

void Mixer::channel_gains(float effects, float announcer, float ambience)
{
    if (std::isfinite(effects)) state_->effects = std::clamp(effects, 0.f, 1.f);
    if (std::isfinite(announcer)) state_->announcer = std::clamp(announcer, 0.f, 1.f);
    if (std::isfinite(ambience)) state_->ambience_gain = std::clamp(ambience, 0.f, 1.f);
    const auto apply = [this](auto& pool) {
        for (auto& voice : pool) {
            if (voice.serial)
                ma_sound_set_volume(&voice.sound, voice.gain * state_->channel_gain(voice.group,voice.category));
        }
    };
    apply(state_->voices);
    apply(state_->ambience);
}

void Mixer::listener(glm::vec3 position, glm::vec3 direction)
{
    if (!valid_point(position) || !valid_point(direction)) return;
    state_->spatial.listener_pos.store(position);
    state_->spatial.listener_dir.store(direction);
    if (state_->ready) {
        auto* engine = &state_->engine;
        ma_engine_listener_set_position(engine, 0, position.x, position.y, position.z);
        ma_engine_listener_set_direction(engine, 0, direction.x, direction.y, direction.z);
    }
}

bool Mixer::preload(const std::filesystem::path& path, bool background)
{
    if (!state_->ready) return false;
    const auto result = state_->preload_status(path);
    if (result == MA_SUCCESS || result == MA_BUSY) return true;
    auto file = std::make_unique<ma_resource_manager_data_buffer>();
    auto* resources = ma_engine_get_resource_manager(&state_->engine);
    const auto flags = MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_DECODE |
        (background ? MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_ASYNC : 0);
    if (ma_resource_manager_data_buffer_init_w(resources, path.c_str(), flags,
                                               nullptr, file.get()) != MA_SUCCESS) {
        return false;
    }
    state_->cached.emplace(path, std::move(file));
    return true;
}

bool Mixer::play(const std::filesystem::path& path, float gain, float pitch,
                 std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
                 bool looping, double offset_seconds)
{
    return play(path, gain, pitch, position, group, delay_ms, looping, offset_seconds, 0.f);
}

bool play_cue(Mixer& mixer, Cue cue, const std::filesystem::path& path, float gain, float pitch,
              std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
              float low_pass_hz, bool occluded)
{
    next_route = {cue, occluded};
    return mixer.play(path, gain, pitch, position, group, delay_ms, false, 0, low_pass_hz);
}

void Mixer::prepare_footstep_layers()
{
    if (!state_->ready) return;
    constexpr ma_uint32 channels_per_bus[]{channels};
    auto config = ma_node_config_init();
    config.vtable = &footstep_gate_vtable;
    config.pInputChannels = channels_per_bus;
    config.pOutputChannels = channels_per_bus;
    for (auto& gate : state_->footstep_gates) {
        if (gate.ready) continue;
        gate.ready = ma_node_init(ma_engine_get_node_graph(&state_->engine), &config, nullptr, &gate.node) == MA_SUCCESS;
    }
}

bool Mixer::play_footstep_layers(Cue cue, std::span<const FootstepVoice> layers,
                                 std::optional<glm::vec3> position)
{
    if (layers.empty() || layers.size() > max_footstep_layers) return false;
    const auto valid_cutoff = [](float hz) { return hz >= 0.f && hz < sample_rate * .5f; };
    for (const auto& layer : layers) {
        if (!layer.path || state_->preload_status(*layer.path) != MA_SUCCESS ||
            !valid_voice(layer.gain, layer.pitch, layer.low_pass_hz) ||
            !valid_cutoff(layer.filters.high_pass_hz) || !valid_cutoff(layer.filters.output_low_pass_hz) ||
            !valid_cutoff(layer.filters.output_high_pass_hz)) return false;
        ma_uint64 frames = 0;
        const auto cached = state_->cached.find(*layer.path);
        if (ma_resource_manager_data_buffer_get_length_in_pcm_frames(cached->second.get(), &frames) != MA_SUCCESS ||
            frames == 0) return false;
    }
    std::size_t free = 0;
    for (auto& voice : state_->voices) {
        if (voice.serial && (ma_sound_at_end(&voice.sound) ||
                             (voice.retiring && !ma_sound_is_playing(&voice.sound)))) voice.reset();
        free += !voice.serial;
    }
    if (free < layers.size()) return false;
    const auto gate = std::ranges::find_if(state_->footstep_gates, [](const FootstepGate& item) {
        return item.ready && !item.users;
    });
    if (gate == state_->footstep_gates.end()) return false;
    const auto gate_index = static_cast<std::size_t>(gate - state_->footstep_gates.begin());
    const auto group = position ? VoiceGroup::general : VoiceGroup::local_player;
    const auto serial_before = state_->serial;
    std::size_t count = 0;
    std::array<Voice*, max_footstep_layers> prepared{};
    const auto rollback = [&] {
        for (std::size_t i = 0; i < count; ++i) prepared[i]->reset();
        state_->serial = serial_before;
        return false;
    };
    for (const auto& layer : layers) {
        next_route = {cue, false};
        const auto id = start_voice(*layer.path, layer.gain, layer.pitch, position, group,
                                    0, false, 0, layer.low_pass_hz, {}, false, gate_index, layer.filters);
        if (!id) return rollback();
        const auto voice = std::ranges::find(state_->voices, id, &Voice::serial);
        prepared[count++] = &*voice;
    }
    // The gate is detached while arming every voice, even if the device is already rendering.
    for (std::size_t i = 0; i < count; ++i) {
        if (ma_sound_start(&prepared[i]->sound) != MA_SUCCESS) return rollback();
    }
    const auto start = ma_engine_get_time_in_pcm_frames(&state_->engine);
    for (std::size_t i = 0; i < count; ++i) {
        auto& voice = *prepared[i];
        ma_sound_set_start_time_in_pcm_frames(&voice.sound,
            start + std::uint64_t(layers[i].delay_ms) * sample_rate / 1000);
    }
    if (ma_node_attach_output_bus(&gate->node, 0, ma_engine_get_endpoint(&state_->engine), 0) != MA_SUCCESS) {
        return rollback();
    }
    for (std::size_t i = 0; i < count; ++i) prepared[i]->staged = false;
    return true;
}

bool Mixer::play(const std::filesystem::path& path, float gain, float pitch,
                 std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
                 bool looping, double offset_seconds, float low_pass_hz)
{
    return start_voice(path, gain, pitch, position, group, delay_ms, looping, offset_seconds,
                       low_pass_hz, AmbienceDistance{}, false) != 0;
}

glm::vec3 Mixer::listener_position() const
{
    return state_->spatial.listener_pos.load();
}

Mixer::VoiceId Mixer::play_one_shot(const std::filesystem::path& path, std::optional<glm::vec3> position,
                                   float gain, float low_pass_hz)
{
    return start_voice(path, gain, 1.f, position, VoiceGroup::general, 0, false, 0,
                       low_pass_hz, {}, false);
}

Mixer::VoiceId Mixer::play_moving_ambience(const std::filesystem::path& path, glm::vec3 position,
                                          double offset_seconds, std::optional<AmbienceDistance> distance,
                                          float gain, float low_pass_hz)
{
    return start_voice(path, gain, 1, position, VoiceGroup::ambience, 0, false, offset_seconds,
                       low_pass_hz, distance, true);
}

Mixer::VoiceId Mixer::start_voice(const std::filesystem::path& path, float gain, float pitch,
                                 std::optional<glm::vec3> position, VoiceGroup group, unsigned delay_ms,
                                 bool looping, double offset_seconds, float low_pass_hz,
                                 std::optional<AmbienceDistance> distance, bool require_seek,
                                 std::optional<std::size_t> footstep_gate, FootstepFilters filters)
{
    const auto [cue, occluded] = std::exchange(next_route, CueRoute{});
    if (!state_->ready || !valid_voice(gain, pitch, low_pass_hz) ||
        (position && !valid_point(*position)) || !std::isfinite(offset_seconds)) return 0;
    if (group == VoiceGroup::ambience && distance &&
        (!(distance->min_m > 0) || !(distance->max_m >= distance->min_m) ||
         !std::isfinite(distance->max_m))) return 0;
    if (group == VoiceGroup::kill || group == VoiceGroup::announcer) {
        stop(group);
    }
    auto& pool = group == VoiceGroup::ambience ? state_->ambience : state_->voices;
    Voice* free = nullptr;
    Voice* oldest = nullptr;
    Voice* oldest_feedback = nullptr;
    unsigned active_feedback = 0;
    for (auto& voice : pool) {
        if (voice.staged) continue;
        if (voice.serial && (ma_sound_at_end(&voice.sound) ||
                             (voice.retiring && !ma_sound_is_playing(&voice.sound)))) {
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
    if (footstep_gate && !free) return 0;
    // Upstream app/site/aim-audio/hit-feedback.mjs:41-66 @ f74986c.
    auto& voice = *(group == VoiceGroup::feedback && active_feedback >= 16 ? oldest_feedback :
                    free ? free : oldest);
    voice.reset();
    auto* engine = &state_->engine;
    auto* sound = &voice.sound;
    // Positioned voices always use the HRTF node; the miniaudio spatializer is only a fallback
    // if the custom node cannot be attached.
    bool use_hrtf = position.has_value();
    if (cue == Cue::low_ammo || (path.empty() && (cue == Cue::ads_in || cue == Cue::ads_out))) {
        if (ma_audio_buffer_ref_init(ma_format_f32, 1, state_->click.data(), state_->click.size(),
                                     &voice.click) != MA_SUCCESS) return 0;
        voice.click_init = true;
        voice.click.sampleRate = sample_rate;
        if (ma_sound_init_from_data_source(engine, &voice.click, MA_SOUND_FLAG_NO_SPATIALIZATION,
                                           nullptr, sound) != MA_SUCCESS) {
            voice.reset();
            return 0;
        }
    } else {
        auto flags = MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_DECODE |
            MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_WAIT_INIT;
        if (state_->preload_status(path) == MA_BUSY) {
            // A shot may arrive with the loadout change. Let the queued decoder initialize it.
            flags |= MA_RESOURCE_MANAGER_DATA_SOURCE_FLAG_ASYNC;
        }
        if (ma_resource_manager_data_buffer_init_w(ma_engine_get_resource_manager(engine), path.c_str(),
            flags, nullptr, &voice.file) != MA_SUCCESS) return 0;
        voice.file_init = true;
        if (ma_sound_init_from_data_source(engine, &voice.file, MA_SOUND_FLAG_NO_SPATIALIZATION,
                                           nullptr, sound) != MA_SUCCESS) {
            voice.reset();
            return 0;
        }
    }
    auto& room = occluded ? state_->enclosed : state_->outdoor;
    auto* gate = footstep_gate ? &state_->footstep_gates[*footstep_gate] : nullptr;
    const bool movement_foley = cue == Cue::step || cue == Cue::land || cue == Cue::jump;
    const bool send = !gate && room.ready && ((position && movement_foley) ||
        cue == Cue::fire || cue == Cue::alternate || cue == Cue::enemy);
    ma_node* target = gate ? &gate->node : send ? &room.base : ma_engine_get_endpoint(engine);
    const bool centered_filter = gate && !position && (low_pass_hz > 0.f || filters.high_pass_hz > 0.f ||
        filters.output_low_pass_hz > 0.f || filters.output_high_pass_hz > 0.f);
    if (use_hrtf || centered_filter) {
        voice.hrtf.reset_dsp();
        voice.hrtf.authored_high_pass.configure(filters.high_pass_hz, true);
        voice.hrtf.output_low_pass.configure(filters.output_low_pass_hz, false);
        voice.hrtf.output_high_pass.configure(filters.output_high_pass_hz, true);
        voice.hrtf.current_low_pass = 0.f;
        voice.hrtf.target_low_pass.store(low_pass_hz, std::memory_order_relaxed);
        voice.hrtf.shared = &state_->spatial;
        voice.hrtf.source.store(position.value_or(glm::vec3{}));
        voice.hrtf.centered = centered_filter;
        voice.hrtf.group = group;
        voice.hrtf.ambience_distance = distance;
        ma_uint32 ch_in[1] = {channels};
        ma_uint32 ch_out[1] = {channels};
        auto node_cfg = ma_node_config_init();
        node_cfg.vtable = &hrtf_vtable;
        node_cfg.pInputChannels = ch_in;
        node_cfg.pOutputChannels = ch_out;
        if (ma_node_init(ma_engine_get_node_graph(engine), &node_cfg, nullptr, &voice.hrtf.base) == MA_SUCCESS) {
            voice.hrtf_init = true;
            use_hrtf = ma_node_attach_output_bus(&voice.hrtf.base, 0, target, 0) == MA_SUCCESS &&
                       ma_node_attach_output_bus(sound, 0, &voice.hrtf.base, 0) == MA_SUCCESS;
        } else {
            use_hrtf = false;
        }
        if (!use_hrtf && gate) {
            voice.serial = ++state_->serial;
            voice.reset();
            return 0;
        }
        if (!use_hrtf) ma_sound_set_spatialization_enabled(sound, MA_TRUE);
    }
    if (!use_hrtf && send) ma_node_attach_output_bus(sound, 0, target, 0);
    if (!use_hrtf && gate && ma_node_attach_output_bus(sound, 0, target, 0) != MA_SUCCESS) {
        voice.serial = ++state_->serial;
        voice.reset();
        return 0;
    }
    voice.group = group;
    voice.category = group==VoiceGroup::announcer ? 2u : group==VoiceGroup::ambience ? 8u :
        movement_foley ? 1u :
        cue==Cue::fire || cue==Cue::alternate || cue==Cue::enemy || group==VoiceGroup::remote_fire ? 4u : 0u;
    voice.gain = gain;
    ma_sound_set_volume(sound, gain * state_->channel_gain(group,voice.category));
    ma_sound_set_pitch(sound, pitch);
    ma_sound_set_looping(sound, looping ? MA_TRUE : MA_FALSE);
    if (offset_seconds > 0) {
        ma_uint32 rate = 0;
        ma_uint64 length = 0;
        const bool known = ma_sound_get_data_format(sound, nullptr, nullptr, &rate, nullptr, 0) == MA_SUCCESS
            && rate && ma_sound_get_length_in_pcm_frames(sound, &length) == MA_SUCCESS && length;
        const double offset = offset_seconds * rate;
        bool sought = false;
        if (known && std::isfinite(offset) && (!require_seek || offset < length)) {
            const auto frame = static_cast<ma_uint64>(std::fmod(offset, double(length)));
            sought = ma_sound_seek_to_pcm_frame(sound, frame) == MA_SUCCESS;
        }
        if (require_seek && !sought) {
            voice.reset();
            return 0;
        }
    }
    if (position && !use_hrtf) {
        ma_sound_set_position(sound, position->x, position->y, position->z);
        if (group == VoiceGroup::ambience && distance) {
            ma_sound_set_min_distance(sound, distance->min_m);
            ma_sound_set_max_distance(sound, distance->max_m);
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
    if (gate) {
        voice.gate = gate;
        ++gate->users;
        voice.staged = true;
        return voice.serial = ++state_->serial;
    }
    if (ma_sound_start(sound) != MA_SUCCESS) {
        voice.reset();
        return 0;
    }
    voice.serial = ++state_->serial;
    if (voice.file_init) state_->retain_short_clip(path, *sound);
    return voice.serial;
}

void Mixer::stop(VoiceId id, unsigned fade_ms)
{
    if (!id) return;
    for (auto* pool : {&state_->voices, &state_->ambience}) {
        for (auto& voice : *pool) {
            if (voice.serial != id) continue;
            if (fade_ms && !ma_sound_at_end(&voice.sound)) {
                if (!voice.retiring) ma_sound_stop_with_fade_in_milliseconds(&voice.sound, fade_ms);
                voice.retiring = true;
            } else {
                voice.reset();
            }
            return;
        }
    }
}

void Mixer::move(VoiceId id, glm::vec3 position, float gain, float low_pass_hz)
{
    if (!id || !valid_point(position) || !valid_voice(gain, 1.f, low_pass_hz)) return;
    for (auto& voice : state_->ambience) {
        if (voice.serial != id) continue;
        if (voice.hrtf_init) {
            voice.hrtf.source.store(position);
            voice.hrtf.target_low_pass.store(low_pass_hz, std::memory_order_relaxed);
        }
        ma_sound_set_position(&voice.sound, position.x, position.y, position.z);
        voice.gain = gain;
        ma_sound_set_volume(&voice.sound, gain * state_->channel_gain(voice.group, voice.category));
        break;
    }
}

unsigned Mixer::active_voices() const
{
    unsigned count = 0;
    for (auto& voice : state_->voices)
        if (voice.serial && !ma_sound_at_end(&voice.sound)) ++count;
    return count;
}

void Mixer::stop(bool keep_ambience)
{
    for (auto& voice : state_->voices) {
        voice.reset();
    }
    if (!keep_ambience) stop(VoiceGroup::ambience);
    state_->outdoor.clear = state_->enclosed.clear = true;
}

Mixer::VoiceId Mixer::voices_started() const
{
    return state_->serial;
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
        if (voice.serial && voice.group == group && !voice.retiring) {
            voice.retiring = true;
            ma_sound_set_fade_in_milliseconds(&voice.sound, -1, 0, milliseconds);
            ma_sound_set_stop_time_in_milliseconds(&voice.sound,
                ma_engine_get_time_in_milliseconds(&state_->engine) + milliseconds + 20);
        }
    }
}

void Mixer::limit_remote_fire(unsigned tag, glm::vec3 position, unsigned limit)
{
    constexpr float same_shooter_m = 3.f;
    constexpr unsigned fade_ms = 40;
    if (!state_->ready) return;
    Voice* oldest = nullptr;
    unsigned active = 0;
    for (auto& voice : state_->voices) {
        if (!voice.serial || voice.tag != tag || voice.retiring || ma_sound_at_end(&voice.sound) ||
            glm::distance(voice.hrtf.source.load(), position) > same_shooter_m) continue;
        ++active;
        if (!oldest || voice.serial < oldest->serial) oldest = &voice;
    }
    if (!oldest || active < limit) return;
    ma_sound_stop_with_fade_in_milliseconds(&oldest->sound, fade_ms);
    oldest->retiring = true;
}

void Mixer::tag_last_voice(unsigned tag)
{
    for (auto& voice : state_->voices) {
        if (voice.serial == state_->serial) voice.tag = tag;
    }
}

void Mixer::move(VoiceGroup group, glm::vec3 position, float gain,
                 std::optional<float> low_pass_hz, std::optional<float> pitch)
{
    if (!valid_point(position) || !valid_voice(gain, pitch.value_or(1.f), low_pass_hz.value_or(0.f))) return;
    for (auto& voice : state_->voices) {
        if (voice.serial && voice.group == group && !voice.retiring) {
            if (voice.hrtf_init) {
                voice.hrtf.source.store(position);
                if (low_pass_hz) voice.hrtf.target_low_pass.store(*low_pass_hz, std::memory_order_relaxed);
            } else {
                ma_sound_set_position(&voice.sound, position.x, position.y, position.z);
            }
            if (pitch) ma_sound_set_pitch(&voice.sound, *pitch);
            voice.gain = gain;
            ma_sound_set_volume(&voice.sound, gain * state_->channel_gain(group,voice.category));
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

std::optional<Loudness> measure_loudness(const std::filesystem::path& path)
{
    ma_decoder decoder{};
    auto config = ma_decoder_config_init(ma_format_f32, Mixer::channels, Mixer::sample_rate);
    if (ma_decoder_init_file_w(path.c_str(), &config, &decoder) != MA_SUCCESS) return std::nullopt;
    constexpr ma_uint64 window = Mixer::sample_rate / 20;
    std::vector<float> samples(window * Mixer::channels);
    Loudness result;
    ma_uint64 read{};
    while (ma_decoder_read_pcm_frames(&decoder, samples.data(), window, &read) == MA_SUCCESS && read) {
        double sum{};
        for (ma_uint64 i = 0; i < read * Mixer::channels; ++i) {
            result.peak = (std::max)(result.peak, std::abs(samples[i]));
            sum += double(samples[i]) * samples[i];
        }
        result.window_rms = (std::max)(result.window_rms,
                                     float(std::sqrt(sum / double(window * Mixer::channels))));
    }
    ma_decoder_uninit(&decoder);
    if (result.peak <= 0) return std::nullopt;
    return result;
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
