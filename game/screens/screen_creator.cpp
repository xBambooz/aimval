#include "../../apps/client/drill_recording.hpp"
#include "player_screens.hpp"
#include "creator_detailed.hpp"
#include "creator_draft_backup.hpp"
#include "map_turns.hpp"
#include "player_data.hpp"
#include "player_settings.hpp"
#include "../services/workshop.hpp"
#include "../../apps/client/workshop_session.hpp"

#include "av/core/json.hpp"
#include "av/core/log.hpp"
#include "av/core/file_layers.hpp"
#include "av/sim/collision.hpp"
#include "av/sim/studio.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>
#include <d3d11.h>
#include <wrl/client.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <iterator>
#include <numbers>
#include <string>
#include <vector>

// The Creator screen: a top down map with the packed minimap, item markers,
// routes and trigger lines, plus the drill settings and the Runs library. The
// drill object and the export are the av::sim::studio ports of
// app/studio/drill.js and tools/export-studio-drills.mjs @f74986c.

namespace aimval {
namespace {

using nlohmann::json;

class CreatorDetailElement : public Rml::Element {
public:
    explicit CreatorDetailElement(const Rml::String& tag) : Element(tag) {}
    ID3D11ShaderResourceView* texture{};
    void OnRender() override
    {
        if (!texture) return;
        const float w = GetClientWidth(), h = GetClientHeight();
        const Rml::ColourbPremultiplied white(255, 255, 255, 255);
        const std::array<Rml::Vertex, 4> vertices{{
            {{0, 0}, white, {0, 0}}, {{w, 0}, white, {1, 0}},
            {{w, h}, white, {1, 1}}, {{0, h}, white, {0, 1}}}};
        const std::array<int, 6> indices{0, 1, 2, 0, 2, 3};
        auto* renderer = Rml::GetRenderInterface();
        const auto geometry = renderer->CompileGeometry({vertices.data(), vertices.size()},
            {indices.data(), indices.size()});
        renderer->RenderGeometry(geometry, GetAbsoluteOffset(),
            reinterpret_cast<Rml::TextureHandle>(texture));
        renderer->ReleaseGeometry(geometry);
    }
};

constexpr const char* range_size_names[] = {"small", "medium", "large"};

bool parse_number(const std::string& text, double& value)
{
    if (text.empty()) {
        return false;
    }
    std::size_t used = 0;
    try {
        const double parsed = std::stod(text, &used);
        if (used != text.size() || !std::isfinite(parsed)) {
            return false;
        }
        value = parsed;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::string number_text(double value)
{
    return std::format("{:.2f}", value);
}

std::string letter_for(const json& item)
{
    const auto kind = item.value("kind", std::string());
    if (kind == "bot") {
        if (item.value("form", std::string()) == "dot") {
            return "D";
        }
        const auto move = item.value("move", std::string());
        return move == "mirror" ? "M" : move == "hunter" ? "Hu" : "H";
    }
    if (kind == "targets") {
        return "T";
    }
    if (kind == "smoke") {
        return "S";
    }
    if (kind == "wall") {
        return "W";
    }
    if (kind == "block") {
        return "B";
    }
    return "?";
}

std::string class_for(const json& item)
{
    const auto kind = item.value("kind", std::string());
    if (kind == "bot") {
        return item.value("form", std::string()) == "dot" ? "creator-dot" : "creator-bot";
    }
    return "creator-" + kind;
}

std::filesystem::path pick_import_file(const std::filesystem::path& initial_directory = {})
{
    wchar_t file[MAX_PATH]{};
    const auto directory = initial_directory.wstring();
    std::error_code error;
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.lpstrFilter = L"AimVal JSON\0*.json\0All files\0*.*\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    if (!directory.empty() && std::filesystem::is_directory(initial_directory, error)) {
        dialog.lpstrInitialDir = directory.c_str();
    }
    dialog.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&dialog)) {
        return std::filesystem::path(file);
    }
    return {};
}

} // namespace

void register_creator_detail_element()
{
    static Rml::ElementInstancerGeneric<CreatorDetailElement> instancer;
    Rml::Factory::RegisterElementInstancer("creatordetail", &instancer);
}

void PlayerScreens::draw_creator_detailed(const av::D3D11Renderer& renderer)
{
    auto* stage = document_->GetElementById("creator-map");
    auto* element = dynamic_cast<CreatorDetailElement*>(document_->GetElementById("creator-detail"));
    if (!stage || !element) return;
    element->texture = nullptr;
    const auto place = creator_.value("place", std::string("range"));
    if (!creator_detailed_ || place == "range") {
        creator_fly_keys_ = 0;
        creator_fly_last_ = {};
        stage->SetClass("is-detailed", false);
        return;
    }
    try {
        if (!creator_detail_scene_ || creator_detail_place_ != place) {
            const auto pack = creator_map_pack(data_, place);
            if (pack.empty()) throw std::runtime_error("Map pack unavailable");
            auto scene = std::make_shared<CreatorDetailed>(renderer.device(), data_.parent_path(), pack, place);
            creator_detail_scene_ = std::move(scene);
            creator_detail_place_ = place;
            creator_detail_levels_ = {};
            if (const auto collision = av::FileLayers::upward(data_.parent_path()).resolve(
                    std::filesystem::path("aim-maps") / (place + ".collision.json"))) {
                try { creator_detail_levels_ = av::sim::CollisionWorld::load_studio_levels(*collision); }
                catch (const std::exception&) { creator_detail_levels_ = {}; }
            }
            const auto& start = creator_.at("start");
            creator_orbit_target_ = {start.value("x", 0.0), start.value("y", 0.0), start.value("z", 0.0)};
            creator_orbit_yaw_ = start.value("facing", 0.0) * std::numbers::pi / 180.0;
            creator_orbit_pitch_ = 40.0 * std::numbers::pi / 180.0;
            creator_orbit_distance_ = 26;
        }
        const auto now = std::chrono::steady_clock::now();
        if (creator_fly_last_ != std::chrono::steady_clock::time_point{}) {
            const double dt = std::chrono::duration<double>(now - creator_fly_last_).count();
            creator_fly(creator_orbit_target_, creator_orbit_yaw_,
                int(bool(creator_fly_keys_ & 1)) - int(bool(creator_fly_keys_ & 2)),
                int(bool(creator_fly_keys_ & 8)) - int(bool(creator_fly_keys_ & 4)),
                int(bool(creator_fly_keys_ & 16)) - int(bool(creator_fly_keys_ & 32)),
                (creator_fly_keys_ & 64) != 0, dt);
        }
        creator_fly_last_ = now;
        av::MapCamera camera;
        const auto yaw = creator_orbit_yaw_, pitch = creator_orbit_pitch_, dist = creator_orbit_distance_;
        camera.eye = {float(creator_orbit_target_[0] + std::sin(yaw) * std::cos(pitch) * dist),
            float(creator_orbit_target_[1] + std::sin(pitch) * dist),
            float(creator_orbit_target_[2] + std::cos(yaw) * std::cos(pitch) * dist)};
        camera.yaw = float(yaw);
        camera.pitch = float(-pitch);
        camera.fov_16_9 = float(2 * std::atan(std::tan(25.0 * std::numbers::pi / 180.0) * 16 / 9) * 180 / std::numbers::pi);
        std::vector<std::string> looks;
        std::vector<av::agents::Instance> agents;
        const auto& items = creator_.at("items");
        looks.reserve(items.size()); agents.reserve(items.size());
        for (const auto& item : items) {
            if (item.value("kind", std::string()) != "bot" || item.value("form", std::string()) == "dot") continue;
            looks.push_back(item.value("look", std::string("phoenix")));
            av::agents::Instance agent;
            agent.id = unsigned(agents.size() + 1);
            agent.position = {item.value("x", 0.f), item.value("y", 0.f), item.value("z", 0.f)};
            agent.yaw = creator_agent_yaw(item, creator_.at("start"));
            agent.crouch = item.value("crouch", false) ? 1.f : 0.f;
            agent.look = looks.back(); agent.motion = "stand"; agent.outline = false;
            agents.push_back(agent);
        }
        element->texture = creator_detail_scene_->render(renderer.context(),
            unsigned(std::max(1.f, stage->GetClientWidth())), unsigned(std::max(1.f, stage->GetClientHeight())), camera, agents);
        stage->SetClass("is-detailed", element->texture != nullptr);
    } catch (const std::exception& error) {
        stage->SetClass("is-detailed", false);
        creator_detail_scene_.reset(); creator_detail_place_.clear();
        creator_status_ = std::string("Detailed map unavailable: ") + error.what();
        set_text(document_, "creator-status", markup(creator_status_));
        document_->GetElementById("creator-status")->SetClass("is-hidden", false);
        creator_detailed_ = false;
    }
}

bool PlayerScreens::handle_creator_detailed_event(Rml::Event& event)
{
    if (!creator_detailed_ || !creator_detail_scene_) return false;
    auto* stage = document_->GetElementById("creator-map");
    if (!stage || !stage->IsClassSet("is-detailed")) return false;
    const auto id = event.GetId();
    if (id == Rml::EventId::Keydown || id == Rml::EventId::Keyup) {
        auto* focused = ui_.context().GetFocusElement();
        const bool typing = focused && (focused->GetTagName() == "input" ||
            focused->GetTagName() == "textarea" || focused->GetTagName() == "select");
        const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter("key_identifier", 0));
        unsigned bit = 0;
        switch (key) {
        case Rml::Input::KI_W: bit = 1; break;
        case Rml::Input::KI_S: bit = 2; break;
        case Rml::Input::KI_A: bit = 4; break;
        case Rml::Input::KI_D: bit = 8; break;
        case Rml::Input::KI_SPACE: bit = 16; break;
        case Rml::Input::KI_LCONTROL: case Rml::Input::KI_RCONTROL: bit = 32; break;
        case Rml::Input::KI_LSHIFT: case Rml::Input::KI_RSHIFT: bit = 64; break;
        default: break;
        }
        const bool modified = event.GetParameter("alt_key", false) || event.GetParameter("meta_key", false);
        if (bit && (id == Rml::EventId::Keyup || (!typing && !modified))) {
            if (id == Rml::EventId::Keyup) creator_fly_keys_ &= ~bit;
            else creator_fly_keys_ |= bit;
            event.StopPropagation();
            return true;
        }
        if (typing) creator_fly_keys_ = 0;
        return false;
    }
    const float x = event.GetParameter("mouse_x", 0.f), y = event.GetParameter("mouse_y", 0.f);
    const auto offset = stage->GetAbsoluteOffset();
    const bool inside = x >= offset.x && y >= offset.y && x < offset.x + stage->GetClientWidth()
        && y < offset.y + stage->GetClientHeight();
    if (id == Rml::EventId::Mousedown && inside) {
        const int button = event.GetParameter("button", 0);
        creator_camera_drag_ = button == 0 && !event.GetParameter("shift_key", false) ? 0 : 1;
        creator_drag_x_ = x; creator_drag_y_ = y;
        creator_camera_travel_ = 0;
        return true;
    }
    if (id == Rml::EventId::Mouseup && creator_camera_drag_ >= 0) {
        creator_camera_drag_ = -1;
        return true;
    }
    if (id == Rml::EventId::Mousemove && creator_camera_drag_ >= 0) {
        const double dx = x - creator_drag_x_, dy = y - creator_drag_y_;
        creator_drag_x_ = x; creator_drag_y_ = y;
        creator_camera_travel_ += std::abs(dx) + std::abs(dy);
        // port: app/studio/view3d.js:851-872 @91eb5be.
        if (creator_camera_drag_ == 0) {
            creator_orbit_yaw_ -= dx * .006;
            creator_orbit_pitch_ = std::clamp(creator_orbit_pitch_ + dy * .006,
                8 * std::numbers::pi / 180, 88 * std::numbers::pi / 180);
        } else {
            const double forward = dy * creator_orbit_distance_ * .0015;
            const double right = -dx * creator_orbit_distance_ * .0015;
            creator_orbit_target_[0] += -std::sin(creator_orbit_yaw_) * forward + std::cos(creator_orbit_yaw_) * right;
            creator_orbit_target_[2] += -std::cos(creator_orbit_yaw_) * forward - std::sin(creator_orbit_yaw_) * right;
        }
        return true;
    }
    if (id == Rml::EventId::Mousescroll && inside) {
        const auto delta = event.GetParameter("wheel_delta_y", 0.f);
        creator_orbit_distance_ = std::clamp(creator_orbit_distance_ * std::exp(delta * .15), 3.0, 400.0);
        return true;
    }
    if (id == Rml::EventId::Click && inside && creator_camera_travel_ >= 4) {
        creator_camera_travel_ = 0;
        return true;
    }
    return false;
}

double PlayerScreens::creator_x() const
{
    return creator_cursor_x_;
}

double PlayerScreens::creator_z() const
{
    return creator_cursor_z_;
}

void PlayerScreens::creator_new()
{
    creator_ = av::sim::new_drill("range");
    creator_workshop_ = json::object();
    workshop_edit_stale_ = true;
    creator_selected_ = -1;
    creator_cursor_x_ = 0;
    creator_cursor_y_ = 0;
    creator_cursor_top_ = false;
    creator_cursor_z_ = -2;
    creator_loaded_ = true;
    creator_place_loaded_.clear();
    creator_status_.clear();
}

void PlayerScreens::creator_load()
{
    const auto draft = creator_folder() / "draft.json";
    std::error_code error;
    if (std::filesystem::is_regular_file(draft, error)) {
        try {
            const auto saved = av::read_json(draft);
            creator_ = av::sim::is_creator_draft(saved)
                ? av::sim::import_creator_draft(saved)
                : saved;
            av::sim::normalize(creator_);
            if (saved.contains("workshop") && saved.at("workshop").is_object())
                creator_workshop_ = saved.at("workshop");
        } catch (const std::exception&) {
            creator_new();
            creator_status_ = "The draft could not be read; started a new drill.";
        }
    } else {
        creator_new();
    }
    creator_loaded_ = true;
    creator_selected_ = creator_.contains("items") && !creator_["items"].empty() ? 0 : -1;
    creator_map_ = {};
    creator_place_loaded_.clear();
}

bool PlayerScreens::creator_save_draft()
{
    try {
        auto draft = av::sim::export_creator_draft(creator_);
        if (!creator_workshop_.empty()) draft["workshop"] = creator_workshop_;
        save_player_json(creator_folder() / "draft.json", draft);
        creator_status_.clear();
        return true;
    } catch (const std::exception& error) {
        creator_status_ = std::string("Could not save the draft: ") + error.what();
        return false;
    }
}

bool PlayerScreens::creator_backup_before_replace()
{
    if (!creator_loaded_) return true;
    // Save the edit that is actually on screen, not just an older draft on disk.
    // If either step fails, do not mutate the current editor state.
    if (!creator_save_draft()) return false;
    try {
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        (void)copy_creator_draft_backup(creator_folder(), static_cast<std::int64_t>(stamp));
        return true;
    } catch (const std::exception& error) {
        creator_status_ = std::string("Could not back up the current draft: ") + error.what();
        return false;
    }
}

