#include <doctest/doctest.h>
#include "../../game/services/workshop.hpp"

TEST_CASE("workshop paths validate and encode input")
{
    using namespace av::workshop;
    CHECK(catalog_path("a &b", "map/one", 2, true) ==
        L"/aimval/workshop/v1/workshop?page=2&q=a%20%26b&map=map%2Fone&sort=popular");
    CHECK_THROWS(catalog_path("", "", 0, false));
    CHECK_THROWS(catalog_path(std::string(129, 'x'), "", 1, false));
    CHECK_NOTHROW(catalog_path(std::string(128, 'x'), std::string(32, 'm'), 1, false));
    CHECK_THROWS(catalog_path("", std::string(33, 'm'), 1, false));
    std::string accented;
    for (int i = 0; i < 128; ++i) accented += "\xC3\xA9";
    CHECK_NOTHROW(catalog_path(accented, "", 1, false));
    CHECK_THROWS(catalog_path(accented + "a", "", 1, false));
    std::string emoji;
    for (int i = 0; i < 16; ++i) emoji += "\xF0\x9F\x98\x80";
    CHECK_NOTHROW(catalog_path("", emoji, 1, false));
    CHECK_THROWS(catalog_path("", emoji + "a", 1, false));
    CHECK_THROWS(catalog_path("\xC3", "", 1, false));
    CHECK_THROWS(catalog_path("", "\xED\xA0\x80", 1, false));
    CHECK(download_path("0123456789abcdef") == L"/aimval/workshop/v1/scenes/0123456789abcdef?format=drill");
    CHECK_THROWS(download_path("0123456789abcdeg"));
    CHECK_THROWS(download_path("123"));
}
