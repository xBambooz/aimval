#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace av {

// Agents whose VALORANT hit mesh (CharacterMesh0) is TP_Core_NewFemaleBase_Skelmesh. Core_Skeleton
// takes the two Shoulder translations from that mesh, never from the clip. Fade draws a female
// bound mesh but hits on the base one, so it is not listed.
inline constexpr std::array<std::string_view, 14> narrowShoulderAgents{
    "astra", "clove", "deadlock", "hush", "jett", "killjoy", "neon", "raze", "reyna", "sage",
    "skye", "viper", "vyse", "waylay"};

[[nodiscard]] inline bool narrow_shoulders(std::string_view agent) noexcept
{
    return std::ranges::find(narrowShoulderAgents, agent) != narrowShoulderAgents.end();
}

// L_Shoulder from L_Clavicle on that mesh, centimetres. R_Shoulder is the negation.
inline constexpr std::array<double, 3> narrowShoulderCm{11.0410, 0.8595, -5.8290};

}
