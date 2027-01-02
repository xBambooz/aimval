#include "notes_history.hpp"
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace av::installer;

TEST_CASE("Launcher notes history lists cached versions newest first")
{
    const auto root = fs::temp_directory_path() /
        ("aimval-notes-history-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const auto notes = root / "notes";
    fs::create_directories(notes);
    const auto write = [&](const char* name, const char* text) {
        std::ofstream(notes / name) << text;
    };
    write("0.1.0.json", R"({"version":"0.1.0","notes":"- Current release"})");
    write("0.0.9.json", R"({"version":"0.0.9","notes":"- Older release"})");
    write("0.1.0-dev.abc123.json", R"({"version":"0.1.0-dev.abc123","notes":"- Dev build"})");
    write("empty.json", R"({"version":"empty","notes":"   "})");
    write("broken.json", "not json");

    auto pending = pending_notes(notes, {});
    std::vector<NotesVersion> entries;
    load_notes_page(notes, pending, entries, 2);
    REQUIRE(entries.size() == 2);
    CHECK_FALSE(pending.empty());
    load_notes_page(notes, pending, entries, 4);
    CHECK(pending.empty());
    REQUIRE(entries.size() == 3);
    CHECK(entries[0].version == "0.1.0");
    CHECK(entries[1].version == "0.1.0-dev.abc123");
    CHECK(entries[2].version == "0.0.9");

    const auto all = notes_history_text(entries);
    CHECK(all.starts_with("## 0.1.0\n- Current release\n"));
    CHECK(all.find("## 0.1.0-dev.abc123\n- Dev build\n") != std::string::npos);
    CHECK(all.find("## 0.0.9\n- Older release\n") != std::string::npos);
    CHECK(all.find("## 0.1.0\n") < all.find("## 0.1.0-dev.abc123\n"));
    CHECK(all.find("## 0.1.0-dev.abc123\n") < all.find("## 0.0.9\n"));

    const auto first_page = notes_history_text(entries, 0, 2);
    CHECK(first_page.find("## 0.1.0\n") != std::string::npos);
    CHECK(first_page.find("## 0.0.9\n") == std::string::npos);
    CHECK(notes_history_text(entries, 0, 2, "0.1.0") == "- Current release\n\n## 0.1.0-dev.abc123\n- Dev build\n");
    const auto next_page = notes_history_text(entries, 2, 1);
    CHECK(next_page == "## 0.0.9\n- Older release\n");
    CHECK(compare_versions("0.10.0", "0.9.0") > 0);
    CHECK(compare_versions("0.1.0", "0.1.0-dev.abc123") > 0);
    CHECK(compare_versions("0.1.0-dev.abc123", "0.1.0-dev.abc122") > 0);

    write("0.0.8.json", R"({"notes":"another release"})");
    pending = pending_notes(notes, "0.1.0-dev.abc123");
    fs::remove(notes / "0.0.9.json");
    entries.clear();
    load_notes_page(notes, pending, entries, 2);
    REQUIRE(entries.size() == 1);
    CHECK(entries.front().version == "0.0.8");
    CHECK(pending.empty());
    fs::remove_all(root, ignored);
}
