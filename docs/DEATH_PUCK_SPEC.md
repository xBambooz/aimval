# Death puck spec (drills and Duels)

Status: research done 2026-12-08 against AimVal a91229c, upstream openVaim 91eb5be and the VALORANT asset index (`tools/asset_index`, run from the main checkout because the extractor lives in `build/tmp/skin-extract` there).

## Finding

The report is real. A dead player tilts over as one rigid body, and there is no death puck.

- Duel opponent: `apps/client/frame_loop.cpp` lines 2053 to 2087. When `online->opponent_death_age()` is set, the code sets `agent.dead`, clears outline, weapon and head, and computes `death_roll = drop * drop * 1.53` with `drop = clamp(age / 0.36)`. `engine/render/agents/agent_renderer.cpp` line 639 passes `bot.death_roll` to `stage(...)`, which rotates the whole model about its feet. That is the tilt Ryan sees. With Bot ragdoll off (`frame_loop.cpp` line 2077) the body is skipped instead.
- Own body in the death camera: `apps/client/frame_loop.cpp` lines 2262 to 2290, same rigid tilt.
- Drill bots: `apps/client/frame_loop.cpp` line 1847 draws bots only while `bot.alive`, so a killed drill bot vanishes on the spot. `apps/client/drill_session.cpp` lines 721, 820 and 1289 to 1291 track `death_age` and a fade from 1.2 to 2.0 s, but the body is already gone.
- No death animation is used anywhere. Upstream ships one (below) and AimVal does not load it.

## What VALORANT and upstream do

### Upstream openVaim (death animation, no puck)

`app/site/local/bot-ragdoll.mjs` at 91eb5be:

- A killed agent bot plays VALORANT's own `TP_Core_Death_*` montage, then vanishes 0.5 s after the clip's `settle` time (`LINGER = 0.5`, `MAX_LIFE = 4`).
- Clip choice, from `BaseDeathReactions`:

```js
export function pickDeathClip(p, region, dir, damage) {
  const rows = p.rules.filter(r => r.category === 'Normal' && r.region === region && r.dir === dir && p.clips[r.clip]);
  let best = null;
  for (const r of rows) if (damage >= r.minDamage && (!best || r.minDamage >= best.minDamage)) best = r;
  return (best ?? rows[0])?.clip ?? 'BodyN_Small';
}
export function damageSide(yaw, fromX, fromZ) {
  let a = Math.atan2(fromX, fromZ) - yaw;
  a = Math.atan2(Math.sin(a), Math.cos(a));
  const d = Math.abs(a);
  return d <= Math.PI / 4 ? 'Front' : d >= Math.PI * 3 / 4 ? 'Rear' : a > 0 ? 'Left' : 'Right';
}
```

- A bot killed in the air drops to its last ground height with gravity 9.81 while the clip plays.
- Setting key `aim-bot-ragdoll-v1` (AimVal already has it as `bot_ragdoll`, `apps/client/menu_settings.cpp` line 233).
- Data: `app/site/local/bot-death-clips.json`, version 2. `rules` (34 rows: category, dir, region, minDamage, clip) and `clips` (27 entries). Each clip has `source`, `settle` (about 1.0 to 1.15 s), `hideGun` [start, end], `frames`, `rate`, `duration`, `moving`, `t`, `q`, `base`. That is the same track layout `Rig` already reads from `rig.json` (`engine/render/agents/agent_data.cpp` lines 219 to 247), with `t` and `q` inline instead of `[offset, length]` parts.

### VALORANT (death puck)

From the asset index:

