#include "av/audio/bank.hpp"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <vector>

namespace {

namespace fs = std::filesystem;
const fs::path source_root = AV_TEST_SOURCE_ROOT;

constexpr auto registry = R"({
  "skins": [ {
    "family": "local-test", "weapon": "vandal", "media": "local-test-media",
    "audio": { "fire": "fire", "fireVariants": 3, "fireGain": 0.7, "killExtension": ".mp3",
               "killGain": 0.5 },
    "variants": [ { "id": "local-test-one", "label": "One", "chroma": "one" } ]
  } ]
})";

// Optional "actions" metadata: equip clips and reload rows with clip variants and millisecond
// offsets. A skin without it (the registry above) still loads.
constexpr auto action_registry = R"({
  "skins": [ {
    "family": "local-test", "weapon": "vandal", "media": "local-test-media",
    "audio": { "fire": "fire", "fireVariants": 2, "killExtension": ".mp3",
      "actions": {
        "equip": { "gain": 0.6, "clips": ["equip-a.wav", "equip-b.wav"] },
        "reload": [
          { "at": 0, "gain": 0.5, "clips": ["reload-a1.wav", "reload-a2.wav"] },
          { "at": 950, "gain": 0.7, "clips": ["reload-b1.wav"] },
          { "at": 2050, "gain": 0.8, "clips": ["reload-c1.wav"] }
        ]
      }
    },
    "variants": [ { "id": "local-test-one", "label": "One", "chroma": "one" } ]
  } ]
})";

constexpr std::array action_files{
    "equip-a.wav", "equip-b.wav", "reload-a1.wav", "reload-a2.wav", "reload-b1.wav",
    "reload-c1.wav"};

void touch(const fs::path& path)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << "x";
}

// A short 16 bit mono WAV so the mixer can decode and start the action clips in a sandbox.
void tone(const fs::path& path)
{
    constexpr unsigned rate = 48000, frames = 4800;
    std::vector<short> samples(frames);
    for (unsigned i = 0; i < frames; ++i) {
        samples[i] = static_cast<short>(std::sin(2 * 3.14159265 * 440 * i / rate) * 12000);
    }
    const auto data_size = static_cast<unsigned>(samples.size() * sizeof(short));
    std::ofstream out(path, std::ios::binary);
    const auto u32 = [&](unsigned value) { out.write(reinterpret_cast<const char*>(&value), 4); };
    const auto u16 = [&](unsigned short value) {
        out.write(reinterpret_cast<const char*>(&value), 2);
    };
    out.write("RIFF", 4);
    u32(36 + data_size);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(1);
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    out.write("data", 4);
    u32(data_size);
    out.write(reinterpret_cast<const char*>(samples.data()),
              static_cast<std::streamsize>(data_size));
}

struct Sandbox {
    fs::path root = source_root / "build" / "tmp" / "audio-local-skin-test";

    explicit Sandbox(const char* document = registry)
    {
        fs::remove_all(root);
        fs::create_directories(root / "data" / "skins");
        std::ofstream(root / "data" / "skins" / "registry.json") << document;
    }

    ~Sandbox()
    {
        std::error_code error;
        fs::remove_all(root, error);
    }

    void files(unsigned fires, unsigned kills) const
    {
        const auto media = media_dir();
        for (unsigned i = 1; i <= fires; ++i) {
            touch(media / ("fire" + std::to_string(i) + ".wav"));
        }
        for (unsigned i = 1; i <= kills; ++i) {
            touch(media / ("kill" + std::to_string(i) + ".mp3"));
        }
    }

    void actions(bool complete = true) const
    {
        unsigned index = 0;
        for (const auto* name : action_files) {
            if (!complete && ++index == std::size(action_files)) {
                continue;
            }
            tone(media_dir() / name);
        }
    }

    [[nodiscard]] fs::path media_dir() const
    {
        return root / "data" / "overrides" / "media" / "local-test-media";
    }
};

