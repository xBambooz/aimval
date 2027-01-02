#include "av/platform/system_font.hpp"

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace av {
namespace {

struct Substitute {
    std::string_view file;
    std::vector<const char*> families; // In order. Only an installed one counts.
    const char* language{};            // Otherwise any font that covers this language.
    int weight = FC_WEIGHT_REGULAR;
};

const std::vector<Substitute>& substitutes()
{
    static const std::vector<Substitute> list{
        {"bahnschrift.ttf", {"Bahnschrift", "DIN Next", "D-DIN", "Barlow", "Roboto"}, "en", FC_WEIGHT_REGULAR},
        {"arialbd.ttf", {"Arial", "Liberation Sans", "Arimo"}, "en", FC_WEIGHT_BOLD},
        {"segoeui.ttf", {"Segoe UI", "Selawik", "Noto Sans"}, "en", FC_WEIGHT_REGULAR},
        {"segoeuib.ttf", {"Segoe UI", "Selawik", "Noto Sans"}, "en", FC_WEIGHT_BOLD},
        {"malgun.ttf", {"Malgun Gothic", "Noto Sans CJK KR"}, "ko", FC_WEIGHT_REGULAR},
        {"YuGothR.ttc", {"Yu Gothic", "Noto Sans CJK JP"}, "ja", FC_WEIGHT_REGULAR},
        {"YuGothM.ttc", {"Yu Gothic", "Noto Sans CJK JP"}, "ja", FC_WEIGHT_MEDIUM},
        {"msyh.ttc", {"Microsoft YaHei", "Noto Sans CJK SC"}, "zh-cn", FC_WEIGHT_REGULAR},
        // Outline emoji only. The atlas cannot use color bitmaps.
        {"seguiemj.ttf", {"Noto Emoji", "Symbola"}, nullptr, FC_WEIGHT_REGULAR},
    };
    return list;
}

using Pattern = std::unique_ptr<FcPattern, decltype(&FcPatternDestroy)>;

std::filesystem::path find(const char* family, const char* language, int weight)
{
    const Pattern pattern(FcPatternCreate(), FcPatternDestroy);
    if (family) FcPatternAddString(pattern.get(), FC_FAMILY, reinterpret_cast<const FcChar8*>(family));
    if (language) {
        FcLangSet* languages = FcLangSetCreate();
        FcLangSetAdd(languages, reinterpret_cast<const FcChar8*>(language));
        FcPatternAddLangSet(pattern.get(), FC_LANG, languages);
        FcLangSetDestroy(languages);
    }
    FcPatternAddInteger(pattern.get(), FC_WEIGHT, weight);
    FcPatternAddInteger(pattern.get(), FC_SLANT, FC_SLANT_ROMAN);
    FcPatternAddBool(pattern.get(), FC_SCALABLE, FcTrue);
    FcConfigSubstitute(nullptr, pattern.get(), FcMatchPattern);
    FcDefaultSubstitute(pattern.get());
    FcResult result{};
    const Pattern match(FcFontMatch(nullptr, pattern.get(), &result), FcPatternDestroy);
    if (!match) return {};
    if (family) {
        bool same = false;
        FcChar8* name = nullptr;
        for (int i = 0; FcPatternGetString(match.get(), FC_FAMILY, i, &name) == FcResultMatch; ++i)
            same |= FcStrCmpIgnoreCase(name, reinterpret_cast<const FcChar8*>(family)) == 0;
        if (!same) return {};
    }
    FcChar8* file = nullptr;
    if (FcPatternGetString(match.get(), FC_FILE, 0, &file) != FcResultMatch) return {};
    return reinterpret_cast<const char*>(file);
}

}

std::filesystem::path system_font(std::string_view file)
{
    const auto& list = substitutes();
    const auto found = std::ranges::find(list, file, &Substitute::file);
    if (found == list.end()) return {};
    for (const auto* family : found->families) {
        if (auto path = find(family, nullptr, found->weight); !path.empty()) return path;
    }
    return found->language ? find(nullptr, found->language, found->weight) : std::filesystem::path{};
}

}