- `/Game/Characters/_Core/FXC_CorpseReplace`: `DefaultSwapDelay` 2.0 s, `MinimapPulseTime` 5.0 s, curve `minimapIconPulseDeath` (pulses between 0.75 and 1.25 about 8 times a second over 1 s), `AttachType` Attach3P. Its particle component sits at Z +3 cm, scale 0.4. Timeline: `FadeAmount` 1.0 to 0.45 and `FresnelFadeValue` 1.0 to 0.3 between 1 and 3 s. Referenced by `BasePlayerCharacter` and `FXC_Finisher_Base_Victim`.
- `/Game/VFX/Meshes/ChinaCorpse_SM`: the puck. About 64 by 66 cm, about 16 cm tall (bounds X -30.8 to 33.4, Y -26.7 to 39.1, Z -1.8 to 14.3), material `ChinaCorpseProxy_MAT`, textures `T_ChinaCorpseProxy` and `T_ChinaCorpseProxy_Mask`.
- `/Game/VFX/Meshes/ChinaCorpse_Light_SM` with `ChinaCorpseLight_MI`: emissive `HardEdges_TEX` (power 0.5, V scroll 0.5), alpha `T_Mask_Gradient_Falloff` times `Static_TEX`, reverse rim fresnel. This is the light cone above the puck.
- `ChinaCorpseHologram_MI` (parent `0_GenericA01_MAT`): emissive base `TX_Character_Thumb_Empty`, a slot filled per agent with the agent's thumbnail, so the hologram shows the agent portrait. Emissive color mult (2, 2, 2), alpha base `Gradient3soft_Beam_TEX`, alpha layer `Static_TEX` scale 30 scrolling V 10, depth fade 10.
- `/Game/VFX/ParticleSystems/ChinaCorpse_Hologram_Adaptive_VFX`: warmup 2 s; emitter `StaticSolids` with `MultiCircles_MI`, local space, lifetime 1, size 100, alpha over life 0.2, axis lock Z (the ground rings).
- Settings `SDA_Bool_ShowCorpses` and `SDA_Bool_ShowCorpsesVisual`: VALORANT's corpse option swaps the body for this hologram.

## Target behaviour

Same in drills and Duels, for bots, opponents and the own body in the death camera:

1. 0 to about 1.1 s: play the death clip picked by hit region, side and damage. The gun hides during `hideGun`. No rigid tilt.
2. At 2.0 s (`DefaultSwapDelay`): the body is replaced by the puck at the feet position, with the light cone and the hologram showing that agent's portrait. The ground rings play.
3. 1 to 3 s after the swap: fade from 1.0 to 0.45 and fresnel from 1.0 to 0.3, then hold.
4. The puck stays until the scene or the round ends (Duel scene reset, drill respawn of that bot).
5. Bot ragdoll off: no clip, the body swaps to the puck at once.

## Batches

### B1: death clips (no puck yet)

- `engine/render/agents/agent_data.hpp` and `.cpp`: add `Rig::add_clips(const nlohmann::json& pack)` that reads the `clips` of `bot-death-clips.json`, decodes inline base64 `t` and `q` (the helper `base64` and `joints` already exist in `agent_data.cpp`), and registers each as `death:<name>` in `bases_`, `tracks_` and `clips_`. Store `settle` and `hideGun` in a side map.
- Load `/local/bot-death-clips.json` through the file layers (it resolves from upstream `app/site/local`) once when the agent renderer starts.
- New `engine/render/agents/death_clips.hpp/.cpp`: `pick_death_clip(region, dir, damage)` and `damage_side(yaw, from)` ported from the snippet above, with the `rules` table.
- `engine/render/agents/agent_renderer.hpp` `Instance`: replace `death_roll` with `death_clip` (string_view) and `death_age` (float). In the renderer, when `dead` is set, sample `death:<clip>` at `min(death_age, duration)` and hide the weapon inside `hideGun`.
- Hit data: drills know the killing hit (region, damage, shooter position) in `engine/sim/src/drill_round.cpp`. Duels need it in the snapshot: add `deathRegion` (u8), `deathDamage` (u8) and `deathFrom` (yaw relative, i8) to the opponent state in `engine/net/include/av/net/duel_state.hpp`, filled by the server at the kill. Bump `gameUdpVersion` in `engine/net/include/av/net/transport.hpp` and mirror the fields in `rust/av_net_codec`. If B3 of `docs/DUEL_BUY_MENU_SPEC.md` lands first, share its bump.
- `apps/client/frame_loop.cpp` lines 2053 to 2087 and 2262 to 2290: remove the `death_roll` math; pass clip and age. Line 1847: keep drawing dead drill bots while `death_age < 2.0` (or until the puck takes over).
- Air deaths: drop the feet to the last ground height with gravity 9.81 while the clip plays (same as upstream).

