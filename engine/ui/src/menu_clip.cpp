#include "menu_clip.hpp"

#include "av/core/log.hpp"
#include "menu_clip_decoder.hpp"
#include "rml_d3d11.hpp"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/RenderManager.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <numbers>
#include <thread>
#include <utility>

namespace av {
namespace {

using Clock = std::chrono::steady_clock;

struct Playback {
    std::atomic<std::shared_ptr<MenuClipFrame>> pending;
    std::atomic<bool> finished{};
    std::jthread worker;

    Playback(MenuClips::Resolve resolve, Rml::String source, std::chrono::milliseconds offset)
        : worker([this, resolve = std::move(resolve), source = std::move(source), offset](std::stop_token stop) {
            try {
                if (const auto path = resolve(source)) {
                    play_menu_clip(*path, stop, offset, [this](MenuClipFrame frame) {
                        pending.store(std::make_shared<MenuClipFrame>(std::move(frame)));
                    });
                }
            } catch (const std::exception& error) {
                log(LogLevel::warning, error.what());
            }
            if (stop.stop_requested()) pending.store(nullptr);
            finished.store(true);
        }) {}
};

using Retired = std::vector<std::unique_ptr<Playback>>;

class ClipElement final : public Rml::Element {
public:
    ClipElement(const Rml::String& tag, RmlD3D11& renderer, Retired& retired)
        : Element(tag), renderer_(renderer), retired_(retired) {}

    ~ClipElement() override { stop(); }

    void update(bool suspended, const MenuClips::Resolve& resolve, Clock::time_point origin)
    {
        const auto* document = GetOwnerDocument();
        if (suspended || !document || !IsVisible(true)) {
            stop();
            return;
        }
        if (const auto image = GetAttribute<Rml::String>("still", {}); !image.empty()) {
            if (image != source_) {
                stop();
                source_ = image;
                still_ = GetRenderManager()->LoadTexture(image);
                image_size_ = still_.GetDimensions();
            }
            return;
        }
        if (document->IsClassSet("es-ui-performance")) {
            stop();
            return;
        }
        const auto source = GetAttribute<Rml::String>("src", {});
        if (source != source_) {
            stop();
            source_ = source;
            if (!source.empty()) {
                const auto offset = HasAttribute("continuous")
                    ? std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - origin)
                    : std::chrono::milliseconds::zero();
                playback_ = std::make_unique<Playback>(resolve, source, offset);
            }
        }
        if (!playback_) return;
        if (const auto frame = playback_->pending.exchange(nullptr)) {
            const Rml::Vector2i dimensions{frame->width, frame->height};
            if (dimensions != image_size_) {
                renderer_.ReleaseTexture(std::exchange(texture_, 0));
                image_size_ = dimensions;
                mesh_size_ = {};
            }
            if (!renderer_.update_video_texture(texture_, frame->bgrx.data(), dimensions)) {
                log(LogLevel::warning, "Menu clip could not allocate its video texture");
                playback_->worker.request_stop();
            } else if (first_frame_ == Clock::time_point{}) {
                first_frame_ = Clock::now();
                SetClass("playing", true);
                log(LogLevel::info, std::format("Menu clip uploaded first frame {}x{}", dimensions.x, dimensions.y));
            }
        }
        if (playback_->finished.load()) {
            renderer_.ReleaseTexture(std::exchange(texture_, 0));
            retired_.push_back(std::move(playback_));
        }
    }

private:
    void stop()
    {
        if (playback_) {
            playback_->worker.request_stop();
            playback_->pending.store(nullptr);
            retired_.push_back(std::move(playback_));
        }
        renderer_.ReleaseTexture(std::exchange(texture_, 0));
        if (geometry_) renderer_.ReleaseGeometry(std::exchange(geometry_, 0));
        still_geometry_ = {};
        still_ = {};
        source_.clear();
        first_frame_ = {};
        SetClass("playing", false);
    }

