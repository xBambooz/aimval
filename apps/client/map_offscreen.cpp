#include "map_offscreen.hpp"
#include "capture_action_clock.hpp"
#include "frame_profile.hpp"
#include "av/render/scene_target.hpp"
#include "av/render/ab_switch.hpp"

#include "client.hpp"
#include "drill_draw.hpp"
#include "alloc_probe.hpp"
#include "agents/agent_renderer.hpp"
#include "agents/ground_shadows.hpp"
#include "map_session.hpp"
#include "av/sim/weapons.hpp"
#include "av/core/file_layers.hpp"
#include "av/core/json.hpp"
#include "crosshair.hpp"
#include "ingame_hud.hpp"

#include <d3d11sdklayers.h>
#include <wincodec.h>

#include <algorithm>
#include <numbers>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>

namespace aimval {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
using nlohmann::json;

constexpr unsigned default_width = 2560;
constexpr unsigned default_height = 1440;
constexpr auto format = DXGI_FORMAT_R8G8B8A8_UNORM;

std::string shot_weapon_id(const fs::path& root, const std::wstring& viewmodel, const json& weapons)
{
    const auto id = fs::path(viewmodel).string();
    if (id == "viewmodel") return "vandal";

    const auto registry_path = av::data_file(root, "data/skins/registry.json");
    if (fs::is_regular_file(registry_path)) {
        const auto registry = av::read_json(registry_path);
        for (const auto& skin : registry.at("skins")) {
            if (skin.at("family") == id || std::ranges::any_of(skin.at("variants"), [&](const auto& variant) {
                    return variant.at("id") == id;
                })) {
                return skin.at("weapon");
            }
        }
    }

    const auto tokens = "-" + id + "-";
    for (const auto& weapon : weapons) {
        const auto stem = weapon.at("id").get<std::string>();
        if (tokens.find("-" + stem + "-") != std::string::npos) return stem;
    }
    return id;
}

void require(HRESULT status, const char* message)
{
    if (FAILED(status)) {
        throw std::runtime_error(std::string(message) + " (" + std::to_string(status) + ")");
    }
}

class Offscreen {
public:
    Offscreen(bool debug, unsigned target_width, unsigned target_height);
    std::vector<unsigned char> pixels() const;
    void check_debug() const;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11RenderTargetView> target;

private:
    ComPtr<ID3D11Texture2D> color_;
};

Offscreen::Offscreen(bool debug, unsigned target_width, unsigned target_height)
{
    require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        debug ? D3D11_CREATE_DEVICE_DEBUG : 0, nullptr, 0, D3D11_SDK_VERSION,
        &device, nullptr, &context), debug ? "Create D3D11 debug device" : "Create D3D11 device");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = target_width;
    desc.Height = target_height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    require(device->CreateTexture2D(&desc, nullptr, &color_), "Create offscreen texture");
    require(device->CreateRenderTargetView(color_.Get(), nullptr, &target), "Create offscreen RTV");
}

std::vector<unsigned char> read_pixels(ID3D11Device* device, ID3D11DeviceContext* context,
                                       ID3D11Texture2D* color)
{
    D3D11_TEXTURE2D_DESC desc;
    color->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    require(device->CreateTexture2D(&desc, nullptr, &staging), "Create readback texture");
    const auto stride = static_cast<std::size_t>(desc.Width) * 4;
    std::vector<unsigned char> bytes(stride * desc.Height);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->CopyResource(staging.Get(), color);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    require(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read offscreen texture");
    const auto* data = static_cast<const unsigned char*>(mapped.pData);
    for (unsigned row = 0; row < desc.Height; ++row) {
        std::copy_n(data + static_cast<std::size_t>(row) * mapped.RowPitch, stride,
                    bytes.data() + row * stride);
    }
    context->Unmap(staging.Get(), 0);
    return bytes;
}

std::vector<unsigned char> Offscreen::pixels() const
{
    return read_pixels(device.Get(), context.Get(), color_.Get());
}

void Offscreen::check_debug() const
{
    ComPtr<ID3D11InfoQueue> queue;
    if (FAILED(device.As(&queue))) {
        return;
    }
    for (UINT64 i = 0; i < queue->GetNumStoredMessages(); ++i) {
        SIZE_T size{};
        require(queue->GetMessage(i, nullptr, &size), "Get D3D11 debug message size");
        std::vector<unsigned char> memory(size);
        auto* message = reinterpret_cast<D3D11_MESSAGE*>(memory.data());
        require(queue->GetMessage(i, message, &size), "Read D3D11 debug message");
        if (message->Severity == D3D11_MESSAGE_SEVERITY_ERROR ||
            message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION ||
            message->Severity == D3D11_MESSAGE_SEVERITY_WARNING) {
            throw std::runtime_error(std::string("D3D11 debug: ") + message->pDescription);
        }
    }
}

#ifdef _WIN32
class ComApartment {
public:
    ComApartment()
    {
        require(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize WIC COM apartment");
    }
    ~ComApartment() { CoUninitialize(); }
};

void save_png(const fs::path& file, std::vector<unsigned char> pixels, unsigned w, unsigned h)
{
    ComApartment apartment;
    ComPtr<IWICImagingFactory> wic;
    require(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&wic)), "Create WIC factory");
    ComPtr<IWICStream> stream;
    require(wic->CreateStream(&stream), "Create PNG stream");
    require(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE), "Open PNG path");
    ComPtr<IWICBitmapEncoder> encoder;
    require(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Create PNG encoder");
    require(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Initialize PNG encoder");
    ComPtr<IWICBitmapFrameEncode> frame;
    require(encoder->CreateNewFrame(&frame, nullptr), "Create PNG frame");
    require(frame->Initialize(nullptr), "Initialize PNG frame");
    require(frame->SetSize(w, h), "Set PNG size");
    WICPixelFormatGUID pixel_format = GUID_WICPixelFormat32bppBGRA;
    require(frame->SetPixelFormat(&pixel_format), "Set PNG format");
    if (pixel_format != GUID_WICPixelFormat32bppBGRA) {
        throw std::runtime_error("PNG encoder rejected BGRA output");
    }
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        std::swap(pixels[i], pixels[i + 2]);
    }
    require(frame->WritePixels(h, w * 4, static_cast<UINT>(pixels.size()), pixels.data()),
            "Write PNG pixels");
    require(frame->Commit(), "Finish PNG frame");
    require(encoder->Commit(), "Finish PNG");
}
#else
void save_png(const fs::path& file, std::vector<unsigned char> pixels, unsigned w, unsigned h)
{
    if (!av::write_png(file, static_cast<int>(w), static_cast<int>(h), pixels))
        throw std::runtime_error("Cannot write " + file.string());
}
#endif

void write_json(const fs::path& file, const json& report)
{
    std::ofstream output(file);
    output << report.dump(2) << '\n';
    output.close();
    if (!output) {
        throw std::runtime_error("Cannot write " + file.string());
    }
}

