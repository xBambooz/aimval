#include "collection_preview.hpp"
#include "player_screens.hpp"

#include "av/core/buddies.hpp"
#include "av/core/log.hpp"
#include "av/render/d3d11_renderer.hpp"
#include "viewmodel/viewmodel.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/ComputedValues.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <wrl/client.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace aimval {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

// Composite the preview's grades in isolation so the wallpaper and UI keep their colors.
constexpr char preview_post[] = R"(
Texture2D weapon : register(t0);
SamplerState linear_clamp : register(s0);
struct Pixel { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Pixel vs(uint index : SV_VertexID) {
    Pixel o;
    o.uv = float2((index << 1) & 2, index & 2);
    o.position = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 ps(Pixel input) : SV_Target {
    uint width, height;
    weapon.GetDimensions(width, height);
    const float2 texel = 1.0 / float2(width, height);
    const float2 tap = max(0, (fwidth(input.uv) - texel) * .5);
    float4 center = 0;
    [unroll] for (int row = -1; row <= 1; row += 2)
        [unroll] for (int col = -1; col <= 1; col += 2)
            center += weapon.SampleLevel(linear_clamp, input.uv + float2(col,row) * tap, 0);
    center *= .25;
    if (center.a <= 0) return 0;
    const float radius = max(1, min(width, height) / 180.0);
    float3 bloom = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
            bloom += weapon.SampleLevel(linear_clamp, input.uv + float2(x,y) * radius * texel, 0).rgb;
    const float2 uv = input.uv * 2 - 1;
    float3 rgb = center.rgb / center.a;
    rgb = saturate((rgb - .5) * 1.075 + .5);
    rgb = pow(rgb, 1.0 / .995) * 1.05;
    rgb += bloom * (.5 / 9) * (1 - rgb);
    rgb *= 1 - .3 * saturate(dot(uv, uv) * .5);
    return float4(saturate(rgb) * center.a, center.a);
}
)";

void require(HRESULT result)
{
    if (FAILED(result)) throw std::runtime_error("Could not create Collection preview resources");
}


struct PreviewPostPipeline {
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11SamplerState> sampler;

    explicit PreviewPostPipeline(ID3D11Device* device)
    {
        ComPtr<ID3DBlob> vs, ps;
        require(D3DCompile(preview_post, sizeof(preview_post) - 1, "Collection preview",
            nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vs, nullptr));
        require(D3DCompile(preview_post, sizeof(preview_post) - 1, "Collection preview",
            nullptr, nullptr, "ps", "ps_4_0", 0, 0, &ps, nullptr));
        require(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex));
        require(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel));
        D3D11_SAMPLER_DESC desc{};
        desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        require(device->CreateSamplerState(&desc, &sampler));
    }
};

} // namespace

class CollectionPreviewLoader {
public:
    using Clock = std::chrono::steady_clock;
    struct Result {
        std::unique_ptr<av::Viewmodel> model;
        std::shared_ptr<const PreviewPostPipeline> post;
        std::string error;
        double milliseconds{};
    };

    std::uint64_t request(ID3D11Device* device, const std::filesystem::path& pack,
                          const std::filesystem::path& root)
    {
        std::scoped_lock lock(mutex_);
        pending_ = Job{++generation_, Microsoft::WRL::ComPtr<ID3D11Device>{device}, pack, root};
        result_.reset();
        changed_.notify_one();
        return generation_;
    }

    void cancel(std::uint64_t generation)
    {
        std::scoped_lock lock(mutex_);
        if (generation != generation_) return;
        ++generation_;
        pending_.reset();
        result_.reset();
    }

    std::optional<Result> take(std::uint64_t generation)
    {
        std::scoped_lock lock(mutex_);
        if (generation != generation_) return std::nullopt;
        return std::exchange(result_, std::nullopt);
    }

private:
    struct Job {
        std::uint64_t generation;
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        std::filesystem::path pack, root;
    };