void PlayerScreens::creator_export()
{
    creator_export_ok_ = false;
    try {
        const auto exported = export_creator_scenario(av::FileLayers::upward(data_.parent_path()),
            creator_);
        const auto name = av::sim::export_file_name(creator_);
        const auto path = creator_folder() / name;
        save_player_json(path, exported);
        lobby_scene_cache_.erase(exported.at("item").at("shareCode").get<std::string>());
        menus_.refresh_creator_drills();
        creator_export_ok_ = true;
        creator_status_.clear();
    } catch (const std::exception& error) {
        creator_status_ = std::string("Export failed: ") + error.what();
    }
}

void PlayerScreens::creator_import()
{
    const auto file = pick_import_file(creator_folder() / "drafts");
    if (file.empty()) {
        return;
    }
    try {
        const auto contents = av::read_json(file);
        // Read once. A failed conversion must leave the current edit intact.
        auto imported = av::sim::is_creator_draft(contents)
            ? av::sim::import_creator_draft(contents)
            : av::sim::import_drill(av::sim::parse_drill(contents, utf8_path(file.filename())));
        av::sim::normalize(imported);
        const bool empty = imported.at("items").empty();
        const bool had_draft = creator_loaded_;
        if (!creator_backup_before_replace()) return;
        creator_ = std::move(imported);
        creator_workshop_ = contents.contains("workshop") && contents.at("workshop").is_object()
            ? contents.at("workshop") : json::object();
        workshop_edit_stale_ = true;
        creator_selected_ = empty ? -1 : 0;
        creator_export_ok_ = false;
        creator_place_loaded_.clear();
        creator_cursor_top_ = false;
        creator_status_ = had_draft ? "Previous draft backed up in Import drill." : "";
    } catch (const std::exception& error) {
        creator_status_ = std::string("Import failed: ") + error.what();
    }
}

void PlayerScreens::finish_creator_recording(const CreatorRecordingLaunch& launch, std::optional<json> take)
{
    if (!take) return;
    try {
        const av::sim::ScenePoint start{launch.start.value("x", 0.0),
            launch.start.value("y", 0.0), launch.start.value("z", 0.0)};
        const auto track = av::sim::track_from_take(*take, launch.bot, start);
        if (track.is_null()) {
            creator_status_ = "The recording has no valid movement take.";
            return;
        }
        const auto folder = creator_folder() / "runs";
        std::filesystem::create_directories(folder);
        for (unsigned i = 1;; ++i) {
            const auto name = std::string("Run ") + std::to_string(i);
            const auto path = folder / (name + ".json");
            const auto contents = json{{"name", name}, {"track", track}}.dump(2);
            HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                if (GetLastError() == ERROR_FILE_EXISTS) continue;
                throw std::runtime_error("Could not create run file.");
            }
            DWORD written = 0;
            const bool ok = contents.size() <= MAXDWORD &&
                WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) &&
                written == contents.size();
            const bool closed = CloseHandle(file) != 0;
            if (!ok || !closed) {
                DeleteFileW(path.c_str());
                throw std::runtime_error("Could not write run file.");
            }
            creator_status_.clear();
            break;
        }
    } catch (const std::exception& error) {
        creator_status_ = std::string("Run recording failed: ") + error.what();
    }
}

void PlayerScreens::creator_import_run()
{
    const auto file = pick_import_file();
    if (file.empty()) {
        return;
    }
    try {
        const auto take = av::read_json(file);
        av::sim::StudioDrill bot = av::sim::new_bot("copycat", {0, 0, 0});
        json track;
        if (take.contains("take")) {
            track = av::sim::track_from_take(take["take"], bot, {0, 0, 10});
        } else if (take.contains("ticks")) {
            track = av::sim::track_from_take(take, bot, {0, 0, 10});
        } else if (take.contains("track")) {
            track = take["track"];
        }
        if (track.is_null()) {
            creator_status_ = "That file has no movement take.";
            return;
        }
        auto destination = creator_folder() / "runs" / file.stem();
        destination += L".json";
        save_player_json(destination, json{{"name", utf8_path(file.stem())}, {"track", track}});
        creator_status_.clear();
    } catch (const std::exception& error) {
        creator_status_ = std::string("Run import failed: ") + error.what();
    }
}

void PlayerScreens::creator_add_bot(std::string_view move)
{
    const av::sim::ScenePoint at{creator_cursor_x_, creator_cursor_y_, creator_cursor_z_};
    const auto bot = av::sim::new_bot(move, at);
    creator_["items"].push_back(bot);
    creator_remember_top();
    creator_selected_ = static_cast<int>(creator_["items"].size()) - 1;
    creator_status_.clear();
}

void PlayerScreens::creator_remember_top()
{
    if (!creator_cursor_top_) return;
    auto& tops = creator_["mapTops"];
    if (!tops.is_array()) tops = nlohmann::json::array();
    const auto found = std::ranges::any_of(tops, [&](const auto& top) {
        return top.is_array() && top.size() == 3 && top[0].is_number() && top[1].is_number() &&
            top[2].is_number() && std::abs(top[0].template get<double>() - creator_cursor_x_) < .006 &&
            std::abs(top[1].template get<double>() - creator_cursor_z_) < .006 &&
            std::abs(top[2].template get<double>() - creator_cursor_y_) < .005;
    });
    if (!found) tops.push_back({creator_cursor_x_, creator_cursor_z_, creator_cursor_y_});
}

std::array<double, 4> PlayerScreens::creator_world_bounds() const
{
    if (creator_map_.image) {
        return {creator_map_.x0, creator_map_.x1, creator_map_.z0, creator_map_.z1};
    }
    static const double sizes[]{24.0, 40.0, 70.0};
    std::size_t preset = 1;
    const auto range = creator_.value("rangeSize", std::string("medium"));
    if (range == "small") {
        preset = 0;
    } else if (range == "large") {
        preset = 2;
    }
    double half = sizes[preset] / 2.0;
    if (creator_.contains("arenaSize") && creator_["arenaSize"].is_number()) {
        half = creator_["arenaSize"].get<double>() / 2.0;
    }
    double x0 = -half;
    double x1 = half;
    double z0 = -half;
    double z1 = half;
    if (creator_.contains("arena") && creator_["arena"].is_object()) {
        const auto& arena = creator_["arena"];
        x0 = arena.value("x0", -half);
        x1 = arena.value("x1", half);
        z0 = arena.value("z0", -half);
        z1 = arena.value("z1", half);
    }
    // A little margin so the arena edge is visible and items at the edge are not
    // cut by the stage border.
    const double pad_x = (x1 - x0) * 0.12;
    const double pad_z = (z1 - z0) * 0.12;
    return {x0 - pad_x, x1 + pad_x, z0 - pad_z, z1 + pad_z};
}

void PlayerScreens::creator_project(double x, double z, double& left, double& top) const
{
    const auto bounds = creator_world_bounds();
    const double width = std::max(0.01, bounds[1] - bounds[0]);
    const double depth = std::max(0.01, bounds[3] - bounds[2]);
    const double u = (x - bounds[0]) / width;
    const double v = (z - bounds[2]) / depth;
    // Markers and the image share the fitted world-space rectangle.
    const auto at = turn_map_point(u, v, creator_map_.image ? creator_map_.turns : 0);
    left = at[0] * 100.0;
    top = at[1] * 100.0;
}

void PlayerScreens::creator_unproject(double left, double top, double& x, double& z) const
{
    const auto bounds = creator_world_bounds();
    const auto [u, v] = turn_map_point(std::clamp(left / 100.0, 0.0, 1.0),
        std::clamp(top / 100.0, 0.0, 1.0), 4 - (creator_map_.image ? creator_map_.turns : 0));
    x = bounds[0] + u * (bounds[1] - bounds[0]);
    z = bounds[2] + v * (bounds[3] - bounds[2]);
}

std::string PlayerScreens::creator_view_markup()
{
    const auto& drill = creator_;
    const auto at = [&](double x, double z) {
        double left = 0;
        double top = 0;
        creator_project(x, z, left, top);
        return std::format("left: {:.4f}%; top: {:.4f}%", left, top);
    };
    std::string markup;
    if (!creator_map_.image) {
        // The arena floor and its wall line. The view is padded around it.
        const auto bounds = creator_world_bounds();
        double x0 = -(bounds[1] - bounds[0]) / 2.24;
        double x1 = -x0;
        double z0 = x0;
        double z1 = -x0;
        if (drill.contains("arena") && drill["arena"].is_object()) {
            const auto& arena = drill["arena"];
            x0 = arena.value("x0", x0);
            x1 = arena.value("x1", x1);
            z0 = arena.value("z0", z0);
            z1 = arena.value("z1", z1);
        }
        double left = 0, top = 0, right = 0, bottom = 0;
        creator_project(x0, z0, left, top);
        creator_project(x1, z1, right, bottom);
        markup += std::format(
            "<div class='creator-arena' style='left: {:.4f}%; top: {:.4f}%; "
            "width: {:.4f}%; height: {:.4f}%'></div>",
            left, top, right - left, bottom - top);
    }
    if (drill.contains("start") && drill["start"].is_object()) {
        const auto x = drill["start"].value("x", 0.0);
        const auto z = drill["start"].value("z", 0.0);
        markup += std::format(
            "<div class='creator-marker creator-start' style='{}' title='Your start'>S</div>",
            at(x, z));
    }
    if (drill.contains("items") && drill["items"].is_array()) {
        for (std::size_t i = 0; i < drill["items"].size(); ++i) {
            const auto& item = drill["items"][i];
            const double x = item.value("x", 0.0);
            const double z = item.value("z", 0.0);
            const bool selected = static_cast<int>(i) == creator_selected_;
            markup += std::format(
                "<div class='creator-marker {} {}' style='{}' action='creator-select' "
                "index='{}' title='{}'>{}</div>",
                class_for(item), selected ? "is-on" : "", at(x, z), i,
                PlayerScreens::markup(av::sim::item_name(drill, item)), letter_for(item));
            if (creator_detailed_ && item.contains("route") && item["route"].is_array()) {
                for (const auto& point : item["route"]) {
                    markup += std::format(
                        "<div class='creator-dotpoint' style='{}'></div>",
                        at(point.value("x", 0.0), point.value("z", 0.0)));
                }
            }
            if (item.value("kind", std::string()) == "bot"
                && item.value("move", std::string()) == "hunter"
                && (selected || creator_detailed_)) {
                // Port: app/studio/studio.js:2522-2541, 2831-2847 @91eb5be.
                const auto handle = [&](std::string_view field, int index, double x, double z,
                                        std::string_view label, std::string_view color) {
                    if (selected) {
                        markup += std::format(
                            "<div id='hunter-{}-{}' hunter-field='{}' hunter-index='{}' "
                            "class='creator-hunter-handle {}' style='{}' title='{}'></div>",
                            field, index, field, index, color, at(x, z), label);
                    } else {
                        const auto cls = field == "hunterStop" || field == "hunterDots"
                            ? "creator-dotpoint" : "creator-triggerpoint";
                        markup += std::format("<div class='{}' style='{}'></div>", cls, at(x, z));
                    }
                };
                if (av::sim::is_hunter2(item)) {
                    const auto points = [&](const char* field, std::string_view label,
                                            std::string_view color) {
                        const auto it = item.find(field);
                        if (it == item.end() || !it->is_array()) {
                            return;
                        }
                        for (std::size_t j = 0; j < it->size(); ++j) {
                            const auto& pt = (*it)[j];
                            if (pt.is_object() && pt.contains("x") && pt["x"].is_number()
                                && pt.contains("z") && pt["z"].is_number()) {
                                handle(field, static_cast<int>(j), pt["x"].get<double>(),
                                    pt["z"].get<double>(), label, color);
                            }
                        }
                    };
                    points("hunterVias", "Way in", "es-rank-gold");
                    points("hunterDots", "Peek spot", "es-red-line");
                } else if (const auto fight = item.find("hunterFight");
                           fight == item.end() || *fight != "rush") {
                    if (item.contains("hunterStop") && item["hunterStop"].is_object()) {
                        const auto& st = item["hunterStop"];
                        handle("hunterStop", 0, st.value("x", 0.0), st.value("z", 0.0),
                            "Stop spot", "es-red-line");
                    } else if (fight != item.end() && *fight == "peek") {
                        const auto [a, b] = av::sim::hunter_peek_segment(item, drill);
                        if (selected) {
                            markup += "<div id='hunter-line' hunter-field='hunterLine' "
                                      "class='creator-hunter-line' title='Peek line'>"
                                      "<div class='creator-hunter-line-stroke es-red-line'></div></div>";
                        }
                        handle("hunterLine", 0, a.x, a.z, "Peek line start", "es-red-line");
                        handle("hunterLine", 1, b.x, b.z, "Peek line end", "es-red-line");
                    }
                }
            }
            if (creator_detailed_ && item.contains("trigger") && item["trigger"].is_object()) {
                const auto& trigger = item["trigger"];
                if (trigger.contains("a") && trigger.contains("b")) {
                    markup += std::format("<div class='creator-triggerpoint' style='{}'></div>",
                        at(trigger["a"].value("x", 0.0), trigger["a"].value("z", 0.0)));
                    markup += std::format("<div class='creator-triggerpoint' style='{}'></div>",
                        at(trigger["b"].value("x", 0.0), trigger["b"].value("z", 0.0)));
                }
            }
        }
    }
    markup += std::format("<div class='creator-cursor' style='{}'></div>",
        at(creator_cursor_x_, creator_cursor_z_));
    return markup;
}

std::string PlayerScreens::creator_items_markup()
{
    std::string markup;
    if (!creator_.contains("items") || creator_["items"].empty()) {
        return "<span class='es-muted'>No bots yet. Click the map, then Add a bot.</span>";
    }
    for (std::size_t i = 0; i < creator_["items"].size(); ++i) {
        const auto& item = creator_["items"][i];
        const bool selected = static_cast<int>(i) == creator_selected_;
        markup += std::format(
            "<div class='creator-item {}'>"
            "<span class='creator-item-kind'>{}</span>"
            "<button class='creator-item-name' action='creator-select' index='{}'>{}</button>"
            "<button action='creator-delete' index='{}' class='es-control'>x</button>"
            "</div>",
            selected ? "is-on" : "", item.value("kind", std::string()), i,
            PlayerScreens::markup(av::sim::item_name(creator_, item)), i);
    }
    return markup;
}

