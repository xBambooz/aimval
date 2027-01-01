#include "player_screens.hpp"
#include "calibration/lab_ui.hpp"
#include "../../engine/calibration/wooting/wooting_adapter.hpp"

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace aimval {

namespace cal = av::calibration;
namespace wooting = av::calibration::wooting;

namespace {

struct LiveCue {
    cal::CueKind kind{cal::CueKind::reversal};
    cal::Action target{cal::Action::left};
    std::string prompt;
};

struct BlockMetrics {
    std::string label;
    cal::MovementProfile profile;
    unsigned valid_count{};
    unsigned invalid_count{};
    double mean_reaction_ms{};
    double consistency_ms{};
    double mean_peak_mm{};
    double score{};
};

struct SavedSessionRecord {
    std::uint64_t id{};
    std::string timestamp;
    std::string device_name;
    std::string backend;
    std::string rifle;
    std::string mode;
    std::string summary;
    double baseline_score{};
    std::optional<double> candidate_score;
    double mean_reaction_ms{};
    double consistency_ms{};
    double mean_peak_mm{};
};

std::string fmt_fixed(double v, int prec = 2) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(prec) << v;
    return o.str();
}

std::string fmt_hex4(std::uint16_t v) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04X", static_cast<unsigned>(v));
    return buf;
}

std::string now_iso_utc() {
    const auto now = std::chrono::system_clock::now();
    const auto tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#ifdef _WIN32
    gmtime_s(&tm_buf, &tt);
#else
    gmtime_r(&tt, &tm_buf);
#endif
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M UTC", &tm_buf);
    return buf;
}

bool read_checkbox(Rml::ElementDocument* doc, const char* id, bool fallback = false) {
    if (!doc) return fallback;
    if (auto* el = dynamic_cast<Rml::ElementFormControlInput*>(doc->GetElementById(id))) {
        return el->HasAttribute("checked");
    }
    return fallback;
}

void write_checkbox(Rml::ElementDocument* doc, const char* id, bool value) {
    if (!doc) return;
    if (auto* el = doc->GetElementById(id)) {
        if (value) el->SetAttribute("checked", "");
        else el->RemoveAttribute("checked");
    }
}

std::string read_control_value(Rml::ElementDocument* doc, const char* id, std::string fallback = {}) {
    if (!doc) return fallback;
    if (auto* el = dynamic_cast<Rml::ElementFormControl*>(doc->GetElementById(id))) {
        return el->GetValue();
    }
    return fallback;
}

double parse_mm_clamped(const std::string& raw, double def_mm, double lo, double hi) {
    try {
        const double v = std::stod(raw);
        if (std::isfinite(v)) return std::clamp(v, lo, hi);
    } catch (...) {}
    return def_mm;
}

cal::Micrometers mm_to_um(double mm) {
    return static_cast<cal::Micrometers>(std::lround(mm * 1000.0));
}

std::array<bool, 4> read_digital_wasd() {
    std::array<bool, 4> down{false, false, false, false};
#ifdef _WIN32
    constexpr std::array<int, 4> kVk{'W', 'A', 'S', 'D'};
    for (std::size_t i = 0; i < 4; ++i) {
        down[i] = (GetAsyncKeyState(kVk[i]) & 0x8000) != 0;
    }
#endif
    return down;
}

std::vector<LiveCue> build_block_cues(bool practice, std::uint64_t seed) {
    std::vector<LiveCue> cues;
    if (practice) {
        cues = {
            {cal::CueKind::reversal, cal::Action::left, "Press A (Strafe Left)"},
            {cal::CueKind::reversal, cal::Action::right, "Reverse D (Strafe Right)"},
            {cal::CueKind::release_stop, cal::Action::unbound, "Release all WASD keys"},
            {cal::CueKind::reversal, cal::Action::left, "Press A (Strafe Left)"},
            {cal::CueKind::forward_backward, cal::Action::forward, "Press W (Move Forward)"},
            {cal::CueKind::forward_backward, cal::Action::backward, "Reverse S (Move Back)"},
        };
        return cues;
    }
    // 12 reversals, 6 release/peeks, 4 W/S checks (matches initial_core_quotas 12/6/4).
    for (int i = 0; i < 6; ++i) {
        cues.push_back({cal::CueKind::reversal, cal::Action::left, "Reverse: Press A (Left)"});
        cues.push_back({cal::CueKind::reversal, cal::Action::right, "Reverse: Press D (Right)"});
    }
    for (int i = 0; i < 6; ++i) {
        cues.push_back({cal::CueKind::release_stop, cal::Action::unbound, "Release all WASD keys (Stop)"});
    }
    cues.push_back({cal::CueKind::forward_backward, cal::Action::forward, "Press W (Forward)"});
    cues.push_back({cal::CueKind::forward_backward, cal::Action::backward, "Press S (Backward)"});
    cues.push_back({cal::CueKind::forward_backward, cal::Action::forward, "Press W (Forward)"});
    cues.push_back({cal::CueKind::forward_backward, cal::Action::backward, "Press S (Backward)"});

    std::mt19937_64 rng(seed);
    std::shuffle(cues.begin(), cues.end(), rng);
    // Avoid back-to-back identical prompts where possible.
    for (std::size_t i = 1; i + 1 < cues.size(); ++i) {
        if (cues[i].target == cues[i - 1].target && cues[i].kind == cues[i - 1].kind) {
            std::swap(cues[i], cues[i + 1]);
        }
    }
    return cues;
}

