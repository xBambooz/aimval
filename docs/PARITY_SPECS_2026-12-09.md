# Parity research, 2026-12-09

Status: partial research, not an implementation-ready parity specification. Baseline is
`1ccd104068f86c919752ec5aaf29ef52e0653f63`. The installed game mounted by the extractor is
VALORANT 13.09. Extracted JSON is under the main checkout's `build/tmp/parity-research` and is
not committed. The game guard reported no game running before extraction.

## Minimap

- AimVal: `apps/client/ingame_hud.cpp:791` draws a rotating map with a backing radius of 140,
  map radius of 135, origin margins 12 and 40, 90 meter view radius and 18 pixel arrow, all
  scaled by height divided by 1080. Map PNG and transform metadata load at lines 713 and 735.
  Rotation off is unsupported, `game/services/valorant_import.cpp:308`.
- openVaim: `app/site/next/js/OkAdunfX.js:950` draws a circular canvas with a white ring at
  38% opacity. Centered mode clips the map two device pixels inside the circle, keeps the
  player at its center, and optionally rotates the map. The view cone is 38 device pixels
  long, spans 36 degrees and uses rgba(129, 237, 224, 0.16). The portrait has a radius of
  6 to 9 pixels and a directional teal triangle. Noncentered mode displays the whole map at
  80% of the canvas size and places the player at its map coordinate. Centered and vision
  cones default on at the component level. The map uses 90% opacity and brightness 1.3.
- In the same component, living bots use red circles of radius 4.2 or 6.5 pixels with a dark
  1.5 pixel outline; offscreen bots become directional triangles inset 13 pixels. Down markers
  are omitted beyond the edge. Centered mode draws white sound rings in map space. Region
  names are disabled on the small map in this source. Sizes here are device-pixel scaled.
- The canvas size is clamped to 140 to 320 CSS pixels and zoom to 1 to 5 in steps of 0.25,
  `app/site/next/js/BiMsX6Xn.js:19`. In centered mode the scale is 1.5 times zoom CSS pixels
  per world meter, as derived from the transform in `OkAdunfX.js:950` and the 1.5 constant
  in `BiMsX6Xn.js:19`. The saved defaults there are size 190, zoom 1.5, centered on,
  rotation off, vision cones on and region names on. Widget placement still needs tracing.
- VALORANT: extracted `ShooterGame/Content/UI/Screens/InGame/HUD/Minimap/Widgets/`
  `ShooterCharacterMinimapWidget` and `VisionConesWidget`. The inspector identifies the
  former as 115 exports and the latter as three. Layout values and parent widget remain unknown.
- The local player slot in `ShooterCharacterMinimapWidget` is 24 by 31 in screen size space,
  centered at 0.5, 0.5, with world position and rotation space. Its `LocalPlayerIcon` brush
  references `TX_Minimap_CharacterContainer`, has image size 34 by 43, a Y translation of -4,
  and specified linear tint (1, 1, 0.371238, 1). The brush size is not the slot size.
  `VisionConesWidget` inherits native `AresVisionConesWidget`; its three exports do not expose
  cone geometry. These asset defaults alone do not establish final rendered size or behavior.
- Next: inspect widget properties and parent UMG, determine map projection, zoom and cone data,
  then change `IngameHud::draw_minimap` and its shader to match. Test world-to-map transforms,
  orientation and clipping. Compare captures at identical position, yaw, settings and resolution.

## Surface audio

- AimVal: `engine/audio/src/bank.cpp:76` and `:969` select from one footstep set;
  `:81` and `:979` use one landing sample. `engine/sim/include/av/sim/collision.hpp:18`
  defines triangles only as vertex arrays; the tree holds those arrays at `:100`.
  `engine/net/include/av/net/events.hpp:71` carries foley cue without surface information.
- openVaim: `app/site/next/js/OkAdunfX.js:72` calls `playFootstep` and `playLanding`
  without surface arguments; line 948 selects between those cues. A complete impact audio
  search remains necessary.
