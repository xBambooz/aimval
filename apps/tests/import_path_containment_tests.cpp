#include <doctest/doctest.h>

#include "av/core/file_layers.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
namespace fs = std::filesystem;

struct Fixture {
    fs::path path;
    Fixture()
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned i = 0; i < 64; ++i) {
            const auto candidate = fs::temp_directory_path() /
                ("aimval-path-test-" + std::to_string(nonce) + "-" + std::to_string(i));
            if (fs::create_directory(candidate)) { path = candidate; return; }
        }
        throw std::runtime_error("Cannot create isolated path fixture");
    }
    ~Fixture() { std::error_code ignored; fs::remove_all(path, ignored); }
};

void write(const fs::path& file, std::string_view bytes)
{
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out << bytes;
    if (!out) throw std::runtime_error("Cannot write fixture");
}

std::string read(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
}

TEST_CASE("Managed asset paths reject Windows aliases on every OS")
{
    using av::valid_asset_relative_path;
    CHECK(valid_asset_relative_path("media/default-outlaw/ads_in.wav"));
    CHECK(valid_asset_relative_path("data/skin file.vfx.json"));
    CHECK(valid_asset_relative_path(fs::path(u8"media/caf\u00e9.wav")));
    for (const auto* name : {"", ".", "..", "../media/a.wav", "/media/a.wav",
                            "media/a/../b.wav", "media/a.wav:stream", "media/CON.wav",
                            "media/prn", "media/AuX.txt", "media/nul.json", "media/com9.wav",
                            "media/LPT1.bin", "media/con .txt", "media/CONIN$",
                            "media/com1/clip.wav", "media/clip.wav.", "media/clip.wav ",
                            "media/a?.wav", "C:/media/a.wav", "media/sub//../a.wav"})
        CHECK_FALSE(valid_asset_relative_path(name));
    CHECK_FALSE(valid_asset_relative_path(fs::path(u8"media/COM\u00b9.wav")));
    auto truncated = std::string("media/good.wav");
    truncated.push_back('\0');
    truncated += "ignored";
    CHECK_FALSE(valid_asset_relative_path(fs::path(truncated)));
}

TEST_CASE("File layers reject escaping links while preserving declared root aliases")
{
    Fixture f;
    const auto root = f.path / "content", outside = f.path / "content-other",
               fallback = f.path / "fallback", alias = f.path / "explicit-root-link";
    write(root / "media/good.wav", "inside");
    write(outside / "secret.wav", "outside");
    write(fallback / "media/leaf.wav", "fallback");
    std::error_code error;
    fs::create_symlink(outside / "secret.wav", root / "media/leaf.wav", error);
    if (error) { WARN_MESSAGE(false, "File symlink fixture unavailable: ", error.message()); return; }
    fs::create_directory_symlink(outside, root / "folder", error);
    if (error) { WARN_MESSAGE(false, "Directory symlink fixture unavailable: ", error.message()); return; }
    fs::create_symlink(root / "media/good.wav", root / "media/internal.wav", error);
    REQUIRE_FALSE(error);
    fs::create_directory_symlink(root, alias, error);
    REQUIRE_FALSE(error);

    const av::FileLayers layers({root, fallback});
    CHECK(layers.resolve("media/leaf.wav") == fs::canonical(fallback / "media/leaf.wav"));
    CHECK_FALSE(layers.resolve("folder/secret.wav"));
    CHECK(layers.resolve("media/internal.wav") == fs::canonical(root / "media/good.wav"));
    CHECK(layers.resolve("media/../media/good.wav") == fs::canonical(root / "media/good.wav"));
    CHECK_FALSE(layers.resolve("../content-other/secret.wav"));
    const av::FileLayers explicitly_linked({alias});
    CHECK(explicitly_linked.resolve("media/good.wav") == fs::canonical(root / "media/good.wav"));
    const av::FileLayers explicitly_declared({root, outside});
    CHECK(explicitly_declared.resolve("folder/secret.wav") == fs::canonical(outside / "secret.wav"));
    // An alias is pinned to its authorized target when a layer is built.
    fs::remove(alias);
    fs::create_directory_symlink(outside, alias, error);
    REQUIRE_FALSE(error);
    CHECK(explicitly_linked.resolve("media/good.wav") == fs::canonical(root / "media/good.wav"));
}