auto find_fixture_skin(const av::audio::Bank& bank)
{
    return std::ranges::find_if(bank.local_skins(), [](const auto& skin) {
        return skin.directory == "local-test-media";
    });
}

bool references(const av::audio::Bank& bank, const std::string& path)
{
    const auto all = bank.references();
    return std::ranges::find(all, path) != all.end();
}

float peak(const std::vector<float>& samples)
{
    float result = 0;
    for (float sample : samples) {
        result = std::max(result, std::abs(sample));
    }
    return result;
}

} // namespace

TEST_CASE("Bot movement falloff uses the exported Wwise boot profile")
{
    using av::audio::Cue;
    const av::audio::Bank bank(source_root);

    for (const Cue cue : {Cue::step, Cue::jump, Cue::land}) {
        const auto mid = bank.spatial_mix(cue, {}, {0, 0, -16}, false);
        CHECK(mid.gain == doctest::Approx(.20389273f));
        CHECK(mid.low_pass_hz > 0.f);
        const auto cutoff = bank.spatial_mix(cue, {}, {0, 3, -34}, false);
        CHECK(cutoff.gain == 0.f);
        CHECK(cutoff.pitch == 1.f);
    }
}

TEST_CASE("A registry skin with every declared file adds its sounds to the bank")
{
    const Sandbox sandbox;
    sandbox.files(3, 5);
    const av::audio::Bank bank(sandbox.root);
    const auto fixture = find_fixture_skin(bank);
    REQUIRE(fixture != bank.local_skins().end());
    const auto& skin = *fixture;
    CHECK(skin.id == "local-test-");
    CHECK(skin.directory == "local-test-media");
    CHECK(skin.variants == 3);
    CHECK(skin.fire_gain == doctest::Approx(0.7f));
    CHECK(skin.kill_gain == doctest::Approx(0.5f));
    CHECK(skin.equip.empty());
    CHECK(skin.reload.empty());
    CHECK(references(bank, "media/local-test-media/fire3.wav"));
    CHECK(references(bank, "media/local-test-media/kill5.mp3"));
}

TEST_CASE("A registry skin with a missing file is left out so shared installs still pass")
{
    const Sandbox sandbox;
    sandbox.files(3, 4);
    const av::audio::Bank bank(sandbox.root);
    CHECK(find_fixture_skin(bank) == bank.local_skins().end());
    CHECK_FALSE(references(bank, "media/local-test-media/fire1.wav"));
    for (const auto& reference : bank.references()) {
        CHECK(reference.find("local-test-media") == std::string::npos);
    }
}

TEST_CASE("Optional action metadata is parsed, resolved and referenced")
{
    const Sandbox sandbox(action_registry);
    sandbox.files(2, 5);
    sandbox.actions();
    const av::audio::Bank bank(sandbox.root);
    const auto fixture = find_fixture_skin(bank);
    REQUIRE(fixture != bank.local_skins().end());
    const auto& skin = *fixture;
    REQUIRE(skin.equip.size() == 2);
    CHECK(skin.equip.front().path == "media/local-test-media/equip-a.wav");
    CHECK(skin.equip.front().gain == doctest::Approx(0.6f));
    REQUIRE(skin.reload.size() == 3);
    constexpr unsigned offsets[]{0, 950, 2050};
    constexpr float gains[]{0.5f, 0.7f, 0.8f};
    for (unsigned i = 0; i < skin.reload.size(); ++i) {
        REQUIRE(!skin.reload[i].empty());
        CHECK(skin.reload[i].front().delay_ms == offsets[i]);
        CHECK(skin.reload[i].front().gain == doctest::Approx(gains[i]));
        for (const auto& clip : skin.reload[i]) {
            CHECK(clip.delay_ms == offsets[i]);
            CHECK(bank.resolve(clip.path));
            CHECK(references(bank, clip.path));
        }
    }
    for (const auto& clip : skin.equip) {
        CHECK(bank.resolve(clip.path));
        CHECK(references(bank, clip.path));
    }
}

