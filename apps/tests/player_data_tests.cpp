#include "migration.hpp"
#include "player_data.hpp"
#include "player_settings.hpp"
#include "updates.hpp"

#include "av/sim/drill_history.hpp"
#include "av/sim/studio.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using aimval::MigrationPreview;
using aimval::PlayerBundle;
using aimval::PlayerCategories;
using aimval::PlayerCategory;
using nlohmann::json;

namespace {

fs::path scratch(std::string_view name)
{
    auto path = fs::path(AV_TEST_SCRATCH) / ("m9-" + std::string(name) + "-" +
                                             std::to_string(GetCurrentProcessId()));
    std::error_code ignored;
    fs::remove_all(path, ignored);
    fs::create_directories(path);
    return path;
}

void write_text(const fs::path& path, std::string_view text)
{
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << text;
    if (!output) throw std::runtime_error("Cannot write fixture " + path.string());
}

std::string read_text(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}

void append_varint(std::string& out, std::uint64_t value)
{
    while (value >= 0x80) {
        out += static_cast<char>((value & 0x7f) | 0x80);
        value >>= 7;
    }
    out += static_cast<char>(value);
}

std::string utf16(const std::string& text)
{
    std::string out;
    for (const auto character : text) {
        out += character;
        out += '\0';
    }
    return out;
}

void append_record(std::string& file, std::string_view payload, char type = 1)
{
    file.append(4, '\0');
    file += static_cast<char>(payload.size() & 0xff);
    file += static_cast<char>((payload.size() >> 8) & 0xff);
    file += type;
    file += payload;
}

void append_batch(std::string& file, std::uint64_t sequence,
                  const std::vector<std::pair<std::string, std::string>>& puts,
                  const std::vector<std::string>& deletes = {})
{
    std::string batch;
    for (int i = 0; i < 8; ++i) batch += static_cast<char>((sequence >> (8 * i)) & 0xff);
    const std::uint32_t count = static_cast<std::uint32_t>(puts.size() + deletes.size());
    for (int i = 0; i < 4; ++i) batch += static_cast<char>((count >> (8 * i)) & 0xff);
    for (const auto& [key, value] : puts) {
        batch += '\1';
        append_varint(batch, key.size());
        batch += key;
        append_varint(batch, value.size());
        batch += value;
    }
    for (const auto& key : deletes) {
        batch += '\0';
        append_varint(batch, key.size());
        batch += key;
    }
    append_record(file, batch);
}

std::string storage_key(std::string_view name)
{
    static const std::string prefix("_http://localhost:8000\0\x01", 24);
    return prefix + std::string(name);
}

std::string value(std::string_view text)
{
    return "\x01" + std::string(text);
}

std::string table_block(const std::vector<std::pair<std::string, std::string>>& entries)
{
    std::string block;
    for (const auto& [key, payload] : entries) {
        append_varint(block, 0);
        append_varint(block, key.size());
        append_varint(block, payload.size());
        block += key;
        block += payload;
    }
    const std::uint32_t restarts = 1;
    const std::uint32_t first = 0;
    for (int i = 0; i < 4; ++i) block += static_cast<char>((first >> (8 * i)) & 0xff);
    for (int i = 0; i < 4; ++i) block += static_cast<char>((restarts >> (8 * i)) & 0xff);
    return block;
}

std::string internal_key(std::string_view user, std::uint64_t sequence, char type)
{
    std::string key(user);
    const auto trailer = (sequence << 8) | static_cast<unsigned char>(type);
    for (int i = 0; i < 8; ++i) key += static_cast<char>((trailer >> (8 * i)) & 0xff);
    return key;
}

std::string table_fixture(const std::vector<std::pair<std::string, std::string>>& entries)
{
    std::string file = table_block(entries);
    file += '\0';
    file.append(4, '\0');
    std::string index_key = entries.empty() ? std::string{} : entries.back().first;
    std::string handle;
    append_varint(handle, 0);
    append_varint(handle, table_block(entries).size());
    const auto index = table_block({{index_key, handle}});
    const auto index_offset = file.size();
    file += index;
    file += '\0';
    file.append(4, '\0');
    std::string footer;
    append_varint(footer, 0);
    append_varint(footer, 0);
    append_varint(footer, index_offset);
    append_varint(footer, index.size());
    if (footer.size() > 40) throw std::runtime_error("Fixture footer overflow");
    footer.append(40 - footer.size(), '\0');
    file += footer;
    const char magic[8]{0x57, char(0xfb), char(0x80), char(0x8b), 0x24, 0x75, 0x47,
                        char(0xdb)};
    file.append(magic, 8);
    return file;
}

void seed_profile(const fs::path& root)
{
    write_text(root / "settings.json", R"({"sensitivity":1.25,"dpi":1600})");
    write_text(root / "settings.ui.json", R"({"language":"en","agent":"jett"})");
    write_text(root / "creator" / "draft.json", R"({"item":{},"drill":{}})");
    write_text(root / "creator" / "runs" / "take.json", R"({"name":"take","track":[]})");
    write_text(root / "duels" / "ascent.json", R"({"map":"ascent","setups":[]})");
    {
        av::sim::DrillHistory history(root);
        av::sim::DrillResult result;
        result.rank = "gold";
        result.score = 1234.5;
        result.time = 42;
        result.kills = 10;
        result.shots = 20;
        result.hits = 15;
        result.complete = true;
        history.append("m9-fixture", result);
    }
}

PlayerCategories all()
{
    return aimval::categories(PlayerCategory::all);
}

int count_launches(const fs::path& root, std::string_view reason)
{
    int count = 0;
    for (const auto& backup : aimval::list_player_backups(root)) {
        if (backup.reason == reason) ++count;
    }
    return count;
}

fs::path backup_path(const fs::path& root, std::string_view reason)
{
    for (const auto& backup : aimval::list_player_backups(root)) {
        if (backup.reason == reason) return backup.path;
    }
    return {};
}

}  // namespace

TEST_CASE("Player data backup keeps the inventory and hashes")
{
    const auto root = scratch("backup");
    seed_profile(root);
    const auto before = aimval::sha256_file(root / "settings.json");
    const auto backup = aimval::create_player_backup(root, "launch", "20260101T010203Z");
    REQUIRE(fs::is_directory(backup));
    CHECK(fs::path(backup.filename()) == "launch-20260101T010203Z");
    const auto manifest = json::parse(read_text(backup / "backup.json"));
    CHECK(manifest.at("format") == "aimval-backup");
    CHECK(manifest.at("reason") == "launch");
    CHECK(manifest.at("files").size() == 6);
    for (const auto& file : manifest.at("files")) {
        const auto relative = fs::path(file.at("path").get<std::string>());
        CHECK(fs::file_size(backup / relative) == file.at("bytes").get<std::uint64_t>());
        CHECK(aimval::sha256_file(backup / relative) ==
              file.at("sha256").get<std::string>());
    }
    CHECK(aimval::sha256_file(root / "settings.json") == before);
    CHECK(fs::file_size(backup / "drills.sqlite3") > 0);
}