json adapter_name(ID3D11Device* device)
{
    ComPtr<IDXGIDevice> dxgi;
    require(device->QueryInterface(IID_PPV_ARGS(&dxgi)), "Query DXGI device");
    ComPtr<IDXGIAdapter> adapter;
    require(dxgi->GetAdapter(&adapter), "Get DXGI adapter");
    DXGI_ADAPTER_DESC desc;
    require(adapter->GetDesc(&desc), "Get DXGI adapter name");
    const auto size = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0,
                                          nullptr, nullptr);
    if (size <= 1) {
        throw std::runtime_error("Cannot convert GPU name to UTF-8");
    }
    std::string name(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name.data(), size, nullptr, nullptr);
    name.pop_back();
    return name;
}

void check_turn(const Offscreen& output, av::StaticMap& map, const MapPose& pose,
                const Options& options, const fs::path& root, unsigned width, unsigned height)
{
    auto* device = output.device.Get();
    auto* context = output.context.Get();
    av::SceneTarget scene;
    scene.reset(device, width, height, options.map_video.samples, options.anti_aliasing == 1);
    auto video = options.map_video;
    video.samples = 1;
    // Isolate image processing from culling and animated map effects.
    video.map_culling = false;
    video.map_vfx = false;
    video.vfx_seconds = std::max(0.f, video.vfx_seconds);
    std::optional<av::Viewmodel> viewmodel;
    auto weapon = options.weapon_view;
    weapon.anisotropy = video.anisotropy;
    weapon.valorant_lighting = video.valorant_lighting;
    weapon.native_graph_frame = !weapon.is_melee;
    if (!options.viewmodel.empty()) {
        const auto pack = viewmodel_pack(root, options.viewmodel);
        viewmodel.emplace(device, pack, root, pack.stem().string());
    }
    const auto read = [&] {
        scene.finish(context, output.target.Get());
        return output.pixels();
    };
    struct FramePixels {
        std::vector<unsigned char> world;
        std::vector<unsigned char> composite;
    };
    const auto draw = [&](const av::MapCamera& camera) {
        (void)map.draw(context, scene.target(), width, height, camera, pose.environment, video, false);
        FramePixels frame{read(), {}};
        if (viewmodel) {
            weapon.world_camera = camera;
            if (weapon.valorant_lighting)
                weapon.map_lighting = map.viewmodel_lighting(camera, pose.environment, video);
            viewmodel->draw(context, scene.target(), width, height, weapon);
            frame.composite = read();
        }
        return frame;
    };
    const auto& directory = *options.output;
    fs::create_directories(directory);
    draw(pose.camera);
    const auto reference = draw(pose.camera);
    const auto save = [&](const std::string& name, const FramePixels& frame) {
        save_png(directory / (name + ".png"), frame.world, width, height);
        if (viewmodel)
            save_png(directory / ("viewmodel-" + name + ".png"), frame.composite, width, height);
    };
    save("stationary", reference);
    const auto diff = [&](const FramePixels& frame, bool weapon_pixels) {
        const auto& before = weapon_pixels ? reference.composite : reference.world;
        const auto& after = weapon_pixels ? frame.composite : frame.world;
        std::size_t changed{};
        std::size_t compared{};
        std::uint64_t absolute{};
        for (std::size_t i = 0; i < before.size(); i += 4) {
            // Use the union of pixels the weapon draw modifies in the two frames.
            if (weapon_pixels && std::equal(before.data() + i, before.data() + i + 4, reference.world.data() + i) &&
                std::equal(after.data() + i, after.data() + i + 4, frame.world.data() + i)) continue;
            ++compared;
            unsigned error{};
            for (std::size_t channel = 0; channel < 3; ++channel)
                error += std::abs(after[i + channel] - before[i + channel]);
            changed += error != 0 || after[i + 3] != before[i + 3];
            absolute += error;
        }
        return json{{"compared_pixels", compared}, {"changed_pixels", changed},
                    {"rgb_mean_absolute_error", compared ? double(absolute) / (3.0 * compared) : 0.0}};
    };
    json report{{"adapter", adapter_name(device)}, {"width", width}, {"height", height},
                {"samples", scene.samples()}, {"fov_16_9", pose.camera.fov_16_9},
                {"eye", pose.camera.eye}, {"yaw_rad", pose.camera.yaw},
                {"pitch_rad", pose.camera.pitch}, {"roll_rad", pose.camera.roll},
                {"map_render_scale", video.scale},
                {"turn_interval_ms", 1000.0 / 480}, {"turns", json::array()}};
    for (const int speed : {300, 1000, 3000}) {
        auto earlier = pose.camera;
        const float angle = speed * (std::numbers::pi_v<float> / (180 * 480));
        earlier.yaw -= angle;
        const auto name = std::to_string(speed);
        const auto preceding = draw(earlier);
        const auto pixels = draw(pose.camera);
        json turn{{"degrees_per_second", speed}, {"yaw_delta_rad", angle},
                  {"preceding", diff(preceding, false)}, {"rerender", diff(pixels, false)}};
        if (viewmodel) {
            turn["viewmodel_preceding"] = diff(preceding, true);
            turn["viewmodel_rerender"] = diff(pixels, true);
        }
        save("preceding-" + name, preceding);
        save("rerender-" + name, pixels);
        report["turns"].push_back(std::move(turn));
    }
    write_json(directory / "turns.json", report);
    output.check_debug();
}

ComPtr<ID3D11Query> query(ID3D11Device* device, D3D11_QUERY kind)
{
    const D3D11_QUERY_DESC desc{kind, 0};
    ComPtr<ID3D11Query> result;
    require(device->CreateQuery(&desc, &result), "Create timestamp query");
    return result;
}