    void run(std::stop_token stop)
    {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        std::shared_ptr<const PreviewPostPipeline> post;
        for (;;) {
            std::unique_lock lock(mutex_);
            if (!changed_.wait(lock, stop, [&] { return pending_.has_value(); }) ||
                stop.stop_requested()) return;
            auto job = std::move(*pending_);
            pending_.reset();
            lock.unlock();
            const auto start = Clock::now();
            Result result;
            try {
                // Use the same unpublished model construction and appearance warmup as gameplay.
                result.model = std::make_unique<av::Viewmodel>(
                    job.device.Get(), job.pack, job.root, job.pack.stem().string());
                result.model->warm_appearance({});
                if (!post) post = std::make_shared<PreviewPostPipeline>(job.device.Get());
                result.post = post;
            } catch (const std::exception& error) {
                result.model.reset();
                result.error = error.what();
            }
            result.milliseconds = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            lock.lock();
            if (!stop.stop_requested() && job.generation == generation_)
                result_ = std::move(result);
            lock.unlock();
        }
    }

    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::uint64_t generation_{};
    std::optional<Job> pending_;
    std::optional<Result> result_;
    std::jthread worker_{[this](std::stop_token stop) { run(stop); }};
};

namespace {

struct PreviewCamera {
    glm::vec3 eye, pivot;
    float pan_cm;
    float fov{70}, min_fov{25}, max_fov{75};
};

PreviewCamera preview_camera(std::string_view weapon, std::string_view skin, std::string_view legacy)
{
    // UIData camera and pivot are in centimeters. Missing FOVs use the
    // AIMVAL viewmodel's 70-degree default and the recorded gun zoom limits.
    static constexpr struct { std::string_view id; PreviewCamera camera; } weapons[]{
        {"classic", {{10,-90,-1}, {9.5,0,-1}, 5.2f}},
        {"ghost", {{26,-100,0}, {27,0,1}, 10.9f}},
        {"sheriff", {{16.5,-90,1.5}, {15,0,0}, 7.1f}},
        {"shorty", {{27,-110,1}, {25,0,2}, 11.5f}},
        {"frenzy", {{12,-110,-6}, {11,0,-6}, 6.8f}},
        {"stinger", {{9,-120,-1}, {10,0,-1}, 14.1f}},
        {"spectre", {{22,-130,-1}, {15,0,-2}, 16.3f}},
        {"bucky", {{22,-140,0}, {25,0,1}, 20.5f}},
        {"judge", {{25,-120,1}, {25,0,1}, 16.4f}},
        {"bulldog", {{5,-110,2}, {0,0,2}, 14.9f}},
        {"guardian", {{31,-145,4}, {30,0,4}, 23.3f}},
        {"phantom", {{27,-125,2}, {25,0,3}, 20.2f}},
        {"vandal", {{23,-140,-2}, {22,0,-5}, 21.4f}},
        {"marshal", {{36,-160,4}, {35,0,3}, 25.7f}},
        {"outlaw", {{36,-160,4}, {35,0,3}, 24.5f}},
        {"operator", {{46,-180,6}, {45,0,2}, 28.7f}},
        {"ares", {{35,-220,3}, {35,0,0}, 25.9f, 50, 25, 55}},
        {"odin", {{48,-175,-8}, {50,0,-8}, 29.0f}},
        {"warden", {{29,-150,-2}, {22,0,-5}, 23.4f}},
        {"melee", {{8,-250,-5}, {7,0,0}, 7.8f, 30, 15, 45}},
        {"bandit", {{10,-110,-4}, {15,0,1}, 7.2f}},
    };
    constexpr auto melee = [](glm::vec3 eye, glm::vec3 pivot) {
        return PreviewCamera{eye, pivot, 7.8f, 30, 15, 45};
    };
    if (skin == "evori-vandal-pink") return {{23,-140,-2}, {23,0,0}, 21.4f};
    if (skin.starts_with("kuronami-sheriff-")) return {{17,-95,0}, {10,0,0}, 7.1f};
    if (skin == "prime-axe-standard") return melee({18,-360,2}, {15,0,-5});
    if (skin == "soulstrife-scythe-standard" || skin.starts_with("ruined-king-blade-"))
        return melee({14,-380,6}, {18,0,6});
    if (skin == "kuronami-no-yaiba-standard") return melee({5,-280,-5}, {7,0,0});
    if (skin == "champions-2024-blade-standard") return melee({35,-330,0}, {30,0,0});
    if (skin.starts_with("vct-2025-karambit-")) return melee({7,-230,-9}, {8,0,-8});
    if (skin.starts_with("naru-kami")) return melee({8,-250,-8}, {8,0,-8});
    if (skin.starts_with("phaseguard-splitter")) return melee({8,-250,-5}, {10,0,-4});
    if (skin.starts_with("champions-2021-karambit") || legacy == "damascus-karambit" ||
        skin == "damascus-karambit") return melee({8,-180,-8}, {8,0,-8});
    if (skin == "onimaru-kunitsuna-standard") return melee({30,-550,-15}, {35,0,-15});
    if (skin == "prime-2-0-karambit-standard") return melee({8,-220,-5}, {-3,0,0});
    if (skin == "silkleaf-fan-standard") return melee({10,-350,2}, {7,0,0});
    // The two ability weapons have no viewer data. Use their closest gun class.
    if (weapon == "headhunter") weapon = "sheriff";
    if (weapon == "tourdeforce") weapon = "operator";
    for (const auto& entry : weapons) {
        if (entry.id == weapon) return entry.camera;
    }
    return {{0,-90,0}, {0,0,0}, 10};
}

std::array<float, 3> xyz(glm::vec4 value)
{
    return {value.x, value.y, value.z};
}

glm::vec3 preview_position(glm::vec3 authored_cm)
{
    // Viewmodel packs mirror the authored Y axis.
    return authored_cm * glm::vec3{.01f, -.01f, .01f};
}

av::ViewmodelLighting preview_lighting(const glm::mat4& view)
{
    av::ViewmodelLighting light;
    light.valid = true;
    const float pitch = glm::radians(-30.43521f), yaw = glm::radians(125.875565f);
    const glm::vec4 incoming{-std::cos(pitch) * std::cos(yaw),
        std::cos(pitch) * std::sin(yaw), -std::sin(pitch), 0};
    light.sun_direction = xyz(view * incoming);
    light.sun_color.fill(50.f * .03f);
    const glm::vec4 point{preview_position({0, 89, 42.11f}), 1};
    light.locals[0].position = xyz(view * point);
    light.locals[0].inv_radius2 = 1.f / (60.f * 60.f);
    // The existing viewmodel light bridge converts authored point intensities to its capped range.
    light.locals[0].color.fill(std::min(12.f, 35000.f * .03f) * (239.f / 255.f));
    light.local_count = 1;
    const auto inverse = glm::inverse(view);
    // The in-game reflection probe uses Y-up world coordinates.
    const auto y_up = glm::rotate(glm::mat4{1}, glm::radians(-90.f), {1,0,0}) * inverse;
    std::copy_n(glm::value_ptr(y_up), 16, light.view_to_world.begin());
    return light;
}

class CollectionPreviewElement final : public Rml::Element {
public:
    explicit CollectionPreviewElement(const Rml::String& tag) : Element(tag) {}
    ~CollectionPreviewElement() override
    {
        release();
        if (geometry_) Rml::GetRenderInterface()->ReleaseGeometry(geometry_);
    }

