#pragma once

#include <algorithm>
#include <cmath>

namespace aimval {

void register_collection_preview_element();

struct CollectionPreviewExtent { int width, height; };

inline CollectionPreviewExtent collection_preview_extent(int width, int height, int samples)
{
    const auto budget = (samples == 1 ? 4.0 : 8.0) * 1024 * 1024;
    const auto scale = std::min({double(samples), 4096.0 / std::max(width, height),
                                 std::sqrt(budget / (double(width) * height))});
    return {std::max(1, int(width * scale)), std::max(1, int(height * scale))};
}

struct CollectionPreviewMotion {
    float default_fov{70}, min_fov{25}, max_fov{75};
    float yaw{}, roll{}, pan{}, fov{default_fov};
    float wanted_yaw{}, wanted_roll{}, wanted_pan{}, wanted_fov{default_fov};
    float start_x{}, start_y{}, last_x{};
    int button{-1};

    void reset()
    {
        release();
        yaw = roll = pan = wanted_pan = 0;
        fov = wanted_fov = default_fov;
    }

    void press(int pressed, float x, float y)
    {
        button = pressed;
        start_x = last_x = x;
        start_y = y;
    }

    void release()
    {
        button = -1;
        wanted_yaw = wanted_roll = 0;
    }

    void move(float x, float y, float width, float height)
    {
        if (width <= 0 || height <= 0) return;
        if (button == 0) {
            wanted_yaw = std::clamp(-240 * (x - start_x) / width, -80.f, 80.f);
            wanted_roll = std::clamp(-240 * (y - start_y) / height, -80.f, 80.f);
        } else if (button == 1) {
            wanted_pan += (x - last_x) / width;
            clamp_pan();
        }
        last_x = x;
    }

    void zoom(float notches)
    {
        wanted_fov = std::clamp(wanted_fov - 5 * notches, min_fov, max_fov);
        clamp_pan();
    }

    void tick(float seconds)
    {
        const float rotation = std::clamp(seconds * 4, 0.f, 1.f);
        const float camera = std::clamp(seconds * 3, 0.f, 1.f);
        yaw = std::lerp(yaw, wanted_yaw, rotation);
        roll = std::lerp(roll, wanted_roll, rotation);
        pan = std::lerp(pan, wanted_pan, camera);
        fov = std::lerp(fov, wanted_fov, camera);
    }

private:
    void clamp_pan()
    {
        const float limit = (max_fov - wanted_fov) / (max_fov - min_fov);
        wanted_pan = std::clamp(wanted_pan, -limit, limit);
    }
};

}