TEST_CASE("Managed output rejects escaping and dangling links but allows an explicit root")
{
    Fixture f;
    const auto root = f.path / "content", outside = f.path / "content-other",
               alias = f.path / "explicit-pack-root";
    write(root / "audio/old.wav", "inside");
    write(outside / "untouched.wav", "outside");
    CHECK(av::managed_asset_destination(root, "audio/new.wav") ==
          fs::canonical(root) / "audio/new.wav");
    CHECK(av::managed_asset_destination(f.path / "fresh-root", "maps/new.pack") ==
          fs::canonical(f.path) / "fresh-root/maps/new.pack");
    CHECK_FALSE(av::managed_asset_destination(root, "audio/a.wav:stream"));
    CHECK_FALSE(av::managed_asset_destination(root, "audio/old.wav/child"));

    std::error_code error;
    fs::create_directory_symlink(outside, root / "escape", error);
    if (error) { WARN_MESSAGE(false, "Directory symlink fixture unavailable: ", error.message()); return; }
    fs::create_symlink(outside / "untouched.wav", root / "leaf.wav", error);
    REQUIRE_FALSE(error);
    fs::create_directory_symlink(outside / "missing", root / "dangling", error);
    REQUIRE_FALSE(error);
    fs::create_symlink(outside / "missing.wav", root / "missing.wav", error);
    REQUIRE_FALSE(error);
    fs::create_symlink(root / "audio/old.wav", root / "alias.wav", error);
    REQUIRE_FALSE(error);
    fs::create_directory_symlink(root / "audio", root / "inside", error);
    REQUIRE_FALSE(error);
    fs::create_directory_symlink(root, alias, error);
    REQUIRE_FALSE(error);
    for (const auto* file : {"escape/untouched.wav", "leaf.wav", "dangling/new.wav",
                            "missing.wav"})
        CHECK_FALSE(av::managed_asset_destination(root, file));
    CHECK(av::managed_asset_destination(root, "alias.wav") == fs::canonical(root) / "alias.wav");
    av::write_managed_asset_file(root, "alias.wav", [&](const auto& file) { write(file, "replacement"); });
    CHECK_FALSE(fs::is_symlink(root / "alias.wav"));
    CHECK(read(root / "alias.wav") == "replacement");
    CHECK(read(root / "audio/old.wav") == "inside");
    CHECK(av::managed_asset_destination(root, "inside/new.wav") ==
          fs::canonical(root) / "audio/new.wav");
    CHECK(av::managed_asset_destination(alias, "audio/new.wav") ==
          fs::canonical(root) / "audio/new.wav");
    CHECK_THROWS(av::write_managed_asset_file(root, "escape/untouched.wav",
        [&](const auto& file) { write(file, "must not write"); }));
    CHECK(read(outside / "untouched.wav") == "outside");
}

TEST_CASE("Managed asset publication replaces a name without truncating hard links")
{
    Fixture f;
    const auto root = f.path / "content", outside = f.path / "outside.wav";
    write(root / "report.json", "old report");
    CHECK_THROWS(av::write_managed_asset_file(root, "report.json", [&](const auto& staging) {
        write(staging, "partial");
        throw std::runtime_error("simulated failure");
    }));
    CHECK(read(root / "report.json") == "old report");
    av::write_managed_asset_file(root, "report.json", [&](const auto& staging) {
        write(staging, "new report");
    });
    CHECK(read(root / "report.json") == "new report");
    av::write_managed_asset_file(root, "new/sub/file.wav", [&](const auto& staging) {
        write(staging, "new tree");
    });
    CHECK(read(root / "new/sub/file.wav") == "new tree");

    write(outside, "outside");
    std::error_code error;
    fs::create_hard_link(outside, root / "clip.wav", error);
    if (error) { WARN_MESSAGE(false, "Hard link fixture unavailable: ", error.message()); return; }
    REQUIRE(read(root / "clip.wav") == "outside");
    av::write_managed_asset_file(root, "clip.wav", [&](const auto& staging) {
        write(staging, "new clip");
        CHECK(staging != root / "clip.wav");
    });
    CHECK(read(root / "clip.wav") == "new clip");
    CHECK(read(outside) == "outside");
    CHECK(fs::hard_link_count(outside) == 1);
}

