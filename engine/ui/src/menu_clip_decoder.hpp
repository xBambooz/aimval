#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <vector>

namespace av {

struct MenuClipFrame {
    int width{};
    int height{};
    std::vector<unsigned char> bgrx;
};

void play_menu_clip(const std::filesystem::path& path, std::stop_token stop,
    std::chrono::milliseconds offset, const std::function<void(MenuClipFrame)>& present);

}