    bool ready() const { return model_ && image_; }
    bool finished() const { return !generation_; }
    bool capture_settled() const
    {
        return !skin_.empty() && finished() &&
            (!ready() || Clock::now() - started_ >= std::chrono::milliseconds(450));
    }

    void release()
    {
        if (loader_ && generation_) loader_->cancel(std::exchange(generation_, 0));
        model_.reset();
        state_.Reset();
        target_.Reset();
        target_view_.Reset();
        post_target_.Reset();
        image_.Reset();
        panel_size_ = {};
        weapon_.clear();
        skin_.clear();
    }

    CollectionPreviewMotion motion;
    bool capture_started{};

    void draw(const av::D3D11Renderer& renderer, const std::filesystem::path& data,
              const WeaponCollection& weapon, const SkinItem& skin,
              const std::shared_ptr<CollectionPreviewLoader>& loader, bool native_capture)
    {
        if (weapon.id != weapon_ || skin.id != skin_) {
            const auto start = Clock::now();
            waiting_frame_ = start;
            max_loading_gap_ = 0;
            const auto camera = preview_camera(weapon.id, skin.id, skin.legacy_id);
            if (weapon.id != weapon_ || camera.fov != motion.default_fov ||
                camera.min_fov != motion.min_fov || camera.max_fov != motion.max_fov) {
                motion.default_fov = camera.fov;
                motion.min_fov = camera.min_fov;
                motion.max_fov = camera.max_fov;
                motion.reset();
            }
            camera_ = camera;
            weapon_ = weapon.id;
            skin_ = skin.id;
            model_.reset();
            loader_ = loader;
            if (generation_) loader_->cancel(std::exchange(generation_, 0));
            if (skin.preview_pack.empty()) {
                av::log(av::LogLevel::info, std::format("Collection preview {}: {}", skin_, skin.picture_reason()));
            } else {
                generation_ = loader_->request(renderer.device(), skin.preview_pack, data.parent_path());
            }
            if (std::getenv("AIMVAL_TEST_COLLECTION_TIMINGS")) {
                av::log(av::LogLevel::info, std::format("Collection preview {} dispatch {:.3f} ms", skin_,
                    std::chrono::duration<double, std::milli>(Clock::now() - start).count()));
            }
        }
        if (generation_) {
            const auto now = Clock::now();
            max_loading_gap_ = std::max(max_loading_gap_,
                std::chrono::duration<double, std::milli>(now - waiting_frame_).count());
            waiting_frame_ = now;
            auto result = loader_->take(generation_);
            if (!result) return;
            generation_ = 0;
            started_ = last_frame_ = Clock::now();
            model_ = std::move(result->model);
            post_ = std::move(result->post);
            if (!result->error.empty())
                av::log(av::LogLevel::warning, "Collection preview " + skin_ + ": " + result->error);
            if (std::getenv("AIMVAL_TEST_COLLECTION_TIMINGS"))
                av::log(av::LogLevel::info, std::format(
                    "Collection preview {} worker {:.3f} ms, longest loading frame gap {:.3f} ms",
                    skin_, result->milliseconds, max_loading_gap_));
        }
        const auto size = GetBox().GetSize(Rml::BoxArea::Content);
        if (!model_ || size.x < 1 || size.y < 1) return;
        try {
            resize(renderer.device(), {int(size.x), int(size.y)}, native_capture);
            const auto now = Clock::now();
            motion.tick(std::chrono::duration<float>(now - last_frame_).count());
            last_frame_ = now;
            const glm::vec3 pan{motion.pan * camera_.pan_cm, 0, 0};
            const auto pivot = preview_position(camera_.pivot + pan);
            const auto eye = preview_position(camera_.eye + pan);
            const auto view = glm::lookAtRH(eye, eye + glm::vec3{0,-1,0}, {0,0,1});
            const auto rotation = glm::rotate(glm::mat4{1}, glm::radians(-motion.yaw), {0,0,1}) *
                                  glm::rotate(glm::mat4{1}, glm::radians(-motion.roll), {1,0,0});
            av::ViewmodelInput input;
            input.preview.emplace();
            input.preview->point_source_radius = 5.f;
            const bool paired_blades = skin_ == "kuronami-no-yaiba-standard";
            const bool ruined_blade = skin_.starts_with("ruined-king-blade-");
            const bool side_on = weapon_ == "melee" && skin_ != "silkleaf-fan-standard";
            // Lay the blades out as in the existing artwork. Give the paired chain rig room to
            // keep both authored idle poses in the panel without fitting its animated bounds.
            // The long sword packs share an offset grip origin. Center the equipped silhouette.
            const auto center = ruined_blade ? glm::vec3{-.25f, 0, -.18f} :
                glm::vec3{paired_blades ? -.34f : 0.f, 0, 0};
            const auto display = glm::translate(glm::mat4{1}, center) *
                glm::rotate(glm::mat4{1}, glm::radians(side_on ? 90.f : 0.f), {0,1,0}) *
                glm::scale(glm::mat4{1}, glm::vec3{paired_blades ? .55f : 1.f});
            input.preview->model_to_view = view * glm::translate(glm::mat4{1}, pivot) * rotation *
                display * glm::translate(glm::mat4{1}, -pivot) * glm::scale(glm::mat4{1}, glm::vec3{.01f});
            // Section 348 is the Body_B_J blade in all four packs. Omit the staged
            // bodies and offhand faces entirely so their collapsed edges cannot rasterize.
            if (skin_.starts_with("suit-of-aeris-")) input.preview->only_section = 348;
            input.is_melee = weapon_ == "melee";
            input.fov_horizontal = motion.fov;
            input.seconds = std::chrono::duration<float>(now - started_).count();
            input.valorant_lighting = true;
            input.map_lighting = preview_lighting(view);
            render_model(renderer.context(), input);
        } catch (const std::exception& error) {
            model_.reset();
            av::log(av::LogLevel::warning, "Collection preview " + skin_ + ": " + error.what());
        }
    }

private:
    void resize(ID3D11Device* device, Rml::Vector2i size, bool native_capture)
    {
        if (size == panel_size_) return;
        const auto started = Clock::now();
        ComPtr<ID3D11Device1> gpu;
        require(device->QueryInterface(IID_PPV_ARGS(&gpu)));
        if (!state_) {
            const auto level = gpu->GetFeatureLevel();
            require(gpu->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION,
                                                  __uuidof(ID3D11Device), nullptr, &state_));
        }
        const auto source = collection_preview_extent(size.x, size.y, native_capture ? 1 : 2);
        const auto output = collection_preview_extent(size.x, size.y, 1);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = source.width;
        desc.Height = source.height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;
        require(device->CreateTexture2D(&desc, nullptr, &texture));
        require(device->CreateRenderTargetView(texture.Get(), nullptr, &target_));
        require(device->CreateShaderResourceView(texture.Get(), nullptr, &target_view_));
        desc.Width = output.width;
        desc.Height = output.height;
        require(device->CreateTexture2D(&desc, nullptr, &texture));
        require(device->CreateRenderTargetView(texture.Get(), nullptr, &post_target_));
        require(device->CreateShaderResourceView(texture.Get(), nullptr, &image_));
        panel_size_ = size;
        render_size_ = {source.width, source.height};
        output_size_ = {output.width, output.height};
        if (std::getenv("AIMVAL_TEST_COLLECTION_TIMINGS")) {
            const auto bytes = 8ull * source.width * source.height + 4ull * output.width * output.height;
            av::log(av::LogLevel::info, std::format(
                "Collection preview targets {}x{} -> {}x{}, {} bytes of color and depth, allocation {:.3f} ms",
                source.width, source.height, output.width, output.height, bytes,
                std::chrono::duration<double, std::milli>(Clock::now() - started).count()));
        }
    }