std::string PlayerScreens::creator_props_markup()
{
    std::string markup;
    const auto& drill = creator_;
    const auto& round = drill.contains("round") ? drill["round"] : json::object();
    const auto goal = round.value("goal", std::string("score"));
    const auto order = round.value("order", std::string("together"));
    markup += std::format(
        "<h2 class='creator-heading'>Round</h2>"
        "<div class='creator-prop-actions'>"
        "<button action='creator-goal-score' class='es-control {}'>Score</button>"
        "<button action='creator-goal-track' class='es-control {}'>Track</button>"
        "<button action='creator-goal-clear' class='es-control {}'>Clear</button>"
        "</div>",
        goal == "score" ? "es-red-wash" : "", goal == "track" ? "es-red-wash" : "",
        goal == "clear" ? "es-red-wash" : "");
    if (goal != "track") {
        markup += std::format(
            "<div class='creator-prop-actions'>"
            "<button action='creator-order-together' class='es-control {}'>All at once</button>"
            "<button action='creator-order-random' class='es-control {}'>Random turns</button>"
            "<button action='creator-order-sequence' class='es-control {}'>In order</button>"
            "<button action='creator-order-waves' class='es-control {}'>Waves</button>"
            "</div>",
            order == "together" ? "es-red-wash" : "", order == "random" ? "es-red-wash" : "",
            order == "inOrder" ? "es-red-wash" : "", order == "waves" ? "es-red-wash" : "");
    }
    const auto weapon = round.value("weapon", std::string("vandal"));
    // Upstream app/studio/drill.js:21-26 (WEAPONS) @ 91eb5be.
    static constexpr std::pair<const char*, const char*> creator_weapons[]{
        {"classic", "Classic"}, {"shorty", "Shorty"}, {"frenzy", "Frenzy"},
        {"ghost", "Ghost"}, {"bandit", "Bandit"}, {"sheriff", "Sheriff"},
        {"headhunter", "Headhunter"}, {"stinger", "Stinger"}, {"spectre", "Spectre"},
        {"bucky", "Bucky"}, {"judge", "Judge"}, {"bulldog", "Bulldog"},
        {"guardian", "Guardian"}, {"warden", "Warden"}, {"phantom", "Phantom"},
        {"vandal", "Vandal"}, {"marshal", "Marshal"}, {"outlaw", "Outlaw"},
        {"operator", "Operator"}, {"tourdeforce", "Tour de Force"}, {"ares", "Ares"},
        {"odin", "Odin"},
    };
    std::string weapon_options;
    bool known_weapon = false;
    for (const auto& [id, label] : creator_weapons) {
        const bool selected = weapon == id;
        known_weapon |= selected;
        weapon_options += std::format("<option value='{}'{}>{}</option>", id,
            selected ? " selected='selected'" : "", label);
    }
    if (!known_weapon && !weapon.empty()) {
        weapon_options += std::format("<option value='{}' selected='selected'>{}</option>",
            PlayerScreens::markup(weapon), PlayerScreens::markup(weapon));
    }
    markup += std::format(
        "<div class='creator-field'><label>Time (s)</label>"
        "<input class='text' type='text' field='creator:time' value='{}'/></div>"
        "<div class='creator-field'><label>Weapon</label>"
        "<select class='es-control' id='creator-weapon'>{}</select></div>",
        number_text(round.value("time", 60.0)), weapon_options);
    if (goal != "track" && (order == "inOrder" || order == "random")) {
        markup += std::format(
            "<div class='creator-field'><label>Pause (s)</label>"
            "<input class='text' type='text' field='creator:gap' value='{}'/></div>"
            "<div class='creator-field'><label>At once</label>"
            "<input class='text' type='text' field='creator:atOnce' value='{}'/></div>",
            number_text(round.value("gap", 1.0)), std::round(round.value("atOnce", 1.0)));
    }
    const bool heal_on = round.value("heal", false);
    const bool shield_on = round.contains("shield") && round["shield"].is_boolean()
        ? round["shield"].get<bool>()
        : heal_on;
    markup += std::format(
        "<div class='creator-prop-actions'>"
        "<button action='creator-round-heal' class='es-control {}'>Refill HP when I kill a bot</button>"
        "<button action='creator-round-shield' class='es-control {}'>Refill shield when I kill a bot</button>"
        "</div>",
        heal_on ? "es-red-wash" : "", shield_on ? "es-red-wash" : "");
    if (heal_on) {
        markup += std::format(
            "<div class='creator-field'><label>HP per kill</label>"
            "<input class='text' type='text' field='creator:healHp' value='{}'/></div>",
            number_text(round.value("healHp", 100.0)));
    }
    if (shield_on) {
        markup += std::format(
            "<div class='creator-field'><label>Shield per kill</label>"
            "<input class='text' type='text' field='creator:shieldAmt' value='{}'/></div>",
            number_text(round.value("shieldAmt", 50.0)));
    }
    const bool wave_mode = goal != "track" && order == "waves" && round.contains("waves")
        && round["waves"].is_object() && round["waves"].contains("waves")
        && round["waves"]["waves"].is_array();
    if (wave_mode) {
        const auto& settings = round["waves"];
        const bool repeat = settings.value("repeat", false);
        markup += std::format(
            "<div class='creator-field'><label>First wave (s)</label>"
            "<input class='text' type='text' field='creator:wave-first' value='{}'/></div>"
            "<div class='creator-field'><label>Wave gap (s)</label>"
            "<input class='text' type='text' field='creator:wave-pause' value='{}'/></div>"
            "<div class='creator-field'><label>Group gap (s)</label>"
            "<input class='text' type='text' field='creator:wave-groupPause' value='{}'/></div>"
            "<div class='creator-prop-actions'>"
            "<button action='creator-wave-repeat' class='es-control {}'>Repeat waves</button>"
            "<button action='creator-wave-clear' class='es-control'>Clear waves</button>"
            "</div>",
            number_text(settings.value("first", 1.0)),
            number_text(settings.value("pause", settings.value("gap", 2.0))),
            number_text(settings.value("groupPause", 0.5)), repeat ? "es-red-wash" : "");
    }
    if (!drill.contains("items") || creator_selected_ < 0
        || static_cast<std::size_t>(creator_selected_) >= drill["items"].size()) {
        markup += "<p class='es-muted'>Select an item to edit it.</p>";
        return markup;
    }
    const auto& item = drill["items"][creator_selected_];
    markup += std::format("<h2 class='creator-heading'>{}</h2>",
        PlayerScreens::markup(av::sim::item_name(drill, item)));
    const auto field = [&](const char* label, const char* key, double value) {
        return std::format(
            "<div class='creator-field'><label>{}</label>"
            "<input class='text' type='text' field='creator:{}' value='{}'/></div>",
            label, key, number_text(value));
    };
    markup += field("X", "x", item.value("x", 0.0));
    markup += field("Z", "z", item.value("z", 0.0));
    markup += field("Y", "y", item.value("y", 0.0));
    if (item.contains("turn")) {
        markup += field("Turn", "turn", item.value("turn", 0.0));
    }
    if (item.value("kind", std::string()) == "block") {
        markup += field("Width", "w", item.value("w", 2.0));
        markup += field("Depth", "d", item.value("d", 2.0));
        markup += field("Height", "h", item.value("h", 1.2));
    } else if (item.value("kind", std::string()) == "wall") {
        markup += field("Length", "length", item.value("length", 4.0));
        markup += field("Height", "height", item.value("height", 2.0));
    } else if (item.value("kind", std::string()) == "targets") {
        markup += field("Width", "width", item.value("width", 6.0));
        markup += field("Height", "height", item.value("height", 2.5));
        markup += field("Count", "count", item.value("count", 1.0));
    } else if (item.value("kind", std::string()) == "bot") {
        if (wave_mode) {
            const auto& waves = round["waves"]["waves"];
            const auto bot_id = item.value("id", std::string());
            markup += "<p class='es-muted'>Select each group this bot should join.</p>"
                      "<div class='creator-prop-actions'>";
            for (std::size_t wi = 0; wi < waves.size(); ++wi) {
                const auto& wave = waves[wi];
                if (!wave.contains("groups") || !wave["groups"].is_array()) continue;
                const auto name = wave.value("name", std::string());
                const auto label = name.empty() ? std::format("Wave {}", wi + 1)
                                                : PlayerScreens::markup(name);
                const auto& groups = wave["groups"];
                for (std::size_t gi = 0; gi < groups.size(); ++gi) {
                    const auto& group = groups[gi];
                    if (!group.contains("bots") || !group["bots"].is_array()) continue;
                    const bool member = std::ranges::any_of(group["bots"], [&](const json& entry) {
                        return entry.contains("bot") && entry["bot"] == bot_id;
                    });
                    markup += std::format(
                        "<button action='creator-wave-toggle' wave='{}' group='{}' "
                        "class='es-control {}'>{} / {}</button>",
                        wi, gi, member ? "es-red-wash" : "", label, gi + 1);
                }
            }
            markup += "<button action='creator-wave-new' class='es-control'>New wave</button></div>";
        }
        if (av::sim::is_dot(item)) {
            markup += field("HP", "dotHp", item.value("dotHp", 1.0));
            markup += field("Leaves after", "leaveAfter", item.value("leaveAfter", 0.0));
            markup += field("Width", "width", item.value("width", 2.0));
            markup +=
                "<div class='creator-prop-actions'>"
                "<button action='creator-move-here' class='es-control'>Move to cursor</button>"
                "<button action='creator-trigger' class='es-control'>Trigger line</button>"
                "</div>";
        } else {
            markup += field("HP", "hp", item.value("hp", 150.0));
            if (item.contains("route") && item["route"].is_array() && item["route"].size() >= 2
                && item.contains("flash") && item["flash"].is_object()) {
                const auto& flash = item["flash"];
                const bool enabled = flash.value("on", false);
                markup += std::format(
                    "<div class='creator-prop-actions'><button action='creator-flash-toggle' "
                    "class='es-control {}'>Flash {}</button></div>",
                    enabled ? "es-red-wash" : "", enabled ? "on" : "off");
                if (enabled) {
                    const double chance = flash.contains("chance") && flash["chance"].is_number()
                        ? flash["chance"].get<double>() : 100.0;
                    const double percent = chance > 0 && chance < 100
                        ? std::clamp(std::round(chance / 5), 1.0, 19.0) * 5 : 100.0;
                    markup += std::format(
                        "<div class='creator-field'><label for='creator-flash-chance' "
                        "style='flex-shrink: 0;'>Flash chance</label>"
                        "<input id='creator-flash-chance' type='range' field='creator:flash-chance' "
                        "style='flex-grow: 1; min-width: 0;' min='5' max='100' step='5' value='{:.0f}'/>"
                        "<span id='creator-flash-value' style='width: 34px; font-size: 12px; "
                        "text-align: right;'>{:.0f}%</span></div>", percent, percent);
                }
            }
            if (av::sim::takes_turn(drill, item)) {
                markup += "<p class='es-muted'>This bot uses the round pause between turns.</p>";
            } else {
                markup += field("Comes back", "backAfter", item.value("backAfter", 1.5));
            }
            markup += field("Leaves after", "leaveAfter", item.value("leaveAfter", 0.0));
            if (item.value("move", std::string()) == "mirror") {
                const bool flip = item.value("mirrorSide", std::string("same")) == "flip";
                const bool away = item.value("mirrorDepth", std::string("toward")) == "away";
                markup += std::format(
                    "<div class='creator-field'><label>Left and right</label></div>"
                    "<div class='creator-prop-actions'>"
                    "<button action='creator-mirror-side' side='same' class='es-control {}'>Same as you</button>"
                    "<button action='creator-mirror-side' side='flip' class='es-control {}'>Flipped</button>"
                    "</div>"
                    "<div class='creator-field'><label>Forward and back</label></div>"
                    "<div class='creator-prop-actions'>"
                    "<button action='creator-mirror-depth' depth='toward' class='es-control {}'>Comes to you</button>"
                    "<button action='creator-mirror-depth' depth='away' class='es-control {}'>Backs off</button>"
                    "</div>",
                    flip ? "" : "es-red-wash", flip ? "es-red-wash" : "",
                    away ? "" : "es-red-wash", away ? "es-red-wash" : "");
                markup += field("Delay", "mirrorDelay", item.value("mirrorDelay", 0.0));
                markup += field("Distance", "mirrorReach", item.value("mirrorReach", 1.0));
            } else if (item.value("move", std::string()) == "hunter") {
                if (av::sim::is_hunter2(item)) {
                    const auto contains_val = [&](const char* k, std::string_view v) {
                        if (!item.contains(k) || !item[k].is_array()) {
                            return false;
                        }
                        for (const auto& entry : item[k]) {
                            if (entry.is_string() && entry.get<std::string>() == v) {
                                return true;
                            }
                        }
                        return false;
                    };
                    const std::size_t dot_count = item.contains("hunterDots")
                            && item["hunterDots"].is_array()
                        ? item["hunterDots"].size()
                        : 0;
                    const std::size_t via_count = item.contains("hunterVias")
                            && item["hunterVias"].is_array()
                        ? item["hunterVias"].size()
                        : 0;
                    markup += "<div class='creator-field'><label>Peek spots</label></div>"
                              "<div class='creator-prop-actions'>";
                    if (dot_count < 4) {
                        markup += "<button action='creator-hunter2-add-dot' class='es-control'>Add a spot</button>";
                    }
                    if (dot_count > 0) {
                        markup += "<button action='creator-hunter2-rem-dot' class='es-control'>Remove last</button>";
                    }
                    markup += "</div><div class='creator-field'><label>Ways in</label></div>"
                              "<div class='creator-prop-actions'>";
                    if (via_count < 3) {
                        markup += "<button action='creator-hunter2-add-via' class='es-control'>Add a way in</button>";
                    }
                    if (via_count > 0) {
                        markup += "<button action='creator-hunter2-rem-via' class='es-control'>Remove last</button>";
                    }
                    markup += "</div>";
                    auto multi_row = [&](const char* label, const char* key,
                                         std::initializer_list<std::pair<const char*, const char*>> opts) {
                        markup += std::format("<div class='creator-field'><label>{}</label></div>"
                                              "<div class='creator-prop-actions'>",
                            label);
                        for (const auto& [val, text] : opts) {
                            markup += std::format(
                                "<button action='creator-hunter2-toggle' field='{}' val='{}' "
                                "class='es-control {}'>{}</button>",
                                key, val, contains_val(key, val) ? "es-red-wash" : "", text);
                        }
                        markup += "</div>";
                    };
                    multi_row("Peek moves", "hunterMoves",
                        {{"wide", "Wide swing"}, {"jiggle", "Jiggle first"}, {"delay", "Waits first"},
                            {"crouch", "Crouch peek"}, {"jump", "Jump peek"}, {"hold", "Just holds"}});
                    multi_row("After it peeks", "hunterAfter",
                        {{"hold", "Holds the angle"}, {"repeek", "Falls back, re-peeks"},
                            {"push", "Pushes you"}});
                    multi_row("While it shoots", "hunterFights",
                        {{"stand", "Stand"}, {"ad", "A-D"}, {"crouch", "Crouch"}, {"jump", "Jump"}});
                    markup += field("Randomness", "hunterChaos", item.value("hunterChaos", 50.0));
                } else {
                    markup += "<div class='creator-prop-actions'>"
                              "<button action='creator-hunter-to-v2' class='es-control es-red-wash'>"
                              "Switch to the new Hunter</button></div>";
                    const auto fit = item.find("hunterFight");
                    const bool fight_false = fit != item.end() && fit->is_boolean()
                        && !fit->get<bool>();
                    const std::string fight_str = fit != item.end() && fit->is_string()
                        ? fit->get<std::string>()
                        : std::string{};
                    const std::string fight_mode = fight_str == "peek" ? "peek"
                        : fight_str == "rush"                        ? "rush"
                        : fight_false                                ? "still"
                                                                     : "ad";
                    markup += "<div class='creator-field'><label>When it gets to you</label></div>"
                              "<div class='creator-prop-actions'>";
                    for (const auto& [val, label] :
                        std::initializer_list<std::pair<const char*, const char*>>{
                            {"peek", "Wide peek once"}, {"ad", "Swing + A-D"},
                            {"still", "Stand still"}, {"rush", "Run in"}}) {
                        markup += std::format(
                            "<button action='creator-hunter-fight' mode='{}' class='es-control {}'>{}</button>",
                            val, fight_mode == val ? "es-red-wash" : "", label);
                    }
                    markup += "</div>";
                    if (fight_mode == "peek") {
                        const auto j2 = item.value("hunterJiggle2", std::string("none"));
                        markup += "<div class='creator-field'><label>Before the wide peek</label></div>"
                                  "<div class='creator-prop-actions'>";
                        for (const auto& [val, label] :
                            std::initializer_list<std::pair<const char*, const char*>>{
                                {"none", "Wide only"}, {"jiggle", "Jiggle first"}, {"random", "Random"}}) {
                            markup += std::format(
                                "<button action='creator-hunter-jiggle2' val='{}' class='es-control {}'>{}</button>",
                                val, j2 == val ? "es-red-wash" : "", label);
                        }
                        markup += "</div>";
                    }
                    if (fight_mode != "rush") {
                        const bool has_stop = item.contains("hunterStop") && item["hunterStop"].is_object();
                        markup += std::format(
                            "<div class='creator-field'><label>Where it stops</label></div>"
                            "<div class='creator-prop-actions'>"
                            "<button action='creator-hunter-stop-mode' val='sees' class='es-control {}'>When it sees you</button>"
                            "<button action='creator-hunter-stop-mode' val='spot' class='es-control {}'>At a spot I pick</button>"
                            "</div>",
                            has_stop ? "" : "es-red-wash", has_stop ? "es-red-wash" : "");
                        const auto pose = item.value("hunterPose", std::string("stand"));
                        markup += "<div class='creator-field'><label>While it fights</label></div>"
                                  "<div class='creator-prop-actions'>";
                        for (const auto& [val, label] :
                            std::initializer_list<std::pair<const char*, const char*>>{
                                {"stand", "Stand"}, {"crouch", "Crouch"}, {"jump", "Jump"},
                                {"random", "Random"}}) {
                            markup += std::format(
                                "<button action='creator-hunter-pose' val='{}' class='es-control {}'>{}</button>",
                                val, pose == val ? "es-red-wash" : "", label);
                        }
                        markup += "</div>";
                        if (fight_mode == "peek" && !has_stop) {
                            markup += field("Peek line", "hunterPeek", item.value("hunterPeek", 5.0));
                            markup += "<div class='creator-prop-actions'>"
                                      "<button action='creator-hunter-reset-line' class='es-control'>Reset line</button>"
                                      "</div>";
                        } else if (fight_mode != "peek") {
                            markup += field(fight_mode == "ad" ? "Fights when it sees you within"
                                                               : "Stops when it sees you within",
                                "hunterHold", item.value("hunterHold", 10.0));
                            if (fight_mode == "ad" || fight_mode == "still") {
                                markup += field("Jiggle m", "hunterJiggle", item.value("hunterJiggle", 0.0));
                            }
                        }
                    }
                }
            } else {
                markup += field("Wait", "wait", item.value("wait", 1.2));
                markup += field("Width", "width", item.value("width", 3.0));
            }
            markup += std::format(
                "<div class='creator-prop-actions'>"
                "<button action='creator-move-here' class='es-control'>Move to cursor</button>"
                "<button action='creator-trigger' class='es-control'>Trigger line</button>"
                "<button action='creator-run-import' class='es-control'>Import run</button>"
                "</div>");
        }
    } else if (item.value("kind", std::string()) == "smoke") {
        markup += field("Height", "height", item.value("height", 0.0));
        markup += field("Life", "life", item.value("life", 0.0));
    }
    markup += std::format(
        "<div class='creator-field'><label>Start X</label>"
        "<input class='text' type='text' field='creator:start-x' value='{}'/></div>"
        "<div class='creator-field'><label>Start Z</label>"
        "<input class='text' type='text' field='creator:start-z' value='{}'/></div>",
        number_text(drill["start"].value("x", 0.0)), number_text(drill["start"].value("z", 0.0)));
    return markup;
}

