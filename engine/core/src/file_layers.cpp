#include "av/core/file_layers.hpp"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <stdexcept>
#include <cstdlib>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <memory>
#endif

namespace av {
namespace {

std::filesystem::path env_path(const char* name)
{
#ifdef _WIN32
    // Environment keys here are ASCII. Keep path values in their native Windows encoding.
    const std::wstring wide_name(name, name + std::char_traits<char>::length(name));
    wchar_t* value = nullptr;
    std::size_t size = 0;
    if (_wdupenv_s(&value, &size, wide_name.c_str()) != 0 || !value) {
        return {};
    }
    const std::unique_ptr<wchar_t, decltype(&std::free)> owned(value, &std::free);
    return owned.get();
#else
    if (const auto* value = std::getenv(name)) {
        return value;
    }
    return {};
#endif
}

namespace fs = std::filesystem;

bool within_root(const fs::path& root, const fs::path& candidate)
{
    auto child = candidate.begin();
    fs::path prefix;
    for (auto part = root.begin(); part != root.end(); ++part) {
        if (child == candidate.end()) return false;
        prefix /= *child++;
    }
    if (prefix == root) return true;
#ifdef _WIN32
    // Filesystems can preserve case or enable per-directory case sensitivity.
    // Compare existing directory identity instead of folding native spelling.
    std::error_code error;
    return fs::equivalent(root, prefix, error) && !error;
#else
    return false;
#endif
}

bool missing_path(const std::error_code& error)
{
    return error == std::errc::no_such_file_or_directory;
}

struct ManagedAssetStage {
    fs::path directory;
    ~ManagedAssetStage() {
        if (!directory.empty()) {
            std::error_code ignored;
            fs::remove_all(directory, ignored);
        }
    }
    void create(const fs::path& parent) {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            const auto folder = parent /
                (".aimval-write-" + std::to_string(nonce) + "-" + std::to_string(attempt));
            std::error_code error;
            if (fs::create_directory(folder, error)) {
                directory = folder;
                return;
            }
            if (error && error != std::errc::file_exists)
                throw fs::filesystem_error("Cannot stage managed asset", folder, error);
        }
        throw std::runtime_error("Cannot create managed asset staging directory");
    }
};

bool unsafe_component(const fs::path& part)
{
    if (part.empty() || part == "." || part == "..") return true;
    const auto& native = part.native();
    if (native.back() == '.' || native.back() == ' ') return true;
    for (const auto c : native)
        if (static_cast<unsigned>(c) < 32u || c == ':' || c == '\\' || c == '<' ||
            c == '>' || c == '"' || c == '|' || c == '?' || c == '*') return true;

    // DOS device aliases also match extensions, mixed case and superscript
    // digits. Test the UTF-8 stem on every platform so imported names stay
    // safe when moved between Linux and Windows.
    auto stem = part.u8string();
    if (const auto dot = stem.find(u8'.'); dot != stem.npos) stem.resize(dot);
    while (!stem.empty() && stem.back() == u8' ') stem.pop_back();
    for (auto& c : stem) if (c >= u8'a' && c <= u8'z') c -= u8'a' - u8'A';
    if (stem == u8"CON" || stem == u8"PRN" || stem == u8"AUX" || stem == u8"NUL" ||
        stem == u8"CONIN$" || stem == u8"CONOUT$" || stem == u8"CLOCK$") return true;
    if (stem.starts_with(u8"COM") || stem.starts_with(u8"LPT")) {
        const auto number = std::u8string_view(stem).substr(3);
        if ((number.size() == 1 && number[0] >= u8'1' && number[0] <= u8'9') ||
            number == u8"\u00b9" || number == u8"\u00b2" || number == u8"\u00b3") return true;
    }
    return false;
}

}

bool valid_asset_relative_path(const std::filesystem::path& relative_path)
{
    using Path = std::filesystem::path;
    if (relative_path.empty() || relative_path.has_root_path() ||
        relative_path.native().find(Path::value_type{}) != Path::string_type::npos ||
        relative_path != relative_path.lexically_normal()) return false;
    try {
        return std::none_of(relative_path.begin(), relative_path.end(), unsafe_component);
    } catch (const fs::filesystem_error&) {
        return false;
    }
}