    void render_model(ID3D11DeviceContext* context, const av::ViewmodelInput& input)
    {
        ComPtr<ID3D11DeviceContext1> gpu;
        require(context->QueryInterface(IID_PPV_ARGS(&gpu)));
        struct RestoreState {
            ID3D11DeviceContext1& context;
            ComPtr<ID3DDeviceContextState> prior;
            ~RestoreState() { context.SwapDeviceContextState(prior.Get(), nullptr); }
        } restore{*gpu.Get(), {}};
        gpu->SwapDeviceContextState(state_.Get(), &restore.prior);
        constexpr float transparent[4]{};
        gpu->ClearRenderTargetView(target_.Get(), transparent);
        model_->draw(gpu.Get(), target_.Get(), render_size_.x, render_size_.y, input);
        gpu->OMSetRenderTargets(1, post_target_.GetAddressOf(), nullptr);
        const D3D11_VIEWPORT viewport{0, 0, float(output_size_.x), float(output_size_.y), 0, 1};
        gpu->RSSetViewports(1, &viewport);
        gpu->RSSetState(nullptr);
        gpu->IASetInputLayout(nullptr);
        gpu->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        gpu->VSSetShader(post_->vertex.Get(), nullptr, 0);
        gpu->PSSetShader(post_->pixel.Get(), nullptr, 0);
        gpu->PSSetSamplers(0, 1, post_->sampler.GetAddressOf());
        gpu->PSSetShaderResources(0, 1, target_view_.GetAddressOf());
        gpu->Draw(3, 0);
        ID3D11ShaderResourceView* empty{};
        gpu->PSSetShaderResources(0, 1, &empty);
        gpu->OMSetRenderTargets(0, nullptr, nullptr);
    }