TEST_CASE("A registry skin with a missing action file is left out")
{
    const Sandbox sandbox(action_registry);
    sandbox.files(2, 5);
    sandbox.actions(false);
    const av::audio::Bank bank(sandbox.root);
    CHECK(find_fixture_skin(bank) == bank.local_skins().end());
    for (const auto& reference : bank.references()) {
        CHECK(reference.find("local-test-media") == std::string::npos);
    }
}

TEST_CASE("A built-in fire pack can use its family's imported inspect and reload")
{
    const Sandbox sandbox(R"({"skins":[]})");
    const auto folder = sandbox.media_dir().parent_path() / "kuronami-vandal";
    fs::create_directories(folder);
    tone(folder / "inspect.wav");
    tone(folder / "reload.wav");
    std::ofstream(folder / "actions.json") << R"({"actions":{"inspect":1,"reload":1}})";
    av::audio::Bank bank(sandbox.root);
    av::audio::Mixer mixer;
    REQUIRE(bank.play(mixer, av::audio::Cue::inspect, "vandal", "kuronami-vandal-standard"));
    CHECK(bank.last_clip().path == "media/kuronami-vandal/inspect.wav");
    REQUIRE(bank.play(mixer, av::audio::Cue::reload, "vandal", "kuronami-vandal-purple"));
    CHECK(bank.last_clip().path == "media/kuronami-vandal/reload.wav");
}

TEST_CASE("Equip and reload cues dispatch to a registry skin's action metadata")
{
    const Sandbox sandbox(action_registry);
    sandbox.files(2, 5);
    sandbox.actions();
    tone(sandbox.media_dir() / "reload.wav");
    tone(sandbox.media_dir() / "inspect.wav");
    std::ofstream(sandbox.media_dir() / "actions.json") << R"({"actions":{"reload":1,"inspect":1}})";
    av::audio::Bank bank(sandbox.root);
    REQUIRE(find_fixture_skin(bank) != bank.local_skins().end());
    CHECK_FALSE(references(bank, "media/local-test-media/reload.wav"));
    av::audio::Mixer mixer;
    REQUIRE_FALSE(mixer.playback_device_open());
    REQUIRE(bank.play(mixer, av::audio::Cue::inspect, "vandal", "local-test-one"));
    CHECK(bank.last_clip().path == "media/local-test-media/inspect.wav");
    CHECK(references(bank, bank.last_clip().path));
    // Every cue fires from a real, decodable clip, so the bank reports the routing decision.
    CHECK(bank.play(mixer, av::audio::Cue::equip, "vandal", "local-test-one"));
    CHECK(bank.play(mixer, av::audio::Cue::reload, "vandal", "local-test-one"));

    // The default Vandal uses its own upstream action clips when they are available.
    CHECK(bank.play(mixer, av::audio::Cue::equip, "vandal") == bank.resolve("media/default-vandal/equip.wav").has_value());
    CHECK(bank.play(mixer, av::audio::Cue::reload, "vandal") == bank.resolve("media/default-vandal/reload.wav").has_value());
}

TEST_CASE("Weapon equip uses the Classic clip and skips unbound weapon sounds")
{
    const Sandbox sandbox;
    const auto overrides = sandbox.root / "data" / "overrides";
    const auto classic = overrides / "media" / "default-classic";
    fs::create_directories(classic);
    tone(classic / "equip.wav");
    const auto jett = overrides / "aim-audio" / "jett";
    fs::create_directories(jett);
    tone(jett / "equip-weapon.wav");
    fs::create_directories(sandbox.root / "data" / "audio");
    fs::copy_file(source_root / "data" / "audio" / "duel-cues.json",
                  sandbox.root / "data" / "audio" / "duel-cues.json");
    av::audio::Bank bank(sandbox.root);
    av::audio::Mixer mixer;
    using av::audio::Cue;
    CHECK(references(bank, "media/default-classic/equip.wav"));
    CHECK(bank.play(mixer, Cue::equip, "classic", {}, 1, {}, {}, false, true));
    CHECK(bank.last_clip().path == "media/default-classic/equip.wav");
    CHECK_FALSE(bank.play(mixer, Cue::equip, "frenzy", {}, 1, {}, {}, false, true));
}