PlayerScreens::~PlayerScreens() = default;

void PlayerScreens::request_workshop_identity()
{
    if (!workshop_session_ || workshop_session_->token.empty() || workshop_identity_.valid()) return;
    const auto token = workshop_session_->token;
    workshop_identity_stale_ = false;
    try {
        workshop_identity_ = std::async(std::launch::async, [token] {
            return std::pair{token, av::workshop::fetch_identity(token)};
        });
    } catch (...) {}
}

void PlayerScreens::load_workshop_account()
{
    auto session = load_workshop_session(menus_.account_directory());
    if (session && workshop_session_ && session->token == workshop_session_->token) {
        session->account_id = workshop_session_->account_id;
        session->buddies = workshop_session_->buddies;
    } else {
        clear_workshop_publish();
        workshop_publish_status_.clear();
        workshop_score_cache_.reset();
        ++workshop_score_generation_;
        workshop_identity_stale_ = true;
    }
    workshop_session_ = std::move(session);
    workshop_account_status_.clear();
    request_workshop_identity();
}

// The AimVal account is the only sign in. The Workshop session follows it in and out.
void PlayerScreens::ensure_workshop_account()
{
    if (!Menus::lobby_capture_view().empty()) return;
    if (const auto dir = menus_.account_directory(); workshop_account_dir_ != dir) {
        workshop_account_dir_ = dir;
        workshop_account_tried_ = false;
        load_workshop_account();
    }
    if (!menus_.account_signed_in()) {
        workshop_account_tried_ = false;
        workshop_sign_in_stale_ = true;
        workshop_account_status_.clear();
        if (workshop_session_) drop_workshop_session();
        return;
    }
    if (workshop_session_ || workshop_account_tried_ || workshop_sign_in_.valid()) return;
    const auto token = Menus::official_account_token();
    if (token.empty()) return;
    workshop_account_tried_ = true;
    workshop_sign_in_stale_ = false;
    try {
        workshop_sign_in_ = std::async(std::launch::async, [token] { return av::workshop::sign_in_with_account(token); });
    } catch (...) { workshop_account_status_ = "Sign in failed."; }
}

void PlayerScreens::drop_workshop_session()
{
    remove_workshop_session(menus_.account_directory());
    clear_workshop_publish();
    workshop_publish_status_.clear();
    workshop_play_stale_ = true;
    workshop_like_stale_ = true;
    workshop_identity_stale_ = true;
    workshop_score_cache_.reset();
    ++workshop_score_generation_;
    if (!workshop_logout_.valid()) {
        try {
            workshop_logout_ = std::async(std::launch::async, [token = workshop_session_->token] {
                try { av::workshop::logout(token); } catch (...) {}
            });
        } catch (...) {}
    }
    workshop_session_.reset();
    if (screen_ == Screen::creator && workshop_open_) {
        set_text(document_, "workshop-results", "");
        request_workshop();
    }
}

void PlayerScreens::poll_workshop_account()
{
    const bool catalog = screen_ == Screen::creator && workshop_open_;
    const bool open = catalog || screen_ == Screen::drills;
    if (workshop_logout_.valid() && workshop_logout_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        workshop_logout_.get();
    if (workshop_sign_in_.valid() && workshop_sign_in_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            auto session = workshop_sign_in_.get();
            if (!workshop_sign_in_stale_) {
                if (!save_workshop_session(menus_.account_directory(), session))
                    av::log(av::LogLevel::warning, "Workshop session could not be saved");
                workshop_score_cache_.reset();
                ++workshop_score_generation_;
                workshop_session_ = std::move(session);
                workshop_identity_stale_ = true;
                request_workshop_identity();
                workshop_account_status_.clear();
                if (catalog) {
                    set_text(document_, "workshop-results", "");
                    request_workshop();
                }
            }
        } catch (...) { if (!workshop_sign_in_stale_) workshop_account_status_ = "Sign in failed."; }
    }
    if (workshop_identity_.valid() && workshop_identity_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        bool succeeded = false;
        try {
            auto [token, response] = workshop_identity_.get();
            succeeded = true;
            if (av::workshop::identity_completion(workshop_identity_stale_, open, workshop_session_ && !workshop_session_->token.empty(), true) == av::workshop::IdentityCompletion::apply) {
                const auto previous_account = workshop_session_->account_id;
                if (av::workshop::apply_identity(*workshop_session_, token, response)) {
                    if (previous_account != workshop_session_->account_id) {
                        clear_workshop_publish();
                        workshop_score_cache_.reset();
                        ++workshop_score_generation_;
                        if (document_ && catalog) request_workshop();
                    }
                }
            }
        } catch (...) {}
        // A saved session the service no longer accepts is replaced by one fresh sign in.
        if (!succeeded && !workshop_identity_stale_ && !workshop_account_tried_ && workshop_session_ && !workshop_session_->account_id)
            workshop_session_.reset();
        if (av::workshop::identity_completion(workshop_identity_stale_, open, workshop_session_ && !workshop_session_->token.empty(), succeeded) == av::workshop::IdentityCompletion::refresh) request_workshop_identity();
    }
}

void PlayerScreens::watch_workshop_run(const std::string& code, int place, std::string name, double score)
{
    if (place < 1 || place > 10) throw std::runtime_error("Invalid replay place");
    menus_.replay_return = screen_;
    workshop_play_token_ = workshop_session_ ? workshop_session_->token : std::string{};
    workshop_play_stale_ = false;
    workshop_play_code_ = code;
    workshop_play_ = std::async(std::launch::async, [code, place, name = std::move(name), score] {
        const auto run = av::workshop::download_run(code, place);
        std::string reason;
        auto recording = av::client::DrillRecording::from_json(run.at("recording"), &reason);
        if (!recording && !reason.empty()) throw std::runtime_error(reason);
        if (!recording || !recording->agent() || !recording->movement_ruleset() || recording->inputs().empty())
            throw std::runtime_error("Invalid replay");
        auto drill = av::sim::parse_drill(run.contains("drill") ? run.at("drill") : av::workshop::download(code), "workshop.json");
        if (drill.item.shareCode != code) throw std::runtime_error("Replay drill code does not match");
        if (recording->seed() != static_cast<std::uint32_t>(drill.doc.meta.seed)) throw std::runtime_error("Replay seed does not match drill");
        return WorkshopOrigin{std::move(drill), code, {}, true, false, std::make_shared<av::client::DrillRecording>(std::move(*recording)), false, name, score};
    });
}