    void OnRender() override
    {
        if (!ready()) return;
        const auto size = GetBox().GetSize(Rml::BoxArea::Content);
        const auto color = GetComputedValues().image_color().ToPremultiplied(GetComputedValues().opacity());
        auto* renderer = Rml::GetRenderInterface();
        if (!geometry_ || size != geometry_size_ || color != geometry_color_) {
            if (geometry_) renderer->ReleaseGeometry(geometry_);
            const Rml::Vertex vertices[]{
                {{0,0}, color, {0,0}}, {{size.x,0}, color, {1,0}},
                {size, color, {1,1}}, {{0,size.y}, color, {0,1}},
            };
            const int indices[]{0, 1, 2, 0, 2, 3};
            geometry_ = renderer->CompileGeometry({vertices, std::size(vertices)},
                                                   {indices, std::size(indices)});
            geometry_size_ = size;
            geometry_color_ = color;
        }
        if (geometry_) renderer->RenderGeometry(geometry_, GetAbsoluteOffset(Rml::BoxArea::Content),
                                                reinterpret_cast<Rml::TextureHandle>(image_.Get()));
    }

    std::string weapon_, skin_;
    PreviewCamera camera_{};
    Clock::time_point started_, last_frame_;
    Clock::time_point waiting_frame_;
    double max_loading_gap_{};
    std::unique_ptr<av::Viewmodel> model_;
    std::shared_ptr<CollectionPreviewLoader> loader_;
    std::uint64_t generation_{};
    ComPtr<ID3DDeviceContextState> state_;
    ComPtr<ID3D11RenderTargetView> target_, post_target_;
    ComPtr<ID3D11ShaderResourceView> target_view_, image_;
    std::shared_ptr<const PreviewPostPipeline> post_;
    Rml::Vector2i panel_size_{}, render_size_{}, output_size_{};
    Rml::CompiledGeometryHandle geometry_{};
    Rml::Vector2f geometry_size_{};
    Rml::ColourbPremultiplied geometry_color_{};
};

