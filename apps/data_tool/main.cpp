// Player data maintenance without a window: backups, export, import and the openVaim migration.
#include "migration.hpp"
#include "player_data.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

struct Options {
    fs::path root = aimval::player_data_root();
    fs::path profile = aimval::upstream_profile_root();
    fs::path target;
    std::string reason = "manual";
    std::string version = "0.1.0";
    unsigned categories = aimval::categories(aimval::PlayerCategory::all);
    bool force{};
};

unsigned parse_categories(std::string_view text)
{
    if (text == "all") return aimval::categories(aimval::PlayerCategory::all);
    unsigned result = 0;
    for (;;) {
        const auto comma = text.find(',');
        const auto name = std::string(text.substr(0, comma));
        if (name == "settings") result |= aimval::categories(aimval::PlayerCategory::settings);
        else if (name == "history") result |= aimval::categories(aimval::PlayerCategory::history);
        else if (name == "creator") result |= aimval::categories(aimval::PlayerCategory::creator);
        else if (name == "duels") result |= aimval::categories(aimval::PlayerCategory::duels);
        else throw std::runtime_error("Unknown category: " + name);
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma + 1);
    }
    return result;
}

// Keep directory arguments wide all the way to std::filesystem. Only textual
// options are converted to UTF-8 for the JSON output and command parser.
std::string argument_text(const wchar_t* value)
{
    const auto utf8 = fs::path(value).u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}

Options parse(int argc, wchar_t** argv)
{
    Options options;
    const std::wstring_view command(argv[1]);
    for (int i = 2; i < argc; ++i) {
        const auto flag = argument_text(argv[i]);
        const auto next = [&]() -> const wchar_t* {
            if (++i >= argc || !*argv[i] || std::wstring_view(argv[i]).starts_with(L"--")) {
                throw std::runtime_error("Missing value for " + flag);
            }
            return argv[i];
        };
        if (flag == "--root") options.root = fs::path(next());
        else if (flag == "--profile") options.profile = fs::path(next());
        else if (flag == "--reason") {
            options.reason = argument_text(next());
            const auto valid = !options.reason.empty() && options.reason.size() <= 48 &&
                options.reason.front() != '.' &&
                options.reason.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                    std::string::npos;
            if (!valid) {
                throw std::runtime_error(
                    "--reason must use letters, digits, hyphen or underscore");
            }
        } else if (flag == "--version") options.version = argument_text(next());
        else if (flag == "--categories") options.categories = parse_categories(argument_text(next()));
        else if (flag == "--force") options.force = true;
        else if ((command == L"export" || command == L"import") && options.target.empty() &&
                 !flag.empty() && !flag.starts_with("--")) {
            options.target = fs::path(argv[i]);
        } else throw std::runtime_error("Unknown option: " + flag);
    }
    return options;
}

json describe(const aimval::PlayerFile& file)
{
    return {{"path", file.path}, {"bytes", file.bytes}, {"sha256", file.sha256}};
}

int run(std::string_view command, const Options& options)
{
    if (command == "backup") {
        const auto path = aimval::create_player_backup(options.root, options.reason);
        std::cout << json{{"backup", aimval::utf8_path(path)}}.dump(2) << '\n';
        return 0;
    }
    if (command == "backups") {
        json list = json::array();
        for (const auto& backup : aimval::list_player_backups(options.root)) {
            list.push_back({{"path", aimval::utf8_path(backup.path)},
                            {"reason", backup.reason},
                            {"createdUtc", backup.created_utc},
                            {"valid", backup.valid},
                            {"skipped", backup.skipped},
                            {"error", backup.error}});
        }
        std::cout << list.dump(2) << '\n';
        return 0;
    }
    if (command == "export") {
        if (options.target.empty()) throw std::runtime_error("export needs a destination folder");
        const auto manifest = aimval::export_player_bundle(options.root, options.target,
                                                           options.categories, options.version);
        std::cout << json{{"manifest", aimval::utf8_path(manifest)}}.dump(2) << '\n';
        return 0;
    }
    if (command == "import") {
        if (options.target.empty()) {
            throw std::runtime_error("import needs an export or backup folder");
        }
        const auto bundle = aimval::validate_player_bundle(options.target);
        json files = json::array();
        for (const auto& file : bundle.files) {
            if (aimval::category_of_path(file.path) & options.categories) {
                files.push_back(describe(file));
            }
        }
        aimval::restore_player_bundle(options.root, bundle, options.categories);
        std::cout << json{{"restored", aimval::utf8_path(bundle.directory)},
                          {"files", std::move(files)}}.dump(2) << '\n';
        return 0;
    }
    if (command == "migrate-preview") {
        const auto preview = aimval::preview_upstream_profile(options.profile, options.root);
        std::cout << json{{"source", aimval::utf8_path(preview.source)},
                          {"found", preview.found},
                          {"applied", preview.applied},
                          {"totalKeys", preview.total_keys},
                          {"recognized", preview.recognized},
                          {"skipped", preview.skipped},
                          {"indexedDatabases", preview.indexed_databases},
                          {"playlistsToAdd", preview.playlists.size()},
                          {"playlistsSkipped", preview.playlists_skipped},
                          {"runsToAdd", preview.runs.size()},
                          {"runsSkipped", preview.runs_skipped},
                          {"draftsToAdd", preview.drafts.size()},
                          {"draftsSkipped", preview.drafts_skipped},
                          {"historyToAdd", preview.history.size()},
                          {"historySkipped", preview.history_skipped},
                          {"settings", preview.settings},
                          {"ui", preview.ui},
                          {"conflicts", preview.conflicts},
                          {"warnings", preview.warnings}}.dump(2) << '\n';
        return 0;
    }
    if (command == "migrate-apply") {
        const auto preview = aimval::preview_upstream_profile(options.profile, options.root);
        const auto result = aimval::apply_migration(options.root, preview, options.force);
        std::cout << json{{"imported", result.imported},
                          {"settingsWritten", result.settings_written},
                          {"uiWritten", result.ui_written},
                          {"playlistsWritten", result.playlists_written},
                          {"runsWritten", result.runs_written},
                          {"draftsWritten", result.drafts_written},
                          {"historyWritten", result.history_written},
                          {"marker", aimval::utf8_path(result.marker)}}.dump(2) << '\n';
        return 0;
    }
    throw std::runtime_error(
        "Use backup, backups, export, import, migrate-preview or migrate-apply.");
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** arguments)
#endif
{
    try {
#ifndef _WIN32
        std::vector<std::wstring> wide;
        for (int i = 0; i < argc; ++i) wide.push_back(std::filesystem::path(arguments[i]).wstring());
        std::vector<wchar_t*> pointers;
        for (auto& argument : wide) pointers.push_back(argument.data());
        wchar_t** argv = pointers.data();
#endif
        if (argc < 2) {
            std::cerr << "aimval_data_tool backup|backups|export|import|migrate-preview|"
                         "migrate-apply [options]\n";
            return 2;
        }
        return run(argument_text(argv[1]), parse(argc, argv));
    } catch (const std::exception& error) {
        std::cerr << "aimval_data_tool: " << error.what() << '\n';
        return 1;
    }
}
