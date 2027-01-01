#pragma once

#include "../../engine/render/viewmodel/ability_play.hpp"

// First person ability presentation. How to attach an effect or a sound to an ability:
//
//   frame.viewmodel->prepare(frame.weapon);                      // poses the hands
//   for (const auto& n : frame.viewmodel->ability_notifies())    // fired in this frame only
//       if (n.kind == AbilityNotifyKind::particle) start(n.asset, n.socket, n.late, n.transform);
//   if (auto at = frame.viewmodel->ability_socket("R_Hand")) ... // to follow a socket later
//
// `ability_socket` searches the hands first, then the held props, and returns nothing if the
// socket or bone does not exist. Both use the viewmodel camera space, which has its own FOV
// (ViewmodelInput::fov_horizontal), so draw attached effects with that projection.
// `frame.weapon.ability` (AbilityPlay) says which montage plays and for how long. Effects the
// ability blueprints start themselves (FXC assets, not montage notifies) should key on
// `ability.montage` plus `ability.serial`: a new serial is a new start.
namespace aimval {

using AbilityPlay = av::vm::AbilityPlay;
using AbilityNotify = av::vm::AbilityNotify;
using AbilityNotifyKind = av::vm::AbilityNotifyKind;

}