CollectionPreviewElement* preview_element(Rml::ElementDocument* document)
{
    return document ? dynamic_cast<CollectionPreviewElement*>(document->GetElementById("col-model")) : nullptr;
}

}

void register_collection_preview_element()
{
    static Rml::ElementInstancerGeneric<CollectionPreviewElement> instancer;
    Rml::Factory::RegisterElementInstancer("collection-model", &instancer);
}

void PlayerScreens::seed_collection_capture()
{
    if (const char* selection = std::getenv("AIMVAL_TEST_COLLECTION_SELECTION")) {
        const std::string_view value(selection);
        const auto separator = value.find(':');
        collection_tab_ = value.substr(0, separator);
        collection_preview_id_ = separator == value.npos ? "" : std::string(value.substr(separator + 1));
        if (collection_tab_ == "buddies" &&
            (collection_preview_id_.empty() || av::find_buddy(collection_preview_id_))) return;
        const auto* weapon = catalog_.find_weapon(collection_tab_);
        if (!weapon || (!collection_preview_id_.empty() && std::ranges::none_of(weapon->skins,
                [&](const auto& skin) { return skin.matches(collection_preview_id_); })))
            throw std::runtime_error("Unknown Collection capture selection: " + std::string(value));
    }
}

void PlayerScreens::draw_collection_preview(const av::D3D11Renderer& renderer)
{
    auto* preview = preview_element(document_);
    const auto* weapon = catalog_.find_weapon(collection_tab_);
    if (!preview || !weapon) return;
    const auto skin = std::ranges::find(weapon->skins, collection_preview_id_, &SkinItem::id);
    if (skin == weapon->skins.end()) return;
    if (!collection_preview_loader_) collection_preview_loader_ = std::make_shared<CollectionPreviewLoader>();
    preview->draw(renderer, data_, *weapon, *skin, collection_preview_loader_,
        menus_.path_.empty() && std::getenv("AIMVAL_TEST_COLLECTION_NATIVE_SIZE"));
    auto* panel = document_->GetElementById("col-preview");
    if (panel->IsClassSet("has-model") != preview->ready()) {
        panel->SetClass("has-model", preview->ready());
        ui_.context().Update();
    }
    if (preview->finished() && menus_.path_.empty() && std::getenv("AIMVAL_TEST_COLLECTION_SELECTION")) {
        const bool expect_model = !skin->preview_pack.empty() &&
                                  !std::getenv("AIMVAL_TEST_COLLECTION_LOAD_FAILURE");
        if (preview->ready() != expect_model)
            throw std::runtime_error("Unexpected Collection capture output for " + weapon->id + ":" + skin->id);
    }
    if (!preview->ready() || !menus_.path_.empty() || std::exchange(preview->capture_started, true))
        return;
    if (const char* fixture = std::getenv("AIMVAL_TEST_COLLECTION_GESTURE")) {
        const std::string_view gesture(fixture);
        if (gesture.starts_with("chroma:")) {
            Rml::ElementList choices;
            document_->GetElementById("col-info")->QuerySelectorAll(choices, "[action=col-pick]");
            for (auto* choice : choices) {
                if (choice->GetAttribute<Rml::String>("field", "") == gesture.substr(7)) {
                    choice->Click();
                    return;
                }
            }
            throw std::runtime_error("Collection capture chroma button is missing");
        }
        const auto start = panel->GetAbsoluteOffset(Rml::BoxArea::Content);
        const auto size = panel->GetBox().GetSize(Rml::BoxArea::Content);
        auto& ctx = ui_.context();
        const int x = int(start.x + size.x * .4f), y = int(start.y + size.y * .5f);
        ctx.ProcessMouseMove(x, y, 0);
        if (gesture == "rotate") {
            ctx.ProcessMouseButtonDown(0, 0);
            ctx.ProcessMouseMove(x + int(size.x * .16f), y + int(size.y * .09f), 0);
            if (preview->motion.wanted_yaw == 0)
                throw std::runtime_error("Collection capture drag did not reach the preview");
            if (std::getenv("AIMVAL_TEST_COLLECTION_MATCH_ANGLE")) preview->motion.tick(1.f);
        } else if (gesture == "zoom") {
            ctx.ProcessMouseWheel({0, -3.f}, 0);
            if (preview->motion.wanted_fov == preview->motion.default_fov)
                throw std::runtime_error("Collection capture zoom did not reach the preview");
        } else if (gesture == "reset") {
            ctx.ProcessMouseWheel({0, -3.f}, 0);
            if (preview->motion.wanted_fov == preview->motion.default_fov)
                throw std::runtime_error("Collection capture zoom did not reach the preview");
            for (int click = 0; click < 2; ++click) {
                ctx.ProcessMouseButtonDown(0, 0);
                ctx.ProcessMouseButtonUp(0, 0);
            }
            if (preview->motion.wanted_fov != preview->motion.default_fov)
                throw std::runtime_error("Collection capture double click did not reset the preview");
        }
    }
}