TEST_CASE("New managed files are created exclusively and leave nothing behind on failure")
{
    Fixture f;
    const auto root = f.path / "content", outside = f.path / "outside", source = f.path / "source.wav";
    write(source, "new clip");
    CHECK(av::copy_new_managed_asset_file(root, "audio/new/clip.wav", source));
    CHECK(read(root / "audio/new/clip.wav") == "new clip");

    write(root / "taken.wav", "kept");
    CHECK_FALSE(av::copy_new_managed_asset_file(root, "taken.wav", source));
    CHECK(read(root / "taken.wav") == "kept");
    CHECK_THROWS(av::copy_new_managed_asset_file(root, "../escape.wav", source));
    CHECK_THROWS(av::copy_new_managed_asset_file(root, "missing.wav", f.path / "no-source.wav"));
    CHECK_FALSE(fs::exists(root / "missing.wav"));

    // Many writers racing for one name: exactly one creates it.
    std::atomic<int> created{};
    {
        std::vector<std::jthread> writers;
        for (int i = 0; i < 8; ++i)
            writers.emplace_back([&] { created += av::copy_new_managed_asset_file(root, "race.wav", source); });
    }
    CHECK(created == 1);
    CHECK(read(root / "race.wav") == "new clip");
#ifdef _WIN32
    // A locked range near the end makes the copy fail after it has started writing.
    const auto large = f.path / "large.wav";
    write(large, std::string(8u << 20, 'x'));
    const auto handle = CreateFileW(large.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    REQUIRE(LockFile(handle, 7u << 20, 0, 4096, 0));
    CHECK_THROWS(av::copy_new_managed_asset_file(root, "large.wav", large));
    CHECK_FALSE(fs::exists(root / "large.wav"));
    CloseHandle(handle);
#endif

    std::error_code error;
    write(outside / "untouched.wav", "outside");
    fs::create_directory_symlink(outside, root / "escape", error);
    if (error) { WARN_MESSAGE(false, "Directory symlink fixture unavailable: ", error.message()); return; }
    fs::create_symlink(outside / "absent.wav", root / "dangling.wav", error);
    REQUIRE_FALSE(error);
    CHECK_THROWS(av::copy_new_managed_asset_file(root, "escape/new.wav", source));
    CHECK_THROWS(av::copy_new_managed_asset_file(root, "dangling.wav", source));
    CHECK_FALSE(fs::exists(outside / "new.wav"));
    CHECK_FALSE(fs::exists(outside / "absent.wav"));
}

#if defined(__unix__) || defined(__APPLE__)
TEST_CASE("POSIX interrupted fresh managed copy never publishes partial bytes")
{
    Fixture f;
    const auto root = f.path / "content", large = f.path / "large.wav";
    write(large, std::string(4096, 'x'));
    write(root / "kept.wav", "kept");
    const auto child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        struct rlimit limit{};
        if (::getrlimit(RLIMIT_FSIZE, &limit) != 0 || limit.rlim_max < 512 ||
            std::signal(SIGXFSZ, SIG_IGN) == SIG_ERR) ::_exit(2);
        limit.rlim_cur = 512;
        if (::setrlimit(RLIMIT_FSIZE, &limit) != 0) ::_exit(2);
        try {
            if (av::copy_new_managed_asset_file(root, "kept.wav", large)) ::_exit(3);
            (void)av::copy_new_managed_asset_file(root, "partial.wav", large);
            ::_exit(4);
        } catch (const fs::filesystem_error&) { ::_exit(0); }
          catch (...) { ::_exit(5); }
    }
    int status = 0;
    REQUIRE(::waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == 0);
    CHECK_FALSE(fs::exists(root / "partial.wav"));
    CHECK(read(root / "kept.wav") == "kept");
    CHECK(read(large) == std::string(4096, 'x'));
    for (const auto& entry : fs::directory_iterator(root))
        CHECK_FALSE(entry.path().filename().string().starts_with(".aimval-write-"));
}
#endif

TEST_CASE("Competing managed fresh copies publish exactly one complete source")
{
    Fixture f;
    const auto root = f.path / "content";
    fs::create_directories(root);
    std::vector<fs::path> sources;
    std::vector<std::string> bytes;
    for (int i = 0; i < 8; ++i) {
        sources.push_back(f.path / ("source-" + std::to_string(i) + ".wav"));
        bytes.emplace_back(4096 + i, static_cast<char>('a' + i));
        write(sources.back(), bytes.back());
    }
    std::atomic<bool> start{false};
    std::atomic<int> winner{-1}, created{0}, failed{0};
    {
        std::vector<std::jthread> jobs;
        for (int i = 0; i < 8; ++i) jobs.emplace_back([&, i] {
            while (!start.load()) std::this_thread::yield();
            try { if (av::copy_new_managed_asset_file(root, "race.wav", sources[i])) { winner = i; ++created; } }
            catch (...) { ++failed; }
        });
        start = true;
    }
    REQUIRE(failed == 0);
    REQUIRE(created == 1);
    REQUIRE(winner >= 0);
    REQUIRE(winner < 8);
    CHECK(read(root / "race.wav") == bytes[static_cast<std::size_t>(winner.load())]);
    for (const auto& entry : fs::directory_iterator(root))
        CHECK_FALSE(entry.path().filename().string().starts_with(".aimval-write-"));
}