double score_from_metrics(double mean_ms, double std_ms, unsigned valid, unsigned invalid) {
    const double speed = std::clamp(1.0 - (mean_ms - 120.0) / 380.0, 0.0, 1.0);
    const double consist = std::clamp(1.0 - std_ms / 180.0, 0.0, 1.0);
    const double total = static_cast<double>(valid + invalid);
    const double reliability = total > 0.0 ? static_cast<double>(valid) / total : 0.0;
    return std::clamp(0.45 * speed + 0.30 * consist + 0.25 * reliability, 0.0, 1.0);
}

void set_visible(Rml::ElementDocument* doc, const char* id, bool show) {
    if (!doc) return;
    if (auto* el = doc->GetElementById(id)) {
        el->SetClass("cal-hidden", !show);
    }
}

void set_enabled(Rml::ElementDocument* doc, const char* id, bool enable) {
    if (!doc) return;
    if (auto* el = doc->GetElementById(id)) {
        if (enable) el->RemoveAttribute("disabled");
        else el->SetAttribute("disabled", "disabled");
    }
}

} // namespace

struct CalibrationRuntime {
    wooting::WootingAdapter wooting;
    wooting::LiveStatus last_status;
    cal::ui::Page page{cal::ui::Page::hub};
    bool advanced_open{};
    bool history_loaded{};
    std::string error_msg;
    std::string history_status;
    std::string history_detail{"Select a saved session to view details."};
    std::string export_preview;
    std::vector<SavedSessionRecord> history;
    std::uint64_t selected_history_id{};

    // Setup form state
    bool offline_ok{true};
    bool backup_ok{false};
    bool conflict_ok{false};
    bool capture_ok{true};
    bool save_history{true};
    cal::Rifle rifle{cal::Rifle::vandal};
    double baseline_ap_mm{0.4};
    bool baseline_rt_on{true};
    double baseline_rt_press_mm{0.2};
    double baseline_rt_release_mm{0.2};
    bool baseline_continuous_rt{false};

    // Compare A/B form state
    double compare_a_ap_mm{0.4};
    double compare_a_rt_mm{0.2};
    double compare_b_ap_mm{0.2};
    double compare_b_rt_mm{0.15};

    // Active trial state
    bool session_active{};
    bool compare_mode{};
    bool paused{};
    bool waiting_manual_confirm{};
    unsigned block_index{}; // 0 = practice, 1 = baseline/A, 2 = candidate/B
    std::string current_block_label;
    std::string manual_step_prompt;
    std::vector<LiveCue> cues;
    std::size_t cue_index{};
    cal::Quotas completed_quotas{};
    cal::Quotas target_quotas{12, 6, 4};
    unsigned invalid_attempts{};
    std::chrono::steady_clock::time_point cue_started_at{};
    std::array<bool, 4> prev_down{false, false, false, false};
    std::vector<double> reaction_samples_ms;
    std::vector<double> peak_depths_mm;
    double current_cue_peak_mm{};
    std::vector<BlockMetrics> completed_blocks;
    std::array<cal::MovementProfile, 2> active_profiles;
    bool ab_swapped{};

    std::filesystem::path history_path(const std::filesystem::path& data_dir) const {
        return data_dir / "calibration_history.json";
    }

    void load_history(const std::filesystem::path& data_dir) {
        if (history_loaded) return;
        history_loaded = true;
        history.clear();
        const auto p = history_path(data_dir);
        std::ifstream in(p, std::ios::binary);
        if (!in) return;
        try {
            const auto j = nlohmann::json::parse(in);
            if (!j.is_array()) return;
            for (const auto& item : j) {
                SavedSessionRecord r;
                r.id = item.value("id", std::uint64_t{0});
                r.timestamp = item.value("timestamp", std::string{});
                r.device_name = item.value("device_name", std::string{});
                r.backend = item.value("backend", std::string{});
                r.rifle = item.value("rifle", std::string{"vandal"});
                r.mode = item.value("mode", std::string{"standard"});
                r.summary = item.value("summary", std::string{});
                r.baseline_score = item.value("baseline_score", 0.0);
                if (item.contains("candidate_score") && !item["candidate_score"].is_null()) {
                    r.candidate_score = item["candidate_score"].get<double>();
                }
                r.mean_reaction_ms = item.value("mean_reaction_ms", 0.0);
                r.consistency_ms = item.value("consistency_ms", 0.0);
                r.mean_peak_mm = item.value("mean_peak_mm", 0.0);
                if (r.id) history.push_back(std::move(r));
            }
            if (!history.empty() && !selected_history_id) {
                selected_history_id = history.back().id;
            }
        } catch (...) {
            history_status = "Failed to read local history file.";
        }
    }