- VALORANT: physical material assets `ShooterGame/Content/Environment/PhysicalMaterials/`
  `M_Water`, `M_Glass`, `M_Metal`, and `M_Concrete` were extracted. Their mapping to Wwise
  events, Lotus C water volume and bullet impact routing remain unknown.
- Next: identify physical material switches and Wwise events, extract the actual map bindings,
  preserve material identity through collision import and hit/ground queries, and pass it to
  local and replicated foley and impact playback. Handle overlay water volumes if the source
  confirms them. Test same-position water, stone, glass and metal, including landing and remote
  playback. Compare decoded samples and gameplay in the matching game build.

## ADS spray

Evidence run (2026-12-09): `apps/tests/sim_ads_spray.cpp` fires a 15 shot spray, hip and ADS, with
the Vandal and the Phantom (seed 1, ADS settled first, still stance). Set `AIMVAL_ADS_SPRAY_LOG`
to a csv path to dump every shot: firing error, bullet direction offset, shot recoil, camera
recoil and the viewmodel kick.

Sources checked:

- VALORANT 13.09 `Equippables/Guns/Rifles/AK/AssaultRifle_AK` (Vandal), exported with
  `Extract.exe json`: `FlaggedStability` Error `ADSStabilityMultipliers` 1.15 and
  `ADSStabilityAddends` -0.13, PitchRecoil and YawRecoil `ADSStabilityMultipliers` 0.7,
  `FlaggedStabilityVisualization` `AdsCameraPopTuning` 0.8 and 0.8, `bAdsAnimationEnabled` true,
  `FiringState` `AnimPunchTuning.ADSPunch` -5.0, `ZoomLevelInfo` 1.25x at 55.2 deg.
- openVaim `app/site/aim-ads/graph-runtime.mjs` @f74986c: `gn` per gun `adsPop` and
  `fire.adsKickBackDistance` (Vandal 0.8, 0.8 and -5; Phantom 0.8, 0.8 and -2.5), the
  `adsRecoveryCurve` tuning, and the ADS mesh pose and kick in `pose()`. `app/site/next/js/DXHU7cEs.js`
  places the mesh with `adsMeshQ` and `adsKickCm`.

Bullet recoil and spread: no difference. The Vandal ADS first shot error is 0.158 (0.25 * 1.15
- 0.13), recoil is 0.7 of hip (shot 8: 5.32 deg against 7.60) and camera recoil is 0.8 of the
shot recoil, all equal to the VALORANT values above and to openVaim `hipFire` (`weapon_spray.cpp:219`
and `:237`). The Phantom matches the same way (ADS first shot 0.110).

Viewmodel: two differences, both fixed (2026-12-09).

- The hip kick weight is `1 - ads`, so every ADS shot after the transition has weight 0.00
  (`procedural.cpp:650`, same as openVaim, which also skips the WGO pass at full ADS). openVaim
  replaces it with an ADS placement that AimVal never ported.
- `adsPop`, `adsKickBackDistance` and `adsRecoveryCurve` have no counterpart in AimVal, so the
  gun stays glued to the camera while the bullets climb (shot 8 Vandal: bullets 5.32 deg up
  against a camera 4.26 deg up, and no kick back).

Fix: `ads_placement` (`procedural.cpp`) ports the pop rotation and the kick back, applied to
`pose.mount` in `viewmodel.cpp` for the native frame. New viewmodel inputs: camera recoil, the hipFire
`cam` follow (`WeaponDefinition::camFollow*`), the zoom scale and the shot cycle seconds
(`WeaponShotBurst::cycle_seconds`). Numbers and sources are in `docs/WEAPONS.md` under ADS viewmodel
placement. Doctests: `apps/tests/sim_ads_spray.cpp`. Not ported: the roll term of the pop, which is
zero for spray recoil, and the pop product order (additive small angles).

The fallback path (`viewmodel.cpp:2397`) is not the cause: `1 - ads` there only scales the lean and
lower movement, the punch is not attenuated (`DXHU7cEs.js` `bO` is not scaled by ads either).