    void OnRender() override
    {
        if ((!texture_ && !still_) || image_size_.x <= 0 || image_size_.y <= 0) return;
        const auto size = GetBox().GetSize(Rml::BoxArea::Content);
        if (size.x <= 0.f || size.y <= 0.f) return;
        const auto elapsed = std::chrono::duration<float>(Clock::now() - first_frame_).count();
        const float t = first_frame_ == Clock::time_point{} ? 1.f : std::clamp(elapsed / 0.25f, 0.f, 1.f);
        const auto& style = GetComputedValues();
        const float maximum_radius = std::min(size.x, size.y) / 2;
        const std::array radii{std::min(style.border_top_left_radius(), maximum_radius),
                               std::min(style.border_top_right_radius(), maximum_radius),
                               std::min(style.border_bottom_right_radius(), maximum_radius),
                               std::min(style.border_bottom_left_radius(), maximum_radius)};
        const auto color = GetComputedValues().image_color().ToPremultiplied(GetComputedValues().opacity() * t * (2.f - t));
        // UV crop zoom for the loading hero. Keep the on-screen clip fixed: no
        // transformed child can escape its parent's clip. Other clips remain at 1.
        const float requested_zoom = still_ ? GetAttribute<float>("crop-zoom", 1.f) : 1.f;
        const float zoom = std::isfinite(requested_zoom)
            ? std::round(std::clamp(requested_zoom, 1.f, 1.15f) * 1024.f) / 1024.f : 1.f;
        if ((!geometry_ && !still_geometry_) || size != mesh_size_ || color != mesh_color_ ||
            radii != mesh_radii_ || zoom != mesh_zoom_) {
            auto mesh = make_mesh(size, radii, color, zoom);
            if (still_) {
                still_geometry_ = GetRenderManager()->MakeGeometry(std::move(mesh));
            } else {
                if (geometry_) renderer_.ReleaseGeometry(geometry_);
                geometry_ = renderer_.CompileGeometry(mesh.vertices, mesh.indices);
            }
            mesh_size_ = size;
            mesh_color_ = color;
            mesh_radii_ = radii;
            mesh_zoom_ = zoom;
        }
        const auto offset = GetAbsoluteOffset(Rml::BoxArea::Content);
        if (still_geometry_) still_geometry_.Render(offset, still_);
        else if (geometry_) renderer_.RenderGeometry(geometry_, offset, texture_);
    }

    Rml::Mesh make_mesh(Rml::Vector2f size, const std::array<float, 4>& radii, Rml::ColourbPremultiplied color, float zoom)
    {
        const float scale = std::max(size.x / image_size_.x, size.y / image_size_.y);
        const auto art = (HasAttribute("stretch") ? size
            : Rml::Vector2f{image_size_.x * scale, image_size_.y * scale}) * zoom;
        const Rml::Vector2f inset{(art.x - size.x) * (HasAttribute("align-right") ? 1.f : .5f),
                                  (art.y - size.y) * .5f};
        const auto vertex = [&](Rml::Vector2f point) {
            return Rml::Vertex{point, color,
                               {(point.x + inset.x) / art.x, (point.y + inset.y) / art.y}};
        };
        if (radii == std::array<float, 4>{}) {
            return {{vertex({0, 0}), vertex({size.x, 0}), vertex(size), vertex({0, size.y})},
                    {0, 1, 2, 0, 2, 3}};
        }
        const Rml::Vector2f centers[]{{radii[0], radii[0]}, {size.x - radii[1], radii[1]},
                                      {size.x - radii[2], size.y - radii[2]}, {radii[3], size.y - radii[3]}};
        Rml::Mesh mesh{{vertex(size * .5f)}, {}};
        constexpr int steps = 6;
        for (int corner = 0; corner < 4; ++corner) {
            for (int step = 0; step <= steps; ++step) {
                const float angle = (corner + 2 + float(step) / steps) * std::numbers::pi_v<float> / 2;
                const auto direction = Rml::Vector2f(std::cos(angle), std::sin(angle));
                mesh.vertices.push_back(vertex(centers[corner] + direction * radii[corner]));
                const auto index = static_cast<int>(mesh.vertices.size()) - 1;
                mesh.indices.insert(mesh.indices.end(), {0, index, index + 1});
            }
        }
        mesh.indices.back() = 1;
        return mesh;
    }

    RmlD3D11& renderer_;
    Retired& retired_;
    Rml::String source_;
    std::unique_ptr<Playback> playback_;
    Clock::time_point first_frame_{};
    Rml::TextureHandle texture_{};
    Rml::CompiledGeometryHandle geometry_{};
    Rml::Texture still_;
    Rml::Geometry still_geometry_;
    Rml::Vector2i image_size_{};
    Rml::Vector2f mesh_size_{};
    Rml::ColourbPremultiplied mesh_color_{};
    std::array<float, 4> mesh_radii_{};
    float mesh_zoom_{1.f};
};

}

struct MenuClips::Impl {
    RmlD3D11& renderer;
    Resolve resolve;
    Retired retired;
    std::vector<ClipElement*> elements;
    Clock::time_point origin = Clock::now();
};

MenuClips::MenuClips(RmlD3D11& renderer, Resolve resolve)
    : impl_(new Impl{renderer, std::move(resolve), {}, {}}) {}

MenuClips::~MenuClips() = default;

void MenuClips::update(bool suspended)
{
    for (auto* element : impl_->elements) element->update(suspended, impl_->resolve, impl_->origin);
    std::erase_if(impl_->retired, [](const auto& playback) {
        return WaitForSingleObject(playback->worker.native_handle(), 0) == WAIT_OBJECT_0;
    });
}

Rml::ElementPtr MenuClips::InstanceElement(Rml::Element*, const Rml::String& tag, const Rml::XMLAttributes&)
{
    auto element = std::make_unique<ClipElement>(tag, impl_->renderer, impl_->retired);
    impl_->elements.push_back(element.get());
    return Rml::ElementPtr(element.release());
}

void MenuClips::ReleaseElement(Rml::Element* element)
{
    std::erase(impl_->elements, static_cast<ClipElement*>(element));
    delete element;
}

}