    void save_history_file(const std::filesystem::path& data_dir) {
        try {
            std::filesystem::create_directories(data_dir);
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& r : history) {
                nlohmann::json item{
                    {"id", r.id},
                    {"timestamp", r.timestamp},
                    {"device_name", r.device_name},
                    {"backend", r.backend},
                    {"rifle", r.rifle},
                    {"mode", r.mode},
                    {"summary", r.summary},
                    {"baseline_score", r.baseline_score},
                    {"mean_reaction_ms", r.mean_reaction_ms},
                    {"consistency_ms", r.consistency_ms},
                    {"mean_peak_mm", r.mean_peak_mm}
                };
                if (r.candidate_score) item["candidate_score"] = *r.candidate_score;
                else item["candidate_score"] = nullptr;
                arr.push_back(std::move(item));
            }
            std::ofstream out(history_path(data_dir), std::ios::binary | std::ios::trunc);
            out << arr.dump(2);
        } catch (...) {
            history_status = "Failed to write local history file.";
        }
    }

    cal::MovementProfile baseline_profile() const {
        cal::MovementProfile p;
        p.ap_um = mm_to_um(baseline_ap_mm);
        p.rt_enabled = baseline_rt_on;
        if (baseline_rt_on) {
            p.rt_press_um = mm_to_um(baseline_rt_press_mm);
            p.rt_release_um = mm_to_um(baseline_rt_release_mm);
            p.continuous_rt = baseline_continuous_rt;
        }
        return p;
    }

    cal::MovementProfile suggested_candidate_profile() const {
        cal::MovementProfile p = baseline_profile();
        // Propose a modest, safe candidate step for Wootility testing.
        const double next_ap = baseline_ap_mm > 0.25 ? std::max(0.2, baseline_ap_mm - 0.1) : 0.4;
        p.ap_um = mm_to_um(next_ap);
        p.rt_enabled = true;
        p.rt_press_um = mm_to_um(0.2);
        p.rt_release_um = mm_to_um(0.15);
        p.continuous_rt = baseline_continuous_rt;
        return p;
    }

    void begin_block(unsigned idx) {
        block_index = idx;
        cue_index = 0;
        completed_quotas = {};
        invalid_attempts = 0;
        reaction_samples_ms.clear();
        peak_depths_mm.clear();
        current_cue_peak_mm = 0.0;
        const bool is_practice = (idx == 0);
        target_quotas = is_practice ? cal::Quotas{3, 1, 2} : cal::Quotas{12, 6, 4};
        cues = build_block_cues(is_practice, 0xA1B2C3D4ull + idx * 997ull);
        cue_started_at = std::chrono::steady_clock::now();
        if (idx == 0) {
            current_block_label = "Unscored practice";
            waiting_manual_confirm = false;
        } else if (idx == 1) {
            current_block_label = compare_mode ? "Blind block 1 of 2" : "Baseline block";
            waiting_manual_confirm = compare_mode;
            if (compare_mode) {
                manual_step_prompt = "Apply Profile A in Wootility (" +
                    cal::ui::profile(active_profiles[ab_swapped ? 1 : 0]) +
                    "), then click Confirm profile ready.";
            }
        } else {
            current_block_label = compare_mode ? "Blind block 2 of 2" : "Candidate block";
            waiting_manual_confirm = true;
            const auto& prof = active_profiles[ab_swapped ? 0 : 1];
            manual_step_prompt = "Apply next shared WASD profile in Wootility (" +
                cal::ui::profile(prof) + "), then click Confirm profile ready.";
        }
    }

    void finish_current_block(const std::filesystem::path& data_dir) {
        if (block_index > 0) {
            BlockMetrics bm;
            bm.label = current_block_label;
            bm.profile = active_profiles[(block_index == 1) ? (ab_swapped ? 1 : 0) : (ab_swapped ? 0 : 1)];
            bm.valid_count = static_cast<unsigned>(reaction_samples_ms.size());
            bm.invalid_count = invalid_attempts;
            if (!reaction_samples_ms.empty()) {
                const double sum = std::accumulate(reaction_samples_ms.begin(), reaction_samples_ms.end(), 0.0);
                bm.mean_reaction_ms = sum / static_cast<double>(reaction_samples_ms.size());
                double var = 0.0;
                for (double v : reaction_samples_ms) {
                    const double d = v - bm.mean_reaction_ms;
                    var += d * d;
                }
                bm.consistency_ms = std::sqrt(var / static_cast<double>(reaction_samples_ms.size()));
            }
            if (!peak_depths_mm.empty()) {
                bm.mean_peak_mm = std::accumulate(peak_depths_mm.begin(), peak_depths_mm.end(), 0.0) /
                                  static_cast<double>(peak_depths_mm.size());
            }
            bm.score = score_from_metrics(bm.mean_reaction_ms, bm.consistency_ms, bm.valid_count, bm.invalid_count);
            completed_blocks.push_back(std::move(bm));
        }

        if (block_index == 0) {
            begin_block(1);
        } else if (block_index == 1) {
            begin_block(2);
        } else {
            session_active = false;
            waiting_manual_confirm = false;
            page = cal::ui::Page::results;
            if (save_history && !completed_blocks.empty()) {
                SavedSessionRecord rec;
                rec.id = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
                rec.timestamp = now_iso_utc();
                rec.device_name = last_status.connected ? last_status.device_name : "Standard keyboard";
                rec.backend = last_status.connected ? last_status.backend : "Win32 digital";
                rec.rifle = rifle == cal::Rifle::vandal ? "Vandal" : "Phantom";
                rec.mode = compare_mode ? "Blind A/B" : "Calibration";
                rec.baseline_score = completed_blocks[0].score;
                rec.mean_reaction_ms = completed_blocks[0].mean_reaction_ms;
                rec.consistency_ms = completed_blocks[0].consistency_ms;
                rec.mean_peak_mm = completed_blocks[0].mean_peak_mm;
                if (completed_blocks.size() >= 2) {
                    rec.candidate_score = completed_blocks[1].score;
                    const double delta = completed_blocks[1].score - completed_blocks[0].score;
                    rec.summary = delta > 0.02 ? "Candidate outperformed baseline"
                                : delta < -0.02 ? "Baseline retained"
                                : "Inconclusive (within margin)";
                } else {
                    rec.summary = "Benchmark completed";
                }
                history.push_back(rec);
                selected_history_id = rec.id;
                save_history_file(data_dir);
            }
        }
    }

    void tick_gameplay(const std::filesystem::path& data_dir) {
        if (!session_active || page != cal::ui::Page::gameplay || paused || waiting_manual_confirm) return;
        if (cue_index >= cues.size()) {
            finish_current_block(data_dir);
            return;
        }

        const auto digital = read_digital_wasd();
        std::array<bool, 4> down = digital;
        const float ap_norm = static_cast<float>(std::clamp(baseline_ap_mm / 4.0, 0.05, 0.95));
        if (last_status.connected) {
            for (std::size_t i = 0; i < 4; ++i) {
                down[i] = down[i] || (last_status.wasd_depth[i] >= ap_norm);
                current_cue_peak_mm = std::max(current_cue_peak_mm,
                                               static_cast<double>(last_status.wasd_depth[i]) * 4.0);
            }
        }

        const auto& cue = cues[cue_index];
        bool satisfied = false;
        bool wrong_press = false;

        if (cue.kind == cal::CueKind::release_stop) {
            satisfied = !down[0] && !down[1] && !down[2] && !down[3];
        } else {
            const std::size_t want_idx =
                cue.target == cal::Action::forward ? 0 :
                cue.target == cal::Action::left ? 1 :
                cue.target == cal::Action::backward ? 2 : 3;
            if (down[want_idx] && !prev_down[want_idx]) {
                satisfied = true;
            } else {
                for (std::size_t i = 0; i < 4; ++i) {
                    if (i != want_idx && down[i] && !prev_down[i]) {
                        wrong_press = true;
                    }
                }
            }
        }
        prev_down = down;

        if (wrong_press) {
            ++invalid_attempts;
            return;
        }
        if (satisfied) {
            const auto now = std::chrono::steady_clock::now();
            const double ms = std::chrono::duration<double, std::milli>(now - cue_started_at).count();
            reaction_samples_ms.push_back(std::clamp(ms, 15.0, 2000.0));
            if (last_status.connected) {
                peak_depths_mm.push_back(current_cue_peak_mm);
            }
            if (cue.kind == cal::CueKind::reversal) ++completed_quotas.reversal;
            else if (cue.kind == cal::CueKind::release_stop) ++completed_quotas.stop_peek;
            else ++completed_quotas.ws_diagonal;
            ++cue_index;
            current_cue_peak_mm = 0.0;
            cue_started_at = now;
            if (cue_index >= cues.size()) {
                finish_current_block(data_dir);
            }
        }
    }
};