#ifdef _WIN32
TEST_CASE("Player backup finalizes after a temporary directory lock clears")
{
    const auto root = scratch("locked-backup");
    write_text(root / "settings.json", "{}");
    const auto stage = root / "backups" / (".stage-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(stage);
    const auto lock = CreateFileW(stage.c_str(), FILE_LIST_DIRECTORY,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    REQUIRE(lock != INVALID_HANDLE_VALUE);
    std::jthread release([&](std::stop_token stop) {
        std::error_code error;
        while (!stop.stop_requested() && !fs::exists(stage / "backup.json", error)) Sleep(5);
        if (!stop.stop_requested()) Sleep(100);
        CloseHandle(lock);
    });
    const auto backup = aimval::create_player_backup(root, "manual", "20260101T010203Z");
    CHECK(fs::is_regular_file(backup / "backup.json"));
    CHECK(read_text(backup / "settings.json") == "{}");
}
#endif

TEST_CASE("Player data launch retention keeps ten and spares other reasons")
{
    const auto root = scratch("retention");
    seed_profile(root);
    for (int index = 0; index < 12; ++index) {
        char stamp[32]{};
        std::snprintf(stamp, sizeof stamp, "20260101T0000%02dZ", index);
        REQUIRE(fs::is_directory(aimval::create_player_backup(root, "launch", stamp)));
    }
    REQUIRE(fs::is_directory(aimval::create_player_backup(root, "manual", "20260102T000000Z")));
    REQUIRE(fs::is_directory(
        aimval::create_player_backup(root, "pre-restore", "20260103T000000Z")));
    CHECK(count_launches(root, "launch") == 10);
    CHECK(count_launches(root, "manual") == 1);
    CHECK(count_launches(root, "pre-restore") == 1);
    CHECK(fs::exists(root / "backups" / "launch-20260101T000011Z"));
    CHECK(!fs::exists(root / "backups" / "launch-20260101T000001Z"));
    CHECK(aimval::prune_launch_backups(root, 10) == 0);
}

TEST_CASE("Player data export and import round trip")
{
    const auto root = scratch("roundtrip");
    seed_profile(root);
    const auto bundle = scratch("bundle") / "export";
    const auto manifest_path =
        aimval::export_player_bundle(root, bundle, all(), "0.1.0-test");
    REQUIRE(fs::exists(manifest_path));
    const auto manifest = json::parse(read_text(manifest_path));
    CHECK(manifest.at("format") == "aimval-player-data");
    CHECK(manifest.at("formatVersion") == 1);
    CHECK(manifest.at("appVersion") == "0.1.0-test");
    CHECK(manifest.at("files").size() == 6);
    const auto text = read_text(manifest_path);
    CHECK(text.find("launcher") == std::string::npos);
    CHECK(text.find("\"key\"") == std::string::npos);

    const auto target = scratch("restored");
    write_text(target / "notes.txt", "keep me");
    const auto checked = aimval::validate_player_bundle(bundle);
    aimval::restore_player_bundle(target, checked, all());
    CHECK(read_text(target / "settings.json") == read_text(root / "settings.json"));
    CHECK(read_text(target / "settings.ui.json") == read_text(root / "settings.ui.json"));
    CHECK(read_text(target / "creator" / "draft.json") ==
          read_text(root / "creator" / "draft.json"));
    CHECK(read_text(target / "notes.txt") == "keep me");
    av::sim::DrillHistory history(target);
    const auto record = history.record("m9-fixture", "gold");
    REQUIRE(record.has_value());
    CHECK(record->score == doctest::Approx(1234.5));
    CHECK(record->time == doctest::Approx(42));
}

TEST_CASE("A timestamped backup folder restores like an export")
{
    const auto root = scratch("backup-restore");
    seed_profile(root);
    const auto settings_before = read_text(root / "settings.json");
    const auto ui_before = read_text(root / "settings.ui.json");
    const auto backup = aimval::create_player_backup(root, "pre-restore", "20260102T030405Z");
    REQUIRE(fs::is_directory(backup));

    write_text(root / "settings.json", R"({"sensitivity":9.5,"dpi":400})");
    write_text(root / "settings.ui.json", R"({"language":"ko","agent":"neon"})");
    write_text(root / "creator" / "draft.json", R"({"item":{"changed":true},"drill":{}})");

    const auto checked = aimval::validate_player_bundle(backup);
    CHECK(checked.files.size() == 6);
    aimval::restore_player_bundle(root, checked, all());
    CHECK(read_text(root / "settings.json") == settings_before);
    CHECK(read_text(root / "settings.ui.json") == ui_before);
    CHECK(read_text(root / "creator" / "draft.json") ==
          R"({"item":{},"drill":{}})");
    CHECK(!fs::exists(root / "restore-staging"));
}

TEST_CASE("Player backups include playlist choices and keep history separately selectable")
{
    const auto source = scratch("lobby-source");
    const auto target = scratch("lobby-target");
    for (const auto* name : {"aim-rush.json", "drill-tweaks.json", "enemy-ranks.json",
                             "lobby-picks.json", "start-weapons.json"}) {
        write_text(source / name, R"({"fixture":1})");
    }
    write_text(source / "es-playlists-v1.json", R"([{"id":"p"}])");
    write_text(source / "es-playlist-sel-v1.json", R"("p")");
    write_text(source / "es-playlist-runs-v1.json", R"([{"pid":"p"}])");
    write_text(source / "hours-played.json", R"({"total":190})");
    write_text(source / "openvaim-history.json", R"([{"origin":"legacy","record":{"score":42}}])");
    write_text(source / "launcher.json", "{}");
    write_text(source / "migration.json", "{}");
    const auto settings = aimval::categories(PlayerCategory::settings);
    const auto history = aimval::categories(PlayerCategory::history);
    CHECK(aimval::player_inventory(source, settings).size() == 7);
    CHECK(aimval::player_inventory(source, history).size() == 3);
    const auto backup = aimval::create_player_backup(source, "manual");
    const auto checked = aimval::validate_player_bundle(backup);
    REQUIRE(checked.files.size() == 10);
    const auto export_dir = scratch("lobby-export") / "data";
    aimval::export_player_bundle(source, export_dir, history, "test");
    const auto exported = aimval::validate_player_bundle(export_dir);
    REQUIRE(exported.files.size() == 3);
    CHECK(read_text(export_dir / "openvaim-history.json") == R"([{"origin":"legacy","record":{"score":42}}])");
    write_text(target / "hours-played.json", R"({"total":12})");
    write_text(target / "openvaim-history.json", R"([])");
    aimval::restore_player_bundle(target, checked, settings);
    CHECK(read_text(target / "es-playlists-v1.json") == R"([{"id":"p"}])");
    CHECK(read_text(target / "es-playlist-sel-v1.json") == R"("p")");
    CHECK(read_text(target / "hours-played.json") == R"({"total":12})");
    CHECK(read_text(target / "openvaim-history.json") == R"([])");
    CHECK(!fs::exists(target / "es-playlist-runs-v1.json"));
    write_text(target / "es-playlist-sel-v1.json", R"("other")");
    aimval::restore_player_bundle(target, checked, history);
    CHECK(read_text(target / "es-playlist-sel-v1.json") == R"("other")");
    CHECK(read_text(target / "es-playlist-runs-v1.json") == R"([{"pid":"p"}])");
    CHECK(read_text(target / "hours-played.json") == R"({"total":190})");
    CHECK(read_text(target / "openvaim-history.json") == R"([{"origin":"legacy","record":{"score":42}}])");
}

TEST_CASE("Older bundles leave absent lobby files intact and preserve Unicode draft paths")
{
    const auto root = scratch("legacy-source");
    const auto target = scratch("legacy-target");
    const auto relative = fs::path("creator") / L"\u8a13\u7df4-\u03c0.json";
    write_text(root / relative, R"({"note":"drill"})");
    write_text(root / "settings.json", R"({"dpi":400})");
    write_text(target / "es-playlists-v1.json", R"([{"id":"keep"}])");
    write_text(target / "hours-played.json", R"({"total":24})");
    const auto export_dir = scratch("legacy-export") / "data";
    aimval::export_player_bundle(root, export_dir, all(), "test");
    const auto checked = aimval::validate_player_bundle(export_dir);
    REQUIRE(checked.files.size() == 2);
    aimval::restore_player_bundle(target, checked, all());
    CHECK(read_text(target / relative) == read_text(root / relative));
    CHECK(read_text(target / "settings.json") == R"({"dpi":400})");
    CHECK(read_text(target / "es-playlists-v1.json") == R"([{"id":"keep"}])");
    CHECK(read_text(target / "hours-played.json") == R"({"total":24})");
}

TEST_CASE("A directory at a live member path is never replaced or recursively removed")
{
    const auto source = scratch("dir-source");
    const auto target = scratch("dir-target");
    write_text(source / "creator" / "draft.json", R"({"draft":1})");
    write_text(source / "settings.json", R"({"dpi":400})");
    const auto backup = aimval::create_player_backup(source, "manual");
    const auto checked = aimval::validate_player_bundle(backup);
    write_text(target / "creator" / "draft.json", R"({"draft":2})");
    const auto sentinel = target / "settings.json" / "keep.txt";
    write_text(sentinel, "keep");
    CHECK_THROWS(aimval::restore_player_bundle(target, checked, all()));
    CHECK(read_text(sentinel) == "keep");
    CHECK(read_text(target / "creator" / "draft.json") == R"({"draft":2})");
}

TEST_CASE("Validation rejects trailing data in JSON members regardless of extension case")
{
    const auto source = scratch("strict-json");
    write_text(source / "creator" / "bad.JSON", "{} trailing");
    const auto backup = aimval::create_player_backup(source, "manual");
    CHECK_THROWS_WITH_AS(aimval::validate_player_bundle(backup),
                         doctest::Contains("Invalid JSON"), std::runtime_error);
}

TEST_CASE("A corrupt live drill database does not stop the launch backup")
{
    const auto root = scratch("corrupt-live-backup");
    seed_profile(root);
    write_text(root / "drills.sqlite3", "not a database");
    const auto backup =
        aimval::create_player_backup(root, "launch", "20260102T030405Z");
    REQUIRE(fs::is_directory(backup));
    const auto manifest = json::parse(read_text(backup / "backup.json"));
    bool has_settings = false;
    for (const auto& file : manifest.at("files")) {
        if (file.at("path") == "settings.json") has_settings = true;
        CHECK(file.at("path") != "drills.sqlite3");
    }
    CHECK(has_settings);
    REQUIRE(manifest.contains("errors"));
    CHECK(manifest.at("errors").at(0).at("path") == "drills.sqlite3");
    CHECK(read_text(backup / "settings.json") == read_text(root / "settings.json"));
    // The skip is visible outside backup.json: in the listing and for the startup log.
    const auto listed = aimval::list_player_backups(root);
    REQUIRE(listed.size() == 1);
    REQUIRE(listed.front().skipped.size() == 1);
    CHECK(listed.front().skipped.front() == "drills.sqlite3");
    CHECK(aimval::player_backup_skipped(backup).front() == "drills.sqlite3");
    CHECK(aimval::player_backup_skipped({}).empty());
}

TEST_CASE("Player data restore keeps the old file when both moves fail")
{
    const auto root = scratch("double-failure-source");
    seed_profile(root);
    const auto bundle = scratch("double-failure-bundle") / "export";
    aimval::export_player_bundle(root, bundle, all(), "test");
    const auto target = scratch("double-failure-target");
    seed_profile(target);
    const auto old_settings = read_text(target / "settings.json");

    const auto checked = aimval::validate_player_bundle(bundle);
    aimval::RestorePolicy policy;
    policy.block_live_path = "settings.json";
    CHECK_THROWS_WITH_AS(aimval::restore_player_bundle(target, checked, all(), policy),
                         doctest::Contains("Recovery files remain"), std::runtime_error);

    fs::path staging;
    std::error_code error;
    for (fs::directory_iterator it(target / "restore-staging", error), end;
         !error && it != end; it.increment(error)) {
        if (it->is_directory()) staging = it->path();
    }
    REQUIRE(!staging.empty());
    CHECK(fs::is_directory(staging));
    CHECK(fs::exists(staging / ".old" / "settings.json"));
    CHECK(read_text(staging / ".old" / "settings.json") == old_settings);
    // A retry in this same process must not clean out the previous recovery folder.
    REQUIRE(fs::remove(target / "settings.json"));
    aimval::restore_player_bundle(target, checked, all());
    CHECK(read_text(staging / ".old" / "settings.json") == old_settings);
}

TEST_CASE("Backup reasons and stamps stay inside the backups folder")
{
    const auto root = scratch("reason");
    seed_profile(root);
    CHECK_THROWS_WITH_AS(aimval::create_player_backup(root, "../escape"),
                         doctest::Contains("Invalid backup reason"), std::runtime_error);
    CHECK_THROWS_WITH_AS(
        aimval::create_player_backup(root, "manual", "../../escape"),
        doctest::Contains("Invalid backup timestamp"), std::runtime_error);
    CHECK(!fs::exists(root.parent_path().parent_path() / "escape"));
    CHECK(aimval::create_player_backup(root, "manual-ok", "20260102T030405Z").filename() ==
          "manual-ok-20260102T030405Z");
}

TEST_CASE("Player data rejects corrupt bundles before touching live files")
{
    const auto root = scratch("corrupt");
    seed_profile(root);
    const auto bundle = scratch("corrupt-bundle") / "export";
    aimval::export_player_bundle(root, bundle, all(), "test");
    const auto target = scratch("corrupt-target");
    write_text(target / "settings.json", R"({"sensitivity":0.5})");
    const auto before = aimval::sha256_file(target / "settings.json");
    const auto manifest_path = bundle / "manifest.json";
    const auto original = read_text(manifest_path);

    auto expect = [&](const std::string& text, const char* reason) {
        write_text(manifest_path, text);
        CHECK_THROWS_WITH_AS(aimval::validate_player_bundle(bundle), doctest::Contains(reason),
                             std::runtime_error);
        aimval::PlayerBundle corrupted;
        corrupted.directory = bundle;
        CHECK_THROWS(aimval::restore_player_bundle(target, corrupted, all()));
        CHECK(aimval::sha256_file(target / "settings.json") == before);
    };

    auto bad_hash = json::parse(original);
    bad_hash["files"][0]["sha256"] = std::string(64, '0');
    expect(bad_hash.dump(), "hash mismatch");

    auto traversal = json::parse(original);
    traversal["files"][0]["path"] = "../escape.json";
    expect(traversal.dump(), "Unsafe");

    auto duplicate = json::parse(original);
    duplicate["files"][1]["path"] = duplicate["files"][0]["path"];
    expect(duplicate.dump(), "Duplicate");

    auto case_duplicate = json::parse(original);
    auto upper = case_duplicate["files"][0]["path"].get<std::string>();
    std::ranges::transform(upper, upper.begin(), [](unsigned char character) {
        return static_cast<char>(std::toupper(character));
    });
    case_duplicate["files"][1]["path"] = upper;
    expect(case_duplicate.dump(), "Duplicate");

    auto empty_member = json::parse(original);
    empty_member["files"][0]["bytes"] = 0;
    expect(empty_member.dump(), "Invalid export entry");

    auto future = json::parse(original);
    future["formatVersion"] = 99;
    expect(future.dump(), "Unsupported");

    write_text(manifest_path, original);
    write_text(bundle / "drills.sqlite3", "not a database");
    auto broken = json::parse(original);
    for (auto& file : broken["files"]) {
        if (file.at("path") == "drills.sqlite3") {
            file["bytes"] = fs::file_size(bundle / "drills.sqlite3");
            file["sha256"] = aimval::sha256_file(bundle / "drills.sqlite3");
        }
    }
    write_text(manifest_path, broken.dump());
    CHECK_THROWS_WITH_AS(aimval::validate_player_bundle(bundle),
                         doctest::Contains("integrity"), std::runtime_error);
    CHECK(aimval::sha256_file(target / "settings.json") == before);
}

TEST_CASE("Player data restore rolls back completed moves")
{
    const auto root = scratch("rollback-source");
    seed_profile(root);
    const auto bundle = scratch("rollback-bundle") / "export";
    aimval::export_player_bundle(root, bundle, all(), "test");
    const auto target = scratch("rollback-target");
    seed_profile(target);
    write_text(target / "creator" / "draft.json", R"({"item":{"old":true},"drill":{}})");
    const auto old_draft = read_text(target / "creator" / "draft.json");
    const auto old_settings = read_text(target / "settings.json");

    const auto checked = aimval::validate_player_bundle(bundle);
    aimval::RestorePolicy policy;
    policy.fail_after_moves = 3;
    CHECK_THROWS_WITH_AS(aimval::restore_player_bundle(target, checked, all(), policy),
                         doctest::Contains("Injected"), std::runtime_error);
    CHECK(read_text(target / "creator" / "draft.json") == old_draft);
    CHECK(read_text(target / "settings.json") == old_settings);
}

TEST_CASE("Player data snapshot stays consistent while history is open")
{
    const auto root = scratch("snapshot");
    av::sim::DrillHistory history(root);
    av::sim::DrillResult result;
    result.rank = "silver";
    result.score = 10;
    result.time = 5;
    result.complete = true;
    history.append("snapshot-fixture", result);
    const auto backup = aimval::create_player_backup(root, "launch", "20260101T000000Z");
    REQUIRE(fs::is_directory(backup));
    const auto bundle = scratch("snapshot-bundle") / "export";
    aimval::export_player_bundle(root, bundle, all(), "test");
    CHECK_NOTHROW(aimval::validate_player_bundle(bundle));
    const auto target = scratch("snapshot-target");
    const auto checked = aimval::validate_player_bundle(bundle);
    aimval::restore_player_bundle(target, checked, all());
    av::sim::DrillHistory restored(target);
    CHECK(restored.record("snapshot-fixture", "silver").has_value());
}

TEST_CASE("Snappy blocks decompress literals and copies")
{
    const std::string block{"\x11\x14hello \x2a\x06\x00", 11};
    CHECK(aimval::snappy_decompress(block) == "hello hello hello");
    CHECK(aimval::snappy_decompress(block, 17) == "hello hello hello");
    CHECK_THROWS(aimval::snappy_decompress(""));
    CHECK_THROWS(aimval::snappy_decompress(block, 4));
    CHECK_THROWS(aimval::snappy_decompress("\x05\x1c", 5));
}

TEST_CASE("LevelDB log and table storage decode into entries")
{
    const auto directory = scratch("leveldb");
    std::string log;
    append_batch(log, 1,
                 {{storage_key("al-sensitivity-v1"), value("0.25")},
                  {storage_key("es-mouse-dpi"), value("1600")},
                  {storage_key("aim-ui-lang"), value("ko")},
                  {storage_key("aim-agent"), value("chamber")},
                  {storage_key("es-vandal-skin"),
                   std::string(1, '\0') + utf16("gaia-vandal-blue")},
                  {storage_key("al-crosshair-v1"), value("0;P;")},
                  {"META:http://localhost:8000", value("meta")}});
    append_batch(log, 10, {{storage_key("unused-key"), value("gone")}});
    append_batch(log, 11, {}, {storage_key("unused-key")});
    write_text(directory / "000001.log", log);

    std::vector<std::pair<std::string, std::string>> entries{
        {internal_key(storage_key("aim-refresh-default-v1"), 2, 1), value("1")},
        {internal_key(storage_key("es-melee-skin"), 3, 1),
         "\x01" + std::string("kuronami")},
    };
    write_text(directory / "000002.ldb", table_fixture(entries));

    const auto values = aimval::read_chromium_local_storage(directory);
    auto find = [&](std::string_view name) -> std::string {
        for (const auto& entry : values) {
            if (entry.key == name) return entry.value;
        }
        return "<missing>";
    };
    CHECK(find("al-sensitivity-v1") == "0.25");
    CHECK(find("es-mouse-dpi") == "1600");
    CHECK(find("aim-ui-lang") == "ko");
    CHECK(find("aim-agent") == "chamber");
    CHECK(find("es-vandal-skin") == "gaia-vandal-blue");
    CHECK(find("al-crosshair-v1") == "0;P;");
    CHECK(find("aim-refresh-default-v1") == "1");
    CHECK(find("es-melee-skin") == "kuronami");
    CHECK(find("unused-key") == "<missing>");
    CHECK(find("META:http://localhost:8000") == "<missing>");
    CHECK(find("__xe_t") == "<missing>");
}

TEST_CASE("Migration preview finds missing recorded runs")
{
    const auto profile = scratch("migration-runs-profile");
    const auto root = scratch("migration-runs-root");
    const auto file = profile / "studio-runs" / "0123456789abcdef.json";
    const std::string run = R"({"id":"0123456789abcdef","name":"Run","track":{"hz":60,"secs":1,"p":[0,1,2,3,4,5],"m":[0,1,2,3],"agent":"jett"}})";
    write_text(file, run);
    write_text(profile / "studio-runs" / "1111111111111111.json", R"({"id":"wrong"})");
    const auto first = aimval::preview_upstream_profile(profile, root);
    CHECK(first.found);
    REQUIRE(first.runs.size() == 1);
    CHECK(first.runs[0] == nlohmann::json::parse(run));
    CHECK(first.runs_skipped == 1);
    write_text(root / "creator" / "runs" / file.filename(), "{}");
    const auto duplicate = aimval::preview_upstream_profile(profile, root);
    CHECK(duplicate.runs.empty());
    CHECK(duplicate.source_hash == first.source_hash);
    write_text(file, run + " ");
    const auto edited = aimval::preview_upstream_profile(profile, root);
    CHECK(edited.source_hash != duplicate.source_hash);
}

TEST_CASE("Migration Creator drafts preserve embedded tracks and reject invalid codes")
{
    const auto profile = scratch("migration-drafts-profile");
    const auto root = scratch("migration-drafts-root");
    const auto source = profile / "studio-drills" / "0123456789abcdef.json";
    const std::string draft = R"({"drill":{"code":"0123456789abcdef","name":"Draft","items":[{"id":"bot","track":{"hz":60,"secs":1,"p":[0,1,2,3,4,5],"m":[0,1,2,3]}}]},"item":{"shareCode":"0123456789abcdef"}})";
    write_text(source, draft);
    write_text(profile / "studio-drills" / "1111111111111111.json", R"({"drill":{"code":"wrong","items":[]},"item":{"shareCode":"1111111111111111"}})");
    write_text(profile / "studio-drills" / "2222222222222222.json", "{");
    const auto preview = aimval::preview_upstream_profile(profile, root);
    CHECK(preview.found);
    REQUIRE(preview.drafts.size() == 1);
    CHECK(preview.drafts_skipped == 2);
    aimval::queue_pending_migration(root, preview);
    write_text(source, draft + " ");
    CHECK_THROWS(aimval::consume_pending_migration(root, profile));
    const auto updated = aimval::preview_upstream_profile(profile, root);
    const auto result = aimval::apply_migration(root, updated);
    CHECK(result.drafts_written == 1);
    const auto saved = json::parse(read_text(root / "creator" / "drafts" / source.filename()));
    CHECK(av::sim::import_creator_draft(saved)["items"][0]["track"] == json::parse(draft)["drill"]["items"][0]["track"]);
}

TEST_CASE("Migration Creator drafts preserve collisions and roll back on marker failure")
{
    const auto profile = scratch("migration-drafts-race-profile");
    const auto root = scratch("migration-drafts-race-root");
    const auto source = profile / "studio-drills" / "0123456789abcdef.json";
    write_text(source, R"({"drill":{"code":"0123456789abcdef","name":"Draft","items":[]},"item":{"shareCode":"0123456789abcdef"}})");
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.drafts.size() == 1);
    const auto target = root / "creator" / "drafts" / source.filename();
    write_text(target, "existing");
    CHECK(aimval::apply_migration(root, preview, true).drafts_written == 0);
    CHECK(read_text(target) == "existing");

    const auto rollback = scratch("migration-drafts-rollback-root");
    write_text(rollback / "creator" / "draft.json", "unfinished");
    const auto old = rollback / "creator" / "drafts" / "1111111111111111.json";
    write_text(old, "existing draft");
    const auto rollback_preview = aimval::preview_upstream_profile(profile, rollback);
    REQUIRE(rollback_preview.drafts.size() == 1);
    REQUIRE(fs::create_directories(aimval::migration_marker_path(rollback)));
    CHECK_THROWS(aimval::apply_migration(rollback, rollback_preview));
    CHECK(!fs::exists(rollback / "creator" / "drafts" / source.filename()));
    CHECK(read_text(old) == "existing draft");
    CHECK(read_text(rollback / "creator" / "draft.json") == "unfinished");
}

TEST_CASE("Migration recorded runs create a missing destination root")
{
    const auto profile = scratch("migration-runs-absent-profile");
    const auto root = scratch("migration-runs-absent-parent") / "child";
    const auto source = profile / "studio-runs" / "0123456789abcdef.json";
    write_text(source, R"({"id":"0123456789abcdef","name":"Run","track":{"hz":60,"secs":1,"p":[0,1,2,3,4,5],"m":[0,1,2,3],"agent":"jett"}})");
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.runs.size() == 1);
    CHECK(aimval::apply_migration(root, preview).runs_written == 1);
    CHECK(fs::exists(root / "creator" / "runs" / source.filename()));
}

