#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <filesystem>
#include <optional>
#include <chrono>
#include <functional>
#include <stop_token>
#include <vector>

namespace av::sim { struct DrillFile; struct DrillResult; }
namespace av::workshop {

std::optional<nlohmann::json> score_payload(const av::sim::DrillResult& result);
bool score_already_held(const nlohmann::json& response, const nlohmann::json& payload, std::chrono::steady_clock::duration elapsed);

struct BuddyAward { std::string id; int place; int season; };
struct WorkshopSession { std::string token; std::string name; std::string expiresUtc; std::optional<std::string> account_id; std::vector<BuddyAward> buddies; };
inline constexpr std::string_view buddy_weapons[] = {"ghost", "sheriff", "vandal", "phantom", "guardian", "operator"};
bool can_equip_buddy(const WorkshopSession& session, std::string_view id);
nlohmann::json clean_buddy_selections(const nlohmann::json& input);
std::string equipped_buddy(const WorkshopSession& session, const nlohmann::json& preferences, std::string_view weapon);
bool equip_buddy(const WorkshopSession& session, nlohmann::json& preferences, std::string_view weapon, std::string_view id, bool all);
enum class IdentityCompletion { apply, discard, refresh };
inline IdentityCompletion identity_completion(bool stale, bool open, bool has_token, bool succeeded) {
    if (stale) return open && has_token ? IdentityCompletion::refresh : IdentityCompletion::discard;
    return has_token && succeeded ? IdentityCompletion::apply : IdentityCompletion::discard;
}
WorkshopSession parse_session(const nlohmann::json& value, std::chrono::system_clock::time_point now = std::chrono::system_clock::now());
nlohmann::json fetch_identity(std::string_view token);
bool apply_identity(WorkshopSession& current, std::string_view requested_token, const nlohmann::json& response);
void logout(std::string_view token);
WorkshopSession sign_in_with_account(const std::string& account_token);
std::string pkce_challenge(std::string_view verifier);

enum class CatalogSort { newest, popular, weekly };

std::wstring catalog_path(std::string_view search, std::string_view map, int page, CatalogSort sort, bool ranked = false);
std::wstring download_path(std::string_view code);
inline bool supports_dash_dodge_replay(const nlohmann::json& health) noexcept {
    if (!health.is_object()) return false;
    const auto ok = health.find("ok"), service = health.find("service"), rules = health.find("replayRules");
    return ok != health.end() && ok->is_boolean() && *ok == true && service != health.end() &&
        service->is_string() && *service == "aimval-workshop" && rules != health.end() &&
        rules->is_number_integer() && *rules >= 3;
}
int probe_replay_rules() noexcept;
std::wstring scores_path(std::string_view code, int replay_rules = 2);
void validate_boards(const nlohmann::json& value);
std::optional<int> board_player_count(const nlohmann::json& catalog, std::string_view code);
void validate_scores(const nlohmann::json& value);
nlohmann::json boards();
nlohmann::json scores(std::string_view code, std::string_view token = {});
std::string catalog_map_id(const nlohmann::json& item);
nlohmann::json catalog(std::string_view search = {}, std::string_view map = {}, int page = 1, CatalogSort sort = CatalogSort::newest, bool ranked = false, std::string_view token = {});
std::wstring like_path(std::string_view code);
void validate_like(const nlohmann::json& value);
nlohmann::json set_liked(std::string_view code, std::string_view token, bool liked);
nlohmann::json download(std::string_view code);
nlohmann::json download_for_edit(std::string_view code, std::string_view token);
nlohmann::json publish_payload(std::string_view title, std::string_view description, const nlohmann::json& compiled_doc_json);
std::string parse_publish_response(const nlohmann::json& value);
std::string publish_drill(const WorkshopSession& session, std::string_view title, std::string_view description,
                         const nlohmann::json& doc, std::string_view source = {});
std::string update_drill(const WorkshopSession& session, std::string_view code, std::string_view revision,
                        std::string_view title, std::string_view description, const nlohmann::json& doc);
void upload_run(const WorkshopSession& session, std::string_view code, std::string_view ticket, std::string_view recording, bool needs_dash_replay = false);
nlohmann::json download_run(std::string_view code, int place);
bool score_eligible(std::string_view expected_account_id, std::string_view code, const av::sim::DrillFile& published, const nlohmann::json& identity, const nlohmann::json& current);
nlohmann::json submit_verified_score(const WorkshopSession& session, std::string_view expected_account_id, std::string_view code, const av::sim::DrillFile& published, const nlohmann::json& payload, bool builtin = false);
void save_drill(std::string_view code, const std::filesystem::path& folder, const nlohmann::json& contents);
av::sim::DrillFile prepare_play_copy(std::string_view code, const std::filesystem::path& folder, const nlohmann::json& published);
bool refresh_downloads(const std::filesystem::path& folder, const nlohmann::json& items);

}
