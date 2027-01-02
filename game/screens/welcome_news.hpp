#pragma once

#include "av/core/json.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aimval {

struct WelcomeNews {
    std::string version;
    std::vector<std::string> items;
    std::vector<std::string> images;
};

inline WelcomeNews load_welcome_news(const std::filesystem::path& path)
{
    try {
        const auto doc = av::read_json(path);
        auto items = doc.at("items").get<std::vector<std::string>>();
        if (items.size() != 5) return {};
        for (const auto& item : items) {
            if (item.empty()) return {};
        }
        return {doc.at("version").get<std::string>(), std::move(items),
                doc.value("images", std::vector<std::string>{})};
    } catch (const std::exception&) {
        return {};
    }
}

enum class WelcomeDisplay { none, news, guide };

inline WelcomeDisplay welcome_display(bool startup, bool new_player, std::string_view running,
                                      std::string_view seen, const WelcomeNews& news)
{
    if (!startup || new_player) return WelcomeDisplay::guide;
    if (!running.empty() && running == news.version && running != seen) return WelcomeDisplay::news;
    return WelcomeDisplay::none;
}

} // namespace aimval