TEST_CASE("The Prelude to Chaos sounds resolve and decode when the assets layer is present")
{
    av::audio::Bank bank(source_root);
    const auto skin = std::ranges::find_if(bank.local_skins(), [](const auto& item) {
        return item.id == "prelude-chaos-vandal-";
    });
    if (skin == bank.local_skins().end()) {
        std::cout << "Skipping Prelude to Chaos sounds: assets layer not present\n";
        return;
    }
    CHECK(skin->variants == 5);
    for (unsigned i = 1; i <= 5; ++i) {
        for (const auto& name : {"fire" + std::to_string(i) + ".wav",
                                 "kill" + std::to_string(i) + ".mp3"}) {
            const auto path = bank.resolve("media/prelude-chaos-vandal/" + name);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
    }
    // The equip clip and every reload row resolve and decode, and the row offsets follow the Vandal
    // reload (mag out, mag in, charging handle) inside the 2.5 s weapon reload.
    REQUIRE(skin->equip.size() == 3);
    for (const auto& clip : skin->equip) {
        const auto path = bank.resolve(clip.path);
        REQUIRE(path);
        CHECK(av::audio::decodes(*path));
    }
    REQUIRE(skin->reload.size() == 11);
    unsigned previous = 0;
    for (const auto& variants : skin->reload) {
        REQUIRE(!variants.empty());
        CHECK(variants.front().delay_ms >= previous);
        previous = variants.front().delay_ms;
        for (const auto& clip : variants) {
            CAPTURE(clip.path);
            CHECK(clip.delay_ms == variants.front().delay_ms);
            const auto path = bank.resolve(clip.path);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
    }
    CHECK(previous <= 2500);
    REQUIRE(skin->inspect.size() == 5);
    for (const auto& variants : skin->inspect) {
        REQUIRE_FALSE(variants.empty());
        for (const auto& clip : variants) {
            const auto path = bank.resolve(clip.path);
            REQUIRE(path);
            CHECK(av::audio::decodes(*path));
        }
    }

    av::audio::Mixer mixer;
    REQUIRE_FALSE(mixer.playback_device_open());
    const std::string id = "prelude-chaos-vandal-green";
    CHECK(bank.play(mixer, av::audio::Cue::equip, "vandal", id));
    std::vector<float> samples(av::audio::Mixer::channels * av::audio::Mixer::sample_rate * 2);
    REQUIRE(mixer.render(samples));
    CHECK(peak(samples) > 0);
    mixer.stop();
    CHECK(bank.play(mixer, av::audio::Cue::reload, "vandal", id));
    std::fill(samples.begin(), samples.end(), 0.f);
    REQUIRE(mixer.render(samples));
    const float reload_peak = peak(samples);
    CHECK(reload_peak > 0);
    CHECK(reload_peak < 0.55f);
    mixer.stop();
    CHECK(bank.play(mixer, av::audio::Cue::inspect, "vandal", id));
    CHECK(bank.play(mixer, av::audio::Cue::equip, "vandal") == bank.resolve("media/default-vandal/equip.wav").has_value());
    CHECK(bank.play(mixer, av::audio::Cue::reload, "vandal") == bank.resolve("media/default-vandal/reload.wav").has_value());
    // A skin id that does not belong to the family is not routed to the Prelude actions.
    CHECK(bank.play(mixer, av::audio::Cue::equip, "vandal", "primordium-vandal") ==
          bank.resolve("media/primordium-vandal/equip.wav").has_value());
}

TEST_CASE("An editor skin requires all five local kill clips")
{
    const Sandbox sandbox(R"({"skins":[{"family":"local-test","weapon":"vandal",
                                        "media":"local-test-media"}]})");
    sandbox.files(1, 5);
    {
        const av::audio::Bank bank(sandbox.root);
        const auto fixture = find_fixture_skin(bank);
        REQUIRE(fixture != bank.local_skins().end());
        CHECK(fixture->kill_extension == ".mp3");
        CHECK(fixture->kill_gain == doctest::Approx(.65f));
        CHECK(references(bank, "media/local-test-media/kill5.mp3"));
    }
    tone(sandbox.media_dir() / "kill2.mp3");
    tone(sandbox.media_dir() / "kill2-headshot.mp3");
    tone(sandbox.media_dir() / "kill3.mp3");
    {
        av::audio::Bank bank(sandbox.root);
        av::audio::Mixer mixer;
        const auto kill = [&](unsigned stage) {
            CHECK(bank.play(mixer, av::audio::Cue::kill, "vandal", "local-test-one", stage));
            return bank.last_clip().path;
        };
        CHECK(kill(2) == "media/local-test-media/kill2.mp3");
        CHECK(kill(2 + av::audio::Bank::headshot_kill) == "media/local-test-media/kill2-headshot.mp3");
        CHECK(kill(3 + av::audio::Bank::headshot_kill) == "media/local-test-media/kill3.mp3");
    }
    const auto legacy = sandbox.media_dir().parent_path() / "local-test";
    touch(legacy / "actions.json");
    tone(legacy / "equip.wav");
    {
        av::audio::Bank bank(sandbox.root);
        av::audio::Mixer mixer;
        CHECK(bank.play(mixer, av::audio::Cue::equip, "vandal", "local-test-one"));
        CHECK(bank.last_clip().path == "media/local-test/equip.wav");
    }
    fs::remove(sandbox.media_dir() / "kill5.mp3");
    std::ofstream(sandbox.media_dir() / "actions.json") << R"({"actions":{"fire1":1}})";
    const av::audio::Bank bank(sandbox.root);
    const auto fixture = find_fixture_skin(bank);
    REQUIRE(fixture != bank.local_skins().end());
    CHECK(fixture->kill_extension.empty());
    CHECK(references(bank, "media/local-test-media/fire1.wav"));
    CHECK_FALSE(references(bank, "media/local-test-media/kill1.mp3"));
}