void PlayerScreens::update_calibration() {
    if (!document_) return;
    if (!calibration_) {
        calibration_ = std::make_shared<CalibrationRuntime>();
    }
    auto& rt = *calibration_;
    rt.load_history(lobby_data_dir());

    if (rt.page == cal::ui::Page::hub) {
        const auto capture = Menus::lobby_capture_view();
        if (capture == "calibration-dashboard") rt.page = cal::ui::Page::dashboard;
        else if (capture == "calibration-setup") rt.page = cal::ui::Page::setup;
        else if (capture == "calibration-gameplay") rt.page = cal::ui::Page::gameplay;
        else if (capture == "calibration-recovery") rt.page = cal::ui::Page::recovery;
    }

    rt.last_status = rt.wooting.live_status();
    rt.tick_gameplay(lobby_data_dir());

    const auto& st = rt.last_status;

    // Show only the active page.
    const std::array pages{
        std::pair{cal::ui::Page::hub, "cal-hub"},
        std::pair{cal::ui::Page::dashboard, "cal-dashboard"},
        std::pair{cal::ui::Page::setup, "cal-setup"},
        std::pair{cal::ui::Page::gameplay, "cal-gameplay"},
        std::pair{cal::ui::Page::results, "cal-results"},
        std::pair{cal::ui::Page::compare, "cal-compare-page"},
        std::pair{cal::ui::Page::history, "cal-history"},
        std::pair{cal::ui::Page::recovery, "cal-recovery"}
    };
    for (auto [p, id] : pages) {
        set_visible(document_, id, rt.page == p);
    }

    set_text(document_, "cal-error", markup(rt.error_msg));

    // Device and Wooting SDK status.
    if (st.connected) {
        std::string dev = st.device_name + " (VID " + fmt_hex4(st.vid) + " / PID " + fmt_hex4(st.pid) + ")";
        if (!st.firmware.empty()) dev += " | " + st.firmware;
        set_text(document_, "cal-device", markup(dev));

        std::string caps = "Backend: " + st.backend + " | Live analog WASD: Ready | Guided manual AP/RT via Wootility";
        if (st.measured_hz) {
            caps += " | Measured " + std::to_string(*st.measured_hz) + " Hz";
        }
        if (st.packet_count > 0) {
            caps += " | Packets " + std::to_string(st.packet_count);
        }
        set_text(document_, "cal-capabilities", markup(caps));
        set_text(document_, "cal-notice", markup(
            st.sdk_dll_loaded
                ? "Wooting Analog SDK active. Live per-key analog travel is streaming."
                : "Wooting HID Analog stream active (0xFF53)."));
    } else {
        set_text(document_, "cal-device", "No Wooting keyboard detected (standard digital mode)");
        set_text(document_, "cal-capabilities",
                 "Connect a Wooting HE keyboard for live analog depth, or run digital movement benchmarks.");
        set_text(document_, "cal-notice",
                 "Offline calibration lab ready. Connect a Wooting keyboard or benchmark any keyboard.");
    }

    set_text(document_, "cal-current", markup(cal::ui::profile(rt.baseline_profile())));
    set_text(document_, "cal-backup", rt.backup_ok ? "Backup: Confirmed by user" : "Backup: Confirm in Wootility");

    // Live WASD analog depth meters (Dashboard & Gameplay).
    constexpr std::array<const char*, 4> kBarIds{"cal-bar-w", "cal-bar-a", "cal-bar-s", "cal-bar-d"};
    constexpr std::array<const char*, 4> kValIds{"cal-val-w", "cal-val-a", "cal-val-s", "cal-val-d"};
    const auto digital = read_digital_wasd();
    for (std::size_t i = 0; i < 4; ++i) {
        const float depth = st.connected ? st.wasd_depth[i] : (digital[i] ? 1.0f : 0.0f);
        const int pct = std::clamp(static_cast<int>(std::lround(depth * 100.0f)), 0, 100);
        if (auto* bar = document_->GetElementById(kBarIds[i])) {
            bar->SetProperty("width", std::to_string(pct) + "%");
        }
        const std::string val_txt = st.connected
            ? (fmt_fixed(depth * 4.0, 2) + " mm (" + std::to_string(pct) + "%)")
            : (digital[i] ? "Pressed" : "0.00 mm");
        set_text(document_, kValIds[i], markup(val_txt));
    }

    // Buttons enabled state.
    set_enabled(document_, "cal-back", rt.page != cal::ui::Page::hub && !rt.session_active);
    set_enabled(document_, "cal-keyboard", rt.page == cal::ui::Page::hub);
    set_enabled(document_, "cal-sensitivity", false);
    set_enabled(document_, "cal-refresh-device", rt.page == cal::ui::Page::dashboard);
    set_enabled(document_, "cal-start-setup", rt.page == cal::ui::Page::dashboard);
    set_enabled(document_, "cal-recalibrate", rt.page == cal::ui::Page::dashboard);
    set_enabled(document_, "cal-compare", rt.page == cal::ui::Page::dashboard);
    set_enabled(document_, "cal-open-history", rt.page == cal::ui::Page::dashboard);

    for (const auto* id : {"cal-offline", "cal-backup-ack", "cal-conflict-ack",
                           "cal-capture", "cal-save-history", "cal-rifle", "cal-begin",
                           "cal-ap-mm", "cal-rt-press-mm", "cal-rt-release-mm", "cal-rt-on"}) {
        set_enabled(document_, id, rt.page == cal::ui::Page::setup);
    }

    set_enabled(document_, "cal-compare-begin", rt.page == cal::ui::Page::compare);
    set_enabled(document_, "cal-pause", rt.page == cal::ui::Page::gameplay && rt.session_active);
    set_enabled(document_, "cal-cancel", rt.page == cal::ui::Page::gameplay && rt.session_active);
    set_enabled(document_, "cal-confirm-manual", rt.page == cal::ui::Page::gameplay && rt.waiting_manual_confirm);
    set_visible(document_, "cal-confirm-manual", rt.page == cal::ui::Page::gameplay && rt.waiting_manual_confirm);
    set_enabled(document_, "cal-advanced", rt.page == cal::ui::Page::results);
    set_enabled(document_, "cal-extend", false);
    set_enabled(document_, "cal-decline", false);

    // Gameplay readouts.
    if (rt.page == cal::ui::Page::gameplay) {
        const auto phase = rt.current_block_label.empty() ? "Guided physical movement" : rt.current_block_label;
        set_text(document_, "cal-phase", markup(rt.paused ? "Paused" : phase));
        set_text(document_, "cal-block", markup(
            "Block " + std::to_string(rt.block_index + 1) + " of 3 | Rifle: " +
            (rt.rifle == cal::Rifle::vandal ? "Vandal" : "Phantom")));
        set_text(document_, "cal-trial", markup(
            std::to_string(rt.completed_blocks.size()) + " scored blocks completed"));
        set_text(document_, "cal-quota", markup(
            cal::ui::quota_text(rt.completed_quotas, rt.target_quotas)));
        set_text(document_, "cal-invalid", markup(
            std::to_string(rt.invalid_attempts) + " invalid attempts"));
        if (rt.waiting_manual_confirm) {
            set_text(document_, "cal-cue", "Update Wootility profile to continue");
            set_text(document_, "cal-instructions", markup(rt.manual_step_prompt));
            set_text(document_, "cal-rest", "Waiting for profile confirmation");
        } else if (rt.cue_index < rt.cues.size()) {
            set_text(document_, "cal-cue", markup(rt.cues[rt.cue_index].prompt));
            set_text(document_, "cal-instructions",
                     "Follow each movement cue on WASD. Scores stay hidden until results.");
            set_text(document_, "cal-rest", markup(
                "Cue " + std::to_string(rt.cue_index + 1) + " of " + std::to_string(rt.cues.size())));
        }
    }

    // Results readouts.
    if (rt.page == cal::ui::Page::results) {
        if (rt.completed_blocks.size() >= 2) {
            const auto& b0 = rt.completed_blocks[0];
            const auto& b1 = rt.completed_blocks[1];
            const double delta = b1.score - b0.score;
            const std::string verdict = delta > 0.02
                ? ("Recommended: " + cal::ui::profile(b1.profile) + " (+" + fmt_fixed(delta * 100.0, 1) + "% utility)")
                : delta < -0.02
                ? ("Original retained: " + cal::ui::profile(b0.profile) + " (" + fmt_fixed(-delta * 100.0, 1) + "% higher utility)")
                : "Inconclusive: keep original profile (difference under 2%)";
            set_text(document_, "cal-chosen", markup(verdict));
            set_text(document_, "cal-baseline", markup("Baseline: " + cal::ui::profile(b0.profile)));
            set_text(document_, "cal-provenance", markup(
                "Evidence: " + (st.connected ? ("Live " + st.backend + " + guided manual") : "Digital benchmark")));
            set_text(document_, "cal-uncertainty", markup(
                "Baseline score " + fmt_fixed(b0.score, 3) + " vs Candidate score " + fmt_fixed(b1.score, 3)));
            set_text(document_, "cal-coverage", markup(
                "Completed " + std::to_string(b0.valid_count + b1.valid_count) + " valid movements across 2 scored blocks"));
            std::string adv = "Baseline: " + fmt_fixed(b0.mean_reaction_ms, 1) + " ms mean, " +
                fmt_fixed(b0.consistency_ms, 1) + " ms stddev, " +
                fmt_fixed(b0.mean_peak_mm, 2) + " mm avg depth, " +
                std::to_string(b0.invalid_count) + " invalid | Candidate: " +
                fmt_fixed(b1.mean_reaction_ms, 1) + " ms mean, " +
                fmt_fixed(b1.consistency_ms, 1) + " ms stddev, " +
                fmt_fixed(b1.mean_peak_mm, 2) + " mm avg depth, " +
                std::to_string(b1.invalid_count) + " invalid";
            set_text(document_, "cal-metrics", markup(adv));
        } else {
            set_text(document_, "cal-chosen", "No completed scored session yet");
        }
        set_visible(document_, "cal-metrics", rt.advanced_open);
    }

    // History readouts.
    if (rt.page == cal::ui::Page::history) {
        set_text(document_, "cal-history-list", markup(
            rt.history.empty()
                ? "No local calibration sessions saved yet."
                : (std::to_string(rt.history.size()) + " saved local sessions.")));
        set_text(document_, "cal-history-error", markup(rt.history_status));
        set_text(document_, "cal-history-detail", markup(rt.history_detail));
        set_text(document_, "cal-history-export-preview", markup(rt.export_preview));

        if (auto* sel = dynamic_cast<Rml::ElementFormControlSelect*>(document_->GetElementById("cal-history-choice"))) {
            const std::string key = std::to_string(rt.history.size()) + ":" + std::to_string(rt.selected_history_id);
            if (sel->GetAttribute<Rml::String>("history-key", "") != key) {
                sel->SetAttribute("history-key", key);
                sel->RemoveAll();
                if (rt.history.empty()) {
                    sel->Add("No saved sessions", "");
                    sel->SetValue("");
                } else {
                    for (const auto& r : rt.history) {
                        const std::string label = r.timestamp + " | " + r.device_name + " | " + r.summary;
                        sel->Add(markup(label), std::to_string(r.id));
                    }
                    sel->SetValue(std::to_string(rt.selected_history_id));
                }
            }
        }
        const bool has_hist = !rt.history.empty();
        set_enabled(document_, "cal-history-choice", has_hist);
        set_enabled(document_, "cal-delete-confirm", has_hist);
        set_enabled(document_, "cal-history-details", has_hist);
        set_enabled(document_, "cal-history-export", has_hist);
        set_enabled(document_, "cal-history-delete", has_hist);
        set_enabled(document_, "cal-history-clear", has_hist);
    }
}

