#include "installer.hpp"
#include "../client/account_profile.hpp"
#include "../client/duel_account.hpp"
#include <stdexcept>

namespace av::installer {
static_assert(dev_access_status(204) == DevAccess::allowed);
static_assert(dev_access_status(401) == DevAccess::denied);
static_assert(dev_access_status(403) == DevAccess::denied);
static_assert(dev_access_status(503) == DevAccess::unavailable);
static_assert(dev_access_status(0) == DevAccess::unavailable);

std::string verified_dev_session(bool launcher_visibility, bool require_available) {
    DevAccess access = DevAccess::unavailable;
    try {
        const auto* appdata = _wgetenv(L"APPDATA");
        if (!appdata || !*appdata) return {};
        auto token = aimval::TokenStore::load(aimval::account_token_path(
            std::filesystem::path(appdata) / L"AimVal"));
        if (!aimval::account_hex(token, 48)) return {};
        access = DownloadSession().dev_access(token, launcher_visibility);
        if (access == DevAccess::allowed) return token;
    } catch (const std::exception&) {
        // Transport and local storage errors cannot confirm a loss of access.
    }
    if (access == DevAccess::unavailable && require_available)
        throw std::runtime_error(dev_access_unavailable_message);
    return {};
}
}