TEST_CASE("Migration recorded runs pending import preserves track and rejects changed source")
{
    const auto profile = scratch("pending-runs-profile");
    const auto root = scratch("pending-runs-root");
    const auto source = profile / "studio-runs" / "0123456789abcdef.json";
    const auto target = root / "creator" / "runs" / source.filename();
    const std::string run = R"({"id":"0123456789abcdef","name":"Run","track":{"hz":60,"secs":1,"p":[0,1,2,3,4,5],"m":[0,1,2,3],"agent":"jett"}})";
    write_text(source, run);
    auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.runs.size() == 1);
    aimval::queue_pending_migration(root, preview);
    write_text(source, run + " ");
    CHECK_THROWS(aimval::consume_pending_migration(root, profile));
    CHECK(!fs::exists(target));
    CHECK(!aimval::pending_migration_exists(root));
    preview = aimval::preview_upstream_profile(profile, root);
    aimval::queue_pending_migration(root, preview);
    const auto result = aimval::consume_pending_migration(root, profile);
    CHECK(result.imported);
    CHECK(result.runs_written == 1);
    const auto saved = json::parse(read_text(target));
    CHECK(saved.at("track").at("m") == json::array({0, 1, 2, 3}));
    CHECK(saved.at("track").at("agent") == "jett");
    CHECK(json::parse(read_text(result.marker)).at("sections") == json::array({"runs"}));
    CHECK(!aimval::consume_pending_migration(root, profile).imported);
}