### B2: puck assets

Export with the repo extractor, never by hand:
- Pattern: `tools/skins/extract-hud.ps1` (game guard, CUE4Parse `Extract.exe` build into `build/tmp/skin-extract`) and the gltf export call in `tools/skins/extract-skin.cjs` line 78.
- Add `tools/skins/extract-corpse.ps1` that exports `ChinaCorpse_SM`, `ChinaCorpse_Light_SM`, the textures `T_ChinaCorpseProxy`, `T_ChinaCorpseProxy_Mask`, `HardEdges_TEX`, `T_Mask_Gradient_Falloff`, `Static_TEX`, `Gradient3soft_Beam_TEX`, `MultiCircles` texture, and every agent's `TX_Character_Thumb_*` into `assets-local/vfx/corpse/`. Use `python tools/fmodel_inspect.py` on the exported JSON to confirm material parameters before coding the shader.
- Run only with `node tools/game-guard.mjs` passing. Never commit the output (assets-local is git ignored).
- If agent thumbs are not under `TX_Character_Thumb_*`, fall back to the portraits AimVal already loads from `ui/hud/portraits/<agent>.png` (`apps/client/ingame_hud.cpp` line 490).

### B3: puck render

- New `engine/render/vfx/corpse_puck.hpp/.cpp`: draws the puck mesh (lit, `ChinaCorpseProxy_MAT` look: base texture and mask), the light cone (additive, scrolling emissive, rim fresnel, gradient alpha) and a camera-facing hologram quad with the agent thumb (emissive x2, beam gradient alpha, static noise scrolling V 10, depth fade 10). Ground rings: one Z-locked quad with `MultiCircles`, alpha 0.2.
- Fade: `FadeAmount` and `FresnelFadeValue` curves over 1 to 3 s after the swap.
- Scale and offset: particle component at Z +3 cm, scale 0.4; mesh at native size.
- Called from the same place the agents draw in `apps/client/frame_loop.cpp`, for every dead instance with `death_age >= 2.0`.

### B4: minimap pulse

- `MinimapPulseTime` 5 s with `minimapIconPulseDeath` on the dead player's minimap icon. Only if the HUD minimap shows enemies in that mode; otherwise skip.

### B5: tests and parity

- Unit test `pick_death_clip` and `damage_side` against the upstream table (head front 79 damage gives `Head_Front_SM`, 80 gives `Head_Front_LG`; legs always `Leg_*_LG`).
- Unit test `Rig::add_clips` loads 27 clips from the upstream file.
- Play test: one drill kill and one Solo Duel kill. Capture at 0.5 s (clip mid way), 2.5 s (puck) and 4 s (faded), with `--monitor 2` and PrintWindow.
- Update `docs/VISUAL_PARITY_SPEC.md` with the puck row and `.agents/skills/valorant-ue-vfx/SKILL.md` with the corpse swap rule.

## Parity table

| Case | Today | Target |
|---|---|---|
| Drill bot killed | vanishes at once | clip, puck at 2 s |
| Duel opponent killed | rigid tilt | clip, puck at 2 s |
| Own body in death camera | rigid tilt | clip, puck at 2 s |
| Bot ragdoll off | Duel body removed, drill vanishes | puck at once |

## Open questions

1. Upstream removes the body 0.5 s after settle and shows nothing. VALORANT shows the puck. Ryan asked for the puck. **Recommended**: follow VALORANT (puck), keep the clip from upstream.
2. Should the puck stay for the rest of the scene in drills with many bots? **Recommended**: yes, capped at 16 pucks, oldest removed first.
