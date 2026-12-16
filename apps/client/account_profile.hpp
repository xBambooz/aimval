#pragma once

#include <nlohmann/json.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace aimval {

inline std::string account_trim(std::string_view value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return std::string(value.substr(first, last - first + 1));
}

// Matches the lobby display name rule: 1 to 24 characters, no control characters.
inline bool valid_account_display_name(std::string_view value)
{
    const auto trimmed = account_trim(value);
    if (trimmed.empty()) return false;
    std::size_t count = 0;
    for (std::size_t i = 0; i < trimmed.size();) {
        const auto byte = static_cast<unsigned char>(trimmed[i]);
        if (byte < 0x20 || byte == 0x7f) return false;
        std::size_t width = 1;
        if ((byte & 0xe0) == 0xc0) width = 2;
        else if ((byte & 0xf0) == 0xe0) width = 3;
        else if ((byte & 0xf8) == 0xf0) width = 4;
        if (i + width > trimmed.size()) return false;
        for (std::size_t j = 1; j < width; ++j)
            if ((static_cast<unsigned char>(trimmed[i + j]) & 0xc0) != 0x80) return false;
        if (width == 3 && static_cast<unsigned char>(trimmed[i]) == 0xe2 &&
            static_cast<unsigned char>(trimmed[i + 1]) == 0x80 &&
            (static_cast<unsigned char>(trimmed[i + 2]) == 0xa8 ||
             static_cast<unsigned char>(trimmed[i + 2]) == 0xa9)) return false;
        ++count;
        i += width;
    }
    return count >= 1 && count <= 24;
}

inline void normalize_account_profile_fields(std::string& field, std::size_t max_bytes)
{
    field = account_trim(field);
    if (field.size() > max_bytes) field.resize(max_bytes);
}

struct AccountProfile {
    std::string discord_id;
    std::string username;
    std::string global_name;
    std::string discord_avatar;
    std::string display_name_override;
    std::string avatar_file;
    bool first_launch_seen{};
    bool signed_in{};

    [[nodiscard]] std::string effective_name() const
    {
        if (!display_name_override.empty()) return display_name_override;
        if (!global_name.empty()) return global_name;
        if (!username.empty()) return username;
        return "Player";
    }

    [[nodiscard]] std::string initials() const
    {
        const auto name = effective_name();
        std::string result;
        bool start = true;
        for (const unsigned char character : name) {
            if (character < 0x80) {
                if (start && std::isalnum(character)) {
                    result.push_back(static_cast<char>(character >= 'a' && character <= 'z'
                        ? character - 'a' + 'A' : character));
                    if (result.size() == 2) break;
                }
                start = character == ' ' || character == '_' || character == '-' || character == '.';
            }
        }
        if (result.empty()) result = "AV";
        return result;
    }

    void normalize()
    {
        discord_id = account_trim(discord_id);
        if (discord_id.find_first_not_of(
                "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") !=
            std::string::npos) discord_id.clear();
        if (discord_id.size() > 24) discord_id.resize(24);
        normalize_account_profile_fields(username, 64);
        normalize_account_profile_fields(global_name, 64);
        discord_avatar = account_trim(discord_avatar);
        if (discord_avatar.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
            std::string::npos) discord_avatar.clear();
        if (discord_avatar.size() > 128) discord_avatar.resize(128);
        display_name_override = account_trim(display_name_override);
        if (!display_name_override.empty() && !valid_account_display_name(display_name_override))
            display_name_override.clear();
        avatar_file = account_trim(avatar_file);
        if (avatar_file.find_first_of("\\/:*?\"<>|") != std::string::npos ||
            avatar_file == "." || avatar_file == "..") avatar_file.clear();
        if (avatar_file.size() > 128) avatar_file.resize(128);
        if (discord_id.empty()) signed_in = false;
    }

    void apply_lobby_profile(const nlohmann::json& profile)
    {
        if (!profile.is_object()) return;
        const auto text = [&](const char* key) {
            return profile.contains(key) && profile.at(key).is_string()
                ? profile.at(key).get<std::string>() : std::string{};
        };
        auto id = text("discordId");
        if (id.empty()) id = text("id");
        if (!id.empty() && id.size() <= 24 &&
            id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") ==
                std::string::npos)
            discord_id = id;
        auto user = text("username");
        auto global = text("globalName");
        auto avatar = text("discordAvatar");
        if (user.empty() && global.empty()) {
            const auto fallback = text("name");
            user = fallback;
        }
        username = account_trim(user);
        if (username.size() > 64) username.resize(64);
        global_name = account_trim(global);
        if (global_name.size() > 64) global_name.resize(64);
        discord_avatar = account_trim(avatar);
        if (discord_avatar.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
            std::string::npos) discord_avatar.clear();
        if (discord_avatar.size() > 128) discord_avatar.resize(128);
        signed_in = true;
        normalize();
    }