std::optional<std::filesystem::path> managed_asset_destination(
    const std::filesystem::path& root, const std::filesystem::path& relative_path)
{
    if (root.empty() || !valid_asset_relative_path(relative_path)) return std::nullopt;
    std::error_code error;
    const auto absolute_root = fs::absolute(root, error);
    if (error) return std::nullopt;
    const auto canonical_root = fs::weakly_canonical(absolute_root, error);
    if (error || canonical_root.empty()) return std::nullopt;

    auto current = canonical_root;
    for (auto it = relative_path.begin(); it != relative_path.end(); ++it) {
        const bool leaf = std::next(it) == relative_path.end();
        const auto candidate = current / *it;
        // lstat-like check is important: weakly_canonical alone can silently
        // leave a dangling link in the missing suffix and later follow it.
        const auto state = fs::symlink_status(candidate, error);
        if (error && !missing_path(error)) return std::nullopt;
        error.clear();
        if (state.type() == fs::file_type::not_found) {
            current = candidate;
            continue;
        }
        if (!fs::exists(state)) return std::nullopt;
        // Resolve existing ancestors, including Windows junctions. An
        // unresolved reparse point fails closed instead of trusting the text.
        const auto resolved = fs::canonical(candidate, error);
        if (error || !within_root(canonical_root, resolved)) return std::nullopt;
        if (leaf) {
            // Preserve the requested ID, even for a legitimate in-root alias.
            // Managed replacements rename this name rather than writing
            // through the link to the old target.
            if (!fs::is_regular_file(resolved, error) || error) return std::nullopt;
            return candidate;
        }
        if (!fs::is_directory(resolved, error) || error) return std::nullopt;
        current = resolved;
    }
    return current;
}

void write_managed_asset_file(const std::filesystem::path& root,
    const std::filesystem::path& relative_path,
    const std::function<void(const std::filesystem::path&)>& writer)
{
    const auto destination = managed_asset_destination(root, relative_path);
    if (!destination) throw std::runtime_error("Invalid managed asset destination");
    fs::create_directories(destination->parent_path());
    // Recheck after creating directories. This is an ordinary workspace
    // guard, not a sandbox against a concurrent malicious local process.
    if (managed_asset_destination(root, relative_path) != destination)
        throw std::runtime_error("Managed asset destination changed");

    ManagedAssetStage stage;
    stage.create(destination->parent_path());
    const auto temporary = stage.directory / "file";
    writer(temporary);
    if (managed_asset_destination(root, relative_path) != destination)
        throw std::runtime_error("Managed asset destination changed");
    // Replace the name, not the existing inode (which may be hard-linked).
    fs::rename(temporary, *destination);
}

bool copy_new_managed_asset_file(const std::filesystem::path& root,
    const std::filesystem::path& relative_path, const std::filesystem::path& source)
{
    const auto destination = managed_asset_destination(root, relative_path);
    if (!destination) throw std::runtime_error("Invalid managed asset destination");
    std::error_code error;
    if (fs::exists(fs::symlink_status(*destination, error))) return false;
    if (!fs::is_directory(destination->parent_path(), error)) {
        fs::create_directories(destination->parent_path());
        if (managed_asset_destination(root, relative_path) != destination)
            throw std::runtime_error("Managed asset destination changed");
    }
#ifdef _WIN32
    // Without an overwrite option the create is exclusive (CopyFileW with bFailIfExists),
    // and CopyFileW deletes its own partial file when the copy fails.
    error.clear();
    if (fs::copy_file(source, *destination, fs::copy_options::none, error)) return true;
    if (error == std::errc::file_exists) return false;
    throw fs::filesystem_error("Cannot copy managed asset", source, *destination, error);
#else
    // A POSIX copy failure can leave a partial file. Keep it in our staging
    // directory until complete, then publish the name exclusively on the same
    // filesystem. Never remove the destination: another writer may own it.
    ManagedAssetStage stage;
    stage.create(destination->parent_path());
    const auto temporary = stage.directory / "file";
    error.clear();
    if (!fs::copy_file(source, temporary, fs::copy_options::none, error))
        throw fs::filesystem_error("Cannot stage managed asset copy", source, temporary, error);
    if (managed_asset_destination(root, relative_path) != destination)
        throw std::runtime_error("Managed asset destination changed");
    error.clear();
    fs::create_hard_link(temporary, *destination, error);
    if (!error) return true;
    if (error == std::errc::file_exists) return false;
    throw fs::filesystem_error("Cannot publish managed asset", temporary, *destination, error);
#endif
}

