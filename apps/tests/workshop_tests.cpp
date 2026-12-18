#include <doctest/doctest.h>
#include "../../game/services/workshop.hpp"

TEST_CASE("workshop paths validate and encode input")
{
    using namespace av::workshop;
    CHECK(catalog_path("a &b", "map/one", 2, true) ==
        L"/aimval/workshop/v1/workshop?page=2&q=a%20%26b&map=map%2Fone&sort=popular");
    CHECK_THROWS(catalog_path("", "", 0, false));
    CHECK_THROWS(catalog_path(std::string(129, 'x'), "", 1, false));
    CHECK(download_path("0123456789abcdef") == L"/aimval/workshop/v1/scenes/0123456789abcdef?format=drill");
    CHECK_THROWS(download_path("0123456789abcdeg"));
    CHECK_THROWS(download_path("123"));
}
