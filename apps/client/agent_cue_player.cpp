#include "agent_cue_player.hpp"

namespace aimval {

struct AgentCuePlayer::Impl {};

AgentCuePlayer::AgentCuePlayer(ID3D11Device*, const std::filesystem::path&, std::string_view) {}
AgentCuePlayer::~AgentCuePlayer() = default;

bool AgentCuePlayer::begin(std::int64_t) { return false; }
void AgentCuePlayer::reset() {}
void AgentCuePlayer::want(std::string_view, std::size_t, bool, std::int64_t, const glm::mat4&, bool, bool) {}
void AgentCuePlayer::follow(std::string_view, std::size_t, const glm::mat4&) {}
void AgentCuePlayer::drop(std::string_view, std::size_t) {}
void AgentCuePlayer::aim(std::string_view, std::size_t, const glm::vec3&) {}
void AgentCuePlayer::draw(ID3D11DeviceContext*, ID3D11RenderTargetView*, ID3D11DepthStencilView*,
                          unsigned, unsigned, const av::MapCamera&, const Attachments&, const av::vfx::RayQuery&) {}
void AgentCuePlayer::draw_camera(ID3D11DeviceContext*, ID3D11RenderTargetView*, unsigned, unsigned,
                                 const av::MapCamera&, float, float, std::span<const av::vfx::Cue>) {}
std::size_t AgentCuePlayer::drawn() const noexcept { return 0; }
bool AgentCuePlayer::has_beam_cue(std::string_view, bool) const { return false; }

const glm::mat4& AgentCuePlayer::basis() noexcept
{
    static const glm::mat4 identity{1};
    return identity;
}

} // namespace aimval
