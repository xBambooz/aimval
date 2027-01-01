#include "menus.hpp"
#include "valorant_import.hpp"
#include "valorant_preview.hpp"

#include "av/platform/window.hpp"

#include <commdlg.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <charconv>

namespace aimval {
namespace {

template<class T>
bool slider(const char* label, T& value, T low, T high, const char* format)
{
    ImGui::SetNextItemWidth(260);
    constexpr auto type = std::is_same_v<T, double> ? ImGuiDataType_Double :
        std::is_same_v<T, float> ? ImGuiDataType_Float : ImGuiDataType_S32;
    return ImGui::SliderScalar(label, type, &value, &low, &high, format,
                               ImGuiSliderFlags_AlwaysClamp);
}

bool fps_limit(const char* label, int& limit, int minimum)
{
    ImGui::PushID(label);
    bool changed = slider("##slider", limit, minimum, 10000, "%d");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(72);
    std::array<char, 32> text{};
    std::to_chars(text.data(), text.data() + text.size(), limit);
    const bool enter = ImGui::InputText("##value", text.data(), text.size(),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (enter || ImGui::IsItemDeactivatedAfterEdit()) {
        const int next = parse_fps_limit(text.data(), limit, minimum);
        changed |= next != limit;
        limit = next;
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
    ImGui::PopID();
    return changed;
}

std::vector<std::filesystem::path> choose_files(HWND window)
{
    std::array<wchar_t, 32768> files{};
    const auto directory = valorant_config_root();
    OPENFILENAMEW picker{};
    picker.lStructSize = sizeof(picker);
    picker.hwndOwner = window;
    picker.lpstrFilter = L"VALORANT settings\0*.ini;*.json\0\0";
    picker.lpstrFile = files.data();
    picker.nMaxFile = static_cast<DWORD>(files.size());
    picker.lpstrInitialDir = directory.c_str();
    picker.lpstrTitle = L"Choose settings from one VALORANT account";
    picker.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
        OFN_ALLOWMULTISELECT | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&picker)) {
        if (CommDlgExtendedError()) {
            throw std::runtime_error("Could not open the settings picker.");
        }
        return {};
    }
    const std::filesystem::path first(files.data());
    const wchar_t* next = files.data() + wcslen(files.data()) + 1;
    if (!*next) {
        return {first};
    }
    std::vector<std::filesystem::path> result;
    while (*next) {
        result.push_back(first / next);
        next += wcslen(next) + 1;
    }
    return result;
}

}

void Menus::settings_page(double fov, bool reflex_available)
{
    bool changed = std::exchange(changed_binding_, false);
    if (ImGui::BeginTabBar("Settings sections")) {
        const auto tab = [&](int index) {
            return select_tab_ && settings_tab_ == index ? ImGuiTabItemFlags_SetSelected : 0;
        };
        if (ImGui::BeginTabItem("Mouse and crosshair", nullptr, tab(0))) {
            const bool split = ImGui::GetContentRegionAvail().x >= 950;
            if (split) {
                ImGui::BeginTable("Mouse and crosshair controls", 2);
                ImGui::TableNextColumn();
            }
            changed |= slider("Sensitivity", settings_.sensitivity, .001, 10., "%.4f");
            changed |= slider("ADS multiplier", settings_.ads, .01, 10., "%.3f");
            changed |= slider("Scope multiplier", settings_.scope, .01, 10., "%.3f");
            int ads_mode = settings_.ads_toggle ? 0 : 1;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Aim down sights", &ads_mode, "Toggle\0Hold\0")) {
                if (!settings_.sniper_ads_toggle) settings_.sniper_ads_toggle = settings_.ads_toggle;
                settings_.ads_toggle = ads_mode == 0;
                changed = true;
            }
            int hand = settings_.left_handed ? 0 : 1;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Viewmodel Position", &hand, "Left\0Right\0")) {
                settings_.left_handed = hand == 0;
                changed = true;
            }
            int sniper_mode = settings_.sniper_ads_toggle.value_or(settings_.ads_toggle) ? 0 : 1;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Sniper rifle aim", &sniper_mode, "Toggle\0Hold\0")) {
                settings_.sniper_ads_toggle = sniper_mode == 0;
                changed = true;
            }
            if (sniper_mode == 0) {
                changed |= ImGui::Checkbox("Auto Re-enter Scope", &settings_.auto_rescope_sniper);
                int scope_mode = settings_.scope_zoom_key_only ? 1 : 0;
                ImGui::SetNextItemWidth(260);
                if (ImGui::Combo("2x zoom (toggle scope)", &scope_mode, "Second click\0" "2x key only\0")) {
                    settings_.scope_zoom_key_only = scope_mode == 1;
                    changed = true;
                }
            }
            changed |= slider("DPI note", settings_.dpi, 1, 100000, "%d");
            ImGui::Text("Horizontal FOV   %.1f° at 16:9", fov);
            if (split) {
                ImGui::TableNextColumn();
            } else {
                ImGui::Spacing();
            }
            auto& profile = settings_.crosshair;
            const auto toggle = [&](const char* title, const char* key, bool fallback) {
                bool value = profile.value(key, fallback);
                if (ImGui::Checkbox(title, &value)) {
                    profile[key] = value;
                    changed = true;
                }
            };
            const auto size = [&](const char* title, const char* key, float fallback, float max) {
                float value = profile.value(key, fallback);
                if (slider(title, value, 0.f, max, "%.0f")) {
                    profile[key] = value;
                    changed = true;
                }
            };
            constexpr const char* colors[]{"White", "Green", "Yellow green", "Green yellow",
                                            "Yellow", "Cyan", "Pink", "Red", "Custom"};
            int color = std::clamp(profile.value("colorIndex", 0), 0, 8);
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Crosshair color", &color, colors, std::size(colors))) {
                profile["colorIndex"] = color;
                changed = true;
            }
            toggle("Center dot", "centerDot", false);
            toggle("Outlines", "outlines", true);
            toggle("Inner lines", "innerLines", true);
            toggle("Outer lines", "outerLines", true);
            size("Inner length", "innerLength", 6, 20);
            size("Inner thickness", "innerThickness", 2, 10);
            size("Inner gap", "innerOffset", 3, 20);
            if (split) {
                ImGui::EndTable();
            }
            int movement = settings_.movement_ruleset == "upstream" ? 1 : 0;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Movement rules", &movement, "VALORANT\0Upstream\0")) {
                settings_.movement_ruleset = movement == 1 ? "upstream" : "valorant";
                changed = true;
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Keybinds", nullptr, tab(1))) {
            int crouch_mode = settings_.crouch_toggle ? 0 : 1;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Crouch mode", &crouch_mode, "Toggle\0Hold\0")) {
                settings_.crouch_toggle = crouch_mode == 0;
                changed = true;
            }
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Scroll jump", &settings_.scroll_jump, "Off\0Up\0Down\0Both\0")) {
                changed = true;
            }
            if (ImGui::Checkbox("Scroll weapon cycle", &settings_.scroll_cycle)) {
                changed = true;
            }
            keybinds();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Video", nullptr, tab(2))) {
            if (ImGui::Checkbox("RmlUi menus", &use_rml_)) {
                save_menu_backend();
            }
            if (ImGui::Button("Apply VALORANT Competitive Low")) {
                apply_competitive_low_profile(settings_);
                changed = true;
            }
            if constexpr (legacy_video_controls_enabled) {
            const auto active_preset = effective_graphics_preset(settings_);
            int preset_idx = active_preset == GraphicsPreset::compat ? 0
                : active_preset == GraphicsPreset::performance ? 1
                : active_preset == GraphicsPreset::balanced ? 2
                : active_preset == GraphicsPreset::quality ? 3 : 4;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Graphics preset", &preset_idx,
                             "Compatibility\0Performance\0Balanced\0Quality\0Custom\0") &&
                preset_idx >= 0 && preset_idx <= 3) {
                constexpr std::array presets{GraphicsPreset::compat, GraphicsPreset::performance,
                                             GraphicsPreset::balanced, GraphicsPreset::quality};
                apply_graphics_preset(settings_, presets[preset_idx]);
                changed = true;
            }
            }
            int ui_mode = settings_.interface_mode == InterfaceMode::performance ? 1 : 0;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Interface", &ui_mode, "Enhanced\0Performance\0")) {
                settings_.interface_mode = ui_mode == 1 ? InterfaceMode::performance
                                                        : InterfaceMode::enhanced;
                changed = true;
            }
            int display = settings_.fullscreen ? 0 : settings_.borderless ? 1 : 2;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Display mode", &display, "Fullscreen\0Borderless\0Windowed\0")) {
                settings_.fullscreen = display == 0;
                settings_.borderless = display != 2;
                changed = true;
            }
            ImGui::SetNextItemWidth(260);
            changed |= ImGui::Combo("Anti-Aliasing", &settings_.anti_aliasing,
                                    "None\0FXAA\0MSAA 2x\0MSAA 4x\0");
            // openVaim 1.5.0 3d-render-scale-v1 (Dc2Dm9E6.js:2): the row, its
            // "Render N%" labels and the renderSize hint.
            {
                int scale_index = 2;
                for (std::size_t i = 0; i < render_scale_options.size(); ++i) {
                    if (valid_render_scale(settings_.render_scale) &&
                        render_scale_options[i] == settings_.render_scale) {
                        scale_index = static_cast<int>(i);
                    }
                }
                ImGui::SetNextItemWidth(260);
                if (ImGui::Combo("3D render scale", &scale_index,
                                 "50%\0" "75%\0" "100%\0" "125%\0")) {
                    settings_.render_scale = render_scale_options[static_cast<std::size_t>(scale_index)];
                    changed = true;
                }
                if (ImGui::IsItemHovered()) {
                    const auto layout = render_scale_layout(
                        static_cast<unsigned>(ImGui::GetIO().DisplaySize.x),
                        static_cast<unsigned>(ImGui::GetIO().DisplaySize.y), settings_.render_scale);
                    ImGui::SetTooltip("%s", render_scale_hint(layout.scene_width, layout.scene_height).c_str());
                }
            }
        if constexpr (legacy_video_controls_enabled) {
            int lamps = settings_.few_map_lamps ? 1 : 0;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Map lamps", &lamps, "All\0" "2 nearest\0")) {
                settings_.few_map_lamps = lamps == 1;
                changed = true;
            }
            int textures = settings_.flat_map_textures ? 1 : 0;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Map textures", &textures, "Normal\0Flat\0")) {
                settings_.flat_map_textures = textures == 1;
                changed = true;
            }
            changed |= ImGui::Checkbox("Sun shadows", &settings_.sun_shadows);
            changed |= ImGui::Checkbox("Map culling", &settings_.map_culling);
        }
            if constexpr (legacy_video_controls_enabled)
                changed |= ImGui::Checkbox("Pass timings", &settings_.profile_passes);
            changed |= ImGui::Checkbox("Bot ragdoll", &settings_.bot_ragdoll);