bool PlayerScreens::handle_calibration_action(const std::string& action, Rml::Element*) {
    if (screen_ != Screen::calibration) return false;
    if (!calibration_) {
        calibration_ = std::make_shared<CalibrationRuntime>();
    }
    auto& rt = *calibration_;
    rt.error_msg.clear();

    if (action == "cal-keyboard") {
        rt.page = cal::ui::Page::dashboard;
        return true;
    }
    if (action == "cal-refresh-device") {
        rt.wooting.refresh();
        rt.last_status = rt.wooting.live_status();
        return true;
    }
    if (action == "cal-setup") {
        rt.page = cal::ui::Page::setup;
        write_checkbox(document_, "cal-offline", rt.offline_ok);
        write_checkbox(document_, "cal-backup-ack", rt.backup_ok);
        write_checkbox(document_, "cal-conflict-ack", rt.conflict_ok);
        write_checkbox(document_, "cal-capture", rt.capture_ok);
        write_checkbox(document_, "cal-save-history", rt.save_history);
        return true;
    }
    if (action == "cal-compare") {
        rt.page = cal::ui::Page::compare;
        return true;
    }
    if (action == "cal-history") {
        rt.load_history(lobby_data_dir());
        rt.page = cal::ui::Page::history;
        return true;
    }
    if (action == "cal-back") {
        if (rt.session_active) return true;
        if (rt.page == cal::ui::Page::dashboard) rt.page = cal::ui::Page::hub;
        else if (rt.page != cal::ui::Page::hub) rt.page = cal::ui::Page::dashboard;
        return true;
    }
    if (action == "cal-begin") {
        rt.offline_ok = read_checkbox(document_, "cal-offline", rt.offline_ok);
        rt.backup_ok = read_checkbox(document_, "cal-backup-ack", rt.backup_ok);
        rt.conflict_ok = read_checkbox(document_, "cal-conflict-ack", rt.conflict_ok);
        rt.capture_ok = read_checkbox(document_, "cal-capture", rt.capture_ok);
        rt.save_history = read_checkbox(document_, "cal-save-history", rt.save_history);
        if (!rt.offline_ok || !rt.backup_ok || !rt.conflict_ok || !rt.capture_ok) {
            rt.error_msg = "Confirm offline lab, backup, conflict check, and WASD capture consent before starting.";
            return true;
        }
        const auto rifle_val = read_control_value(document_, "cal-rifle", "vandal");
        rt.rifle = (rifle_val == "phantom") ? cal::Rifle::phantom : cal::Rifle::vandal;
        rt.baseline_ap_mm = parse_mm_clamped(read_control_value(document_, "cal-ap-mm", "0.4"), 0.4, 0.1, 4.0);
        rt.baseline_rt_on = read_checkbox(document_, "cal-rt-on", true);
        rt.baseline_rt_press_mm = parse_mm_clamped(read_control_value(document_, "cal-rt-press-mm", "0.2"), 0.2, 0.15, 2.35);
        rt.baseline_rt_release_mm = parse_mm_clamped(read_control_value(document_, "cal-rt-release-mm", "0.2"), 0.2, 0.15, 2.35);

        rt.compare_mode = false;
        rt.ab_swapped = false;
        rt.active_profiles[0] = rt.baseline_profile();
        rt.active_profiles[1] = rt.suggested_candidate_profile();
        rt.completed_blocks.clear();
        rt.paused = false;
        rt.session_active = true;
        rt.page = cal::ui::Page::gameplay;
        rt.begin_block(0);
        return true;
    }
    if (action == "cal-compare-begin") {
        rt.compare_a_ap_mm = parse_mm_clamped(read_control_value(document_, "cal-cmp-a-ap", "0.4"), 0.4, 0.1, 4.0);
        rt.compare_a_rt_mm = parse_mm_clamped(read_control_value(document_, "cal-cmp-a-rt", "0.2"), 0.2, 0.15, 2.35);
        rt.compare_b_ap_mm = parse_mm_clamped(read_control_value(document_, "cal-cmp-b-ap", "0.2"), 0.2, 0.1, 4.0);
        rt.compare_b_rt_mm = parse_mm_clamped(read_control_value(document_, "cal-cmp-b-rt", "0.15"), 0.15, 0.15, 2.35);
        cal::MovementProfile pa{mm_to_um(rt.compare_a_ap_mm), true, mm_to_um(rt.compare_a_rt_mm), mm_to_um(rt.compare_a_rt_mm), false};
        cal::MovementProfile pb{mm_to_um(rt.compare_b_ap_mm), true, mm_to_um(rt.compare_b_rt_mm), mm_to_um(rt.compare_b_rt_mm), false};
        if (cal::effective_profile(pa) == cal::effective_profile(pb)) {
            rt.error_msg = "Choose two distinct profiles for A/B comparison.";
            return true;
        }
        rt.compare_mode = true;
        rt.ab_swapped = (std::chrono::steady_clock::now().time_since_epoch().count() & 1) != 0;
        rt.active_profiles[0] = pa;
        rt.active_profiles[1] = pb;
        rt.completed_blocks.clear();
        rt.paused = false;
        rt.session_active = true;
        rt.page = cal::ui::Page::gameplay;
        rt.begin_block(0);
        return true;
    }
    if (action == "cal-confirm-manual") {
        if (rt.waiting_manual_confirm) {
            rt.waiting_manual_confirm = false;
            rt.cue_started_at = std::chrono::steady_clock::now();
        }
        return true;
    }
    if (action == "cal-pause") {
        rt.paused = !rt.paused;
        if (!rt.paused) rt.cue_started_at = std::chrono::steady_clock::now();
        return true;
    }
    if (action == "cal-cancel") {
        rt.session_active = false;
        rt.waiting_manual_confirm = false;
        rt.paused = false;
        rt.page = cal::ui::Page::dashboard;
        return true;
    }
    if (action == "cal-advanced") {
        rt.advanced_open = !rt.advanced_open;
        return true;
    }
    if (action == "cal-history-details") {
        const auto chosen = read_control_value(document_, "cal-history-choice");
        for (const auto& r : rt.history) {
            if (std::to_string(r.id) == chosen) {
                rt.selected_history_id = r.id;
                rt.history_detail = r.timestamp + " | " + r.device_name + " (" + r.backend + ") | Rifle: " +
                    r.rifle + " | " + r.summary + " | Mean: " + fmt_fixed(r.mean_reaction_ms, 1) +
                    " ms | Stddev: " + fmt_fixed(r.consistency_ms, 1) + " ms | Avg depth: " +
                    fmt_fixed(r.mean_peak_mm, 2) + " mm";
                return true;
            }
        }
        return true;
    }
    if (action == "cal-history-export") {
        const auto dest = lobby_data_dir() / "calibration_export.json";
        rt.save_history_file(lobby_data_dir());
        try {
            std::filesystem::copy_file(rt.history_path(lobby_data_dir()), dest,
                                       std::filesystem::copy_options::overwrite_existing);
            rt.export_preview = "Exported to " + dest.string();
        } catch (...) {
            rt.history_status = "Export failed.";
        }
        return true;
    }
    if (action == "cal-history-delete") {
        if (!read_checkbox(document_, "cal-delete-confirm", false)) {
            rt.history_status = "Check Confirm local deletion before deleting.";
            return true;
        }
        const auto chosen = read_control_value(document_, "cal-history-choice");
        std::erase_if(rt.history, [&](const SavedSessionRecord& r) { return std::to_string(r.id) == chosen; });
        rt.selected_history_id = rt.history.empty() ? 0 : rt.history.back().id;
        rt.save_history_file(lobby_data_dir());
        rt.history_status = "Deleted selected session.";
        return true;
    }
    if (action == "cal-history-clear") {
        if (!read_checkbox(document_, "cal-delete-confirm", false)) {
            rt.history_status = "Check Confirm local deletion before clearing.";
            return true;
        }
        rt.history.clear();
        rt.selected_history_id = 0;
        rt.save_history_file(lobby_data_dir());
        rt.history_status = "Cleared all local calibration sessions.";
        return true;
    }
    return false;
}

} // namespace aimval