void PlayerScreens::update_creator()
{
    if (workshop_publish_.valid() && workshop_publish_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto code = workshop_publish_.get();
            if (!workshop_publish_stale_ && workshop_open_ && workshop_session_ && workshop_session_->token == workshop_publish_token_ && workshop_session_->account_id.value_or("") == workshop_publish_account_) {
                if (workshop_updating_.empty()) {
                    workshop_publish_status_ = "Pending review: " + code;
                } else {
                    if (creator_workshop_.value("code", std::string{}) == workshop_updating_) {
                        creator_workshop_["revision"] = code;
                        creator_save_draft();
                    }
                    workshop_publish_status_ = "Drill updated.";
                    request_workshop();
                }
            }
        } catch (const std::exception& error) {
            if (!workshop_publish_stale_ && workshop_open_ && workshop_session_ && workshop_session_->token == workshop_publish_token_ && workshop_session_->account_id.value_or("") == workshop_publish_account_)
                workshop_publish_status_ = std::string("Publish failed: ") + error.what();
        }
        workshop_updating_.clear();
        clear_workshop_publish();
    }
    if (auto* button = document_ ? document_->GetElementById("workshop-publish") : nullptr)
        set_text_if_changed(*button, markup(tr(creator_workshop_.value("own", false) ? "Update published drill" : "Publish draft")));
    const bool update = workshop_publish_confirm_ &&
        workshop_publish_draft_.value("edit", json::object()).value("own", false);
    set_text(document_, "workshop-publish-confirmation", workshop_publish_confirm_
        ? markup(tr(update ? "Update" : "Submit for review")) + " " +
            markup(workshop_publish_draft_.at("item").at("name").get<std::string>()) +
            "? <button action='workshop-publish-confirm' class='es-control'>" +
            markup(tr(update ? "Update drill" : "Submit for review")) +
            "</button> <button action='workshop-publish-cancel' class='es-control'>" + markup(tr("Cancel")) + "</button>"
        : "");
    set_text(document_, "workshop-publish-status", markup(workshop_publish_status_));
    poll_workshop_account();
    if (workshop_open_) ensure_workshop_account();
    if (workshop_like_.valid() && workshop_like_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto [token, success] = workshop_like_.get();
        if (!workshop_like_stale_ && workshop_open_ && workshop_session_ && workshop_session_->token == token) {
            if (success) request_workshop();
            else creator_status_ = "Could not update like.";
        }
    }
    if (workshop_edit_.valid() && workshop_edit_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto source = workshop_edit_.get();
            if (!workshop_edit_stale_ && workshop_open_ &&
                workshop_edit_token_ == (workshop_session_ ? workshop_session_->token : std::string{})) {
                const auto drill = av::sim::parse_drill(source, "workshop.json");
                const auto revision = source.at("item").at("updateTime").get<std::string>();
                const bool own = source.at("edit").value("own", false);
                const auto same = creator_workshop_.value("code", std::string{}) == drill.item.shareCode &&
                    creator_workshop_.value("revision", std::string{}) == revision &&
                    creator_workshop_.value("own", false) == own;
                if (!same) {
                    auto imported = av::sim::import_drill(drill);
                    av::sim::normalize(imported);
                    if (!creator_save_draft()) throw std::runtime_error(creator_status_);
                    const auto backup = creator_folder() / "drafts";
                    std::filesystem::create_directories(backup);
                    const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
                    std::filesystem::copy_file(creator_folder() / "draft.json", backup / ("draft-" + std::to_string(stamp) + ".json"));
                    creator_ = std::move(imported);
                    creator_workshop_ = {{"code", drill.item.shareCode}, {"revision", revision}, {"own", own}};
                    creator_selected_ = creator_.at("items").empty() ? -1 : 0;
                    creator_export_ok_ = false;
                    creator_place_loaded_.clear();
                    creator_cursor_top_ = false;
                    creator_save_draft();
                }
                workshop_open_ = false;
                workshop_scores_open_ = false;
                workshop_play_stale_ = true;
            }
        } catch (const std::exception& error) {
            if (!workshop_edit_stale_ && workshop_open_)
                workshop_publish_status_ = std::string("Could not open drill: ") + error.what();
        }
    }
    set_text(document_, "workshop-account-status", markup(tr(workshop_account_status_)));
    if (!creator_loaded_) {
        creator_load();
    }
    if (!document_) {
        return;
    }
    if (workshop_catalog_.valid() && workshop_catalog_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            auto catalog = workshop_catalog_.get();
            if (catalog.value("downloadsRefreshed", false)) menus_.refresh_creator_drills();
            if (workshop_open_ && !workshop_stale_) {
                workshop_page_ = std::max(1, catalog.value("page", 1));
                workshop_page_size_ = std::max(1, catalog.value("pageSize", 1));
                workshop_total_ = std::max(0, catalog.value("total", 0));
                std::string results;
                auto render_item = [&](const nlohmann::json& item, bool featured) {
                    const auto code = item.value("shareCode", std::string{});
                    try { av::workshop::download_path(code); } catch (const std::exception&) { return; }
                    std::string standing;
                    if (item.value("ranked", false) && catalog.contains("boards")) {
                        const auto& boards = catalog.at("boards");
                        if (const auto players = av::workshop::board_player_count(catalog, code))
                            standing = tr("Players") == "Players" ? std::to_string(*players) + (*players == 1 ? " player" : " players") : markup(tr("Players")) + " " + std::to_string(*players);
                        if (boards.contains(code)) {
                            const auto& board = boards.at(code);
                            if (board.contains("leader") && board.at("leader").is_object()) {
                                const auto& leader = board.at("leader");
                                if (leader.contains("name") && leader.at("name").is_string() && leader.contains("score") && leader.at("score").is_number())
                                    standing += " " + markup(leader.at("name").get<std::string>()) + " " + markup(leader.at("score").dump());
                            }
                        }
                    }
                    if (featured && item.contains("playersWeek") && item.at("playersWeek").is_number_integer() && item.at("playersWeek").get<long long>() >= 0)
                        standing = tr("Weekly players") == "Weekly players" ? std::to_string(item.at("playersWeek").get<long long>()) + (item.at("playersWeek").get<long long>() == 1 ? " player this week" : " players this week") : markup(tr("Weekly players")) + " " + std::to_string(item.at("playersWeek").get<long long>());
                    const auto likes = item.value("likes", 0);
                    const auto map = av::workshop::catalog_map_id(item);
                    std::string details = markup(menus_.map_name(map));
                    auto photo = "ui/menu/maps/" + map + "-large.jpg";
                    if (!has_asset(photo)) photo = "ui/menu/maps/range-large.jpg";
                    const auto art = has_asset(photo) ? std::format("style='decorator:image(/{} cover)'", markup(photo)) : "";
                    auto append_detail = [&](const std::string& value) { if (!value.empty()) { if (!details.empty()) details += " | "; details += value; } };
                    const bool coach = item.contains("coach") && item.at("coach").is_boolean() && item.at("coach").get<bool>();
                    if (featured && coach && item.contains("authorName") && item.at("authorName").is_string()) append_detail(markup(item.at("authorName").get<std::string>()));
                    if (coach) append_detail(markup(tr("Verified coach")));
                    if (const auto source = item.find("basedOn"); source != item.end() && source->is_object())
                        append_detail(markup(tr("Based on")) + " " + markup(source->value("title", std::string{})) +
                            " " + markup(tr("by")) + " " + markup(source->value("author", std::string{})));
                    const bool ranked = item.value("ranked", false);
                    if (ranked) append_detail(markup(tr("Ranked")));
                    append_detail(standing);
                    results += "<div class='workshop-result'><div class='workshop-photo es-soft' " + art +
                        "></div><div class='workshop-result-info'><strong>" +
                        (featured ? markup(tr("Drill of the week")) + ": " : "") +
                        markup(item.value("title", std::string{})) +
                        "</strong><div class='es-muted'>" + details +
                        "</div></div><div class='workshop-result-actions'>" +
                        (workshop_session_ && item.contains("liked") && item.at("liked").is_boolean()
                            ? "<button action='workshop-like' code='" + markup(code) + "' liked='" + (item.at("liked").get<bool>() ? "1" : "0") + "' class='es-control'>" + markup(tr(item.at("liked").get<bool>() ? "Unlike" : "Like")) + " (" + std::to_string(likes) + ")</button>"
                            : "<span class='es-muted'>" + (tr("Likes") == "Likes" ? std::to_string(likes) + (likes == 1 ? " like" : " likes") : markup(tr("Likes")) + " " + std::to_string(likes)) + "</span>") +
                        "<button action=\"workshop-play\" code=\"" + markup(code) + "\" ranked=\"" +
                        (ranked ? "1" : "0") + "\" class=\"es-control\">" + markup(tr("Play")) + "</button> " +
                        "<button action=\"creator-download\" code=\"" +
                        markup(code) + "\" class=\"es-control\">" + markup(tr("Download")) + "</button> <button action=\"workshop-edit\" code=\"" +
                        markup(code) + "\" class=\"es-control\">" + markup(tr("Edit")) + "</button> <button action=\"workshop-scores\" code=\"" +
                        markup(code) + "\" class=\"es-control\">" + markup(tr("Scores")) + "</button></div></div>";
                };
                std::string featured_code;
                if (catalog.contains("drillOfWeek") && catalog.at("drillOfWeek").is_object()) {
                    try {
                        const auto& featured = catalog.at("drillOfWeek");
                        const auto code = featured.at("shareCode").get<std::string>();
                        if (!featured.at("title").is_string() || !featured.at("playersWeek").is_number_integer() || featured.at("playersWeek").get<long long>() < 0) throw std::invalid_argument("Invalid featured drill");
                        av::workshop::download_path(code);
                        render_item(featured, true);
                        featured_code = code;
                        std::transform(featured_code.begin(), featured_code.end(), featured_code.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    } catch (const std::exception&) {}
                }
                auto* query_field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("workshop-query"));
                auto* map_field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("workshop-map"));
                const bool grouped = !workshop_ranked_ && (!query_field || query_field->GetValue().empty()) && (!map_field || map_field->GetValue().empty());
                std::vector<std::pair<std::string, std::vector<const nlohmann::json*>>> groups;
                std::vector<std::string> seen;
                for (const auto& item : catalog.at("items")) {
                    if (!item.is_object() || !item.contains("shareCode") || !item.at("shareCode").is_string()) continue;
                    const auto code = item.at("shareCode").get<std::string>();
                    try { av::workshop::download_path(code); } catch (const std::exception&) { continue; }
                    auto key = code;
                    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
                    seen.push_back(key);
                    if (grouped && item.contains("coach") && item.at("coach").is_boolean() && item.at("coach").get<bool>() && item.contains("authorName") && item.at("authorName").is_string() && !item.at("authorName").get<std::string>().empty()) {
                        const auto name = item.at("authorName").get<std::string>();
                        auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& entry) { return entry.first == name; });
                        if (group == groups.end()) { groups.emplace_back(name, std::vector<const nlohmann::json*>{}); group = std::prev(groups.end()); }
                        group->second.push_back(&item);
                    }
                }
                for (const auto& [name, items] : groups) {
                    std::string codes;
                    for (const auto* item : items) { if (!codes.empty()) codes += ","; codes += item->at("shareCode").get<std::string>(); }
                    auto coach_attr = markup(name);
                    for (std::size_t pos = 0; (pos = coach_attr.find('\'', pos)) != std::string::npos; pos += 5) coach_attr.replace(pos, 1, "&#39;");
                    results += "<div class='workshop-row workshop-coach'><h2>" + markup(tr("Coach picks")) +
                        ": " + markup(name) + "</h2><button action='workshop-coach-playlist' coach='" +
                        coach_attr + "' codes='" + markup(codes) + "' class='es-control'>" +
                        markup(tr("Add to playlists")) + "</button></div>";
                    for (const auto* item : items) {
                        auto code = item->at("shareCode").get<std::string>();
                        std::transform(code.begin(), code.end(), code.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (code != featured_code) render_item(*item, false);
                    }
                }
                seen.clear();
                for (const auto& item : catalog.at("items")) {
                    if (!item.is_object() || !item.contains("shareCode") || !item.at("shareCode").is_string()) continue;
                    auto code = item.at("shareCode").get<std::string>();
                    std::transform(code.begin(), code.end(), code.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (std::find(seen.begin(), seen.end(), code) != seen.end()) continue;
                    seen.push_back(code);
                    if (code == featured_code) continue;
                    if (grouped && item.contains("coach") && item.at("coach").is_boolean() && item.at("coach").get<bool>() && item.contains("authorName") && item.at("authorName").is_string() && !item.at("authorName").get<std::string>().empty()) continue;
                    render_item(item, false);
                }
                set_text(document_, "workshop-results", results.empty() ? "No results found." : results);
                creator_status_.clear();
            }
        } catch (const std::exception& error) {
            if (workshop_open_ && !workshop_stale_) {
                set_text(document_, "workshop-results", "");
                workshop_total_ = 0;
                creator_status_ = std::string("Workshop failed: ") + error.what();
            }
        } catch (...) {
            if (workshop_open_ && !workshop_stale_) {
                set_text(document_, "workshop-results", "");
                workshop_total_ = 0;
                creator_status_ = "Workshop failed.";
            }
        }
        const bool refresh = workshop_open_ && workshop_stale_;
        workshop_stale_ = false;
        if (refresh) request_workshop();
    }
    if (workshop_scores_identity_generation_ != workshop_score_generation_) {
        workshop_scores_identity_generation_ = workshop_score_generation_;
        ++workshop_scores_generation_;
        if (workshop_scores_open_) {
            set_text(document_, "workshop-scores", "");
            workshop_scores_pending_ = workshop_scores_code_;
        }
    }
    for (auto it = workshop_scores_.begin(); it != workshop_scores_.end();) {
        if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++it; continue; }
        const bool current = workshop_open_ && workshop_scores_open_ && it->first == workshop_scores_generation_;
        try {
            auto scores = it->second.get();
            if (current) {
                std::string rows;
                for (const auto& row : scores.at("top")) {
                    const auto rank = row.at("rank").get<int>();
                    const bool available = rank >= 1 && rank <= 10 && row.contains("run") && row.at("run").is_boolean() && row.at("run").get<bool>();
                    rows += std::format("<div class='workshop-score-row'><span>{}</span><span>{}</span><span>{:.0f}</span><span>{:.2f}s</span><span>{:.1f}%</span><span>{}</span></div>",
                        row.at("rank").get<int>(), markup(row.at("name").get<std::string>()), row.at("score").get<double>(),
                        row.at("seconds").get<double>(), row.at("accuracy").get<double>() * 100.0,
                        available ? std::format("<button action=\"workshop-watch\" place=\"{}\" player=\"{}\" score=\"{}\" class=\"es-control\">{}</button>", rank,
                            markup(row.at("name").get<std::string>()), row.at("score").get<double>(), markup(tr("Watch"))) : std::string{});
                }
                const auto best = [this](const nlohmann::json& board) {
                    if (!workshop_session_ || workshop_session_->token.empty() || !workshop_session_->account_id || workshop_session_->account_id->empty() || workshop_identity_.valid() || workshop_identity_stale_ || !board.contains("best") || board.at("best").is_null()) return std::string{};
                    const auto& row = board.at("best");
                    return std::format("<p>{}: #{} | {:.0f} | {:.2f}s</p>", markup(tr("Your best")), row.at("rank").get<int>(), row.at("score").get<double>(), row.at("seconds").get<double>());
                };
                std::string result = std::format("<p>{}: {} {}</p>", markup(tr("Last 14 days")), scores.value("playerCount", 0), markup(tr("players"))) + best(scores) + (rows.empty() ? markup(tr("No scores yet.")) : std::format("<div class='workshop-score-row'><span>{}</span><span>{}</span><span>{}</span><span>{}</span><span>{}</span><span></span></div>", markup(tr("Rank")), markup(tr("Player")), markup(tr("Score")), markup(tr("Time")), markup(tr("Accuracy"))) + rows);
                if (scores.contains("season") && scores.at("season").is_object()) {
                    const auto& season = scores.at("season");
                    const auto end = season.at("endsAt").get<std::string>();
                    const auto end_display = end.size() >= 16 && end[10] == 'T' ? end.substr(0, 10) + " " + end.substr(11, 5) + " UTC" : "Unknown";
                    result += std::format("<p>{} {} | {} {} | {} {} | {} {}</p>", markup(tr("7-day season")), season.at("index").get<int>() + 1, markup(tr("Ends")), markup(end_display), season.at("playerCount").get<int>(), markup(tr("players")), markup(tr("Minimum")), season.at("minPlayers").get<int>()) + best(season);
                    result += std::format("<div class='workshop-score-row'><span>{}</span><span>{}</span><span>{}</span><span>{}</span></div>", markup(tr("Rank")), markup(tr("Player")), markup(tr("Score")), markup(tr("Time")));
                    for (const auto& row : season.at("top"))
                        result += std::format("<div class='workshop-score-row'><span>{}</span><span>{}</span><span>{:.0f}</span><span>{:.2f}s</span></div>", row.at("rank").get<int>(), markup(row.at("name").get<std::string>()), row.at("score").get<double>(), row.at("seconds").get<double>());
                }
                set_text(document_, "workshop-scores", result);
                creator_status_.clear();
            }
        } catch (const std::exception& error) {
            if (current) creator_status_ = std::string("Scores failed: ") + error.what();
        } catch (...) { if (current) creator_status_ = "Scores failed."; }
        it = workshop_scores_.erase(it);
    }
    if (workshop_scores_.empty() && workshop_open_ && workshop_scores_open_ && !workshop_scores_pending_.empty() && !workshop_identity_.valid()) {
        auto code = std::exchange(workshop_scores_pending_, {});
        try {
            const std::string token = workshop_session_ && workshop_session_->account_id && !workshop_session_->account_id->empty() && !workshop_identity_.valid() && !workshop_identity_stale_ ? workshop_session_->token : std::string{};
            workshop_scores_.emplace_back(workshop_scores_generation_, std::async(std::launch::async, [code, token] { return av::workshop::scores(code, token); }));
        } catch (const std::exception& error) { creator_status_ = std::string("Scores failed: ") + error.what(); }
    }
    for (const auto* id : {"workshop-catalog-controls", "workshop-results", "workshop-pages", "workshop-share"})
        if (auto* el = document_->GetElementById(id)) el->SetClass("is-hidden", workshop_scores_open_);
    for (const auto* id : {"workshop-scores", "workshop-scores-back"})
        if (auto* el = document_->GetElementById(id)) el->SetClass("is-hidden", !workshop_scores_open_);
    set_text(document_, "workshop-title", tr("Workshop"));
    for (const auto& [id, label] : {std::pair{"workshop-close", "Close"}, {"workshop-prev", "Previous"},
                                   {"workshop-next", "Next"}, {"workshop-scores-back", "Back"}})
        document_->GetElementById(id)->SetAttribute("aria-label", tr(label));
    set_text(document_, "workshop-search-label", tr("Search"));
    set_text(document_, "workshop-map-label", tr("Map"));
    set_text(document_, "workshop-search", tr("Search"));
    set_text(document_, "workshop-share-label", tr("Share code"));
    set_text(document_, "workshop-download", tr("Download"));
    set_text(document_, "workshop-page", std::to_string(workshop_page_));
    set_text(document_, "workshop-sort", tr(workshop_sort_ == av::workshop::CatalogSort::popular ? "Popular" : workshop_sort_ == av::workshop::CatalogSort::weekly ? "Weekly" : "Latest"));
    set_text(document_, "workshop-ranked", tr(workshop_ranked_ ? "Ranked" : "All"));
    const auto place = creator_.value("place", std::string("range"));
    if (place != creator_place_loaded_) {
        creator_map_ = load_creator_map(data_, place, theme_ ? *theme_ : themes.front());
        creator_place_loaded_ = place;
    }
    if (auto* image = document_->GetElementById("creator-map-img")) {
        if (creator_map_.image) {
            if (image->GetAttribute<Rml::String>("src", {}) != creator_map_.source) {
                image->SetAttribute("src", creator_map_.source);
            }
            image->SetClass("is-hidden", false);
        } else {
            image->SetClass("is-hidden", true);
        }
    }
    if (auto* map = document_->GetElementById("creator-map")) {
        map->SetClass("is-detailed", creator_detailed_);
    }
    // Name and note inputs are only written when the document is first shown or
    // the value changed, so typing is not interrupted.
    if (auto* name = document_->GetElementById("creator-name")) {
        if (name->GetAttribute<Rml::String>("value", {}) != creator_.value("name", std::string())) {
            name->SetAttribute("value", creator_.value("name", std::string()));
        }
    }
    if (auto* note = document_->GetElementById("creator-note")) {
        if (note->GetAttribute<Rml::String>("value", {}) != creator_.value("note", std::string())) {
            note->SetAttribute("value", creator_.value("note", std::string()));
        }
    }
    const auto place_now = creator_.value("place", std::string("range"));
    const bool boxyard_on =
        place_now == "range" && creator_.value("floorSurface", std::string()) == "crates";
    auto* place_choice = document_->GetElementById("creator-place-choice");
    auto* place_options = document_->GetElementById("creator-place-options");
    std::string maps;
    const auto choice_art = [&](std::string_view id) {
        const auto photo = std::format("ui/menu/maps/{}-large.jpg", id == "boxyard" ? "range" : id);
        if (!has_asset(photo)) return std::string{};
        return std::format("<menu-clip class='creator-place-art' still='/{}' aria-hidden='true'/><span class='creator-place-fade'></span>", photo);
    };
    const auto add_place = [&](std::string_view id, const std::string& label) {
        const bool selected = id == (boxyard_on ? "boxyard" : place_now);
        maps += std::format("<button action='creator-place' map-id='{}' class='es-control {}'>"
                            "{}<span class='creator-place-name'>{}</span></button>",
                            id, selected ? "es-red-wash" : "", choice_art(id), markup(label));
    };
    add_place("range", tr("Range"));
    for (const auto id : av::sim::upstream_map_ids()) {
        add_place(id, menus_.map_name(std::string(id)));
        if (id == "aimrush2") add_place("boxyard", tr("Boxyard"));
    }
    set_text_if_changed(*place_options, maps);
    set_text_if_changed(*place_choice, choice_art(place_now) + "<span class='creator-place-name'>" +
        markup(boxyard_on ? tr("Boxyard") : place_now == "range" ? tr("Range") : menus_.map_name(place_now)) +
        "</span><span class='creator-place-arrow'></span>");

    std::string adds;
    for (const auto& [action, label] : std::vector<std::pair<const char*, const char*>>{
             {"still", "Holder"}, {"strafe", "Strafer"}, {"peek", "Peeker"},
             {"cross", "Runner"}, {"patrol", "Rusher"}, {"copycat", "Copycat"},
             {"mirror", "Mirror"}, {"hunter", "Hunter"}}) {
        adds += std::format("<button action='creator-add-bot' move='{}' class='es-control'>{}</button>",
            action, label);
    }
    adds += "<button action='creator-add-dot' class='es-control'>Dot</button>";
    adds += "<button action='creator-add-wall' class='es-control'>Wall</button>";
    adds += "<button action='creator-add-targets' class='es-control'>Targets</button>";
    adds += "<button action='creator-add-smoke' class='es-control'>Smoke</button>";
    for (const auto& [shape, label] : std::vector<std::pair<const char*, const char*>>{
             {"box", "Box"}, {"floor", "Floor"}, {"ramp", "Ramp"}, {"stairs", "Stairs"},
             {"window", "Window"}, {"door", "Door"}, {"pillar", "Pillar"}, {"room", "Room"}}) {
        adds += std::format(
            "<button action='creator-add-block' shape='{}' class='es-control'>{}</button>", shape,
            label);
    }
    set_text_if_changed(*document_->GetElementById("creator-adds"), adds);
    set_text_if_changed(*document_->GetElementById("creator-items"), creator_items_markup());
    set_text_if_changed(*document_->GetElementById("creator-props"), creator_props_markup());
    set_text(document_, "creator-markers", creator_view_markup());

    std::string runs;
    std::error_code error;
    const auto runs_dir = creator_folder() / "runs";
    // Apply an index to the same snapshot the user saw. A second directory
    // scan could silently select a different take after a file was moved.
    creator_run_files_.clear();
    for (std::filesystem::directory_iterator it(runs_dir, error), end;
         !error && it != end; it.increment(error)) {
        if (it->is_regular_file(error) && it->path().extension() == ".json") {
            creator_run_files_.push_back(it->path());
        }
    }
    std::sort(creator_run_files_.begin(), creator_run_files_.end());
    for (std::size_t i = 0; i < creator_run_files_.size(); ++i) {
        runs += std::format(
            "<button action='creator-run-apply' index='{}' class='creator-run es-control'>{}</button>",
            i, PlayerScreens::markup(utf8_path(creator_run_files_[i].stem())));
    }
    if (runs.empty()) {
        runs = "<span class='es-muted'>No runs yet. Record a run or import a take JSON.</span>";
    }
    set_text(document_, "creator-runs", runs);
    set_text(document_, "creator-status", PlayerScreens::markup(creator_status_));
    if (auto* status = document_->GetElementById("creator-status")) {
        status->SetClass("is-hidden", creator_status_.empty());
    }
}

