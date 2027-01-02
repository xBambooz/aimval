#pragma once
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace av::installer {
struct NotesVersion {
    std::string version;
    std::string notes;
};

// Negative when left is older, positive when left is newer, zero when equal.
inline int compare_versions(std::string_view left, std::string_view right)
{
    const auto split = [](std::string_view value) {
        const auto dash = value.find('-');
        if (dash == value.npos) return std::pair{value, std::string_view{}};
        return std::pair{value.substr(0, dash), value.substr(dash + 1)};
    };
    const auto [left_base, left_suffix] = split(left);
    const auto [right_base, right_suffix] = split(right);
    const auto parts = [](std::string_view base) {
        std::vector<std::string_view> result;
        for (std::size_t start = 0; start <= base.size();) {
            const auto dot = base.find('.', start);
            const auto end = dot == base.npos ? base.size() : dot;
            result.push_back(base.substr(start, end - start));
            if (end == base.size()) break;
            start = end + 1;
        }
        return result;
    };
    const auto numeric = [](std::string_view value, std::size_t& next) {
        if (value.empty()) return false;
        for (std::size_t i = 0; i < value.size(); ++i)
            if (value[i] < '0' || value[i] > '9') return false;
        next = 0;
        while (next + 1 < value.size() && value[next] == '0') ++next;
        return true;
    };
    const auto left_parts = parts(left_base);
    const auto right_parts = parts(right_base);
    const auto count = std::max(left_parts.size(), right_parts.size());
    for (std::size_t i = 0; i < count; ++i) {
        const auto left_part = i < left_parts.size() ? left_parts[i] : std::string_view("0");
        const auto right_part = i < right_parts.size() ? right_parts[i] : std::string_view("0");
        std::size_t left_digits = 0, right_digits = 0;
        const bool left_number = numeric(left_part, left_digits);
        const bool right_number = numeric(right_part, right_digits);
        if (left_number && right_number) {
            const auto left_trimmed = left_part.substr(left_digits);
            const auto right_trimmed = right_part.substr(right_digits);
            if (left_trimmed.size() != right_trimmed.size())
                return left_trimmed.size() < right_trimmed.size() ? -1 : 1;
            if (left_trimmed != right_trimmed) return left_trimmed < right_trimmed ? -1 : 1;
        } else if (left_part != right_part) {
            return left_part < right_part ? -1 : 1;
        }
    }
    if (left_suffix.empty() != right_suffix.empty()) return left_suffix.empty() ? 1 : -1;
    if (left_suffix == right_suffix) return 0;
    return left_suffix < right_suffix ? -1 : 1;
}

// Keep the newest version at the back so scrolling only opens files for the next page.
inline std::vector<std::string> pending_notes(const std::filesystem::path& directory, std::string_view shown)
{
    std::vector<std::string> versions;
    std::error_code failure;
    if (!std::filesystem::is_directory(directory, failure)) return versions;
    const auto allowed = [](std::string_view version) {
        if (version.empty()) return false;
        for (const char character : version) {
            const bool ok = (character >= '0' && character <= '9') ||
                (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                character == '.' || character == '-' || character == '_' || character == '+';
            if (!ok) return false;
        }
        return true;
    };
    for (std::filesystem::directory_iterator it(directory, failure), end;
         !failure && it != end; it.increment(failure)) {
        std::error_code ignored;
        if (!it->is_regular_file(ignored) || it->path().extension() != L".json") continue;
        const auto version = it->path().stem().string();
        if (!allowed(version) || version == shown || (!shown.empty() && compare_versions(version, shown) > 0)) continue;
        versions.push_back(version);
    }
    std::sort(versions.begin(), versions.end(), [](const auto& left, const auto& right) {
        return compare_versions(left, right) < 0;
    });
    return versions;
}

inline void load_notes_page(const std::filesystem::path& directory, std::vector<std::string>& pending,
                            std::vector<NotesVersion>& entries, std::size_t limit)
{
    while (!pending.empty() && entries.size() < limit) {
        auto version = std::move(pending.back());
        pending.pop_back();
        std::ifstream input(directory / (version + ".json"), std::ios::binary);
        if (!input) continue;
        const std::string text{std::istreambuf_iterator<char>(input),
                               std::istreambuf_iterator<char>()};
        auto document = nlohmann::json::parse(text, nullptr, false);
        if (document.is_discarded() || !document.is_object() ||
            !document.contains("notes") || !document.at("notes").is_string()) continue;
        auto notes = document.at("notes").get<std::string>();
        if (notes.find_first_not_of(" \t\r\n") == notes.npos) continue;
        entries.push_back({std::move(version), std::move(notes)});
    }
}

// Each version starts with a "## <version>" heading. count == npos includes every remaining entry.
inline std::string notes_history_text(const std::vector<NotesVersion>& entries,
                                      std::size_t first = 0,
                                      std::size_t count = static_cast<std::size_t>(-1),
                                      std::string_view title_version = {})
{
    std::string text;
    const auto available = entries.size() > first ? entries.size() - first : 0;
    const auto end = first + std::min(available, count);
    for (std::size_t i = first; i < end; ++i) {
        const auto& entry = entries[i];
        if (entry.version.empty() || entry.notes.find_first_not_of(" \t\r\n") == std::string::npos) continue;
        if (!text.empty()) text += '\n';
        if (i != 0 || entry.version != title_version) text += "## " + entry.version + "\n";
        text += entry.notes;
        if (text.back() != '\n') text += '\n';
    }
    return text;
}
}