TEST_CASE("Migration recorded runs preserve duplicates and roll back new files")
{
    const auto profile = scratch("migration-runs-race-profile");
    const auto root = scratch("migration-runs-race-root");
    const auto source = profile / "studio-runs" / "0123456789abcdef.json";
    const auto target = root / "creator" / "runs" / source.filename();
    const std::string run = R"({"id":"0123456789abcdef","name":"Run","track":{"hz":60,"secs":1,"p":[0,1,2,3,4,5],"m":[0,1,2,3],"agent":"jett"}})";
    write_text(source, run);
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.runs.size() == 1);
    write_text(target, "old run");
    const auto duplicate = aimval::apply_migration(root, preview, true);
    CHECK(duplicate.runs_written == 0);
    CHECK(read_text(target) == "old run");

    const auto rollback_root = scratch("migration-runs-rollback-root");
    const auto old = rollback_root / "creator" / "runs" / "1111111111111111.json";
    write_text(old, "old run");
    write_text(rollback_root / "creator" / "unfinished.json", "{");
    const auto rollback_preview = aimval::preview_upstream_profile(profile, rollback_root);
    REQUIRE(rollback_preview.runs.size() == 1);
    REQUIRE(fs::create_directories(aimval::migration_marker_path(rollback_root)));
    CHECK_THROWS(aimval::apply_migration(rollback_root, rollback_preview));
    CHECK(!fs::exists(rollback_root / "creator" / "runs" / source.filename()));
    CHECK(read_text(old) == "old run");
    CHECK(read_text(rollback_root / "creator" / "unfinished.json") == "{");
}