void PlayerScreens::layout_creator_map()
{
    auto* stage = document_->GetElementById("creator-map");
    if (!stage) return;
    const auto bounds = creator_world_bounds();
    double across = bounds[1] - bounds[0], down = bounds[3] - bounds[2];
    if (creator_map_.image && creator_map_.turns % 2) std::swap(across, down);
    const auto rect = creator_map_fit(stage->GetClientWidth(), stage->GetClientHeight(), across, down);
    for (const auto* id : {"creator-map-img", "creator-markers"}) {
        if (auto* element = document_->GetElementById(id)) {
            element->SetProperty("left", std::format("{:.3f}px", rect[0]));
            element->SetProperty("top", std::format("{:.3f}px", rect[1]));
            element->SetProperty("width", std::format("{:.3f}px", rect[2]));
            element->SetProperty("height", std::format("{:.3f}px", rect[3]));
        }
    }
}

bool PlayerScreens::creator_pointer(Rml::Event& event, double& x, double& z) const
{
    auto* canvas = document_ ? document_->GetElementById("creator-markers") : nullptr;
    if (!canvas || canvas->GetClientWidth() <= 0 || canvas->GetClientHeight() <= 0) {
        return false;
    }
    const auto offset = canvas->GetAbsoluteOffset();
    const double u = (event.GetParameter("mouse_x", 0.0f) - offset.x) / canvas->GetClientWidth();
    const double v = (event.GetParameter("mouse_y", 0.0f) - offset.y) / canvas->GetClientHeight();
    if (u < 0 || u > 1 || v < 0 || v > 1) return false;
    creator_unproject(u * 100.0, v * 100.0, x, z);
    return true;
}

void PlayerScreens::handle_creator_map(Rml::Event& event)
{
    if (creator_detailed_ && creator_detail_scene_) {
        auto* stage = document_->GetElementById("creator-map");
        if (!stage || !stage->IsClassSet("is-detailed")) return;
        const auto offset = stage->GetAbsoluteOffset();
        const float x = event.GetParameter("mouse_x", 0.f) - offset.x;
        const float y = event.GetParameter("mouse_y", 0.f) - offset.y;
        if (x < 0 || y < 0) return;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        // The rendering context is the immediate context belonging to this scene's device.
        // Obtained from the active renderer through the texture's owning device.
        auto* element = dynamic_cast<CreatorDetailElement*>(document_->GetElementById("creator-detail"));
        if (!element || !element->texture) return;
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        element->texture->GetDevice(&device);
        device->GetImmediateContext(&context);
        bool placed = false;
        if (const auto point = creator_detail_scene_->pick(context.Get(), unsigned(x), unsigned(y))) {
            const auto standing = creator_stand_on(*point, creator_detail_levels_,
                event.GetParameter("alt_key", false), [&](const auto& at) {
                    return creator_detail_scene_->visible(context.Get(), at);
                });
            if (standing) {
                creator_cursor_x_ = (*standing)[0]; creator_cursor_y_ = (*standing)[1]; creator_cursor_z_ = (*standing)[2];
                creator_cursor_top_ = point->normal[1] >= .5f;
                creator_status_.clear(); placed = true; update_ = true;
            }
        }
        if (!placed) {
            creator_status_ = "Nothing to stand on there.";
            update_ = true;
        }
        return;
    }
    if (creator_pointer(event, creator_cursor_x_, creator_cursor_z_)) {
        creator_cursor_y_ = 0;
        creator_cursor_top_ = false;
        update_ = true;
    }
}

void PlayerScreens::position_creator_hunter_line()
{
    auto* line = document_->GetElementById("hunter-line");
    if (!line) {
        return;
    }
    const auto endpoints = av::sim::hunter_peek_segment(creator_["items"][creator_selected_], creator_);
    auto* canvas = line->GetParentNode();
    double left, top, right, bottom;
    creator_project(endpoints[0].x, endpoints[0].z, left, top);
    creator_project(endpoints[1].x, endpoints[1].z, right, bottom);
    const double dx = (right - left) * canvas->GetClientWidth() / 100;
    const double dy = (bottom - top) * canvas->GetClientHeight() / 100;
    line->SetProperty("left", std::format("{:.4f}%", left));
    line->SetProperty("top", std::format("{:.4f}%", top));
    line->SetProperty("width", std::format("{:.2f}px", std::hypot(dx, dy)));
    line->SetProperty("transform", std::format("rotate({:.6f}rad)", std::atan2(dy, dx)));
}

void PlayerScreens::handle_creator_hunter_drag(Rml::Event& event)
{
    auto* handle = event.GetTargetElement();
    if (!handle) {
        return;
    }
    const auto field = handle->GetAttribute<Rml::String>("hunter-field", {});
    if (field.empty() || creator_selected_ < 0
        || static_cast<std::size_t>(creator_selected_) >= creator_["items"].size()) {
        return;
    }
    if (event.GetId() == Rml::EventId::Dragend) {
        creator_hunter_dragging_ = false;
        update_ = true;
        return;
    }
    double x, z;
    if (!creator_pointer(event, x, z)) {
        return;
    }
    auto& item = creator_["items"][creator_selected_];
    if (event.GetId() == Rml::EventId::Dragstart) {
        creator_hunter_dragging_ = true;
        creator_hunter_drag_from_ = {x, z};
        if (field == "hunterLine") {
            creator_hunter_drag_line_ = av::sim::hunter_peek_segment(item, creator_);
        }
        return;
    }
    if (!creator_hunter_dragging_) {
        return;
    }
    const bool free = event.GetParameter("alt_key", 0) != 0;
    const auto snap = [free](double value) {
        return free ? value : std::floor(value * 10 + 0.5) / 10;
    };
    const auto position = [&](Rml::Element* marker, const json& point) {
        if (!marker) {
            return;
        }
        double left, top;
        creator_project(point["x"].get<double>(), point["z"].get<double>(), left, top);
        marker->SetProperty("left", std::format("{:.4f}%", left));
        marker->SetProperty("top", std::format("{:.4f}%", top));
    };
    const int index = handle->GetAttribute<int>("hunter-index", -1);
    const auto point = json{{"x", snap(x)}, {"z", snap(z)}};
    if (field == "hunterLine") {
        auto& line = item[field];
        for (int i = 0; i < 2; ++i) {
            const auto& from = creator_hunter_drag_line_[i];
            const auto end = i == 0 ? "a" : "b";
            if (index < 0) {
                line[end] = {{"x", snap(from.x + x - creator_hunter_drag_from_.x)},
                             {"z", snap(from.z + z - creator_hunter_drag_from_.z)}};
            } else {
                line[end] = index == i ? point : json{{"x", from.x}, {"z", from.z}};
            }
            position(document_->GetElementById(std::format("hunter-hunterLine-{}", i)), line[end]);
        }
    } else {
        if (field == "hunterStop") {
            item[field] = point;
        } else {
            item[field][index] = point;
        }
        position(handle, point);
    }
}

