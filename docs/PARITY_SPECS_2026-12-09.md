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

- AimVal: `engine/sim/src/weapon_spray.cpp:185` applies ADS-dependent recoil scaling and
  `:237` computes camera recoil. `engine/sim/src/weapons.cpp:422` records shot and camera
  recoil. `engine/render/viewmodel/viewmodel.cpp:2241` computes procedural kick and `:2390`
  applies it, while the fallback path at `:2397` receives `1 - ads`.
- openVaim: `docs/WEAPONS.md:167` documents the active pitch and yaw curves, stance and ADS
  factors, camera pop, and sources in `BiMsX6Xn.js:6123-6169`. Separate zoomed fire tables
  apply to scoped weapons. The ADS visual animation graph still needs a direct comparison.
- VALORANT: matching weapon animation and recoil data has not yet been verified. The fallback
  attenuation is a possible cause of missing visual kick, not a proven diagnosis.
- Next: trace the active rig path and compare per-frame gun and camera transforms with the
  actual source animation and game data. Add deterministic ADS spray and transition traces,
  verify hit directions and compare video with fixed input. Do not change multipliers without
  primary evidence.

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
- Resolved 2026-12-09: see the Tagging section of `docs/WEAPONS.md`. AimVal already matches
  VALORANT (slowest module wins, no stacking); the override curves are accuracy, not movement.
- Old next step (done): trace the gameplay effect and force module lifecycle and determine whether weaker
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
- 2026-12-09 cause found: a Duel session never received its inspect clip flags when it was
  created (`apps/client/frame_loop.cpp`), so every gun inspect press was dropped in Duels while
  Drills worked. Fixed there. `tools/inspect-smoke.ps1` presses inspect in a Drill or local Duel
  (`AIMVAL_TEST_INSPECT`). Only Prelude, Jade Sword, Damascus Karambit and Arcane Sheriff packs
  carry `armsInspect` and `gunInspect`; Kuronami Vandal has the arms clip only; every other pack
  has neither, so those guns still cannot inspect.
