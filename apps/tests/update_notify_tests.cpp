#include "updates.hpp"
#include <doctest/doctest.h>
#include <filesystem>

TEST_CASE("update notification helpers")
{
    CHECK_FALSE(aimval::needs_update("", "1.0"));
    CHECK_FALSE(aimval::needs_update("1.0", "1.0"));
    CHECK(aimval::needs_update("1.0", "1.1"));
    CHECK_FALSE(aimval::needs_update("0.1.3", "0.1.2"));
    CHECK(aimval::needs_update("0.1.9", "0.1.10"));
    CHECK_FALSE(aimval::needs_update("0.1.10", "0.1.9"));
    CHECK_FALSE(aimval::needs_update("1.1", "1.1.0"));
    CHECK(aimval::needs_update("1.0-dev.1", "1.0-dev.2"));
    CHECK(aimval::needs_update("1.0+abc", "1.0+def"));
    const std::optional<std::string> version = "1.1";
    CHECK(aimval::toast_visible(true, false, "", version));
    CHECK_FALSE(aimval::toast_visible(false, false, "", version));
    CHECK_FALSE(aimval::toast_visible(true, true, "", version));
    CHECK_FALSE(aimval::toast_visible(true, false, "1.1", version));
    CHECK(aimval::toast_visible(true, false, "1.0", version));
    const auto root = std::filesystem::path(L"C:/AimVal");
    CHECK(aimval::update_launcher_command(root) ==
          L"\"" + (root / L"AimValLauncher.exe").wstring() + L"\" --play");
}