#ifdef AIMVAL_FRAME_WARP
            if (reflex_available)
                changed |= ImGui::Checkbox("NVIDIA Reflex Frame Warp", &settings_.frame_warp);
#endif
            changed |= ImGui::Checkbox("Minimap rotate", &settings_.minimap_rotates);
            changed |= slider("Minimap zoom", settings_.minimap_zoom, .5f, 2.f, "%.2f");
            changed |= ImGui::Checkbox("Minimap centered", &settings_.minimap_centered);
            changed |= slider("Minimap size", settings_.minimap_size, .8f, 1.2f, "%.2f");
            changed |= ImGui::Checkbox("Minimap vision cones", &settings_.minimap_vision_cones);
            changed |= ImGui::Checkbox("Show drill enemies on minimap", &settings_.minimap_drill_enemies);
            int performance_counter = std::clamp(settings_.performance_counter, 0, 2);
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Performance counter", &performance_counter,
                             "Off\0On\0On + details\0")) {
                settings_.performance_counter = performance_counter;
                changed = true;
            }
            constexpr std::array filtering_values{1, 2, 4, 8, 16};
            int filtering = int(std::find(filtering_values.begin(), filtering_values.end(),
                                          settings_.anisotropic_filtering) - filtering_values.begin());
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Anisotropic Filtering", &filtering, "Off\0" "2x\0" "4x\0" "8x\0" "16x\0")) {
                settings_.anisotropic_filtering = filtering_values[filtering];
                changed = true;
            }
        if constexpr (legacy_video_controls_enabled) {
            changed |= ImGui::Checkbox("Valorant lighting", &settings_.valorant_lighting);
            int sky = settings_.skybox ? 1 : 0;
            if (ImGui::Combo("Sky background", &sky, "Original\0Autumn Field\0")) {
                settings_.skybox = sky == 1;
                changed = true;
            }
        }
            changed |= ImGui::Checkbox("KAY/O arms in Duels", &settings_.kayo_arms);
            int headshot_fx = settings_.headshot_effect == HeadshotEffect::blood ? 0 : 1;
            ImGui::SetNextItemWidth(260);
            if (ImGui::Combo("Damage effect", &headshot_fx, "Blood\0Sparks\0")) {
                settings_.headshot_effect = headshot_fx == 0 ? HeadshotEffect::blood : HeadshotEffect::sparks;
                changed = true;
            }
        if constexpr (legacy_video_controls_enabled) {
            changed |= ImGui::Checkbox("Cascaded sun shadows", &settings_.shadow_cascades);
            changed |= ImGui::Checkbox("Ambient occlusion", &settings_.ssao);
            changed |= ImGui::Checkbox("Map effects", &settings_.map_vfx);
            ImGui::SetNextItemWidth(260);
            changed |= ImGui::SliderFloat("Map effect density", &settings_.map_vfx_density,
                                          0.0f, 1.0f, "%.2f");
            ImGui::SetNextItemWidth(260);
            changed |= ImGui::Combo("Agent shadows", &settings_.agent_shadows, "Off\0Blob\0");
        }
            const auto count = GetSystemMetrics(SM_CMONITORS);
            const auto current = std::to_string(settings_.monitor);
            ImGui::SetNextItemWidth(260);
            if (ImGui::BeginCombo("Monitor", current.c_str())) {
                for (int monitor = 1; monitor <= count; ++monitor) {
                    const auto label = std::to_string(monitor);
                    if (ImGui::Selectable(label.c_str(), monitor == settings_.monitor)) {
                        settings_.monitor = monitor;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            changed |= ImGui::Checkbox("VSync", &settings_.vsync);
            changed |= fps_limit("FPS cap (0 for unlimited)", settings_.cap, 0);
            changed |= ImGui::Checkbox("Limit FPS in background", &settings_.limit_fps_background);
            changed |= fps_limit("Max FPS in background", settings_.max_fps_background, 1);
            if (reflex_available) {
                ImGui::SetNextItemWidth(260);
                changed |= ImGui::Combo("Reflex", &settings_.reflex, "Off\0On\0On + boost\0");
            } else if (amd_anti_lag_available()) {
                int anti_lag = settings_.reflex == 0 ? 0 : 1;
                ImGui::SetNextItemWidth(260);
                if (ImGui::Combo("AMD Radeon Anti-Lag 2", &anti_lag, "Off\0On\0")) {
                    settings_.reflex = anti_lag;
                    changed = true;
                }
            } else {
                ImGui::TextDisabled("Low latency: Off (supported NVIDIA or AMD GPU/driver required)");
            }
            ImGui::SeparatorText("Stats");
            changed |= ImGui::Checkbox("Network RTT", &settings_.show_network_rtt);
            changed |= ImGui::Checkbox("Packet loss", &settings_.show_packet_loss);
            ImGui::SetNextItemWidth(260);
            changed |= ImGui::Combo("Network buffering", &settings_.network_buffering,
                                    "Minimum\0Moderate\0Maximum\0");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Audio", nullptr, tab(3))) {
            float percent = settings_.volume * 100;
            if (slider("Master volume", percent, 0.f, 100.f, "%.0f%%")) {
                settings_.volume = percent / 100;
                changed = true;
            }
            percent = settings_.announcer_volume * 100;
            if (slider("Announcer volume", percent, 0.f, 100.f, "%.0f%%")) {
                settings_.announcer_volume = percent / 100;
                changed = true;
            }
            changed |= ImGui::Checkbox("Kill streak announcements", &settings_.streak_announcements);
            changed |= ImGui::Checkbox("Match title sound", &settings_.match_title_sound);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Import", nullptr, tab(4))) {
            // Same preview, backup and undo as the RmlUi wizard. One menu, one preview.
            static std::optional<ImportPreview> preview;
            if (button("Import VALORANT settings", 244, true)) {
                try {
                    preview.reset();
                    const auto files = choose_files(static_cast<HWND>(window_));
                    if (!files.empty()) {
                        preview = preview_valorant_import(files);
                    }
                } catch (const std::exception& error) {
                    error_ = error.what();
                }
            }
            if (has_import_backup(path_) && button("Undo last import", 244, false)) {
                try {
                    settings_ = undo_valorant_import(path_, default_settings_);
                    enforce_competitive_lighting(settings_);
                    save();
                    preview.reset();
                } catch (const std::exception& error) {
                    error_ = error.what();
                }
            }
            if (preview) {
                if (!preview->imported.profiles.empty() &&
                    ImGui::BeginCombo("Crosshair profile",
                                      preview->imported.profiles[preview->profile].name.c_str())) {
                    for (std::size_t i = 0; i < preview->imported.profiles.size(); ++i) {
                        ImGui::PushID(static_cast<int>(i));
                        if (ImGui::Selectable(preview->imported.profiles[i].name.c_str(),
                                              i == preview->profile)) {
                            try {
                                preview = preview_valorant_import(preview->files, true, i);
                            } catch (const std::exception& error) {
                                error_ = error.what();
                            }
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                for (const auto& diff : preview->diffs) {
                    ImGui::BulletText("%s: %s", diff.label.c_str(), diff.after.c_str());
                }
                for (const auto& warning : preview->imported.warnings) {
                    ImGui::TextWrapped("%s", warning.c_str());
                }
                if (preview->changed && button("Apply import", 244, true)) {
                    try {
                        auto next = preview->imported.apply(settings_, preview->profile);
                        enforce_competitive_lighting(next);
                        apply_valorant_import(path_, settings_, next);
                        settings_ = std::move(next);
                        preview.reset();
                    } catch (const std::exception& error) {
                        error_ = error.what();
                    }
                }
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        select_tab_ = false;
    }
    if (changed) {
        save();
    }
}

}