bool PlayerScreens::handle_creator_field(const std::string& field, const std::string& raw)
{
    const auto key = field.substr(std::string("creator:").size());
    if (key == "name") {
        creator_["name"] = raw;
        return true;
    }
    if (key == "note") {
        creator_["note"] = raw;
        return true;
    }
    if (key == "weapon") {
        creator_["round"]["weapon"] = raw;
        return true;
    }
    double value = 0;
    if (!parse_number(raw, value)) {
        return false;
    }
    if (key == "time") {
        creator_["round"]["time"] = std::clamp(value, 5.0, 1800.0);
        return true;
    }
    if (key == "wave-first" || key == "wave-pause" || key == "wave-groupPause") {
        creator_["round"]["waves"][key.substr(5)] = std::clamp(value, 0.0, 30.0);
        return true;
    }
    if (key == "gap") {
        creator_["round"]["gap"] = std::clamp(value, 0.0, 5.0);
        return true;
    }
    if (key == "atOnce") {
        creator_["round"]["atOnce"] = std::clamp(std::round(value), 1.0, 5.0);
        return true;
    }
    if (key == "healHp") {
        creator_["round"]["healHp"] = std::clamp(std::round(value), 10.0, 100.0);
        return true;
    }
    if (key == "shieldAmt") {
        if (!creator_["round"].contains("shield") || !creator_["round"]["shield"].is_boolean()) {
            creator_["round"]["shield"] = creator_["round"].value("heal", false);
        }
        creator_["round"]["shieldAmt"] = std::clamp(std::round(value), 5.0, 50.0);
        return true;
    }
    if (key == "start-x") {
        creator_["start"]["x"] = value;
        return true;
    }
    if (key == "start-z") {
        creator_["start"]["z"] = value;
        return true;
    }
    if (creator_selected_ < 0 || !creator_.contains("items")
        || static_cast<std::size_t>(creator_selected_) >= creator_["items"].size()) {
        return false;
    }
    auto& item = creator_["items"][creator_selected_];
    if (key == "flash-chance") {
        auto& flash = item["flash"];
        const auto percent = std::clamp(std::round(value / 5), 1.0, 20.0) * 5;
        if (percent == 100) {
            flash.erase("chance");
        } else {
            flash["chance"] = percent;
        }
        if (auto* label = document_->GetElementById("creator-flash-value")) {
            label->SetInnerRML(std::format("{:.0f}%", percent));
        }
        // Keep the active range input in place while dragging.
        return false;
    } else if (key == "hp" || key == "dotHp") {
        item[key] = std::clamp(std::round(value), 1.0, 1000.0);
    } else if (key == "leaveAfter") {
        item[key] = std::clamp(value, 0.0, 30.0);
    } else if (key == "mirrorDelay") {
        item[key] = std::clamp(value, 0.0, 1.0);
    } else if (key == "mirrorReach") {
        item[key] = std::clamp(value, 0.5, 2.0);
    } else if (key == "hunterHold") {
        item[key] = std::clamp(std::round(value), 3.0, 60.0);
    } else if (key == "hunterJiggle") {
        item[key] = std::clamp(value, 0.0, 2.0);
    } else if (key == "hunterPeek") {
        item[key] = std::clamp(value, 1.0, 30.0);
    } else if (key == "hunterChaos") {
        item[key] = std::clamp(std::round(value), 0.0, 100.0);
    } else {
        item[key] = value;
    }
    return true;
}

void PlayerScreens::request_workshop()
{
    if (workshop_catalog_.valid()) {
        workshop_stale_ = true;
        creator_status_ = "Loading workshop...";
        return;
    }
    workshop_stale_ = false;
    auto* query_field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("workshop-query"));
    auto* map_field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("workshop-map"));
    const std::string query = query_field ? query_field->GetValue() : std::string{};
    const std::string map = map_field ? map_field->GetValue() : std::string{};
    const int page = workshop_page_;
    const auto sort = workshop_sort_;
    const bool ranked = workshop_ranked_;
    const std::string token = workshop_session_ ? workshop_session_->token : std::string{};
    try {
        workshop_catalog_ = std::async(std::launch::async, [query, map, page, sort, ranked, token, folder = creator_folder()] {
            auto result = av::workshop::catalog(query, map, page, sort, ranked, token);
            result["downloadsRefreshed"] = av::workshop::refresh_downloads(folder, result.at("items"));
            if (ranked) {
                try { result["boards"] = av::workshop::boards().at("boards"); } catch (...) {}
            }
            return result;
        });
        creator_status_ = "Loading workshop...";
    } catch (const std::exception& error) {
        set_text(document_, "workshop-results", "");
        workshop_total_ = 0;
        creator_status_ = std::string("Workshop failed: ") + error.what();
    }
}