TEST_CASE("Optional sixth kill audio plays through the mixer and falls back for older skins")
{
    using av::audio::Bank;
    using av::audio::Cue;
    const Sandbox sandbox;
    sandbox.files(3, 5);
    const auto media = sandbox.media_dir();
    tone(media / "kill1.mp3");
    tone(media / "kill5.mp3");

    const auto check_clip = [](Bank& bank, av::audio::Mixer& mixer, unsigned tier,
                               std::string_view expected) {
        mixer.stop();
        REQUIRE(bank.play(mixer, Cue::kill, "vandal", "local-test-one", tier));
        CHECK(bank.last_clip().path == expected);
        std::vector<float> samples(960);
        REQUIRE(mixer.render(samples));
        CHECK(peak(samples) > 0.f);
    };
    {
        Bank bank(sandbox.root);
        av::audio::Mixer mixer;
        CHECK_FALSE(references(bank, "media/local-test-media/kill6.mp3"));
        check_clip(bank, mixer, 6, "media/local-test-media/kill5.mp3");
    }

    tone(media / "kill6.mp3");
    {
        Bank bank(sandbox.root);
        av::audio::Mixer mixer;
        check_clip(bank, mixer, 6 + Bank::headshot_kill, "media/local-test-media/kill6.mp3");
    }

    tone(media / "kill6-headshot.mp3");
    Bank bank(sandbox.root);
    av::audio::Mixer mixer;
    CHECK(references(bank, "media/local-test-media/kill6.mp3"));
    CHECK(references(bank, "media/local-test-media/kill6-headshot.mp3"));
    bank.preload(mixer, "vandal", "local-test-one");
    check_clip(bank, mixer, 5, "media/local-test-media/kill5.mp3");
    check_clip(bank, mixer, 6, "media/local-test-media/kill6.mp3");
    check_clip(bank, mixer, 7, "media/local-test-media/kill6.mp3");
    check_clip(bank, mixer, 7 + Bank::headshot_kill, "media/local-test-media/kill6-headshot.mp3");
    check_clip(bank, mixer, 1, "media/local-test-media/kill1.mp3");
}