template <typename T>
T get_query(ID3D11DeviceContext* context, ID3D11Query* query)
{
    T value{};
    const auto end = Clock::now() + std::chrono::seconds(20);
    HRESULT status;
    while ((status = context->GetData(query, &value, sizeof(value),
                                       D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE) {
        if (Clock::now() >= end) {
            throw std::runtime_error("Timed out waiting for GPU timestamp");
        }
        std::this_thread::yield();
    }
    require(status, "Read GPU timestamp");
    return value;
}

double median(std::vector<double> samples)
{
    if (samples.empty()) {
        return 0;
    }
    std::ranges::sort(samples);
    const auto mid = samples.size() / 2;
    return samples.size() % 2 ? samples[mid] : (samples[mid - 1] + samples[mid]) / 2;
}

double mean(const std::vector<double>& samples)
{
    if (samples.empty()) {
        return 0;
    }
    double total = 0;
    for (const auto value : samples) {
        total += value;
    }
    return total / static_cast<double>(samples.size());
}

// Nearest-rank percentile: the value at rank ceil(fraction * count).
double percentile(std::vector<double> samples, double fraction)
{
    if (samples.empty()) {
        return 0;
    }
    std::ranges::sort(samples);
    const auto rank = static_cast<std::size_t>(std::ceil(fraction * samples.size()));
    return samples[std::min(samples.size() - 1, rank == 0 ? 0 : rank - 1)];
}

json pass_table(const std::vector<av::MapPassSample>& samples)
{
    auto table = json::object();
    for (unsigned index = 0; index < av::map_pass_count; ++index) {
        std::vector<double> values;
        for (const auto& sample : samples) {
            if (sample.pass_ms[index] >= 0) {
                values.push_back(sample.pass_ms[index]);
            }
        }
        table[av::map_pass_name(static_cast<av::MapPass>(index))] = {
            {"samples", values.size()},
            {"frames", samples.size()},
            {"p50_ms", percentile(values, .5)},
            {"p99_ms", percentile(values, .99)},
            {"mean_ms", mean(values)},
        };
    }
    return table;
}

double barrier_time([[maybe_unused]] const av::MapVideo& video)
{
    return 0.0;
}

json benchmark(const Offscreen& output, av::StaticMap& map, const std::vector<MapPose>& poses,
               const av::MapVideo& video, bool pvs, bool hold_poses,
               unsigned width, unsigned height,
               av::AllocDelta* out_warmup_alloc = nullptr,
               std::vector<av::AllocDelta>* out_run_allocs = nullptr,
               DrillDraw* barrier_draw = nullptr, const av::net::DeathmatchBoundary* boundary = nullptr,
               const av::net::DeathmatchWallState* walls = nullptr,
               av::agents::Renderer* agents = nullptr, std::span<const av::agents::Instance> actors = {})
{
    using Milliseconds = std::chrono::duration<double, std::milli>;
    constexpr unsigned frames = 240;
    constexpr unsigned warmup = 80;
    auto* device = output.device.Get();
    auto* context = output.context.Get();
    // A fresh query slot per frame means no slot is reused before its data is harvested, so the
    // draw path never waits on a previous frame.
    av::MapGpuProfiler profiler(device, frames);
    profiler.set_detail(barrier_draw != nullptr);
    double barrier_cpu_ms = 0;
    const auto draw = [&](unsigned i) {
        // Hold each view long enough to measure steady-state rendering between camera cuts.
        const auto index = hold_poses ? i * poses.size() / frames : i;
        const auto& pose = poses[index % poses.size()];
        av::MapOpaquePass barrier_pass;
        if (barrier_draw) {
            barrier_pass = [&](auto* target, auto* depth, unsigned w, unsigned h) {
                const auto begin = Clock::now();
                if (boundary || walls) barrier_draw->draw_deathmatch_barrier(context, target, depth, w, h,
                    pose.camera, boundary, walls, barrier_time(video));
                barrier_cpu_ms = Milliseconds(Clock::now() - begin).count();
            };
        } else if (agents) {
            barrier_pass = [&](auto* target, auto* depth, unsigned w, unsigned h) {
                agents->draw(context, target, depth, w, h, pose.camera, pose.environment,
                             true, i / 60., actors, video.anisotropy, nullptr, true);
            };
        }
        return map.draw(context, output.target.Get(), width, height, pose.camera,
                        pose.environment, video, pvs, -1, barrier_pass, nullptr, &profiler);
    };
    const auto alloc_warmup_before = av::take_alloc_snapshot();
    for (unsigned i = 0; i < warmup; ++i) {
        (void)draw(i);
    }
    auto ready = query(device, D3D11_QUERY_EVENT);
    context->End(ready.Get());
    context->Flush();
    (void)get_query<BOOL>(context, ready.Get());
    profiler.reset(context);
    const auto alloc_warmup_after = av::take_alloc_snapshot();
    if (out_warmup_alloc) {
        *out_warmup_alloc = av::diff_alloc_snapshot(alloc_warmup_before, alloc_warmup_after);
    }

    json runs = json::array();
    std::vector<double> fps;
    std::vector<double> cpu;
    std::vector<double> gpu;
    for (unsigned run = 0; run < 3; ++run) {
        std::vector<double> cpu_frames;
        std::vector<double> barrier_cpu, barrier_gpu;
        cpu_frames.reserve(frames);
        const auto alloc_before = av::take_alloc_snapshot();
        av::MapDrawStats counts;
        const auto first_sample = profiler.samples().size();
        const auto start = Clock::now();
        for (unsigned i = 0; i < frames; ++i) {
            const auto before = Clock::now();
            const auto frame = draw(i);
            cpu_frames.push_back(Milliseconds(Clock::now() - before).count());
            if (barrier_draw) barrier_cpu.push_back(barrier_cpu_ms);
            counts.drawn += frame.drawn;
            counts.pvs_hidden += frame.pvs_hidden;
            counts.frustum_hidden += frame.frustum_hidden;
            counts.triangles += frame.triangles;
            counts.shadow_passes += frame.shadow_passes;
            counts.opaque_draw_calls += frame.opaque_draw_calls;
            counts.opaque_draws_saved += frame.opaque_draws_saved;
        }
        context->Flush();
        profiler.collect(context, true);
        const double elapsed = Milliseconds(Clock::now() - start).count();
        std::vector<double> gpu_frames;
        const auto alloc_after = av::take_alloc_snapshot();
        if (out_run_allocs) {
            out_run_allocs->push_back(av::diff_alloc_snapshot(alloc_before, alloc_after));
        }
        gpu_frames.reserve(frames);
        for (std::size_t i = first_sample; i < profiler.samples().size(); ++i) {
            gpu_frames.push_back(profiler.samples()[i].span_ms);
            if (barrier_draw)
                barrier_gpu.push_back(profiler.samples()[i].pass_ms[static_cast<unsigned>(av::MapPass::map_post_opaque)]);
        }
        const auto run_summary =
            av::summarize_benchmark_run(frames, elapsed, cpu_frames, gpu_frames);
        // fps measures wall-clock throughput (including Flush/collect); cpu_1pct_low_fps and
        // gpu_1pct_low_fps measure StaticMap::draw CPU submit and MapGpuProfiler span_ms tails.
        fps.push_back(run_summary.fps);
        gpu.push_back(run_summary.gpu.p50_ms);
        cpu.push_back(run_summary.cpu.p50_ms);
        runs.push_back({{"fps", fps.back()}, {"gpu_frame_ms", gpu.back()},
                        {"cpu_frame_ms", cpu.back()}, {"total_ms", elapsed},
                        {"cpu_p50_ms", run_summary.cpu.p50_ms},
                        {"cpu_p95_ms", run_summary.cpu.p95_ms},
                        {"cpu_p99_ms", run_summary.cpu.p99_ms},
                        {"cpu_worst_ms", run_summary.cpu.worst_ms},
                        {"cpu_1pct_low_fps", run_summary.cpu.one_percent_low_fps},
                        {"gpu_p50_ms", run_summary.gpu.p50_ms},
                        {"gpu_p95_ms", run_summary.gpu.p95_ms},
                        {"gpu_p99_ms", run_summary.gpu.p99_ms},
                        {"gpu_worst_ms", run_summary.gpu.worst_ms},
                        {"gpu_1pct_low_fps", run_summary.gpu.one_percent_low_fps},
                        {"pass_samples", profiler.samples().size() - first_sample},
                        {"batches_per_frame", double(counts.drawn) / frames},
                        {"opaque_draw_calls_per_frame", double(counts.opaque_draw_calls) / frames},
                        {"opaque_draws_saved_per_frame", double(counts.opaque_draws_saved) / frames},
                        {"pvs_hidden_per_frame", double(counts.pvs_hidden) / frames},
                        {"frustum_hidden_per_frame", double(counts.frustum_hidden) / frames},
                        {"triangles_per_frame", double(counts.triangles) / frames},
                        {"shadow_passes_per_frame", double(counts.shadow_passes) / frames}});
        if (barrier_draw) {
            runs.back()["barrier"] = {{"cpu_p50_ms", percentile(barrier_cpu, .50)},
                                      {"cpu_p95_ms", percentile(barrier_cpu, .95)},
                                      {"gpu_p50_ms", percentile(barrier_gpu, .50)},
                                      {"gpu_p95_ms", percentile(barrier_gpu, .95)}};
        }
    }
    return {{"width", width}, {"height", height}, {"samples", video.samples},
            {"render_scale", video.scale}, {"pvs", pvs}, {"reflex", "off"},
            {"shadows", video.shadows}, {"shadow_cascades", video.shadow_cascades},
            {"ssao", false}, {"cache_far_shadow", video.cache_far_shadow},
            {"hold_poses", hold_poses},
            {"frames_per_run", frames}, {"warmup_frames", warmup},
            {"adapter", adapter_name(device)}, {"median_fps", median(fps)},
            {"median_gpu_frame_ms", median(gpu)}, {"median_cpu_frame_ms", median(cpu)},
            {"passes", pass_table(profiler.samples())},
            {"profiler", {{"samples", profiler.samples().size()},
                          {"begun_frames", profiler.begun_frames()},
                          {"recorded_frames", profiler.recorded_frames()},
                          {"skipped_frames", profiler.skipped_frames()},
                          {"disjoint_frames", profiler.disjoint_frames()},
                          {"wait_failures", profiler.wait_failures()}}},
            {"runs", std::move(runs)}};
}

// The authored poses plus standing eyes sampled from baked PVS cells, four headings each.
std::vector<MapPose> pvs_probes(const std::filesystem::path& path,
                                const std::vector<MapPose>& poses, unsigned eyes)
{
    constexpr float quarter = 1.5707964f;
    auto probes = poses;
    for (const auto& eye : av::sample_pvs_eyes(path, eyes)) {
        for (unsigned heading = 0; heading < 4; ++heading) {
            auto probe = poses.front();
            probe.camera.eye = eye;
            probe.camera.yaw = quarter * static_cast<float>(heading);
            probe.camera.pitch = heading % 2 ? -.2f : .1f;
            probes.push_back(probe);
        }
    }
    return probes;
}

json verify_pvs(const Offscreen& output, av::StaticMap& map, const std::vector<MapPose>& poses,
                const av::MapVideo& video)
{
    auto result = json::array();
    for (const auto& pose : poses) {
        const auto draw = [&](bool pvs) {
            return map.draw(output.context.Get(), output.target.Get(), default_width, default_height,
                            pose.camera, pose.environment, video, pvs);
        };
        const auto stats = draw(true);
        const auto visible = output.pixels();
        json culprits = json::array();
        (void)draw(false);
        const auto baseline = output.pixels();
        unsigned changed_pixels = 0;
        for (std::size_t i = 0; i < visible.size(); i += 4) {
            changed_pixels += !std::equal(visible.begin() + i, visible.begin() + i + 4,
                                          baseline.begin() + i);
        }
        if (changed_pixels) {
            // Name the hidden batches whose forced drawing alone changes the picture.
            for (const auto index : map.pvs_hidden_batches(pose.camera.eye)) {
                (void)map.draw(output.context.Get(), output.target.Get(), default_width, default_height,
                               pose.camera, pose.environment, video, true,
                               static_cast<int>(index));
                const auto forced = output.pixels();
                if (forced != visible) {
                    const auto box = map.batch_bounds(index);
                    const auto gap_axis = [](float center, float extent, float eye) {
                        return std::max(0.f, std::abs(center - eye) - extent);
                    };
                    const float gx = gap_axis(box[0], box[3], pose.camera.eye[0]);
                    const float gy = gap_axis(box[1], box[4], pose.camera.eye[1]);
                    const float gz = gap_axis(box[2], box[5], pose.camera.eye[2]);
                    const auto gap = std::sqrt(gx * gx + gy * gy + gz * gz);
                    culprits.push_back({{"label", map.batch_label(index)}, {"gap", gap}});
                }
            }
        }
        result.push_back({{"eye", pose.camera.eye}, {"yaw", pose.camera.yaw},
                          {"counts", draw_counts(stats)}, {"changed_pixels", changed_pixels},
                          {"culled_but_visible", std::move(culprits)}});
    }
    return result;
}

// Renders options.sequence: {"fps", "seconds", "out", "events": [{"t", "viewmodel", "melee",
// "held", "inspect", "reload", "fire", "heavy", "agent", "ability", "kills", "ads"}], "camera": {"velocity": [x, y, z], "yaw_rate", "tick_hz"}}.
// Each frame builds the same ViewmodelInput fields a drill fills from its clock, so the clip,
// emission and effect timing match play. The optional camera block moves the eye in metres per
// second and turns it in degrees per second, in one process so per-frame render state (the far
// shadow cache) carries over. A tick_hz holds the camera still between ticks of that rate, as an
// unsmoothed network camera does (docs/NEAR_CAMERA_FLICKER_SPEC.md).
template <class Pose>
void render_sequence(Offscreen& output, av::StaticMap& map, Pose& pose,
                     const av::ViewmodelInput& base, const Options& options, const fs::path& root,
                     unsigned width, unsigned height, const av::MapOpaquePass& draw_agent = {},
                     av::agents::GroundShadows* agent_shadows = nullptr,
                     const av::agents::Instance* agent = nullptr)
{
    const auto script = av::read_json(*options.sequence);
    const double fps = script.value("fps", 60.0);
    const double length = script.at("seconds").get<double>();
    const fs::path out = script.at("out").get<std::string>();
    if (fps <= 0 || fps > 240 || length <= 0 || length > 120) {
        throw std::runtime_error("--sequence needs fps up to 240 and seconds up to 120");
    }
    fs::create_directories(out);
    auto events = script.value("events", json::array());
    const auto motion = script.value("camera", json::object());
    const auto velocity = motion.value("velocity", std::array<double, 3>{});
    const double yaw_rate = motion.value("yaw_rate", 0.0);
    const double tick_hz = motion.value("tick_hz", 0.0);
    if (tick_hz < 0 || tick_hz > 1000) throw std::runtime_error("--sequence tick_hz must be 0 to 1000");
    struct CameraKey { double time; std::array<float, 3> offset; };
    std::vector<CameraKey> camera_keys;
    for (const auto& key : motion.value("offsets", json::array())) {
        const auto at = key.at("t").get<double>();
        const auto offset = key.at("offset").get<std::array<float, 3>>();
        if (at < 0 || !std::isfinite(at) || !std::ranges::all_of(offset, [](auto n) { return std::isfinite(n); }) ||
            (!camera_keys.empty() && at <= camera_keys.back().time)) {
            throw std::runtime_error("Sequence camera offsets must have increasing finite times and finite positions");
        }
        camera_keys.push_back({at, offset});
    }
    const auto start = pose.camera;
    // Explicit frame indices keep simulated recoil runs small without skipping weapon ticks.
    const auto frame_samples = script.value("frame_samples", std::vector<unsigned>{});
    const bool simulate_weapon = script.value("simulate_weapon", false);
    const bool legacy_ads = script.value("legacy_ads", false);
    std::optional<av::sim::WeaponRules> rules;
    if (simulate_weapon) {
        rules.emplace(av::sim::WeaponRules::load(root / "data/rulesets/upstream-weapons.json",
                                                root / "data/rulesets/upstream.json"));
    }
    const av::sim::WeaponDefinition* definition = nullptr;
    av::sim::WeaponState gun;
    av::sim::ShotRandom random(1);
    av::sim::WeaponInput trigger;
    trigger.limitedAmmo = false;
    trigger.captureLegacyCameraFollow = legacy_ads;
    int zoom = 0;
    std::int64_t tick = 0;
    auto scope_hud = simulate_weapon ? std::make_unique<av::Crosshair>(output.device.Get(), root, true)
                                    : nullptr;
    std::stable_sort(events.begin(), events.end(), [](const json& a, const json& b) {
        return a.at("t").get<double>() < b.at("t").get<double>();
    });

    std::map<std::string, std::unique_ptr<av::Viewmodel>> models;
    av::Viewmodel* model{};
    bool melee{};
    double equip_start{};
    CaptureActionClock actions;
    std::optional<double> fire_at;
    std::string active_viewmodel;
    std::optional<json> sequence_weapons;
    bool heavy{};
    double ability_at{};
    std::string ability;
    std::uint32_t ability_serial{};

    av::SceneTarget scene;
    scene.reset(output.device.Get(), width, height, options.map_video.samples,
                options.anti_aliasing == 1);
    auto video = options.map_video;
    video.samples = 1;
    auto view = base;
    view.valorant_lighting = options.map_video.valorant_lighting;
    if (view.valorant_lighting) {
        view.map_lighting = map.viewmodel_lighting(pose.camera, pose.environment, video);
    }
    // Static screenshot shot ages are not a clock for a moving sequence.
    view.fixed_fire_pose = false;
    const auto reload_duration = [&]() -> double {
        if (!model || active_viewmodel.empty() || melee) {
            throw std::runtime_error("Sequence reload needs an equipped reloadable weapon");
        }
        if (!sequence_weapons) {
            sequence_weapons = av::read_json(root / "data/rulesets/upstream-weapons.json").at("weapons");
        }
        const auto id = shot_weapon_id(root, fs::path(active_viewmodel).wstring(), *sequence_weapons);
        const auto weapon = std::ranges::find_if(*sequence_weapons,
            [&](const auto& entry) { return entry.at("id") == id; });
        if (weapon == sequence_weapons->end() || !weapon->contains("reloadSeconds") ||
            !weapon->at("reloadSeconds").is_number()) {
            throw std::runtime_error("Sequence has no reload duration for " + id);
        }
        return weapon->at("reloadSeconds").template get<double>();
    };
    std::size_t next = 0;
    const auto frames = static_cast<unsigned>(std::llround(length * fps));
    for (unsigned frame = 0; frame < frames; ++frame) {
        const double t = frame / fps;
        for (; next < events.size() && events[next].at("t").get<double>() <= t + 1e-9; ++next) {
            const auto& e = events[next];
            const double at = e.at("t").get<double>();
            if (e.contains("viewmodel")) {
                const auto id = e.at("viewmodel").get<std::string>();
                auto& slot = models[id];
                if (!slot) {
                    const auto pack = viewmodel_pack(root, fs::path(id).wstring());
                    const auto path_utf8 = pack.u8string();
                    std::fprintf(stderr, "Sequence viewmodel %s -> %s\n", id.c_str(),
                        reinterpret_cast<const char*>(path_utf8.c_str()));
                    slot = std::make_unique<av::Viewmodel>(output.device.Get(), pack, root,
                                                           pack.stem().string());
                }
                model = slot.get();
                active_viewmodel = id;
                melee = e.value("melee", false);
                equip_start = e.value("held", false) ? at - 100 : at;
                actions.reset();
                fire_at.reset();
                if (rules && !melee) {
                    if (!sequence_weapons) {
                        sequence_weapons = av::read_json(root / "data/rulesets/upstream-weapons.json").at("weapons");
                    }
                    definition = &rules->weapon(shot_weapon_id(root, fs::path(id).wstring(), *sequence_weapons));
                    gun = av::sim::equip_weapon(*definition);
                } else {
                    definition = nullptr;
                }
            }
            if (e.contains("zoom")) zoom = e.at("zoom").get<int>();
            if (e.contains("fire_held")) trigger.fire = trigger.holdFire = e.at("fire_held").get<bool>();
            actions.advance(at);
            if (e.value("inspect", false)) actions.inspect(at);
            if (e.value("reload", false) && !actions.reload(at, reload_duration())) {
                throw std::runtime_error("Invalid sequence reload duration");
            }
            if (e.contains("agent")) view.arms_agent = e.at("agent").get<std::string>();
            if (e.contains("ability")) { // An ability table key; "" hands the item back.
                if (e.at("ability").get<std::string>().empty() && !ability.empty()) equip_start = at;
                ability = e.at("ability").get<std::string>();
                ability_at = at;
                ++ability_serial;
            }
            view.forward_speed = e.value("forward_speed", view.forward_speed);
            view.right_speed = e.value("right_speed", view.right_speed);
            if (e.contains("forward_speed") || e.contains("right_speed")) {
                const auto speed = std::hypot(view.forward_speed, view.right_speed);
                view.moving = speed / view.run_speed;
            }
            view.vertical_speed = e.value("vertical_speed", view.vertical_speed);
            view.grounded = e.value("grounded", view.grounded);
            view.land_speed = e.value("land_speed", view.land_speed);
            view.spawn_protected = e.value("spawn_protected", view.spawn_protected);
            if (e.contains("stability")) view.stability_index = e.at("stability").get<float>();
            if (e.contains("ads")) view.ads = e.at("ads").get<float>();
            if (e.contains("kills")) view.gun_kill_count = e.at("kills").get<std::uint32_t>();
            if (e.value("fire", false)) {
                actions.fire();
                fire_at = at;
                heavy = e.value("heavy", false);
            }
        }
        // Drills start their clock well before the first input; keep looping clips off zero.
        view.buddy_seconds = t + 5;
        view.seconds = static_cast<float>(view.buddy_seconds);
        view.equip_seconds = static_cast<float>(t - equip_start);
        actions.advance(t);
        view.inspect_seconds = actions.inspect_age(t);
        view.reload_seconds = actions.reload_age(t);
        view.fire_seconds = fire_at ? static_cast<float>(std::max(0.0, t - *fire_at)) : -1.f;
        view.fire_tick = fire_at ? std::llround(*fire_at * 128) : -1;
        view.fire_heavy = fire_at && heavy;
        view.fire_burst_span = 0;
        view.fire_burst_index = 0;
        view.fire_interval_seconds = 0;
        view.ability = ability.empty() ? av::vm::AbilityPlay{}
            : av::vm::AbilityPlay{ability, static_cast<float>(t - ability_at), ability_serial};
        view.is_melee = melee;
        view.native_graph_frame = !melee;
        view.zoomable = !melee;
        video.vfx_seconds = static_cast<float>(t + 5);
        const double moved = tick_hz > 0 ? std::floor(t * tick_hz + 1e-6) / tick_hz : t;
        std::array<float, 3> camera_offset{};
        if (!camera_keys.empty()) {
            const auto next_key = std::ranges::upper_bound(camera_keys, t, {}, &CameraKey::time);
            if (next_key == camera_keys.begin()) camera_offset = next_key->offset;
            else if (next_key == camera_keys.end()) camera_offset = camera_keys.back().offset;
            else {
                const auto& from = *(next_key - 1);
                const auto blend = static_cast<float>((t - from.time) / (next_key->time - from.time));
                for (std::size_t axis = 0; axis < camera_offset.size(); ++axis)
                    camera_offset[axis] = std::lerp(from.offset[axis], next_key->offset[axis], blend);
            }
        }
        for (int axis = 0; axis < 3; ++axis) {
            pose.camera.eye[axis] = static_cast<float>(start.eye[axis] + velocity[axis] * moved) + camera_offset[axis];
        }
        pose.camera.yaw = static_cast<float>(start.yaw + yaw_rate * std::numbers::pi / 180 * moved);
        view.world_camera = pose.camera;
        bool scope = false;
        if (definition) {
            const auto next_tick = std::llround(t * av::sim::tick_rate);
            while (tick <= next_tick) {
                av::sim::update_weapon_zoom(gun, *definition, zoom);
                (void)av::sim::step_weapon(gun, *definition, trigger, {}, {}, random);
                ++tick;
            }
            constexpr auto degrees = 180.0 / std::numbers::pi;
            view.capture_legacy_ads = legacy_ads;
            view.ads = static_cast<float>(gun.adsAmount);
            view.zoom_scale = static_cast<float>(gun.zoomFovScale);
            view.recoil_pitch = static_cast<float>(gun.shotRecoil.pitch * degrees);
            view.recoil_yaw = static_cast<float>(-gun.shotRecoil.yaw * degrees);
            view.cam_recoil_pitch = static_cast<float>(gun.cameraRecoil.pitch * degrees);
            view.cam_recoil_yaw = static_cast<float>(-gun.cameraRecoil.yaw * degrees);
            view.cam_follow_pitch = static_cast<float>(definition->camFollowPitch);
            view.cam_follow_yaw = static_cast<float>(definition->camFollowYaw);
            const auto& shot = gun.viewmodel_burst;
            view.fire_tick = shot.last_tick;
            view.fire_seconds = shot.last_tick < 0 ? -1.0f
                : static_cast<float>((gun.tick - shot.last_tick) * av::sim::tick_seconds);
            view.fire_cycle_seconds = shot.cycle_seconds;
            view.fire_burst_index = shot.index;
            view.fire_burst_span = static_cast<float>((shot.last_tick - shot.first_tick) * av::sim::tick_seconds);
            const double rate = gun.zoomLevel > 0 ? definition->zoomFireRate : definition->fireRate;
            view.fire_interval_seconds = shot.interval_ticks > 0
                ? static_cast<float>(shot.interval_ticks * av::sim::tick_seconds)
                : static_cast<float>(1 / rate);
            view.muzzle_zoomed = shot.zoomed;
            view.muzzle_spread = shot.spread_degrees;
            view.muzzle_firing_error = shot.firing_degrees;
            view.stability_index = static_cast<float>(av::sim::stability_index(gun, *definition));
            pose.camera.yaw += static_cast<float>(gun.cameraRecoil.yaw);
            pose.camera.pitch = start.pitch + static_cast<float>(gun.cameraRecoil.pitch);
            pose.camera.fov_16_9 = static_cast<float>(zoomed_world_fov(start.fov_16_9, gun.zoomFovScale));
            view.fov_horizontal = base.fov_horizontal;
            if (!definition->levels.empty()) {
                const auto& level = definition->levels[gun.zoomLevel > 0 ? gun.zoomLevel - 1 : 0];
                view.fov_horizontal = std::lerp(view.fov_horizontal, static_cast<float>(level.viewmodelFovDegrees),
                                                view.ads);
                const double open = definition->id == "operator" || definition->id == "tourdeforce" ? .85 : .75;
                scope = level.scoped && gun.zoomLevel > 0 && gun.adsLinear >= open;
            }
        }
        view.world_camera = pose.camera;
        if (!frame_samples.empty() && std::ranges::find(frame_samples, frame) == frame_samples.end()) {
            if (model && !scope) model->prepare(view);
            continue;
        }
        if (agent_shadows && agent) {
            agent_shadows->prepare(output.context.Get(),
                options.agent_shadows.value_or(av::AgentShadowMode::blob), {agent, 1},
                pose.camera.eye);
        }
        if (const auto* range_score = _wgetenv(L"AIMVAL_RANGE_SCORE"); range_score && *range_score) {
            map.set_range_scoreboard(std::max(0, std::stoi(range_score)), 0);
        }
        (void)map.draw(output.context.Get(), scene.target(), width, height, pose.camera,
                       pose.environment, video, options.pvs, -1, draw_agent, agent_shadows);
        if (model && !scope) {
            model->draw(output.context.Get(), scene.target(), width, height, view);
        }
        scene.finish(output.context.Get(), output.target.Get());
        if (scope) {
            av::CrosshairInput hud;
            hud.scope = 1;
            hud.ads = true;
            hud.warden_scope = definition->id == "warden";
            hud.tourdeforce_scope = definition->id == "tourdeforce";
            scope_hud->draw(output.context.Get(), output.target.Get(), width, height, json::object(), hud);
        }
        char name[32];
        std::snprintf(name, sizeof name, "frame_%05u.png", frame);
        save_png(out / name, output.pixels(), width, height);
    }
    output.check_debug();
}

}

#include "match_title_capture.inc"

void run_map_offscreen(const Options& options, const Settings& settings, const fs::path& root)
{
    auto poses = map_poses(root / "data", options.map, settings.fov_16_9);
    constexpr float radians = 3.14159265f / 180;
    const auto apply_camera = [&](MapPose& pose) {
        if (options.eye) {
            pose.camera.eye = *options.eye;
        }
        if (options.yaw_degrees) {
            pose.camera.yaw = *options.yaw_degrees * radians;
        }
        if (options.pitch_degrees) {
            pose.camera.pitch = *options.pitch_degrees * radians;
        }
    };
    const auto path = map_pack(root, options.map);
    const auto [width, height] = options.shot_size.value_or(
        std::array{default_width, default_height});
    const auto append_render_selection = [&](json& report) {
        // Offscreen entrypoints still use serial map/agent preparation.
        const auto config = options.render_mt_selection();
        report["render_mt"] = {{"requested", av::render_mt::serialize(config.requested)},
                               {"effective", "legacy:0"},
                               {"fallback", "offscreen_not_installed"},
                               {"workers_per_stage", options.render_mt_workers}};
        report["render_ab"] = {{"coalesce_depth_runs", av::render_ab::enabled("coalesce_depth_runs", true)}};
    };
    Offscreen output(options.d3d_debug, width, height);
    av::StaticMap map(output.device.Get(), path, map_sky(root, options.map));
    // Capture aid: AIMVAL_MAP_DOORS="bind-a:1" poses a door using the live geometry.
    if (const char* spec = std::getenv("AIMVAL_MAP_DOORS"); spec && *spec) {
        const auto map_id = fs::path(options.map).string();
        auto doors = av::sim::MapDoors::load(root / "data/map-doors.json", map_id,
                                            map_collision_path(root, map_id));
        const std::string_view pose(spec);
        const auto colon = pose.find(':');
        if (colon == std::string_view::npos ||
            !doors.set_progress(pose.substr(0, colon), std::stod(std::string(pose.substr(colon + 1))))) {
            throw std::runtime_error("AIMVAL_MAP_DOORS requires a door id and progress");
        }
        // An optional third number is damage dealt to that door: "ascent-a:0:250".
        if (const auto hit = pose.find(':', colon + 1); hit != std::string_view::npos) {
            const auto found = std::ranges::find(doors.doors(), pose.substr(0, colon), &av::sim::MapDoor::id);
            (void)doors.damage(std::uint32_t(found - doors.doors().begin()) + 1, std::stod(std::string(pose.substr(hit + 1))));
        }
        map.set_doors(map_door_transforms(doors));
    }
    const auto label = path.stem().string();
    std::optional<DrillDraw> barrier_draw;
    if (options.deathmatch_barrier_test || options.deathmatch_wall_test)
        barrier_draw.emplace(output.device.Get(), root);
    if (options.map_mode == MapMode::bench) {
        if (options.eye || options.yaw_degrees || options.pitch_degrees) {
            poses.resize(1);
            apply_camera(poses.front());
        }
        av::AllocDelta warmup_alloc{};
        std::vector<av::AllocDelta> run_allocs;
        auto video = options.map_video;
        if (barrier_draw) {
            if (options.deathmatch_barrier_test &&
                !deathmatch_barrier_in_range(*options.deathmatch_barrier_test, poses.front().camera.eye))
                throw std::runtime_error("The benchmark camera must be near the Deathmatch barrier");
            poses.resize(1);
        }
        std::optional<av::agents::Renderer> agents;
        json specs;
        std::vector<av::agents::Instance> actors;
        if (options.agent_shot) {
            if (barrier_draw) throw std::runtime_error("Agent and barrier benchmarks are separate");
            agents.emplace(output.device.Get(), root);
            if (!agents->available()) throw std::runtime_error("Import agent packs before benchmarking");
            agents->set_map(fs::path(options.map).string());
            specs = av::read_json(*options.agent_shot);
            if (!specs.is_array() || specs.empty())
                throw std::runtime_error("Agent benchmark requires an array of actors");
            for (const auto& spec : specs) {
                const auto p = spec.at("position").get<std::array<float, 3>>();
                actors.push_back({static_cast<unsigned>(actors.size() + 1), 0, {p[0], p[1], p[2]},
                    spec.at("yaw"), 1.f, 0.f, spec.contains("look") ? spec.at("look").get_ref<const std::string&>() : std::string_view{},
                    "stand", spec.at("weapon").get_ref<const std::string&>(), false, false});
                actors.back().skin = spec.value("skin", std::string{});
                actors.back().face_vfx = false;
            }
        }
        auto report = benchmark(output, map, poses, video, options.pvs,
                                options.hold_bench_poses, width, height,
                                av::alloc_probe_enabled() ? &warmup_alloc : nullptr,
                                av::alloc_probe_enabled() ? &run_allocs : nullptr,
                                barrier_draw ? &*barrier_draw : nullptr,
                                options.deathmatch_barrier_test ? &*options.deathmatch_barrier_test : nullptr,
                                options.deathmatch_wall_test ? &*options.deathmatch_wall_test : nullptr,
                                agents ? &*agents : nullptr, actors);
        if (agents) {
            report["agents"] = actors.size();
            report["visible_weapon_muzzles"] = std::ranges::count_if(actors, [&](const auto& actor) {
                return agents->muzzle(actor.id).has_value();
            });
        }
        if (barrier_draw)
            report["barrier_off"] = benchmark(output, map, poses, video, options.pvs,
                options.hold_bench_poses, width, height, nullptr, nullptr, &*barrier_draw);
        report["map"] = label;
        append_render_selection(report);
        if (av::alloc_probe_enabled()) {
            auto& runs = report.at("runs");
            for (std::size_t i = 0; i < runs.size() && i < run_allocs.size(); ++i) {
                av::append_run_alloc_fields(runs[i], run_allocs[i]);
            }
            av::tag_bench_alloc_report(report, warmup_alloc);
        }
        output.check_debug();
        write_json(options.output.value_or(fs::path(label + "-bench.json")), report);
    } else if (options.map_mode == MapMode::verify_pvs) {
        auto probes = verify_pvs(output, map, pvs_probes(path, poses, options.pvs_eyes),
                                 options.map_video);
        output.check_debug();
        const bool changed = std::ranges::any_of(probes, [](const auto& probe) {
            return probe.at("changed_pixels") != 0;
        });
        json report{{"pvs_batch_names", map.pvs_batch_names()},
                    {"unmatched_names", map.pvs_unmatched_names()},
                    {"probes", std::move(probes)}};
        append_render_selection(report);
        if (options.pvs_dump) {
            const auto [baked, groups] = map.pvs_name_dump();
            report["baked_only"] = baked;
            report["group_only"] = groups;
        }
        write_json(options.output.value_or(fs::path(label + "-pvs.json")), report);
        if (changed) {
            throw std::runtime_error("PVS changed visible pixels");
        }
    } else {
        if (options.pose >= poses.size()) {
            throw std::runtime_error("Map pose must be between 0 and " +
                                     std::to_string(poses.size() - 1));
        }
        auto pose = poses[options.pose];
        apply_camera(pose);
        if (options.turn_check) {
            check_turn(output, map, pose, options, root, width, height);
            return;
        }
        auto weapon_view = options.weapon_view;
        weapon_view.anisotropy = options.map_video.anisotropy;
        bool scope = false;
        std::string weapon_id;
        if (weapon_view.ads > 0) {
            const auto rules = av::read_json(root / "data/rulesets/upstream-weapons.json");
            const auto& weapons = rules.at("weapons");
            weapon_id = shot_weapon_id(root, options.viewmodel, weapons);
            const auto found = std::ranges::find_if(weapons,
                [&](const auto& weapon) { return weapon.at("id") == weapon_id; });
            if (found != weapons.end() && !found->at("ads").is_null() &&
                !found->at("ads").at("levels").empty()) {
                const auto& level = found->at("ads").at("levels").front();
                const auto zoom = level.at("zoomMultiplier").get<double>();
                const auto fov = level.at("fov1PDegrees").get<float>();
                scope = fov < rules.at("simulation").at("scopeFovThreshold").get<float>();
                weapon_view.fov_horizontal *= fov / 70.f;
                pose.camera.fov_16_9 = static_cast<float>(zoomed_world_fov(pose.camera.fov_16_9, 1 / zoom));
            }
        }
        if (options.sequence && !options.agent_shot) {
            render_sequence(output, map, pose, weapon_view, options, root, width, height);
            return;
        }
        std::optional<av::agents::Renderer> agents;
        std::optional<av::agents::GroundShadows> agent_shadows;
        std::optional<av::agents::Instance> instance;
        std::string look, motion, weapon, skin;
        double agent_seconds{};
        av::MapOpaquePass draw_agent;
        if (options.agent_shot) {
            const auto agent = av::read_json(*options.agent_shot);
            agents.emplace(output.device.Get(), root);
            if (!agents->available()) {
                throw std::runtime_error("Import agent packs before rendering --agent-shot");
            }
            agents->set_map(fs::path(options.map).string());
            const auto pos = agent.at("position").get<std::array<float, 3>>();
            look = agent.value("look", std::string{});
            motion = agent.value("motion", std::string("stand"));
            weapon = agent.value("weapon", std::string{});
            agent_seconds = agent.value("seconds", 0.);
            instance = av::agents::Instance{1, 0, {pos[0], pos[1], pos[2]},
                agent.at("yaw"), agent.value("scale", 1.f), agent.value("crouch", 0.f),
                look, motion, weapon, agent.value("ads", false), agent.value("outline", true)};
            skin = agent.value("skin", std::string{});
            const bool exact_held_skin = agent.value("require_held_skin", false);
            if (exact_held_skin) {
                if (skin.empty() || weapon.empty() || agent.value("dead", false))
                    throw std::runtime_error("A strict held-skin capture needs a living armed agent and a skin ID");
                agents->require_held_skin();
            }
            instance->skin = skin;
            instance->stock_weapon = weapon;
            instance->firing = agent.value("firing", false);
            instance->fire_seconds = agent.value("fire_seconds", -1.f);
            instance->hit = agent.value("hit", false);
            instance->dead = agent.value("dead", false);
            instance->face_vfx = agent.value("face_vfx", true);
            instance->team_tint = agent.value("team_tint", -1);
            if (agent.contains("velocity")) {
                // Pose as a duel opponent: the same stateless snapshot pose the live client draws.
                const auto v = agent.at("velocity").get<std::array<float, 3>>();
                instance->velocity = {v[0], v[1], v[2]};
                instance->has_velocity = instance->rewind_pose = true;
                instance->grounded = agent.value("grounded", true);
                instance->ads_blend = instance->ads ? 1.f : 0.f;
                instance->gait_time = agent_seconds;
                instance->duel_air_time = instance->grounded ? -1. : agent.value("air_seconds", 0.);
            }
            agent_shadows.emplace(root);
            agent_shadows->prepare(output.context.Get(),
                options.agent_shadows.value_or(av::AgentShadowMode::blob), {&*instance, 1},
                pose.camera.eye);
            draw_agent = [&, exact_held_skin](ID3D11RenderTargetView* target, ID3D11DepthStencilView* depth,
                             unsigned w, unsigned h) {
                agents->draw(output.context.Get(), target, depth, w, h, pose.camera,
                             pose.environment, true, agent_seconds, {&*instance, 1},
                             options.map_video.anisotropy, &*agent_shadows, true);
                if (exact_held_skin && !agents->posed_rig(instance->id))
                    throw std::runtime_error("Strict held-skin capture did not draw the agent");
            };
        }
        if (options.sequence) {
            render_sequence(output, map, pose, weapon_view, options, root, width, height,
                            draw_agent, &*agent_shadows, &*instance);
            return;
        }
        av::SceneTarget scene;
        scene.reset(output.device.Get(), width, height, options.map_video.samples,
                    options.anti_aliasing == 1);
        auto video = options.map_video;
        video.samples = 1;
        av::MapOpaquePass draw_opaque = draw_agent;
        if (barrier_draw) {
            draw_opaque = [&](auto* target, auto* depth, unsigned w, unsigned h) {
                if (draw_agent) draw_agent(target, depth, w, h);
                barrier_draw->draw_deathmatch_barrier(output.context.Get(), target, depth, w, h,
                    pose.camera, options.deathmatch_barrier_test ? &*options.deathmatch_barrier_test : nullptr,
                    options.deathmatch_wall_test ? &*options.deathmatch_wall_test : nullptr,
                    barrier_time(video));
            };
        }
        if (const auto* range_score = _wgetenv(L"AIMVAL_RANGE_SCORE"); range_score && *range_score) {
            map.set_range_scoreboard(std::max(0, std::stoi(range_score)), 0);
        }
        (void)map.draw(output.context.Get(), scene.target(), width, height, pose.camera,
                       pose.environment, video, options.pvs, -1, draw_opaque,
                       agent_shadows ? &*agent_shadows : nullptr);
        if (!options.viewmodel.empty()) {
            const auto pack = viewmodel_pack(root, options.viewmodel);
            av::Viewmodel viewmodel(output.device.Get(), pack, root, pack.stem().string());
            if (!scope) {
                weapon_view.world_camera = pose.camera;
                weapon_view.valorant_lighting = options.map_video.valorant_lighting;
                if (options.map_video.valorant_lighting) {
                    weapon_view.map_lighting = map.viewmodel_lighting(pose.camera, pose.environment, video);
                }
                weapon_view.native_graph_frame = !weapon_view.is_melee;
                if (weapon_view.ads > 0) {
                    // Capture aid: a Collection sight folds on its own clock, and this path draws
                    // one frame. Warm the ADS transition first so the captured frame shows the
                    // open device instead of the open clip's first, folded frame. Use the graph
                    // ADS frame the live client uses, not the offline clip.
                    auto warm = weapon_view;
                    warm.seconds = 0;
                    viewmodel.prepare(warm);
                    viewmodel.prepare(weapon_view);
                }
                viewmodel.draw(output.context.Get(), scene.target(), width, height,
                               weapon_view);
            }
        }
        scene.finish(output.context.Get(), output.target.Get());
        if (scope || options.crosshair) {
            const auto profile = options.crosshair ? av::read_json(*options.crosshair)
                                                    : json::object();
            av::Crosshair hud(output.device.Get(), root, scope);
            av::CrosshairInput input;
            input.scope = scope ? options.weapon_view.ads : 0;
            input.warden_scope = scope && weapon_id == "warden";
            input.tourdeforce_scope = scope && weapon_id == "tourdeforce";
            input.ads = options.weapon_view.ads > 0;
            hud.draw(output.context.Get(), output.target.Get(), width, height, profile, input);
        }
        auto pixels = output.pixels();
        if (const auto* titles = _wgetenv(L"AIMVAL_TEST_MATCH_TITLE_SHOTS"); titles && *titles)
            capture_match_titles(titles, output, root, width, height);
        output.check_debug();
        save_png(options.output.value_or(fs::path(label + "-" + std::to_string(options.pose) +
                                                  ".png")), std::move(pixels), width, height);
    }
}

void save_render_target_png(const fs::path& file, ID3D11Device* device,
                            ID3D11DeviceContext* context, ID3D11RenderTargetView* target)
{
    ComPtr<ID3D11Resource> resource;
    target->GetResource(&resource);
    ComPtr<ID3D11Texture2D> color;
    require(resource.As(&color), "Get capture texture");
    D3D11_TEXTURE2D_DESC desc;
    color->GetDesc(&desc);
    if (desc.Format != format || desc.SampleDesc.Count != 1) {
        throw std::runtime_error("PNG capture requires a single-sample RGBA8 render target");
    }
    save_png(file, read_pixels(device, context, color.Get()), desc.Width, desc.Height);
}

}
