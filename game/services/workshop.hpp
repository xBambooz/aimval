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

struct PendingAuth { std::string state; std::string verifier; std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now(); };
enum class CallbackStatus { unrelated, invalid, expired, cancelled, success };
struct CallbackResult { CallbackStatus status; std::string code; std::string verifier; };
struct BuddyAward { std::string id; int place; int season; };
struct WorkshopSession { std::string token; std::string name; std::string expiresUtc; std::optional<std::string> account_id; std::vector<BuddyAward> buddies; };
nlohmann::json clean_buddy_selections(const nlohmann::json& input);
std::string equipped_buddy(const WorkshopSession& session, const nlohmann::json& preferences, std::string_view weapon);
bool equip_buddy(const WorkshopSession& session, nlohmann::json& preferences, std::string_view weapon, std::string_view id, bool all);
enum class IdentityCompletion { apply, discard, refresh };
inline IdentityCompletion identity_completion(bool stale, bool open, bool has_token, bool succeeded) {
    if (stale) return open && has_token ? IdentityCompletion::refresh : IdentityCompletion::discard;
    return has_token && succeeded ? IdentityCompletion::apply : IdentityCompletion::discard;
}
WorkshopSession parse_session(const nlohmann::json& value, std::chrono::system_clock::time_point now = std::chrono::system_clock::now());
std::string validate_authorization_url(const nlohmann::json& value, const PendingAuth& pending);
std::string authorization_url(const PendingAuth& pending);
WorkshopSession exchange(const CallbackResult& callback);
nlohmann::json fetch_identity(std::string_view token);
bool apply_identity(WorkshopSession& current, std::string_view requested_token, const nlohmann::json& response);
void logout(std::string_view token);
std::optional<WorkshopSession> sign_in(std::stop_token stop, const std::function<void(const std::string&)>& open_url);
CallbackResult handle_auth_callback(std::optional<PendingAuth>& pending, std::string_view host, std::string_view target,
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
CallbackResult handle_auth_request(std::optional<PendingAuth>& pending, std::string_view complete_request);
CallbackResult receive_auth_callback(PendingAuth pending, std::stop_token stop, const std::function<void()>& on_ready);
PendingAuth make_pending_auth();
std::string pkce_challenge(std::string_view verifier);

enum class CatalogSort { newest, popular, weekly };

std::wstring catalog_path(std::string_view search, std::string_view map, int page, CatalogSort sort, bool ranked = false);
std::wstring download_path(std::string_view code);
std::wstring scores_path(std::string_view code);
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
nlohmann::json publish_payload(std::string_view title, std::string_view description, const nlohmann::json& compiled_doc_json);
std::string parse_publish_response(const nlohmann::json& value);
std::string publish_drill(const WorkshopSession& session, std::string_view title, std::string_view description, const nlohmann::json& compiled_doc_json);
void upload_run(const WorkshopSession& session, std::string_view code, std::string_view ticket, std::string_view recording);
std::string download_run(std::string_view code, int place);
bool score_eligible(std::string_view expected_account_id, std::string_view code, const av::sim::DrillFile& published, const nlohmann::json& identity, const nlohmann::json& current);
nlohmann::json submit_verified_score(const WorkshopSession& session, std::string_view expected_account_id, std::string_view code, const av::sim::DrillFile& published, const nlohmann::json& payload);
void save_drill(std::string_view code, const std::filesystem::path& folder, const nlohmann::json& contents);
av::sim::DrillFile prepare_play_copy(std::string_view code, const std::filesystem::path& folder, const nlohmann::json& published);

}
