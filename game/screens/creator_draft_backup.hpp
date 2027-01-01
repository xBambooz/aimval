#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

namespace aimval {

// The caller must first atomically save the current draft to its normal path.
// Copy it to the existing Import drill recovery directory, without overwriting
// a previous backup even if two saves have the same clock stamp.
[[nodiscard]] inline std::filesystem::path copy_creator_draft_backup(
    const std::filesystem::path& folder, std::int64_t stamp)
{
    namespace fs = std::filesystem;
    const auto source = folder / "draft.json";
    const auto backups = folder / "drafts";
    fs::create_directories(backups);
    for (unsigned suffix = 0; suffix < 100; ++suffix) {
        auto name = "draft-" + std::to_string(stamp);
        if (suffix) name += "-" + std::to_string(suffix);
        const auto target = backups / (name + ".json");
        std::error_code error;
        if (fs::copy_file(source, target, fs::copy_options::none, error)) return target;
        if (error == std::errc::file_exists) continue;
        // A failed or incomplete backup must never authorize replacement.
        if (!error) error = std::make_error_code(std::errc::io_error);
        throw fs::filesystem_error("Could not create a recovery draft", source, target, error);
    }
    throw fs::filesystem_error("Too many recovery drafts with this timestamp", source, backups,
                               std::make_error_code(std::errc::file_exists));
}

} // namespace aimval