    void sign_out()
    {
        discord_id.clear();
        username.clear();
        global_name.clear();
        discord_avatar.clear();
        signed_in = false;
    }

    [[nodiscard]] nlohmann::json to_json() const
    {
        return {
            {"discordId", discord_id},
            {"username", username},
            {"globalName", global_name},
            {"discordAvatar", discord_avatar},
            {"displayName", display_name_override},
            {"avatarFile", avatar_file},
            {"firstLaunchSeen", first_launch_seen},
        };
    }

    static AccountProfile from_json(const nlohmann::json& document)
    {
        AccountProfile profile;
        if (!document.is_object()) return profile;
        const auto text = [&](const char* key) {
            return document.contains(key) && document.at(key).is_string()
                ? document.at(key).get<std::string>() : std::string{};
        };
        profile.discord_id = text("discordId");
        profile.username = text("username");
        profile.global_name = text("globalName");
        profile.discord_avatar = text("discordAvatar");
        profile.display_name_override = text("displayName");
        profile.avatar_file = text("avatarFile");
        profile.first_launch_seen = document.contains("firstLaunchSeen") &&
            document.at("firstLaunchSeen").is_boolean() &&
            document.at("firstLaunchSeen").get<bool>();
        profile.signed_in = !profile.discord_id.empty();
        profile.normalize();
        return profile;
    }
};

inline std::filesystem::path account_profile_path(const std::filesystem::path& directory)
{
    return directory / L"account.json";
}

inline std::filesystem::path account_token_path(const std::filesystem::path& directory)
{
    return directory / L"account.token";
}

inline bool write_account_file(const std::filesystem::path& path, const void* data, std::size_t size)
{
    if (path.empty()) return false;
    std::error_code failure;
    std::filesystem::create_directories(path.parent_path(), failure);
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        output.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        output.close();
        if (!output) {
            std::filesystem::remove(temporary, failure);
            return false;
        }
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, failure);
        return false;
    }
    return true;
}

inline bool read_account_file(const std::filesystem::path& path, std::vector<unsigned char>& bytes)
{
    bytes.clear();
    if (path.empty()) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return input.good() || input.eof();
}

inline AccountProfile load_account_profile(const std::filesystem::path& directory)
{
    std::vector<unsigned char> bytes;
    if (!read_account_file(account_profile_path(directory), bytes) || bytes.empty())
        return AccountProfile{};
    auto document = nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);
    if (document.is_discarded()) return AccountProfile{};
    return AccountProfile::from_json(document);
}

inline bool save_account_profile(const std::filesystem::path& directory, const AccountProfile& profile)
{
    if (directory.empty()) return false;
    AccountProfile normalized = profile;
    normalized.normalize();
    const auto text = normalized.to_json().dump(2) + "\n";
    return write_account_file(account_profile_path(directory), text.data(), text.size());
}

// Stores the lobby session token encrypted for the current Windows user with DPAPI.
struct TokenStore {
    static bool save(const std::filesystem::path& path, std::string_view token)
    {
        if (path.empty() || token.empty()) return false;
        DATA_BLOB input{static_cast<DWORD>(token.size()),
                        reinterpret_cast<BYTE*>(const_cast<char*>(token.data()))};
        DATA_BLOB output{};
        if (!CryptProtectData(&input, L"AimVal account session", nullptr, nullptr, nullptr,
                              CRYPTPROTECT_UI_FORBIDDEN, &output)) return false;
        const bool written = write_account_file(
            path, output.pbData, static_cast<std::size_t>(output.cbData));
        LocalFree(output.pbData);
        return written;
    }

    static std::string load(const std::filesystem::path& path)
    {
        std::vector<unsigned char> bytes;
        if (!read_account_file(path, bytes) || bytes.empty()) return {};
        DATA_BLOB input{static_cast<DWORD>(bytes.size()), bytes.data()};
        DATA_BLOB output{};
        if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                                CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
        std::string token(reinterpret_cast<const char*>(output.pbData), output.cbData);
        LocalFree(output.pbData);
        return token;
    }

    static bool remove(const std::filesystem::path& path)
    {
        if (path.empty()) return true;
        std::error_code failure;
        std::filesystem::remove(path, failure);
        return !failure;
    }
};

}