bool PlayerScreens::handle_creator_action(const std::string& action, Rml::Element* element)
{
    if (!action.starts_with("creator-") && !action.starts_with("workshop-")) {
        return false;
    }
    if (Menus::lobby_capture_view() == "workshop-publish") return true;
    if (action == "creator-play" || action == "creator-download" || action == "creator-back")
        workshop_play_stale_ = true;
    if (action == "workshop-close") {
        workshop_edit_stale_ = true;
        clear_workshop_publish();
        workshop_publish_status_.clear();
        workshop_play_stale_ = true;
        workshop_scores_pending_.clear();
        workshop_open_ = false;
        workshop_stale_ = true;
        workshop_scores_open_ = false;
        ++workshop_scores_generation_;
    } else if (action == "workshop-edit") {
        if (workshop_open_ && !workshop_edit_.valid() && !workshop_publish_.valid()) {
            const auto code = element->GetAttribute<Rml::String>("code", "");
            workshop_edit_token_ = workshop_session_ ? workshop_session_->token : std::string{};
            workshop_edit_stale_ = false;
            workshop_play_stale_ = true;
            workshop_publish_status_ = tr("Opening drill...");
            workshop_edit_ = std::async(std::launch::async, [code, token = workshop_edit_token_] {
                return av::workshop::download_for_edit(code, token);
            });
        }
    } else if (action == "workshop-publish-cancel") {
        clear_workshop_publish();
    } else if (action == "workshop-publish") {
        if (Menus::lobby_capture_view().empty() && workshop_open_ && !workshop_publish_.valid()) {
            if (!workshop_session_ || workshop_session_->token.empty() || !workshop_session_->account_id || workshop_session_->account_id->empty() || workshop_identity_.valid() || workshop_identity_stale_) {
                workshop_publish_status_ = menus_.account_signed_in()
                    ? "Checking your account. Try again in a moment." : "Sign in with Discord at the top right first.";
            } else try {
                workshop_publish_draft_ = export_creator_scenario(av::FileLayers::upward(data_.parent_path()), creator_);
                workshop_publish_draft_.at("item").at("name").get<std::string>();
                workshop_publish_draft_.at("item").at("description").get<std::string>();
                workshop_publish_draft_.at("scene").at("doc");
                workshop_publish_draft_["edit"] = creator_workshop_;
                workshop_publish_token_ = workshop_session_->token;
                workshop_publish_account_ = *workshop_session_->account_id;
                workshop_publish_confirm_ = true;
                workshop_publish_status_.clear();
            } catch (const std::exception& error) { workshop_publish_status_ = std::string("Export failed: ") + error.what(); }
        }
    } else if (action == "workshop-publish-confirm") {
        if (Menus::lobby_capture_view().empty() && workshop_open_ && workshop_publish_confirm_ && !workshop_publish_.valid() && workshop_session_ && workshop_session_->token == workshop_publish_token_ && workshop_session_->account_id.value_or("") == workshop_publish_account_ && !workshop_identity_.valid() && !workshop_identity_stale_) {
            try {
                const auto session = *workshop_session_;
                const auto item = workshop_publish_draft_.at("item");
                const auto title = item.at("name").get<std::string>();
                const auto description = item.at("description").get<std::string>();
                const auto doc = workshop_publish_draft_.at("scene").at("doc");
                const auto& edit = workshop_publish_draft_.at("edit");
                const auto code = edit.value("code", std::string{});
                const auto revision = edit.value("revision", std::string{});
                const bool update = edit.value("own", false) && !code.empty();
                workshop_publish_stale_ = false;
                workshop_updating_ = update ? code : std::string{};
                workshop_publish_ = std::async(std::launch::async, [session, title, description, doc, code, revision, update] {
                    return update ? av::workshop::update_drill(session, code, revision, title, description, doc)
                                  : av::workshop::publish_drill(session, title, description, doc, code);
                });
                workshop_publish_status_ = update ? tr("Updating drill...") : tr("Submitting for review...");
            } catch (...) { workshop_publish_status_ = "Publish failed."; }
        }
        workshop_publish_confirm_ = false;
        workshop_publish_draft_ = nullptr;
        if (!workshop_publish_.valid()) clear_workshop_publish();
    } else if (action == "workshop-coach-playlist") {
        if (workshop_open_) {
            const auto coach = element->GetAttribute<Rml::String>("coach", "");
            const auto codes = element->GetAttribute<Rml::String>("codes", "");
            std::vector<std::string> list;
            try {
                for (std::size_t start = 0; start < codes.size();) {
                    const auto end = codes.find(',', start);
                    auto code = codes.substr(start, end == std::string::npos ? end : end - start);
                    av::workshop::download_path(code);
                    list.push_back(std::move(code));
                    if (end == std::string::npos) break;
                    start = end + 1;
                }
                if (!coach.empty() && !list.empty()) add_coach_playlist(coach, std::move(list));
            } catch (const std::exception&) { creator_status_ = "Could not add coach playlist."; }
        }
    } else if (action == "workshop-like") {
        if (workshop_open_ && workshop_session_ && !workshop_like_.valid()) {
            const auto code = element->GetAttribute<Rml::String>("code", "");
            const auto liked = element->GetAttribute<Rml::String>("liked", "");
            try {
                av::workshop::download_path(code);
                if (liked != "0" && liked != "1") return true;
                const auto token = workshop_session_->token;
                workshop_like_stale_ = false;
                workshop_like_ = std::async(std::launch::async, [code, token, liked] {
                    try { av::workshop::set_liked(code, token, liked == "0"); return std::pair{token, true}; }
                    catch (...) { return std::pair{token, false}; }
                });
            } catch (...) { creator_status_ = "Could not update like."; }
        }
    } else if (action == "workshop-scores-back") {
        workshop_play_stale_ = true;
        workshop_scores_code_.clear();
        workshop_scores_pending_.clear();
        workshop_scores_open_ = false;
        ++workshop_scores_generation_;
        creator_status_.clear();
    } else if (action == "workshop-scores") {
        const auto code = element->GetAttribute<Rml::String>("code", "");
        workshop_play_stale_ = true;
        workshop_scores_code_ = code;
        workshop_scores_open_ = true;
        ++workshop_scores_generation_;
        set_text(document_, "workshop-scores", "");
        workshop_scores_pending_ = code;
        creator_status_ = "Loading scores...";
    } else if (action == "creator-workshop" || action == "workshop-search" || action == "workshop-sort" || action == "workshop-ranked" || action == "workshop-prev" || action == "workshop-next") {
        if (action == "creator-workshop") {
            workshop_account_dir_.reset();
            ensure_workshop_account();
        }
        workshop_open_ = true;
        if (action == "creator-workshop" || action == "workshop-search") workshop_page_ = 1;
        if (action == "workshop-sort") { workshop_sort_ = workshop_sort_ == av::workshop::CatalogSort::newest ? av::workshop::CatalogSort::popular : workshop_sort_ == av::workshop::CatalogSort::popular ? av::workshop::CatalogSort::weekly : av::workshop::CatalogSort::newest; workshop_page_ = 1; }
        if (action == "workshop-ranked") { workshop_ranked_ = !workshop_ranked_; workshop_page_ = 1; }
        if (action == "workshop-prev") workshop_page_ = std::max(1, workshop_page_ - 1);
        if (action == "workshop-next" && static_cast<long long>(workshop_page_) * workshop_page_size_ < workshop_total_) ++workshop_page_;
        request_workshop();
    } else if (action == "creator-new") {
        const bool had_draft = creator_loaded_;
        if (!creator_backup_before_replace()) return true;
        creator_new();
        if (had_draft) creator_status_ = "Previous draft backed up in Import drill.";
    } else if (action == "creator-save") {
        creator_save_draft();
    } else if (action == "creator-export") {
        creator_export();
    } else if (action == "creator-import") {
        creator_import();
    } else if (action == "workshop-watch") {
        if (workshop_open_ && workshop_scores_open_ && !workshop_scores_code_.empty() && !workshop_play_.valid()) {
            try {
                watch_workshop_run(workshop_scores_code_, element->GetAttribute<int>("place", 0),
                    element->GetAttribute<Rml::String>("player", ""), element->GetAttribute<double>("score", 0));
                creator_status_ = "Preparing replay...";
            } catch (const std::exception& error) { creator_status_ = std::string("Watch failed: ") + error.what(); }
        }
    } else if (action == "workshop-play") {
        if (workshop_open_ || (screen_ == Screen::drills && home_active_)) {
            const auto code = element->GetAttribute<Rml::String>("code", "");
            const bool ranked = element->GetAttribute<Rml::String>("ranked", "0") == "1";
            if (workshop_play_.valid()) {
                if (code != workshop_play_code_ || workshop_play_stale_) {
                    workshop_play_stale_ = true;
                    creator_status_ = "Please wait for the current request, then try again.";
                }
            } else {
                try {
                    const auto folder = creator_folder();
                    const auto account_id = workshop_session_ ? workshop_session_->account_id.value_or("") : std::string{};
                    const bool share_replay = menus_.settings_.share_ranked_replays && ranked &&
                        workshop_session_ && !workshop_session_->token.empty() && !account_id.empty();
                    workshop_play_token_ = workshop_session_ ? workshop_session_->token : std::string{};
                    workshop_play_stale_ = false;
                    workshop_play_code_ = code;
                    workshop_play_ = std::async(std::launch::async, [code, folder, account_id, ranked, share_replay] {
                        return WorkshopOrigin{av::workshop::prepare_play_copy(code, folder, av::workshop::download(code)), code, account_id, ranked, share_replay};
                    });
                    creator_status_ = "Preparing drill...";
                } catch (const std::exception& error) {
                    creator_status_ = std::string("Play failed: ") + error.what();
                }
            }
        }
    } else if (action == "creator-download") {
        if (!creator_download_.valid()) {
            auto* field = dynamic_cast<Rml::ElementFormControl*>(document_->GetElementById("creator-share-code"));
            const auto code = element->GetAttribute<Rml::String>("code", field ? field->GetValue() : std::string{});
            try {
                const auto folder = creator_folder();
                creator_download_ = std::async(std::launch::async, [code, folder] {
                    (void)av::workshop::prepare_play_copy(code, folder, av::workshop::download(code));
                });
                creator_status_ = "Downloading drill...";
            } catch (const std::exception& error) {
                creator_status_ = std::string("Download failed: ") + error.what();
            }
        }
    } else if (action == "creator-run-import") {
        creator_import_run();
    } else if (action == "creator-back") {
        if (!creator_save_draft()) return true;
        lobby_picker_on_show_ = true;
        menus_.set_screen(Screen::drills);
    } else if (action == "creator-detailed") {
        creator_detailed_ = !creator_detailed_;
    } else if (action == "creator-run-record") {
        if (creator_selected_ < 0 || !creator_.contains("items") || !creator_["items"].is_array()
            || static_cast<std::size_t>(creator_selected_) >= creator_["items"].size()
            || creator_["items"][creator_selected_].value("kind", std::string()) != "bot") {
            creator_status_ = "Select a bot to record a run.";
            return true;
        }
        try {
            const auto& bot = creator_["items"][creator_selected_];
            auto compiled = av::sim::compile_recording(creator_, bot);
            CreatorRecordingLaunch launch;
            launch.bot = bot;
            launch.start = creator_.at("start");
            launch.drill.id = "creator-recording";
            launch.drill.file = "creator-recording.json";
            launch.drill.name = creator_.value("name", std::string("Creator recording"));
            launch.drill.map = compiled.doc.environment.map.value_or("");
            launch.drill.type = compiled.type;
            launch.drill.weapon = creator_.at("round").value("weapon", std::string("vandal"));
            launch.drill.buy_menu = false;
            launch.drill.is_creator = true;
            launch.file.source = launch.drill.file;
            launch.file.item.name = launch.drill.name;
            launch.file.item.mapId = compiled.doc.environment.map;
            launch.file.item.shareCode = launch.drill.id;
            launch.file.item.type = compiled.type == "basic" ? av::sim::DrillType::basic
                : compiled.type == "hold" ? av::sim::DrillType::hold
                : compiled.type == "moment" ? av::sim::DrillType::moment : av::sim::DrillType::aim;
            launch.file.doc = std::move(compiled.doc);
            menus_.creator_launch_ = std::move(launch);
            creator_status_.clear();
            action_ = MenuAction::start;
        } catch (const std::exception& error) {
            creator_status_ = std::string("Could not record the run: ") + error.what();
        }
    } else if (action == "creator-play") {
        if (!creator_save_draft()) return true;
        creator_export();
        if (creator_export_ok_) {
            try {
                const auto name = av::sim::export_file_name(creator_);
                menus_.select_drill(name);
                menus_.launch_config_ = {}; // Preview the authored rules, even after a playlist.
                action_ = MenuAction::start;
            } catch (const std::exception& error) {
                creator_status_ = std::string("Could not start the drill: ") + error.what();
            }
        }
    } else if (action == "creator-place-toggle" || action == "creator-place") {
        auto* options = document_->GetElementById("creator-place-options");
        const bool open = action == "creator-place-toggle" && options->IsClassSet("is-hidden");
        options->SetClass("is-hidden", !open);
        document_->GetElementById("creator-place-choice")->SetAttribute("aria-expanded", open ? "true" : "false");
        if (action == "creator-place-toggle") return true;
        const auto picked = element->GetAttribute<Rml::String>("map-id", "range");
        creator_cursor_top_ = false;
        if (picked == "boxyard") {
            creator_ = av::sim::boxyard_drill();
            creator_selected_ = creator_["items"].empty() ? -1 : 0;
        } else {
            creator_["place"] = picked;
        }
        creator_place_loaded_.clear();
        creator_status_.clear();
    } else if (action == "creator-add-bot") {
        creator_add_bot(element->GetAttribute<Rml::String>("move", "still"));
    } else if (action == "creator-add-dot") {
        const av::sim::ScenePoint at{creator_cursor_x_, creator_cursor_y_, creator_cursor_z_};
        creator_["items"].push_back(av::sim::new_dot(at));
        creator_remember_top();
        creator_selected_ = static_cast<int>(creator_["items"].size()) - 1;
        creator_status_.clear();
    } else if (action == "creator-add-wall") {
        creator_["items"].push_back(av::sim::new_wall({creator_cursor_x_, creator_cursor_y_, creator_cursor_z_}));
        creator_remember_top();
        creator_selected_ = static_cast<int>(creator_["items"].size()) - 1;
    } else if (action == "creator-add-block") {
        creator_["items"].push_back(av::sim::new_block(
            element->GetAttribute<Rml::String>("shape", "box"),
            {creator_cursor_x_, creator_cursor_y_, creator_cursor_z_}));
        creator_remember_top();
        creator_selected_ = static_cast<int>(creator_["items"].size()) - 1;
    } else if (action == "creator-add-targets") {
        creator_["items"].push_back(
            av::sim::new_targets({creator_cursor_x_, creator_cursor_y_, creator_cursor_z_}));
        creator_remember_top();
        creator_selected_ = static_cast<int>(creator_["items"].size()) - 1;
    } else if (action == "creator-add-smoke") {
        creator_["items"].push_back(
            av::sim::new_smoke({creator_cursor_x_, creator_cursor_y_, creator_cursor_z_}));
        creator_remember_top();
        creator_selected_ = static_cast<int>(creator_["items"].size()) - 1;
    } else if (action == "creator-select") {
        creator_selected_ = element->GetAttribute<int>("index", -1);
    } else if (action == "creator-delete") {
        const int index = element->GetAttribute<int>("index", -1);
        if (index >= 0 && static_cast<std::size_t>(index) < creator_["items"].size()) {
            creator_["items"].erase(creator_["items"].begin() + index);
            creator_selected_ = std::min<int>(index, static_cast<int>(creator_["items"].size()) - 1);
        }
    } else if (action == "creator-move-here") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& item = creator_["items"][creator_selected_];
            const double old_x = item.value("x", 0.0);
            const double old_z = item.value("z", 0.0);
            item["x"] = creator_cursor_x_;
            item["y"] = creator_cursor_y_;
            creator_remember_top();
            item["z"] = creator_cursor_z_;
            if (item.contains("route") && item["route"].is_array()) {
                const double dx = creator_cursor_x_ - old_x;
                const double dz = creator_cursor_z_ - old_z;
                for (auto& point : item["route"]) {
                    point["x"] = point.value("x", 0.0) + dx;
                    point["z"] = point.value("z", 0.0) + dz;
                }
            }
        }
    } else if (action == "creator-flash-toggle") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& flash = creator_["items"][creator_selected_]["flash"];
            flash["on"] = !flash.value("on", false);
        }
    } else if (action == "creator-trigger") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& item = creator_["items"][creator_selected_];
            if (item.value("kind", std::string()) == "bot") {
                const av::sim::ScenePoint start{creator_["start"].value("x", 0.0), 0,
                    creator_["start"].value("z", 0.0)};
                item["trigger"] = av::sim::new_trigger(item, start);
                creator_status_.clear();
            }
        }
    } else if (action == "creator-goal-score") {
        creator_["round"]["goal"] = "score";
    } else if (action == "creator-goal-track") {
        creator_["round"]["goal"] = "track";
    } else if (action == "creator-goal-clear") {
        creator_["round"]["goal"] = "clear";
    } else if (action == "creator-order-together") {
        creator_["round"]["order"] = "together";
    } else if (action == "creator-order-random") {
        creator_["round"]["order"] = "random";
    } else if (action == "creator-order-sequence") {
        creator_["round"]["order"] = "inOrder";
    } else if (action == "creator-order-waves") {
        av::sim::enable_waves(creator_);
    } else if (action == "creator-round-heal") {
        auto& round = creator_["round"];
        if (!round.contains("shield") || !round["shield"].is_boolean()) {
            round["shield"] = round.value("heal", false);
        }
        round["heal"] = !round.value("heal", false);
    } else if (action == "creator-round-shield") {
        auto& round = creator_["round"];
        const bool cur = round.contains("shield") && round["shield"].is_boolean()
            ? round["shield"].get<bool>()
            : round.value("heal", false);
        round["shield"] = !cur;
    } else if (action == "creator-mirror-side") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            const auto side = element->GetAttribute<Rml::String>("side", "same");
            creator_["items"][creator_selected_]["mirrorSide"] = side == "flip" ? "flip" : "same";
        }
    } else if (action == "creator-mirror-depth") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            const auto depth = element->GetAttribute<Rml::String>("depth", "toward");
            creator_["items"][creator_selected_]["mirrorDepth"] = depth == "away" ? "away" : "toward";
        }
    } else if (action == "creator-hunter-to-v2") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            av::sim::to_hunter2(creator_["items"][creator_selected_]);
        }
    } else if (action == "creator-hunter-fight") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            const auto mode = element->GetAttribute<Rml::String>("mode", "peek");
            auto& bot = creator_["items"][creator_selected_];
            if (mode == "peek" || mode == "rush") {
                bot["hunterFight"] = std::string(mode);
            } else if (mode == "still") {
                bot["hunterFight"] = false;
            } else {
                bot["hunterFight"] = true;
            }
        }
    } else if (action == "creator-hunter-jiggle2") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            const auto val = element->GetAttribute<Rml::String>("val", "none");
            creator_["items"][creator_selected_]["hunterJiggle2"] =
                (val == "jiggle" || val == "random") ? std::string(val) : std::string("none");
        }
    } else if (action == "creator-hunter-stop-mode") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& bot = creator_["items"][creator_selected_];
            const auto val = element->GetAttribute<Rml::String>("val", "sees");
            if (val == "spot") {
                const double sx = creator_["start"].value("x", 0.0);
                const double sz = creator_["start"].value("z", 0.0);
                const double mx = std::round(((bot.value("x", 0.0) + sx) * 0.5) * 10.0) / 10.0;
                const double mz = std::round(((bot.value("z", 0.0) + sz) * 0.5) * 10.0) / 10.0;
                bot["hunterStop"] = json{{"x", mx}, {"z", mz}};
            } else {
                bot["hunterStop"] = nullptr;
            }
        }
    } else if (action == "creator-hunter-pose") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            const auto val = element->GetAttribute<Rml::String>("val", "stand");
            creator_["items"][creator_selected_]["hunterPose"] =
                (val == "crouch" || val == "jump" || val == "random") ? std::string(val)
                                                                      : std::string("stand");
        }
    } else if (action == "creator-hunter-reset-line") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& bot = creator_["items"][creator_selected_];
            bot["hunterLine"] = nullptr;
            bot["hunterPeek"] = 5;
        }
    } else if (action == "creator-hunter2-add-dot") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& bot = creator_["items"][creator_selected_];
            if (!bot.contains("hunterDots") || !bot["hunterDots"].is_array()) {
                bot["hunterDots"] = json::array();
            }
            auto& dots = bot["hunterDots"];
            if (dots.size() < 4) {
                const double sx = creator_["start"].value("x", 0.0);
                const double sz = creator_["start"].value("z", 0.0);
                const double bx = bot.value("x", 0.0);
                const double bz = bot.value("z", 0.0);
                const int k = static_cast<int>(dots.size());
                const double x = std::round(((bx + sx) * 0.5 + (k % 2 ? 2 : -2) * k) * 10.0) / 10.0;
                const double z = std::round(((bz + sz) * 0.5) * 10.0) / 10.0;
                dots.push_back(json{{"x", x}, {"z", z}});
            }
        }
    } else if (action == "creator-hunter2-rem-dot") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& bot = creator_["items"][creator_selected_];
            if (bot.contains("hunterDots") && bot["hunterDots"].is_array()
                && !bot["hunterDots"].empty()) {
                bot["hunterDots"].erase(bot["hunterDots"].end() - 1);
            }
        }
    } else if (action == "creator-hunter2-add-via") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& bot = creator_["items"][creator_selected_];
            if (!bot.contains("hunterVias") || !bot["hunterVias"].is_array()) {
                bot["hunterVias"] = json::array();
            }
            auto& vias = bot["hunterVias"];
            if (vias.size() < 3) {
                double tox = creator_["start"].value("x", 0.0);
                double toz = creator_["start"].value("z", 0.0);
                if (bot.contains("hunterDots") && bot["hunterDots"].is_array()
                    && !bot["hunterDots"].empty()) {
                    tox = bot["hunterDots"][0].value("x", tox);
                    toz = bot["hunterDots"][0].value("z", toz);
                }
                const double bx = bot.value("x", 0.0);
                const double bz = bot.value("z", 0.0);
                const double L = std::hypot(tox - bx, toz - bz) > 1e-6
                    ? std::hypot(tox - bx, toz - bz)
                    : 1.0;
                const double side = (vias.size() % 2) != 0 ? 1.0 : -1.0;
                const double x =
                    std::round((((bx + tox) * 0.5) + (-(toz - bz) / L) * 3.0 * side) * 10.0) / 10.0;
                const double z =
                    std::round((((bz + toz) * 0.5) + ((tox - bx) / L) * 3.0 * side) * 10.0) / 10.0;
                vias.push_back(json{{"x", x}, {"z", z}});
            }
        }
    } else if (action == "creator-hunter2-rem-via") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& bot = creator_["items"][creator_selected_];
            if (bot.contains("hunterVias") && bot["hunterVias"].is_array()
                && !bot["hunterVias"].empty()) {
                bot["hunterVias"].erase(bot["hunterVias"].end() - 1);
            }
        }
    } else if (action == "creator-hunter2-toggle") {
        if (creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            auto& bot = creator_["items"][creator_selected_];
            const std::string field_key = element->GetAttribute<Rml::String>("field", "");
            const std::string val = element->GetAttribute<Rml::String>("val", "");
            if ((field_key == "hunterMoves" || field_key == "hunterAfter"
                    || field_key == "hunterFights")
                && !val.empty()) {
                if (!bot.contains(field_key) || !bot[field_key].is_array()) {
                    bot[field_key] = json::array();
                }
                auto& arr = bot[field_key];
                auto it = std::find_if(arr.begin(), arr.end(),
                    [&](const json& e) { return e.is_string() && e.get<std::string>() == val; });
                if (it != arr.end()) {
                    if (arr.size() > 1) {
                        arr.erase(it);
                    }
                } else {
                    arr.push_back(val);
                }
            }
        }
    } else if (action == "creator-wave-repeat") {
        auto& settings = creator_["round"]["waves"];
        settings["repeat"] = !settings.value("repeat", false);
    } else if (action == "creator-wave-toggle" || action == "creator-wave-new") {
        if (creator_selected_ < 0
            || static_cast<std::size_t>(creator_selected_) >= creator_["items"].size()) return true;
        const auto& item = creator_["items"][creator_selected_];
        if (item.value("kind", std::string()) != "bot") return true;
        const auto bot_id = item.value("id", std::string());
        if (action == "creator-wave-toggle") {
            const auto wave = element->GetAttribute<int>("wave", -1);
            const auto group = element->GetAttribute<int>("group", -1);
            if (wave >= 0 && group >= 0) {
                av::sim::toggle_wave_bot(creator_, wave, group, bot_id);
            }
        } else {
            auto& waves = creator_["round"]["waves"]["waves"];
            const auto label = "Wave " + std::string(1, static_cast<char>('A' + waves.size() % 26));
            const json group{{"id", av::sim::studio_new_id("group")},
                {"bots", json::array({json{{"bot", bot_id}, {"at", 0}}})}};
            waves.push_back(json{{"id", av::sim::studio_new_id("wave")}, {"name", label},
                {"groups", json::array({group})}});
        }
    } else if (action == "creator-wave-clear") {
        if (creator_.contains("round") && creator_["round"].contains("waves")) {
            creator_["round"].erase("waves");
        }
        creator_["round"]["order"] = "together";
    } else if (action == "creator-run-apply") {
        const int index = element->GetAttribute<int>("index", -1);
        if (index >= 0 && static_cast<std::size_t>(index) < creator_run_files_.size() && creator_selected_ >= 0
            && static_cast<std::size_t>(creator_selected_) < creator_["items"].size()) {
            try {
                const auto run = av::read_json(creator_run_files_[index]);
                auto& item = creator_["items"][creator_selected_];
                if (item.value("kind", std::string()) == "bot" && run.contains("track")) {
                    item["track"] = run["track"];
                    item["move"] = "copycat";
                    item["shoots"] = item.value("shoots", std::string("gold"));
                    creator_status_.clear();
                } else {
                    creator_status_ = "Select a bot before applying a run.";
                }
            } catch (const std::exception& error) {
                creator_status_ = std::string("Run could not be read: ") + error.what();
            }
        }
    } else {
        return false;
    }
    return true;
}

} // namespace aimval
