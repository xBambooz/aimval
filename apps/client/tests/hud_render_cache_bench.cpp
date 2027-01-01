// Portable CPU acceptance/operation-count microbench; no D3D/GPU time claim.
#include "../hud_render_cache.hpp"
#include <cassert>
#include <chrono>
#include <iostream>

using namespace aimval;

int main()
{
    // Baseline and optimized NDC/UV transforms must remain bit-exact.
    for (const auto angle : {0.f, -0.f, .25f, -1.3f}) {
        const std::array<float,4> rect{10,20,30,40}, tint{.1f,.2f,.3f,.4f};
        const float w = 1920.f, h = 1080.f;
        HudSpriteInstance baseline{};
        baseline.rect = {(rect[0] + rect[2] * .5f) / w * 2.f - 1.f,
                         1.f - (rect[1] + rect[3] * .5f) / h * 2.f, rect[2]/w,rect[3]/h};
        baseline.tint = tint;
        baseline.xform = {std::cos(angle), std::sin(angle), -1.f, 1.f};
        const auto actual = hud_sprite_instance(rect, 1920, 1080, tint, angle, true, true);
        assert(std::memcmp(&actual, &baseline, sizeof(actual)) == 0);
    }

    constexpr std::size_t frames = 100'000;
    constexpr std::size_t sprite_count = 48;
    HudSpriteBatch<int> batch;
    batch.reserve(128);
    std::size_t uploads = 0, draws = 0, reuses = 0;
    HudWorkStats stats;
    std::array<HudLabelCache<int>,7> labels;
    std::array<HudLabelCache<std::string>,4> keys;
    const auto format = [](int n) { return std::to_string(n); };
    const auto measure = [](const std::string& text) { return std::array{float(text.size()*10),18.f}; };
    int font{};
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t frame = 0; frame < frames; ++frame) {
        batch.begin();
        for (std::size_t i = 0; i < sprite_count; ++i) {
            // One mutable instance changes every fourth frame. All others are fixed
            // and textures are contiguous runs of four, not globally reordered.
            const float offset = i == 0 ? float((frame / 4) % 100) : 0.f;
            batch.append(int(i / 4 + 1), hud_sprite_instance({10.f + float(i) + offset,20,30,40},
                1920,1080,{1,1,1,1}));
        }
        assert(batch.runs().size() == 12);
        draws += batch.runs().size();
        if (batch.upload_matches()) ++reuses;
        else { ++uploads; batch.remember_upload(); }
        // Timer and ammo change on their respective synthetic schedules; score,
        // reserve, HP and armor are stable. Armor intentionally measures twice.
        const std::array<int,7> values{int(frame/500),0,1,100,50,30-int((frame/15)%30),60};
        for (std::size_t i=0;i<labels.size();++i) {
            const auto& text = labels[i].get(values[i],&font,18,format,measure,&stats);
            assert(text.text == format(values[i]));
        }
        (void)labels[4].get(values[4],&font,18,format,measure,&stats);
        const std::array<std::string_view,4> inputs{"C","Q","E","X"};
        for(std::size_t i=0;i<keys.size();++i)
            assert(keys[i].get(inputs[i],&font,10,[](std::string_view v){return std::string(v);},measure,&stats).text==inputs[i]);
    }
    const auto end = std::chrono::steady_clock::now();
    assert(uploads == frames / 4);
    assert(reuses == frames - uploads);
    assert(draws == frames * 12);
    assert(stats.label_formats < 8'000 && stats.label_measures == stats.label_formats);
    assert(stats.label_hits + stats.label_measures == frames * 12);

    // Never merge across an intervening resource or treat new geometry as reusable.
    batch.begin();
    auto x = hud_sprite_instance({1,2,3,4},1920,1080,{1,1,1,1});
    batch.append(1,x);batch.append(2,x);batch.append(1,x);batch.append(0,x);
    assert(batch.instances().size()==3 && batch.runs().size()==3 && !batch.upload_matches());
    batch.remember_upload();
    assert(batch.upload_matches());
    batch.invalidate_upload();
    assert(!batch.upload_matches());

    HudExactUploadCache<HudSpriteInstance> exact;
    exact.remember(x);assert(exact.matches(x));
    x.xform[1]=-0.f;assert(!exact.matches(x));
    HudLabelCache<int> label;
    int alternate_font{};
    const auto initial = stats.label_measures;
    assert(label.get(5,&font,18,format,measure,&stats).text=="5");
    assert(label.get(6,&font,18,format,measure,&stats).text=="6");
    (void)label.get(6,&alternate_font,18,format,measure,&stats);
    (void)label.get(6,&alternate_font,24,format,measure,&stats);
    assert(stats.label_measures==initial+4);

    std::cout << "frames=" << frames << " legacy_sprite_uploads=" << frames*sprite_count
              << " planned_uploads=" << uploads << " exact_upload_reuses=" << reuses
              << " legacy_draws=" << frames*sprite_count << " planned_draws=" << draws
              << " legacy_label_measures=" << frames*12 << " cached_label_measures=" << initial
              << " CPU_harness_ms=" << std::chrono::duration<double,std::milli>(end-start).count() << "\n";
}