## Hit slow

- AimVal: `engine/sim/src/movement.cpp:358` keeps one tag type and elapsed time. A new tag
  replaces it and resets elapsed only if its initial multiplier is no greater than the current
  multiplier. It does not multiply consecutive hit penalties. Movement combines tag with other
  movement modifiers at `:203`. Three curve tuples are in `movement.hpp:59-64`; server applies
  tags at `engine/net/src/duels.cpp:298-332`, and prediction is covered by
  `apps/tests/net_duel.cpp:334`.
- openVaim: movement spread tag curves are documented in `docs/WEAPONS.md:125`; whether its
  multiplayer victim movement implements hit tagging has not been established.
- VALORANT: `ShooterGame/Content/Equippables/Guns/_Core/Curves/TaggingOverrideCurveRifles`
  was extracted. Its role, values and stacking or replacement behavior are not established.
- Seven override curves contain constant keys at time 0 with value 0 and time 0.25 with these
  values: AutoPistol 1.25, BasePistol 2, LugerPistol 2, MachineGuns 5.5, RevolverPistol 2.3,
  Rifles 5, SMGs 2.2. These are raw curve values, not proven speed multipliers or durations.
  The asset-name search also found ability-specific increased tagging buffs. Default curves,
  evaluation input, application and repeat-hit behavior remain unverified.
- Next: trace the gameplay effect and force module lifecycle and determine whether weaker
  hits reset, replace, or are ignored. Add same-type repeated, stronger-after-weaker and
  weaker-after-stronger tests, plus server and prediction agreement. Compare recorded movement
  over successive hits in game. Do not change replacement rules until verified.

## Victim camera reaction

- AimVal: landing camera shake exists in `engine/render/viewmodel/procedural.hpp:79` and
  sessions hold it, but this alone says nothing about victim hit flinch.
- openVaim: victim hit reaction has not yet been traced.
- VALORANT: the asset list includes `Blueprints/Weapons/LandingCameraShakeEffect`, which is
  landing-specific and does not establish hit shake. Whether body or head hits cause victim
  camera shake remains unknown. Absence has not been proven.
- An asset-name search for tagging, camera shake, hit reaction, flinch and damage camera found
  `Characters/_Core/BaseShooterCamera`, third-person body, head and leg hit-react animations,
  and ability-specific camera shakes. Names alone cannot establish a victim camera effect or
  prove one is absent; the damage path and native camera logic remain to be traced.
- Next: trace player damage effects, camera effect classes and animation references, then
  implement only any verified reaction. Test body and survivable head hits separately in game
  with matched camera input, including shield and unshielded cases.

## Weapon inspect

- `docs/PRELUDE_INSPECT_SPEC.md` is stale for this baseline. Both sessions now start gun
  inspect when the clip gate and state permit it, `apps/client/drill_session.cpp:753-761` and
  `apps/client/online_session.cpp:857-865`. `apps/client/frame_loop.cpp:1180` and `:2610`
  populate the gate from loaded viewmodels; `Viewmodel::has_inspect` checks `armsInspect` at
  `engine/render/viewmodel/viewmodel.cpp:2967`. The importer now writes both arms and gun clips,
  `tools/skins/import-demonstone-vandal.cjs:378` and `:388`.
- openVaim supports inspect for a fixed skin list, as quoted in the older inspect spec. The
  skin in that spec is different from Prelude to Chaos.
- VALORANT: the older spec identifies the DemonStone inspect montage and audio events. Its
  previously stated missing importer and input paths no longer describe current source. The
  user's remaining failure and loaded pack contents have not been reproduced or established.
- Next: inspect the actual selected pack and loaded clip manifest for all chromas, verify the
  bound key and `inspect_clips_` per slot, then trace the current state gate in drill and duel.
  Fix the observed break, not the old one. Test both clips, input and cancellation, and capture
  an interactive inspect and its sound after the equip lock.
