#include "skin_plan.hpp"
#include <algorithm>

namespace av::import {
bool valid_id(std::string_view id)
{
    return !id.empty() && id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") ==
                              std::string_view::npos;
}

SkinImportPlan plan_registry_skins(const std::filesystem::path&, const std::filesystem::path&)
{
    return {};
}
}
