#pragma once

// Private overlay only. No source pack or substitute particles are bundled.
#include "agent_cue_player.hpp"
#include "source_ability_bindings.hpp"
#include "../../engine/render/viewmodel/ability_play.hpp"
#include "av/core/json.hpp"
#include <vfx/descriptor.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <filesystem>
#include <memory>
#include <vector>

namespace aimval {

class SourceAbilityFx {
public:
    static std::unique_ptr<SourceAbilityFx> load(ID3D11Device* device, const std::filesystem::path& dir)
    {
        const auto receipt_path = dir / "source-bindings.json";
        if (!std::filesystem::is_regular_file(receipt_path)) return {};
        const auto descriptor = av::vfx::parse_descriptor(av::read_json(dir / "descriptor.json"), "standard");
        std::vector<std::string> names;
        for (const auto& effect : descriptor.effects)
            if (!effect.cue.empty()) names.push_back(effect.cue);
        auto bindings = source_ability_bindings(av::read_json(receipt_path), names);
        if (!bindings.any()) return {};
        return std::unique_ptr<SourceAbilityFx>(new SourceAbilityFx(device, dir, std::move(bindings)));
    }

    template <class Model>
    void draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
              unsigned w, unsigned h, const av::MapCamera& camera, float view_fov,
              const SourceCameraInput& in, const Model* model)
    {
        const auto samples = clock_.sample(in);
        if (generation_ != clock_.generation()) {
            generation_ = clock_.generation();
            notifies_.clear();
            player_.reset();
        }
        if (!in.active) return;
        hud_.clear();
        view_.clear();
        for (const auto& sample : samples.view()) {
            const auto i = static_cast<std::size_t>(sample.cue);
            if (!bindings_.camera[i]) continue;
            const auto& spec = source_camera_cues[i];
            // Source camera socket x is forward in UE centimetres. Other transforms are
            // baked into the verified descriptor, never synthesized by this adapter.
            const auto anchor = glm::translate(AgentCuePlayer::basis(), glm::vec3{spec.forward_cm, 0, 0});
            auto& pass = spec.hud ? hud_ : view_;
            pass.push_back({std::string(spec.name), sample.id ^ (std::uint64_t{i} << 56),
                            anchor, sample.age, sample.stop});
        }

        // Q's specific particles and attachment policy come from actual source montage
        // notify records, not a guessed asset name or an invented hand material.
        if (!model || in.montage.empty()) notifies_.clear();
        else {
            const auto socket = [&](std::string_view id) -> std::optional<glm::mat4> {
                if (const auto at = model->ability_socket(id))
                    return glm::scale(glm::make_mat4(at->data()), glm::vec3{1, -1, 1});
                return std::nullopt;
            };
            const auto now = in.visual_tick * av::sim::tick_seconds;
            std::erase_if(notifies_, [&](const auto& n) {
                return n.serial != in.serial || n.binding->montage != in.montage ||
                    now < n.began || now - n.began > n.binding->max_seconds;
            });
            for (const auto& notify : model->ability_notifies()) {
                if (notify.kind != av::vm::AbilityNotifyKind::particle || notify.serial != in.serial ||
                    notify.montage != in.montage || !std::isfinite(notify.late) || notify.late < 0.f)
                    continue;
                const auto binding = std::ranges::find_if(bindings_.notifies, [&](const auto& b) {
                    return b.montage == notify.montage && b.asset == notify.asset;
                });
                if (binding == bindings_.notifies.end() || notify.late > binding->max_seconds ||
                    notifies_.size() >= 32) continue;
                const auto at = socket(notify.socket);
                if (!at) continue; // A missing rig socket is not the camera origin.
                // begin/prepare can report the same serialized notify more than once
                // across overlapping frame snapshots.
                if (std::ranges::any_of(notifies_, [&](const auto& n) {
                        return n.serial == notify.serial && n.binding == &*binding &&
                            n.notify_time == notify.time && n.socket == notify.socket;
                    })) continue;
                notifies_.push_back({&*binding, std::string(notify.socket), notify.serial,
                    notify.time, now - notify.late, *at, ++notify_id_,
                    notify.duration > 0.f && std::isfinite(notify.duration) ? notify.duration
                        : (std::numeric_limits<float>::max)()});
            }
            for (auto& n : notifies_) {
                if (n.binding->follow) {
                    const auto at = socket(n.socket);
                    if (!at) continue;
                    n.anchor = *at;
                }
                view_.push_back({n.binding->cue, (generation_ << 32) ^ n.id,
                                 n.anchor, static_cast<float>(now - n.began), n.stop});
            }
        }
        const float seconds = static_cast<float>(in.visual_tick * av::sim::tick_seconds);
        player_.draw_camera(context, target, w, h, camera, view_fov, seconds, view_);
        player_.draw_camera(context, target, w, h, camera, 70.f, seconds, hud_);
    }

private:
    SourceAbilityFx(ID3D11Device* device, const std::filesystem::path& dir, SourceAbilityBindings bindings)
        : player_(device, dir, "source-ability"), bindings_(std::move(bindings)) {}
    struct NotifyTrack {
        const SourceNotifyBinding* binding;
        std::string socket;
        std::uint32_t serial;
        float notify_time;
        double began;
        glm::mat4 anchor;
        std::uint64_t id;
        float stop;
    };
    AgentCuePlayer player_;
    SourceAbilityBindings bindings_;
    SourceCameraClock clock_;
    std::uint64_t generation_{}, notify_id_{};
    std::vector<NotifyTrack> notifies_;
    std::vector<av::vfx::Cue> hud_, view_;
};

} // namespace aimval
