#pragma once

#include "installer.hpp"

#include <algorithm>

namespace av::installer {

inline constexpr auto release_proof_name = ".aimval-release-proof.json";

inline std::string fold_release_path(std::string_view path) {
    std::string folded(path);
    for (auto& c : folded) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return folded;
}

inline bool runtime_binary(std::string_view path) {
    const auto folded = fold_release_path(path);
    return folded.ends_with(".exe") || folded.ends_with(".dll");
}

inline bool root_loader_binary(std::string_view path) {
    const auto folded = fold_release_path(path);
    return folded.ends_with(".dll") || folded == "aimval.exe" ||
        folded == "aimval_import.exe" || folded == "aimval_quick_host.exe";
}

enum class ExtraRuntimeFile { none, warn_dll, reject_managed_executable };

inline bool signed_game_binary(const Manifest& manifest, std::string_view path) {
    return std::ranges::any_of(manifest.files, [&](const File& file) {
        return fold_release_path(file.path) == fold_release_path(path);
    });
}

inline ExtraRuntimeFile extra_runtime_file(const Manifest& manifest, std::string_view path) {
    if (signed_game_binary(manifest, path)) return ExtraRuntimeFile::none;
    if (fold_release_path(path).ends_with(".dll")) return ExtraRuntimeFile::warn_dll;
    return root_loader_binary(path) ? ExtraRuntimeFile::reject_managed_executable : ExtraRuntimeFile::none;
}

inline bool unchanged_runtime_layout(bool valid, const std::vector<std::filesystem::path>& expected,
                                     const std::vector<std::filesystem::path>& actual) {
    return valid && expected == actual;
}

inline std::wstring unverified_dll_warning(const std::vector<std::wstring>& names) {
    std::wstring message = L"AimVal's signed runtime files passed verification, but extra DLLs are unverified."
        L" This launch is not fully verified. Extra DLLs may modify the game or compromise safety."
        L" Continue only if you trust them.\n\n";
    const auto count = std::min<std::size_t>(names.size(), 6);
    for (std::size_t i = 0; i < count; ++i) message += L"• " + names[i] + L"\n";
    if (names.size() > count) message += L"and " + std::to_wstring(names.size() - count) + L" more.\n";
    return message;
}

// current.json routes the launcher to a slot; only the exact signed pair authenticates
// the selected channel, release version, content commit and runtime file identities.
inline Manifest verify_release_proof(std::string_view signed_channels, std::string_view signed_manifest,
                                     std::string_view channel, std::string_view version,
                                     std::string_view content, std::string_view key) {
    const auto channels = read_channels(signed_channels, key);
    auto manifest = read_manifest(signed_manifest, key);
    const auto selected = channels.find(std::string(channel));
    if (selected == channels.end() || selected->second != version || manifest.version != version ||
        manifest.upstream_commit != content || !manifest.launcher ||
        !signed_game_binary(manifest, "aimval.exe")) {
        throw std::runtime_error("Installed release identity does not match the signed channel and manifest.");
    }
    return manifest;
}

template<typename Match>
bool runtime_files_match(const Manifest& manifest, Match match) {
    return std::ranges::all_of(manifest.files, [&](const File& file) {
        return !runtime_binary(file.path) || match(file);
    });
}

}
