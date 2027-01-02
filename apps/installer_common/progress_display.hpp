#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>

namespace av::installer {

inline constexpr std::wstring_view prepare_message = L"Preparing game files";

struct PreparationProgress {
    int percent{-1};
    unsigned ready{};
    std::wstring stage{L"game files"};
    std::wstring file;
    bool working{};

    void read(std::string_view line) {
        constexpr std::string_view marker = "AIMVAL_PREPARE ";
        if (line.starts_with(marker)) {
            std::istringstream counts{std::string(line.substr(marker.size()))};
            unsigned done{}, total{};
            if (!(counts >> done >> total) || !total || done > total || total > 100) return;
            percent = static_cast<int>(100 * done / total);
            constexpr std::wstring_view stages[]{L"agents", L"audio", L"weapons", L"skins", L"sights", L"maps"};
            stage = L"game files";
            if (total == std::size(stages) && done < total) {
                stage = stages[done];
                stage += L"    Step " + std::to_wstring(done + 1) + L" of " + std::to_wstring(total);
            }
            file.clear();
            return;
        }
        // Live 0.1.4 only reports completed packs.
        const bool active = line.starts_with("AIMVAL_FILE ");
        if (!active && !line.starts_with("Cached ") && !line.starts_with("Imported ")) return;
        line.remove_prefix(line.find(' ') + 1);
        const auto end = line.find(".pack");
        if (end == 0 || end == line.npos) return;
        const auto id = line.substr(0, end);
        if (id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") != id.npos) return;
        working = active;
        if (!active) ++ready;
        file.assign(id.begin(), id.end());
        std::replace_if(file.begin(), file.end(), [](wchar_t c) { return c == '-' || c == '_'; }, L' ');
        if (file.size() > 28) file = file.substr(0, 25) + L"...";
    }

    std::wstring text(std::uint64_t seconds) const {
        auto label = L"Preparing " + stage + L"    " + std::to_wstring(seconds / 60) +
            (seconds % 60 < 10 ? L":0" : L":") + std::to_wstring(seconds % 60) + L" elapsed";
        label += L"\n" + std::to_wstring(ready) + (ready == 1 ? L" file ready" : L" files ready");
        if (!file.empty()) label += (working ? L"    Working on " : L"    Finished ") + file;
        return label;
    }
};

// Critically damped: a new target keeps the current position and speed, and it never overshoots.
struct Glide {
    double value{}, target{}, speed{};

    void set(double to) { *this = {to, to, 0}; }
    bool moving() const { return value != target; }

    // tolerance is the distance that counts as arrived.
    void step(double seconds, double response, double tolerance) {
        const double rate = 2 * 3.14159265358979 / response;
        const double away = value - target;
        const double push = (speed + rate * away) * seconds;
        const double decay = std::exp(-rate * seconds);
        value = target + (away + push) * decay;
        speed = (speed - rate * push) * decay;
        if (std::abs(value - target) < tolerance && std::abs(speed) < tolerance * rate) set(target);
    }
};

class ProgressDisplay {
public:
    int target() const { return target_; }

    int sample(std::uint64_t now) const {
        const auto elapsed = now > started_ ? std::min(now - started_, duration) : 0;
        return start_ + (target_ - start_) * static_cast<int>(elapsed) / static_cast<int>(duration);
    }

    void update(int percent, std::uint64_t now, bool animate) {
        const int target = std::clamp(percent, 0, 100) * 100;
        if (percent < 0 || (animate && target <= target_)) return;
        start_ = animate ? std::max(sample(now), 0) : std::max(target_, target);
        target_ = std::max(target_, target);
        started_ = now;
    }

    void finish() { start_ = target_; }

private:
    static constexpr std::uint64_t duration = 160;
    int start_{-1};
    int target_{-1};
    std::uint64_t started_{};
};

}