bool PlayerScreens::collection_capture_settled() const
{
    const auto* preview = preview_element(document_);
    return !preview || preview->capture_settled();
}

void PlayerScreens::release_collection_preview()
{
    end_collection_drag();
    if (auto* preview = preview_element(document_)) preview->release();
}

bool PlayerScreens::handle_collection_preview_event(Rml::Event& event)
{
    auto* preview = preview_element(document_);
    if (!preview || !preview->ready()) return false;
    auto* panel = preview->GetParentNode();
    bool inside = false;
    for (auto* node = event.GetTargetElement(); node; node = node->GetParentNode()) {
        if (node == panel) { inside = true; break; }
    }
    auto& motion = preview->motion;
    const float x = event.GetParameter("mouse_x", 0.f), y = event.GetParameter("mouse_y", 0.f);
    const auto size = preview->GetBox().GetSize(Rml::BoxArea::Content);
    const int button = event.GetParameter("button", -1);
    switch (event.GetId()) {
    case Rml::EventId::Mousedown:
        if (!inside || motion.button >= 0 || (button != 0 && button != 1)) return false;
        motion.press(button, x, y);
        // RmlUi recognizes double clicks only when mousedown propagates.
        return false;
    case Rml::EventId::Mouseup:
        if (button < 0 || button != motion.button) return false;
        motion.release();
        break;
    case Rml::EventId::Mousemove:
        if (motion.button < 0) return false;
        motion.move(x, y, size.x, size.y);
        break;
    case Rml::EventId::Mousescroll: {
        const float delta = event.GetParameter("wheel_delta_y", 0.f);
        if (!inside || !delta) return false;
        motion.zoom(-delta);
        break;
    }
    case Rml::EventId::Dblclick:
        if (!inside) return false;
        motion.reset();
        break;
    default:
        return false;
    }
    event.StopPropagation();
    return true;
}

void PlayerScreens::end_collection_drag()
{
    if (auto* preview = preview_element(document_)) preview->motion.release();
}

}