TEST_CASE("Migration preview maps recognized openVaim values")
{
    const auto profile = scratch("migration-profile");
    const auto storage = profile / "Local Storage" / "leveldb";
    std::string log;
    append_batch(log, 1,
                 {{storage_key("al-sensitivity-v1"), value("0.3")},
                  {storage_key("es-mouse-dpi"), value("1600")},
                  {storage_key("aim-ui-lang"), value("ja")},
                  {storage_key("aim-agent"), value("neon")},
                  {storage_key("es-phantom-skin"), value("recon-phantom")},
                  {storage_key("al-crosshair-v1"), value("0;P;")},
                  {storage_key("al-keybinds-v1"), value("{}")},
                  {storage_key("vea:ui:theme"), value("light")}});
    write_text(storage / "000001.log", log);
    const auto root = scratch("migration-root");
    const auto preview = aimval::preview_upstream_profile(profile, root);
    CHECK(preview.found);
    CHECK(!preview.applied);
    CHECK(preview.total_keys == 8);
    CHECK(preview.recognized == 5);
    CHECK(preview.settings.at("sensitivity").get<double>() == doctest::Approx(0.3));
    CHECK(preview.settings.at("dpi") == 1600);
    CHECK(preview.ui.at("language") == "ja");
    CHECK(preview.ui.at("agent") == "neon");
    CHECK(preview.ui.at("skins").at("phantom") == "recon-phantom");
    bool crosshair_warning = false;
    for (const auto& warning : preview.warnings) {
        crosshair_warning |= warning.find("crosshair") != std::string::npos;
    }
    CHECK(crosshair_warning);
}

TEST_CASE("Migration preview preserves Reyna and Iso selections")
{
    const auto profile = scratch("migration-agent-profile");
    const auto root = scratch("migration-agent-root");
    for (const auto* agent : {"reyna", "iso", "raze"}) {
        std::string log;
        append_batch(log, 1, {{storage_key("aim-agent"), value(agent)}});
        write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
        const auto preview = aimval::preview_upstream_profile(profile, root);
        CHECK(preview.ui.at("agent") == agent);
    }
}

TEST_CASE("OpenVaim playlists append by ID and retain repeated rows, lengths and options")
{
    const auto profile = scratch("migration-playlists-profile");
    const auto root = scratch("migration-playlists-target");
    const auto file = root / "es-playlists-v1.json";
    const auto selection = root / "es-playlist-sel-v1.json";
    const std::string old = R"([{"id":"mine","name":"Local","items":[],"future":12}])";
    write_text(file, old);
    write_text(selection, R"("mine")");
    std::string log;
    append_batch(log, 1, {{storage_key("es-playlists-v1"), value(R"([
        {"id":"mine","name":"Other","items":[]},
        {"id":"p42","name":"Warm-up","opts":{"auto":false,"shuffle":true},
         "items":[{"code":"abc_123","rounds":2,"secs":90},{"code":"abc_123","rounds":1}]},
        {"id":"p42","name":"Duplicate","items":[]},
        {"id":"bad","name":"Incomplete","items":[{"code":"abc_123","rounds":99}]},
        {"id":"over","name":"Too long","items":[{"code":"abc_123","rounds":2,"secs":2000}]},
        {"id":"bad2","name":"Invalid","items":[{"code":"abc_123","rounds":1},null]}
    ])")}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.playlists.size() == 1);
    CHECK(preview.playlists_skipped == 5);
    CHECK(read_text(file) == old);
    const auto result = aimval::apply_migration(root, preview);
    CHECK(result.playlists_written == 1);
    const auto contents = read_text(file);
    const auto merged = json::parse(contents);
    REQUIRE(merged.size() == 2);
    CHECK(merged.at(0) == json::parse(old).at(0));
    CHECK(merged.at(1).at("opts").at("auto") == false);
    CHECK(merged.at(1).at("opts").at("shuffle") == true);
    const auto& items = merged.at(1).at("items");
    REQUIRE(items.size() == 2);
    CHECK(items.at(0).at("secs") == 90);
    CHECK(items.at(0).at("rounds") == 2);
    CHECK(items.at(1).at("code") == "abc_123");
    CHECK(!items.at(1).contains("secs"));
    CHECK(read_text(selection) == R"("mine")");
    CHECK(!fs::exists(root / "settings.json"));
    CHECK(read_text(backup_path(root, "pre-import") / file.filename()) == old);
    CHECK(json::parse(read_text(result.marker)).at("sections") == json::array({"playlists"}));
    CHECK(!aimval::apply_migration(root, preview, true).imported);
    const auto again = aimval::preview_upstream_profile(profile, root);
    CHECK(again.applied);
    CHECK(again.playlists.empty());
    CHECK(!aimval::apply_migration(root, again, true).imported);
    CHECK(read_text(file) == contents);
}

TEST_CASE("Playlist migration keeps unreadable catalogs and rechecks changes after preview")
{
    const auto profile = scratch("migration-playlist-race-profile");
    const auto root = scratch("migration-playlist-race-target");
    const auto path = root / "es-playlists-v1.json";
    std::string log;
    const std::string list = R"([{"id":"p1","name":"Caf)" + std::string(1, char(0xe9)) +
                             R"(","items":[]}])";
    append_batch(log, 1, {{storage_key("es-playlists-v1"), value(list)}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.playlists.size() == 1);
    CHECK(preview.playlists.at(0).at("name") == "Caf\xc3\xa9");
    write_text(path, R"([{"id":"p1","name":"Keep","items":[]}])");
    CHECK(!aimval::apply_migration(root, preview).imported);
    CHECK(json::parse(read_text(path)).at(0).at("name") == "Keep");
    write_text(path, "{");
    CHECK_THROWS(aimval::apply_migration(root, preview));
    const auto broken = aimval::preview_upstream_profile(profile, root);
    CHECK(broken.playlists.empty());
    CHECK(broken.playlists_skipped == 1);
    CHECK(!aimval::apply_migration(root, broken, true).imported);
    CHECK(read_text(path) == "{");
    CHECK(!fs::exists(aimval::migration_marker_path(root)));
}

