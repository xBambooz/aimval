#include "match_chat_emoji.hpp"

#include <imgui.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <vector>

namespace aimval {

ChatEmojiGlyphs build_chat_emoji_atlas(ImFontAtlas& atlas, ImFont& font, float size,
                                      const std::filesystem::path& emoji_font, ImFont* name_font)
{
    std::ifstream file(emoji_font, std::ios::binary);
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), {}};
    stbtt_fontinfo face{};
    if (bytes.empty() || !stbtt_InitFont(&face, bytes.data(), 0)) return {};

    struct Bitmap {
        std::array<int, 2> rects{-1, -1};
        std::vector<unsigned char> pixels;
    };
    std::array<Bitmap, chat_emoji_codepoints.size()> bitmaps;
    ChatEmojiGlyphs glyphs;
    const float scale = stbtt_ScaleForPixelHeight(&face, size * 0.9f);
    for (std::size_t i = 0; i < bitmaps.size(); ++i) {
        const int glyph = stbtt_FindGlyphIndex(&face, chat_emoji_codepoints[i]);
        if (!glyph) continue;
        int x0, y0, x1, y1;
        stbtt_GetGlyphBitmapBox(&face, glyph, scale, scale, &x0, &y0, &x1, &y1);
        const int width = x1 - x0, height = y1 - y0;
        if (width <= 0 || height <= 0) continue;
        auto& bitmap = bitmaps[i];
        bitmap.pixels.resize(static_cast<std::size_t>(width) * height);
        stbtt_MakeGlyphBitmap(&face, bitmap.pixels.data(), width, height, width, scale, scale, glyph);
        if (std::ranges::none_of(bitmap.pixels, [](auto alpha) { return alpha != 0; })) continue;
        const auto add_glyph = [&](ImFont& target) {
            return atlas.AddCustomRectFontGlyph(&target, static_cast<ImWchar>(chat_emoji_slot + i),
                width, height, width + 2.f, {1.f, (size - height) * 0.5f});
        };
        bitmap.rects[0] = add_glyph(font);
        if (name_font) bitmap.rects[1] = add_glyph(*name_font);
        glyphs.set(i);
    }
    if (glyphs.none() || !atlas.Build()) return {};

    // Populate the alpha atlas before the DX11 backend requests its RGBA texture.
    unsigned char* pixels{};
    int stride{}, height{};
    atlas.GetTexDataAsAlpha8(&pixels, &stride, &height);
    for (const auto& bitmap : bitmaps) {
        for (const auto slot : bitmap.rects) {
            if (slot < 0) continue;
            const auto& rect = *atlas.GetCustomRectByIndex(slot);
            for (int y = 0; y < rect.Height; ++y)
                std::copy_n(bitmap.pixels.data() + y * rect.Width, rect.Width,
                            pixels + (rect.Y + y) * stride + rect.X);
        }
    }
    return glyphs;
}

} // namespace aimval