TEST_CASE("Editor skins count consecutive fire takes up to five and cycle them")
{
    const Sandbox sandbox(R"({"skins":[{"family":"local-test","weapon":"vandal",
                                        "media":"local-test-media"}]})");
    fs::create_directories(sandbox.media_dir());
    for (unsigned i = 1; i <= 6; ++i) {
        tone(sandbox.media_dir() / ("fire" + std::to_string(i) + ".wav"));
    }
    std::ofstream(sandbox.media_dir() / "actions.json") << R"({"actions":{"fire1":1}})";
    av::audio::Bank bank(sandbox.root);
    const auto fixture = find_fixture_skin(bank);
    REQUIRE(fixture != bank.local_skins().end());
    CHECK(fixture->fire == "fire");
    CHECK(fixture->variants == 5);
    CHECK(references(bank, "media/local-test-media/fire5.wav"));
    CHECK_FALSE(references(bank, "media/local-test-media/fire6.wav"));
    av::audio::Mixer mixer;
    std::vector<std::string> played;
    for (unsigned i = 0; i < 6; ++i) {
        REQUIRE(bank.play(mixer, av::audio::Cue::fire, "vandal", "local-test-one"));
        played.push_back(bank.last_clip().path);
    }
    CHECK(played[0] == "media/local-test-media/fire1.wav");
    CHECK(played[1] == "media/local-test-media/fire2.wav");
    CHECK(played[4] == "media/local-test-media/fire5.wav");
    CHECK(played[5] == "media/local-test-media/fire1.wav");
}

TEST_CASE("Imported local skin wins over hardcoded table entry with the same id")
{
    const Sandbox sandbox(R"({"skins":[{"family":"mystbloom-phantom","weapon":"phantom",
                                        "media":"mystbloom-phantom-local"}]})");
    const auto media = sandbox.root / "data" / "overrides" / "media" / "mystbloom-phantom-local";
    fs::create_directories(media);
    tone(media / "fire1.wav");
    tone(media / "fire2.wav");
    std::ofstream(media / "actions.json") << R"({"actions":{"fire1":1}})";
    av::audio::Bank bank(sandbox.root);
    av::audio::Mixer mixer;
    REQUIRE(bank.play(mixer, av::audio::Cue::fire, "phantom", "mystbloom-phantom-standard"));
    CHECK(bank.last_clip().path == "media/mystbloom-phantom-local/fire1.wav");
    REQUIRE(bank.play(mixer, av::audio::Cue::fire, "phantom", "mystbloom-phantom-standard"));
    CHECK(bank.last_clip().path == "media/mystbloom-phantom-local/fire2.wav");
}

TEST_CASE("An imported skin's own fire level sets how loud it plays")
{
    const auto gain = [](const char* actions) {
        const Sandbox sandbox(R"({"skins":[{"family":"local-test","weapon":"vandal",
                                            "media":"local-test-media"}]})");
        fs::create_directories(sandbox.media_dir());
        tone(sandbox.media_dir() / "fire1.wav");
        std::ofstream(sandbox.media_dir() / "actions.json") << actions;
        av::audio::Bank bank(sandbox.root);
        av::audio::Mixer mixer;
        REQUIRE(bank.play(mixer, av::audio::Cue::fire, "vandal", "local-test-one"));
        return bank.last_clip().gain;
    };
    const float plain = gain(R"({"actions":{"fire1":1}})");
    CHECK(gain(R"({"actions":{"fire1":1},"fireDb":-6})") / plain == doctest::Approx(std::pow(10.f, -6.f / 20)).epsilon(.001));
}