TEST_CASE("An older settings-only migration marker still requires explicit force for playlists")
{
    const auto profile = scratch("migration-playlist-marker-profile");
    const auto root = scratch("migration-playlist-marker-target");
    std::string log;
    append_batch(log, 1, {{storage_key("es-playlists-v1"),
                            value(R"([{"id":"p1","name":"My list","items":[]}])")},
                          {storage_key("es-mouse-dpi"), value("800")}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    auto legacy = aimval::preview_upstream_profile(profile, root);
    legacy.playlists.clear(); // simulate the previous importer, which ignored this key
    REQUIRE(aimval::apply_migration(root, legacy).imported);
    const auto path = root / "es-playlists-v1.json";
    CHECK(!fs::exists(path));
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.applied);
    REQUIRE(preview.playlists.size() == 1);
    CHECK(!aimval::apply_migration(root, preview).imported);
    CHECK(!fs::exists(path));
    CHECK(aimval::apply_migration(root, preview, true).playlists_written == 1);
    CHECK(aimval::apply_migration(root, preview, true).playlists_written == 0);
    CHECK(json::parse(read_text(path)).size() == 1);
}

TEST_CASE("Migration practice history preserves records and skips invalid or conflicting IDs")
{
    const auto profile = scratch("migration-history-profile");
    const auto root = scratch("migration-history-root");
    const auto record = json::parse(R"({"id":"one","shareCode":"code","sceneHash":"hash","name":"Practice","end":"cleared","createdAt":100,"seconds":30,"score":10,"accuracy":0.5,"damage":null,"killed":null,"total":null,"deletedAt":123,"future":{"x":1}})");
    auto second = record;
    second["id"] = "two";
    auto conflict = record;
    conflict["score"] = 99;
    auto invalid = record;
    invalid.erase("accuracy");
    std::string log;
    append_batch(log, 1, {{storage_key("al-workshop-runs-v1"), value(json::array({record, second, record, conflict, invalid}).dump())}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.history.size() == 2);
    CHECK(preview.history_skipped == 3);
    CHECK(preview.history.at(0).at("record") == record);
    CHECK(preview.history.at(1).at("record") == second);
    CHECK(aimval::apply_migration(root, preview).history_written == 2);
    CHECK(json::parse(read_text(root / "openvaim-history.json")) == preview.history);
}

TEST_CASE("Migration practice history rechecks conflicts and rolls back on marker failure")
{
    const auto profile = scratch("migration-history-race-profile");
    const auto root = scratch("migration-history-race-root");
    std::string log;
    append_batch(log, 1, {{storage_key("al-workshop-runs-v1"), value(R"([{"id":"one","shareCode":"code","sceneHash":"hash","name":"Practice","end":"time","createdAt":100,"seconds":30,"score":10,"accuracy":0.5,"damage":null,"killed":null,"total":null}])")}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.history.size() == 1);
    auto existing = preview.history;
    existing[0]["record"]["score"] = 77;
    const auto path = root / "openvaim-history.json";
    const auto old = existing.dump(2);
    write_text(path, old);
    CHECK(!aimval::apply_migration(root, preview).imported);
    CHECK(read_text(path) == old);
    existing[0]["record"]["id"] = "other";
    const auto rollback_old = existing.dump(2);
    write_text(path, rollback_old);
    REQUIRE(fs::create_directories(aimval::migration_marker_path(root)));
    CHECK_THROWS(aimval::apply_migration(root, preview));
    CHECK(read_text(path) == rollback_old);
}

TEST_CASE("Migration practice history requires new confirmation for an old pending request")
{
    const auto profile = scratch("migration-history-pending-profile");
    const auto root = scratch("migration-history-pending-root");
    std::string log;
    append_batch(log, 1, {{storage_key("al-workshop-runs-v1"), value(R"([{"id":"one","shareCode":"code","sceneHash":"hash","name":"Practice","end":"died","createdAt":100,"seconds":30,"score":10,"accuracy":0.5,"damage":null,"killed":null,"total":null}])")},
                          {storage_key("es-mouse-dpi"), value("800")}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.history.size() == 1);
    write_text(root / "pending-migration.json", json{{"source_hash", preview.source_hash}}.dump());
    CHECK(aimval::consume_pending_migration(root, profile).imported);
    CHECK(!fs::exists(root / "openvaim-history.json"));
    write_text(root / "settings.json", R"({"dpi":1200})");
    preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.applied);
    const auto missing = aimval::preview_migration_missing(root, preview);
    REQUIRE(missing.history.size() == 1);
    CHECK(missing.settings.empty());
    aimval::queue_pending_migration(root, missing);
    CHECK(aimval::consume_pending_migration(root, profile).history_written == 1);
    CHECK(json::parse(read_text(root / "settings.json")).at("dpi") == 1200);
    CHECK(!aimval::consume_pending_migration(root, profile).imported);
    CHECK(aimval::preview_migration_missing(root, aimval::preview_upstream_profile(profile, root)).history.empty());
}

TEST_CASE("Migration imports supported video preferences without resetting native choices")
{
    const auto profile = scratch("migration-video-profile");
    const auto root = scratch("migration-video-root");
    std::string log;
    append_batch(log, 1,
                 {{storage_key("es-ui-mode"), value("performance")},
                  {storage_key("aim-map-lamps-v1"), value("few")},
                  {storage_key("aim-map-textures-v1"), value("flat")},
                  {storage_key("aim-map-culling-v1"), value("off")},
                  {storage_key("aim-bot-ragdoll-v1"), value("off")},
                  {storage_key("aim-sky-background-v1"), value("original")}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    const auto file = root / "settings.json";
    write_text(file, R"({"dpi":800,"video":{"bot_ragdoll":true,"map_culling":false,
        "ssao":false,"future_option":42}})");
    const auto preview = aimval::preview_upstream_profile(profile, root);
    CHECK(preview.recognized == 6);
    REQUIRE(preview.conflicts.size() == 1);
    CHECK(preview.conflicts.at(0).at("field") == "video.bot_ragdoll");
    CHECK(aimval::apply_migration(root, preview).settings_written == 6);
    const auto settings = aimval::load_player_settings(file, {});
    CHECK(settings.interface_mode == aimval::InterfaceMode::performance);
    CHECK(settings.few_map_lamps);
    CHECK(settings.flat_map_textures);
    CHECK(!settings.map_culling);
    CHECK(!settings.bot_ragdoll);
    CHECK(!settings.skybox);
    CHECK(!settings.ssao);
    CHECK(json::parse(read_text(file)).at("video").at("future_option") == 42);
}

TEST_CASE("Migration skips unsupported video values without changing the local choice")
{
    const auto profile = scratch("migration-video-invalid-profile");
    const auto root = scratch("migration-video-invalid-root");
    std::string log;
    append_batch(log, 1, {{storage_key("aim-map-textures-v1"), value("future")},
                          {storage_key("aim-bot-ragdoll-v1"), value("maybe")},
                          {storage_key("aim-map-lamps-v1"), value("all")}});
    write_text(profile / "Local Storage" / "leveldb" / "000001.log", log);
    const auto file = root / "settings.json";
    write_text(file, R"({"video":{"map_textures":"flat","bot_ragdoll":false}})");
    const auto preview = aimval::preview_upstream_profile(profile, root);
    CHECK(preview.skipped == 2);
    CHECK(preview.recognized == 1);
    CHECK(aimval::apply_migration(root, preview).settings_written == 1);
    const auto settings = aimval::load_player_settings(file, {});
    CHECK(settings.flat_map_textures);
    CHECK(!settings.bot_ragdoll);
    CHECK(!settings.few_map_lamps);
}

TEST_CASE("Migration apply is one time and keeps the source unchanged")
{
    const auto profile = scratch("migration-apply-profile");
    const auto storage = profile / "Local Storage" / "leveldb";
    std::string log;
    append_batch(log, 1,
                 {{storage_key("al-sensitivity-v1"), value("0.3")},
                  {storage_key("es-mouse-dpi"), value("1600")},
                  {storage_key("aim-ui-lang"), value("ko")}});
    write_text(storage / "000001.log", log);
    const auto root = scratch("migration-apply-root");
    write_text(root / "settings.json", R"({"sensitivity":0.7,"volume":0.5})");
    const auto source_before = aimval::sha256_file(storage / "000001.log");

    const auto preview = aimval::preview_upstream_profile(profile, root);
    const auto result = aimval::apply_migration(root, preview);
    CHECK(result.imported);
    CHECK(result.settings_written == 2);
    CHECK(result.ui_written == 1);
    const auto settings = json::parse(read_text(root / "settings.json"));
    CHECK(settings.at("sensitivity").get<double>() == doctest::Approx(0.3));
    CHECK(settings.at("dpi") == 1600);
    CHECK(settings.at("volume").get<double>() == doctest::Approx(0.5));
    CHECK(json::parse(read_text(root / "settings.ui.json")).at("language") == "ko");
    CHECK(fs::exists(result.marker));
    CHECK(count_launches(root, "pre-import") == 1);

    const auto rerun = aimval::preview_upstream_profile(profile, root);
    CHECK(rerun.applied);
    CHECK(!aimval::apply_migration(root, rerun).imported);
    CHECK(aimval::apply_migration(root, rerun, true).imported);
    CHECK(aimval::sha256_file(storage / "000001.log") == source_before);
}

TEST_CASE("Pending migration consumes only the confirmed profile")
{
    const auto root = scratch("pending-migration-root");
    const auto profile = scratch("pending-migration-profile");
    const auto log_path = profile / "Local Storage" / "leveldb" / "000001.log";
    CHECK(!aimval::consume_pending_migration(root, profile).imported);
    CHECK(!fs::exists(root / "pending-migration.json"));
    std::string log;
    append_batch(log, 1, {{storage_key("al-sensitivity-v1"), value("0.3")}});
    write_text(log_path, log);
    auto preview = aimval::preview_upstream_profile(profile, root);
    aimval::queue_pending_migration(root, preview);
    CHECK(aimval::pending_migration_exists(root));
    aimval::cancel_pending_migration(root);
    CHECK(!aimval::pending_migration_exists(root));
    CHECK(!aimval::consume_pending_migration(root, profile).imported);
    CHECK(!fs::exists(root / "settings.json"));
    aimval::queue_pending_migration(root, preview);
    append_batch(log, 2, {{storage_key("al-sensitivity-v1"), value("0.4")}});
    write_text(log_path, log);
    CHECK_THROWS(aimval::consume_pending_migration(root, profile));
    CHECK(!fs::exists(root / "settings.json"));
    CHECK(!fs::exists(root / "pending-migration.json"));
    preview = aimval::preview_upstream_profile(profile, root);
    aimval::queue_pending_migration(root, preview);
    CHECK(aimval::consume_pending_migration(root, profile).imported);
    CHECK(json::parse(read_text(root / "settings.json")).at("sensitivity").get<double>() ==
          doctest::Approx(0.4));
    CHECK(!aimval::consume_pending_migration(root, profile).imported);
}

TEST_CASE("Missing-only migration preserves current preferences")
{
    const auto root = scratch("migration-missing-only");
    aimval::MigrationPreview preview;
    preview.found = true;
    preview.settings = {{"sensitivity", 0.3}, {"dpi", 1600}, {"video", {{"vsync", true}}},
                        {"rawInput", true}, {"reflex", 2}, {"aim-sky-background-v1", "autumn"},
                        {"unexpected", true}};
    preview.ui = {{"language", "ko"}, {"agent", "test"}, {"unexpected", true},
                  {"skins", {{"Vandal", "new"}, {"Ghost", "other"}}}};
    write_text(root / "settings.json", R"({"sensitivity":0.7})");
    write_text(root / "settings.ui.json", R"({"skins":{"Vandal":"existing"}})");
    preview.playlists = json::array({{{"id", "same"}, {"name", "Same"}, {"items", json::array()}},
                                    {{"id", "new"}, {"name", "New"}, {"items", json::array()}},
                                    {{"id", "new"}, {"name", "Duplicate"}, {"items", json::array()}}});
    write_text(root / "es-playlists-v1.json", R"([{"id":"same","name":"Existing","items":[]}])");
    const auto before = aimval::preview_migration_missing(root, preview);
    CHECK(before.settings.size() == 1);
    CHECK(before.ui.size() == 3);
    CHECK(before.ui.at("skins").size() == 1);
    REQUIRE(before.playlists.size() == 1);
    CHECK(before.playlists[0].at("id") == "new");
    const auto result = aimval::apply_migration_missing(root, preview);
    CHECK(result.imported);
    CHECK(result.playlists_written == 1);
    const auto settings = json::parse(read_text(root / "settings.json"));
    CHECK(settings.at("sensitivity").get<double>() == doctest::Approx(0.7));
    CHECK(settings.at("dpi") == 1600);
    CHECK(!settings.contains("video"));
    CHECK(!settings.contains("rawInput"));
    CHECK(!settings.contains("reflex"));
    CHECK(!settings.contains("aim-sky-background-v1"));
    CHECK(!settings.contains("unexpected"));
    const auto ui = json::parse(read_text(root / "settings.ui.json"));
    CHECK(ui.at("skins").at("Vandal") == "existing");
    CHECK(ui.at("skins").at("Ghost") == "other");
    CHECK(ui.at("language") == "ko");
    CHECK(ui.at("agent") == "test");
    CHECK(!ui.contains("unexpected"));
    CHECK(!aimval::apply_migration_missing(root, preview).imported);

    const auto protected_root = scratch("migration-protected-only");
    aimval::MigrationPreview protected_preview;
    protected_preview.found = true;
    protected_preview.settings = {{"aim-sky-background-v1", "autumn"}, {"unexpected", true}};
    protected_preview.ui = {{"unexpected", true}};
    const auto eligible = aimval::preview_migration_missing(protected_root, protected_preview);
    CHECK(eligible.settings.empty());
    CHECK(eligible.ui.empty());
    CHECK(eligible.playlists.empty());
    const auto protected_result = aimval::apply_migration_missing(protected_root, protected_preview);
    CHECK(!protected_result.imported);
    CHECK(!fs::exists(protected_result.marker));
}

TEST_CASE("Migration preview reports conflicts and unsupported shell settings")
{
    const auto profile = scratch("migration-conflict-profile");
    const auto storage = profile / "Local Storage" / "leveldb";
    std::string log;
    append_batch(log, 1,
                 {{storage_key("al-sensitivity-v1"), value("0.3")},
                  {storage_key("es-mouse-dpi"), value("1600")}});
    write_text(storage / "000001.log", log);
    write_text(profile / "shell-settings.json", R"({"vsync":true})");
    const auto root = scratch("migration-conflict-root");
    write_text(root / "settings.json", R"({"sensitivity":0.7,"dpi":1600})");

    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.conflicts.size() == 1);
    CHECK(preview.conflicts.at(0).at("field") == "sensitivity");
    CHECK(preview.conflicts.at(0).at("current").get<double>() == doctest::Approx(0.7));
    CHECK(preview.conflicts.at(0).at("incoming").get<double>() == doctest::Approx(0.3));
    bool shell_warning = false;
    bool conflict_warning = false;
    for (const auto& warning : preview.warnings) {
        shell_warning |= warning.find("shell-settings.json") != std::string::npos;
        conflict_warning |= warning.find("different sensitivity") != std::string::npos;
    }
    CHECK(shell_warning);
    CHECK(conflict_warning);

    write_text(root / "settings.json", R"({"sensitivity":0.3,"dpi":1600})");
    const auto matched = aimval::preview_upstream_profile(profile, root);
    CHECK(matched.conflicts.empty());
}

#ifdef _WIN32
TEST_CASE("Migration restores the pre-import settings when the UI write fails")
{
    const auto profile = scratch("migration-failure-profile");
    const auto storage = profile / "Local Storage" / "leveldb";
    std::string log;
    append_batch(log, 1,
                 {{storage_key("al-sensitivity-v1"), value("0.3")},
                  {storage_key("aim-ui-lang"), value("ko")}});
    write_text(storage / "000001.log", log);
    const auto root = scratch("migration-failure-root");
    write_text(root / "settings.json", R"({"sensitivity":0.7,"volume":0.5})");
    const auto ui_path = root / "settings.ui.json";
    write_text(ui_path, R"({"language":"en"})");
    REQUIRE(SetFileAttributesW(ui_path.c_str(), FILE_ATTRIBUTE_READONLY));

    const auto preview = aimval::preview_upstream_profile(profile, root);
    CHECK_THROWS(aimval::apply_migration(root, preview));
    SetFileAttributesW(ui_path.c_str(), FILE_ATTRIBUTE_NORMAL);

    const auto settings = json::parse(read_text(root / "settings.json"));
    CHECK(settings.at("sensitivity").get<double>() == doctest::Approx(0.7));
    CHECK(settings.at("volume").get<double>() == doctest::Approx(0.5));
    CHECK(json::parse(read_text(ui_path)).at("language") == "en");
    CHECK(!fs::exists(aimval::migration_marker_path(root)));
}
#endif

TEST_CASE("Migration removes a half import when the backup has no settings files")
{
    const auto profile = scratch("migration-half-profile");
    const auto storage = profile / "Local Storage" / "leveldb";
    std::string log;
    append_batch(log, 1,
                 {{storage_key("al-sensitivity-v1"), value("0.15")},
                  {storage_key("es-mouse-dpi"), value("1600")},
                  {storage_key("aim-ui-lang"), value("ko")}});
    write_text(storage / "000001.log", log);
    const auto root = scratch("migration-half-root");
    // No settings.json before the import and one file in another backup category, so the
    // pre-import backup is written but has an empty settings category. A directory at the UI
    // preferences path makes the second write fail.
    write_text(root / "creator" / "a.json", R"({"item":{},"drill":{}})");
    REQUIRE(fs::create_directories(root / "settings.ui.json"));

    const auto preview = aimval::preview_upstream_profile(profile, root);
    REQUIRE(preview.settings.at("dpi") == 1600);
    REQUIRE(preview.settings.at("sensitivity").get<double>() == doctest::Approx(0.15));
    CHECK_THROWS(aimval::apply_migration(root, preview));

    CHECK(!fs::exists(root / "settings.json"));
    CHECK(fs::is_directory(root / "settings.ui.json"));
    CHECK(!fs::exists(aimval::migration_marker_path(root)));
    const auto backup = backup_path(root, "pre-import");
    REQUIRE(!backup.empty());
    CHECK(fs::exists(backup / "creator" / "a.json"));
    CHECK(!fs::exists(backup / "settings.json"));
}

TEST_CASE("A malformed unrelated draft cannot prevent migration rollback")
{
    const auto root = scratch("migration-bad-draft");
    write_text(root / "creator" / "unfinished.json", "{");
    const std::string before = R"({ "dpi" : 800, "futureKey" : 17 })";
    write_text(root / "settings.json", before);
    const auto playlists = root / "es-playlists-v1.json";
    const std::string before_playlists = R"([ {"id":"keep","items":[]} ])";
    write_text(playlists, before_playlists);
    // Fail the marker write after both settings writes have completed.
    REQUIRE(fs::create_directories(aimval::migration_marker_path(root)));
    MigrationPreview preview;
    preview.found = true;
    preview.settings["dpi"] = 1200;
    preview.ui["language"] = "ja";
    preview.playlists.push_back({{"id", "p1"}, {"name", "New"}, {"items", json::array()}});
    CHECK_THROWS(aimval::apply_migration(root, preview));
    CHECK(read_text(root / "settings.json") == before);
    CHECK(!fs::exists(root / "settings.ui.json"));
    CHECK(read_text(playlists) == before_playlists);
    CHECK(read_text(root / "creator" / "unfinished.json") == "{");
    CHECK(fs::is_directory(aimval::migration_marker_path(root)));
}

TEST_CASE("Process detection matches a running executable without case")
{
#ifdef _WIN32
    CHECK(aimval::process_running("aimval_tests.exe"));
    CHECK(aimval::process_running("AIMVAL_TESTS.EXE"));
#else
    CHECK(aimval::process_running("aimval_tests"));
    CHECK(aimval::process_running("AIMVAL_TESTS"));
#endif
    CHECK(!aimval::process_running("definitely-not-running.exe"));
}

TEST_CASE("Migration preview reports a missing profile without failing")
{
    const auto preview = aimval::preview_upstream_profile(scratch("missing-profile"),
                                                          scratch("missing-root"));
    CHECK(!preview.found);
    CHECK(preview.total_keys == 0);
    CHECK_THROWS(aimval::apply_migration(scratch("missing-root-2"), preview));
}

TEST_CASE("Updates link opens the launcher notes for this build")
{
    CHECK(aimval::updates_uri("") == L"aimval://updates");
    CHECK(aimval::updates_uri("0.1.0-dev.abc123") ==
          L"aimval://updates/0.1.0-dev.abc123");
    CHECK(aimval::updates_uri("bad version").empty());
    CHECK(aimval::updates_uri("../escape").empty());
    CHECK(aimval::updates_uri("0.1.0/extra").empty());

    const auto root = scratch("updates-root");
    write_text(root / "current.json",
               R"({"version":"0.1.0+abc123","slot":"0.1.0+abc123"})");
    fs::create_directories(root / "versions" / "0.1.0+abc123");
    const auto slot = root / "versions" / "0.1.0+abc123";
    // The buttons pass av::executable_folder(), which is this slot folder.
    CHECK(aimval::running_build_version(slot) == "0.1.0+abc123");
    CHECK(aimval::updates_uri(aimval::running_build_version(slot)) ==
          L"aimval://updates/0.1.0+abc123");
    CHECK(aimval::running_build_version(root / "checkout").empty());
    // An executable path is not the folder, so it must not resolve.
    CHECK(aimval::running_build_version(slot / "aimval.exe").empty());
    write_text(root / "current.json", R"({"version":"0.1.0+abc123","slot":"other"})");
    CHECK(aimval::running_build_version(slot).empty());
    write_text(slot / "version.json", R"({"version":"0.1.0+abc123"})");
    CHECK(aimval::running_build_version(slot) == "0.1.0+abc123");
}