std::filesystem::path pack_root(const std::filesystem::path& data_root)
{
    auto root = env_path("AIMVAL_PACK_ROOT");
    return root.empty() ? data_root / "content" : root;
}

std::filesystem::path data_file(const std::filesystem::path& root,
                                const std::filesystem::path& relative_path)
{
    const auto direct = root / relative_path;
    return direct;
}

std::filesystem::path map_rope_sidecar(const std::filesystem::path& content_root,
                                       const std::filesystem::path& collision_file)
{
    constexpr std::string_view suffix = ".collision.json";
    const auto filename = collision_file.filename().string();
    if (!filename.ends_with(suffix)) return {};
    const auto rope = std::filesystem::path("aim-maps") /
        (filename.substr(0, filename.size() - suffix.size()) + ".ropes.json");
    return FileLayers::upward(content_root).resolve(rope).value_or(std::filesystem::path{});
}

FileLayers::FileLayers(std::vector<std::filesystem::path> roots)
{
    // Callers walk upward with repeated env roots and missing dirs; keep existing ones once.
    roots_.reserve(roots.size());
    canonical_roots_.reserve(roots.size());
    for (auto& root : roots) {
        if (root.empty()) continue;
        std::error_code error;
        if (!std::filesystem::is_directory(root, error)) continue;
        if (std::find(roots_.begin(), roots_.end(), root) != roots_.end()) continue;
        auto canonical = std::filesystem::canonical(root, error);
        if (error) continue;
        canonical_roots_.push_back(std::move(canonical));
        roots_.push_back(std::move(root));
    }
}

FileLayers FileLayers::from_content(const std::filesystem::path& repo_root)
{
    auto upstream = env_path("AIMVAL_UPSTREAM");
    if (upstream.empty()) {
        upstream = repo_root / ".upstream" / "open-aim";
    }
    // A client started without the launcher still finds the repo's local asset layer.
    auto assets = env_path("AIMVAL_ASSETS");
    std::error_code error;
    if (assets.empty() && std::filesystem::is_directory(repo_root / "assets-local", error)) {
        assets = repo_root / "assets-local";
    }
    return FileLayers({
                       repo_root / "data" / "overrides", assets,
                       upstream / "app" / "site", upstream / "base",
                       upstream / "app"});
}

FileLayers FileLayers::upward(const std::filesystem::path& repo_root)
{
    std::vector<std::filesystem::path> roots;
    for (auto dir = repo_root; !dir.empty(); dir = dir.parent_path()) {
        auto layers = from_content(dir);
        roots.insert(roots.end(), layers.roots_.begin(), layers.roots_.end());
        if (dir == dir.root_path()) {
            break;
        }
    }
    return FileLayers(std::move(roots));
}

std::optional<std::filesystem::path> FileLayers::resolve(
    const std::filesystem::path& relative_path) const
{
    using Path = std::filesystem::path;
    if (relative_path.empty() || relative_path.has_root_path() ||
        relative_path.native().find(Path::value_type{}) != Path::string_type::npos) {
        return std::nullopt;
    }
    const auto normalized = relative_path.lexically_normal();
    if (!valid_asset_relative_path(normalized)) return std::nullopt;
    for (const auto& root : canonical_roots_) {
        std::error_code error;
        const auto candidate = root / normalized;
        if (!std::filesystem::is_regular_file(candidate, error) || error) continue;
        auto resolved = std::filesystem::canonical(candidate, error);
        if (error) continue;
        // A configured root may itself be a symlink, and developers can
        // explicitly add another asset root. An alias cannot extend that
        // declared set of roots to arbitrary files on disk.
        if (std::ranges::any_of(canonical_roots_, [&](const auto& allowed) {
                return within_root(allowed, resolved);
            })) return resolved;
    }
    return std::nullopt;
}

}
