#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

namespace av {

[[nodiscard]] std::filesystem::path pack_root(const std::filesystem::path& data_root);
[[nodiscard]] std::filesystem::path data_file(const std::filesystem::path& root,
                                               const std::filesystem::path& relative_path);

// Explicitly resolve a map's configured rope sidecar independently of the
// collision file's directory. Empty means the raw loader keeps its fallback.
[[nodiscard]] std::filesystem::path map_rope_sidecar(const std::filesystem::path& content_root,
                                                       const std::filesystem::path& collision_file);

// Asset names are portable relative paths, not platform-specific device or ADS
// aliases. Callers may lexically normalize their own trusted path first.
[[nodiscard]] bool valid_asset_relative_path(const std::filesystem::path& relative_path);

// Resolve a destination under an explicitly selected content root. Existing
// aliases are followed only when they stay within that root; escaping or
// dangling links are rejected. The returned path retains its requested
// filename and has its existing parent links resolved. Publish replacements
// by renaming the requested leaf, not writing through it.
// This prevents pre-existing link escapes, not races with concurrent renames.
[[nodiscard]] std::optional<std::filesystem::path> managed_asset_destination(
    const std::filesystem::path& root, const std::filesystem::path& relative_path);

// Publish a replacement without truncating an existing hard-linked file.
// The writer receives a fresh staging file in a newly created directory.
void write_managed_asset_file(const std::filesystem::path& root,
    const std::filesystem::path& relative_path,
    const std::function<void(const std::filesystem::path&)>& writer);

// Create a managed file exclusively: Windows copies directly; other platforms stage
// before atomic no-replace publication (requires hard-link support on the destination FS).
// Returns false and changes nothing if the name is taken, even by a concurrent writer.
// A failed copy throws and leaves no partial destination.
bool copy_new_managed_asset_file(const std::filesystem::path& root,
    const std::filesystem::path& relative_path, const std::filesystem::path& source);

class FileLayers {
public:
    explicit FileLayers(std::vector<std::filesystem::path> roots);

    // Uses .upstream/open-aim under repo_root when AIMVAL_UPSTREAM is unset.
    [[nodiscard]] static FileLayers from_content(const std::filesystem::path& repo_root);

    // Union of from_content for repo_root and every ancestor. A client launched from build/
    // still finds the repo's assets-local, content overrides and .upstream layers.
    [[nodiscard]] static FileLayers upward(const std::filesystem::path& repo_root);

    [[nodiscard]] const std::vector<std::filesystem::path>& roots() const { return roots_; }

    [[nodiscard]] std::optional<std::filesystem::path> resolve(
        const std::filesystem::path& relative_path) const;

private:
    std::vector<std::filesystem::path> roots_, canonical_roots_;
};

}
