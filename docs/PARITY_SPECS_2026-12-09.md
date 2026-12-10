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

Footsteps and landings (done 2026-12-09). Bullet impacts reuse the same surface ids (research below).

- AimVal before: `engine/audio/src/bank.cpp` played one footstep set and one landing sample,
  collision triangles carried no material, and `FoleyCue` carried no surface.
- openVaim: `app/site/next/js/OkAdunfX.js:72` calls `playFootstep` and `playLanding` without a
  surface argument. There is nothing to copy. `jam.surfaces.json` holds only the eight penetration
  codes (no water), so it cannot drive footsteps.
- Wwise events (verified, dumped with `Extract.exe wwisetree`): each boot has
  `Events_FS_Final_Test/<Boot>/Play_FS_<Boot>_{Run,Land,Jump}` (package
  `ShooterGame/Content/WwiseAudio/Events/SFX/Core/Events_FS_Final_Test/<Boot>/`). The event is a
  switch container tree: an outer value (state), the `Perspective` group (`FirstPerson` and two
  third person values), then group `SurfaceType` (default `Snow`), then a random sequence of
  wems. Per boot, every state and perspective branch holds the same wems for a surface, so one
  pool per surface and boot is exact. Agents pick the boot (`RunFootstepEvents` on each agent PC
  blueprint) and add a cloth layer `Play_FS_Mvt_<Agent>_*` that AimVal does not play.
- Shipped boot: `QuietSneaker` (8 of 33 agents, the most common). Other boots have the same
  structure with their own wems; a per agent boot table would be about 2600 wavs and is not done.
  Run has 8 wems per surface (16 for ConcretePuddle and WoodPuddle, 9 for Ice), Land has 3 (4
  for Water, 8 for the puddles). Jump is not played because AimVal has no jump footstep cue.
- Surfaces with a named Wwise value and wems (23): Concrete, Dirt, Gravel, Water, Metal, Wood,
  Grass, Snow, Linoleum, CarpetOnWood, ConcretePuddle, Mud, Sand, Ice, Cobblestone, CeramicTile,
  CarpetOnConcrete, PlasticHollow, CrunchyLeaves, GlassFloor, MetalThin, MetalNonResonant,
  WoodPuddle. Names come from hashing candidates with Wwise FNV (`footstep-surface-names.txt`).
  Two values stay unnamed (hash 29017916 with one wem, 441661375 with 8 run and 4 land) and are
  not shipped: no mapping is invented for them.
- Physical material to Wwise value (verified by name): the `M_<Name>` physical material under
  `ShooterGame/Content/Environment/PhysicalMaterials/` whose `AudioSurfaceType` (else
  `SurfaceType`) is its own surface id owns that id, and the Wwise value has the same name
  (`M_Water` is SurfaceType4 and Wwise `Water`, `M_Metal_Thin` is 11 and `MetalThin`). A
  material with no named value (`M_Glass`, `M_Tree`, `M_Metal_Pipe`, `M_Impenetrable`,
  `M_BrokenGlass`, `M_GoldenRipple`) has no footstep set, and `WoodPuddle` has no physical
  material of that name, so it is unreachable.
- Map binding (verified on Lotus): the map GLB materials are VALORANT material instances by name
  (`Water_M0_Pond_MI`, `Puddle_2_M0_MI`). A material instance names a `PhysMaterial`; one
  without it inherits the parent chain (`BaseEnv_MAT_V4` is `M_Concrete`). Lotus water is the
  mesh material `Water_M0_Pond_MI` and the puddle and floor water materials, all
  `M_Water`. No water volume is involved, so a water volume is not a surface in this port.
  `data/footstep-materials.json` holds the result for every map GLB (2992 mapped materials; 3
  conflicting names, left unmapped). The Wwise default when a switch has no value is `Snow`,
  but AimVal plays `Concrete` for an unknown surface (an AimVal choice, not VALORANT data).
- Not known: whether VALORANT's native `FootstepsComponent` traces the complex mesh per section
  or the simple collision body material. This port reads the mesh material under the feet.
- Regenerate: `tools/audio/extract-footstep-surfaces.ps1` writes `data/audio/footstep-surfaces.json`
  and `data/footstep-materials.json` and the wavs in `assets-local/media/footsteps/`.
- Shipped runtime design. No map pack format change was needed: collision is not in an AimVal
  pack, it comes from the upstream `aim-maps/<id>.collision.json` and `<id>.glb` at runtime, so
  there is no pack version bump or rebuild and old content simply has unknown surfaces (which
  play Concrete).
  - Table: CMake embeds `data/footstep-materials.json` (`engine/sim/step_material_data.hpp.in`).
    `terrain_load.cpp` `expand_art` gives every art triangle a `StepSurface` from its GLB
    material name (`TerrainArt::stepSurfaces`, `engine/core/include/av/core/step_surface.hpp`).
  - Lookup: `CollisionWorld::load` builds a `StepSurfaceMap` (`engine/sim/src/step_surface_map.cpp`:
    upward facing triangles in a 4 m horizontal grid, the highest triangle within 0.6 m below and
    0.5 m above the feet wins) and exposes `CollisionWorld::step_surface(feet)`. NoCollision decor
    (puddle decals) is stripped before it, so it never decides a step. Triangles the pawn
    collision ignores stay in the map: the Lotus C site water sheet is one of them, the pawn
    walks on a collision floor under it that has no material, and leaving them out made every
    Lotus step read Concrete.
  - Playback: `Bank::step_clips(cue, surface)` falls back to Concrete and then to the old upstream
    clips. `DrillAudio::step(round, alt, lookup)` and `positioned_step(cue, weapon, source,
    surface)` take the surface; `drill_session.cpp` and `online_session.cpp` pass
    `collision.step_surface`. Remote players use the same lookup on the foley position, which
    is the pawn feet, so no `FoleyCue` or network change was needed.
  - Trace: `AIMVAL_AUDIO_TRACE=1` prints `surface=<name> clip=<path>` for each step and landing
    (`unknown` when the map has no surface there).
- Evidence (2026-12-09): tests are `apps/tests/sim_step_surface_tests.cpp` (including real Lotus
  collision: Water in the C site pool, Concrete on the stone east of it) and three cases at the end
  of `apps/tests/audio_tests.cpp`. A scripted Release client walk on Lotus (volume 0, secondary
  monitor, `--play-test` with `--auto-walk`, spawn moved into the pool) logged `surface=Water` with
  `media/footsteps/water/run_*.wav` clips, then `surface=Concrete` after x -34
  (`build/validation/surface-audio/lotus-steps.log` in the main checkout).
- Bullet impacts (research 2026-12-09, runtime below):
  - openVaim has no wall impact audio: `app/site/aim-audio/hit-feedback` holds only the enemy
    body, head and knife hit confirms, and `aim-impact/` is visual effects only (headshot and
    blood). Nothing to copy.
  - Wwise events (verified, dumped with `Extract.exe wwisetree`, output in
    `build/validation/impact-audio/tree/wwisetree.txt`): package
    `ShooterGame/Content/WwiseAudio/Events/SFX/Weapons/Events_Bullet_Impacts/` holds
    `Play_Bullet_Impact` (switch on `SurfaceType` only), `Play_Bullet_Impact_FirstImpact`,
    `_FirstImpactTerminator` (plus `_Gunslinger` and `_Gunslinger_Neo`), `_WallEntryImpact`,
    `_WallEntryTerminatingImpact` and `_WallExitImpact`. Every event except the base one is a
    switch container on a shooter relation group (values Enemy 2299321487, Ally 3067736403, Self
    836804715 by Wwise FNV) and then `SurfaceType`. The wems per surface are the same for all three
    relations and across the events (exceptions: CeramicTile, CFabric, GlassFloor and GoldenRipple
    differ in the terminator and wall events), so one pool per surface from `FirstImpact` is exact
    for a first hit. `Play_Bullet_Impact_WallEntryImpact` Self has one wem and no surface switch.
  - A surface value holds one or two random sequences under the same switch value, which Wwise
    plays together as layers (Concrete has two sequences of 9 wems), so a hit picks one wem from
    each layer. Wems per layer run from 1 to 9. Surface values with impact wems and a name: the
    23 footstep surfaces plus Glass, Tree, Impenetrable, CFabric, MetalPipe and Cloth (hash
    matches: `MetalPipe` 1712442, `Cloth` 1367384683; `Impenetrable` comes from the physical
    material of the same name). `GoldenRipple` exists only in the terminator events and is not
    shipped. One value, 1669548410 (5 wems), is still
    unnamed and is not shipped. The Wwise default when no value is set is `Snow` (not copied).
  - Not known: which game code posts each event (the call sites are native or Blueprint and were
    not found by name in the package search), so "first hit uses FirstImpact, wall pass uses
    WallEntry and WallExit" is the likely reading, not verified. The attenuation of these
    sounds is a Wwise attenuation ShareSet whose id CUE4Parse discards while parsing the
    positioning params (`AkPositioningParams.cs` reads and drops `AttenuationId`), so the real
    range is not extracted. The port binds impacts to a measured curve of the same family as
    footsteps (`tac_e_4250`) and marks it provisional in `data/audio/impact-surfaces.json`.
  - Map binding: the surface of a hit point is the same physical material table as footsteps
    (`data/footstep-materials.json`), extended with Glass, Tree, Impenetrable, CFabric, MetalPipe
    and Cloth so a glass pane maps to Glass (3188 mapped materials, 196 more than before). Footsteps on those surfaces
    have no clips and keep playing Concrete.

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
- Resolved 2026-12-09: see the Tagging section of `docs/WEAPONS.md`. AimVal already matches
  VALORANT (slowest module wins, no stacking); the override curves are accuracy, not movement.
- Old next step (done): trace the gameplay effect and force module lifecycle and determine whether weaker
  hits reset, replace, or are ignored. Add same-type repeated, stronger-after-weaker and
  weaker-after-stronger tests, plus server and prediction agreement. Compare recorded movement
  over successive hits in game. Do not change replacement rules until verified.

## Victim camera

Answer: VALORANT does shake the victim's camera when a bullet hits, but only for two cases, both proven in the cooked data. A headshot plays a hit roll from the damage type, and an Odin hit on a first person victim always plays a machine gun roll. Body and leg hits from every other weapon have no camera reaction. A hit roll cannot repeat within 0.75 s. Landing while still slowed by a hit tag adds a second, larger roll. The HUD damage direction indicator is separate and is not a camera effect.

What exists (VALORANT 13.09, FModel/CUE4Parse kismet exports under `assets-local/_work/victimcam/`, tool `tools/skins/extract` `kismet` mode):

- Damage type property `OnHitHeadshotCameraMod` and `OnHitMovingTargetCameraMod` (class references to a camera shake). Per weapon, with inheritance resolved (full table `build/validation/victim-camera/weapon-dmgtypes.txt`, from `Equippables/Guns/**/DmgType_*` and `Weapons/Pistol/DmgType_*`):
  - Rifle roll on headshot: Vandal, Phantom, Bulldog, Warden, Guardian (`DmgType_RifleBase`), Sheriff (`DmgType_Revolver`), Operator, Marshal, Outlaw, Chamber's Headhunter and Tour De Force, Ares and Odin.
  - Pistol roll on headshot: Classic, Ghost, Frenzy (`DmgType_PistolBase`), Spectre and Stinger (`DmgType_SubMachineGunBase`).
  - Shotgun roll on headshot: Bucky, Judge, Shorty.
  - Ares and Odin (`DmgType_LightMachineGun`, `DmgType_HeavyMachineGun`) also set the moving target mod to the machine gun roll. Neon's Overdrive laser (`DmgType_Sprinter_X_LightningGun`) sets both to null. Knife, abilities and all other damage types have no camera mod.
- `Characters/_Core/BasePawn` function `ShouldAimPunch(DamageResponse)` wraps the native `ShooterCharacter::ShouldAimPunch` (kismet 0 to 472): a result of the Shotgun, Pistol or Rifle roll is returned as is. Otherwise it returns the machine gun roll when the damage type is exactly `DmgType_HeavyMachineGun` (Odin) and the pawn `IsFirstPerson`, else null. So Ares moving target hits are filtered out, and every Odin hit on a first person victim rolls, headshot or not.
- BasePawn defaults: `MinimumTimeBetweenCameraHitRolls` 0.75 s and `CameraShakeDamageScalar` 0.1.
- Shake classes in `Blueprints/Weapons/`, all `LegacyCameraShake` (angles in degrees, times in seconds, blend in then out):

| Class | Duration | In | Out | Pitch | Yaw | Roll |
|---|---|---|---|---|---|---|
| RifleHitRollEffect | 0.2 | 0.05 | 0.15 | 4.5 | 0.35 | 5 |
| PistolHitRollEffect | 0.225 | 0.0375 | 0.2625 | 3.25 | 0.225 | 4 |
| ShotgunHitRollEffect | 0.15 | 0.0375 | 0.2625 | 2.75 | 0.225 | 1.75 |
| MachineGunHitRollEffect | 0.175 | 0.025 | 0.15 | 3 | 0.35 | 2 |
| LandWhileTaggedHitRollEffect | 0.4 | 0.025 | 0.375 | -3 | 0.5 | 12 |

  Pitch and yaw use `EOO_OffsetMax` (full amplitude at the start), roll uses the default random initial offset. No `Frequency` is set on any of them, and no location or FOV oscillation (the landing effect has Z -40 cm, the hit rolls have none).
- `Characters/_Core/Comp_CharacterFalling`: on landing, when `GetCharacterTaggingSlowPercent` is above 0, `ClientPlayAimpunchSimple(LandWhileTaggedHitRollEffect, LandingCameraShakeCurve(fallDistance), true)`; then, for the locally controlled or spectated pawn, `ClientPlayAimpunchSimple(LandingCameraShakeEffect, curve, false)` (the existing landing shake). The curve is (0,0), (25,0), (200,1), (400,2) in cm. Fall damage of 600 cm or more also applies `JumpLandSlowGameplayBuff` and plays `FXC_Character_FallDamage1P` (audio only).

HUD, not camera: `DmgType_Base` has `ShowDamageDirection` and `ShowNormalDamageIndicators` (true by default, false for fall damage and the bomb plant explosion), `HUD_HitIndicator` is a texture, and `Characters/_Core/Gamepad/Haptics/.../FFE_DamageTaken_Percent_{20,60,80,100}` are controller rumble.

Other camera shakes found, none triggered by a bullet hit: LandingCameraShakeEffect, ability shakes (`CameraShake_Clay_X_Fire`, `CameraShake_FishingHook_Fire`, `CameraShake_Terra_C_TimeSlowGrenade_Fire`, `CameraShake_Clay_Q_Fire`, `CameraShake_Pandemic_X_Casting`, `CameraShake_Clay_P_ShellShocked`, Cashew and AggroBot landing curves), `CameraShake_Global_Concussed` through `Comp_FXC_CameraShake`, knife `CameraShake_SimpleMovement` (every melee WhileEquipped FXC), and `CameraShake_DeceptionOrb`. `package_rdeps` of the five HitRoll classes returns only BasePawn (Shotgun, Pistol, Rifle, MachineGun results) and Comp_CharacterFalling (LandWhileTagged); the damage types reference them as properties.

What is not proven:

- The scale the native code passes with a hit roll. `CameraShakeDamageScalar` 0.1 is only a default on BasePawn; how damage maps to scale lives in native `ShooterCharacter` (`ClientPlayAimpunch`) and is not in the pak. AimVal uses scale 1 (the class as authored), provisional.
- The `Frequency` default of an unset oscillator and the sign of the random roll. AimVal treats the oscillators as constant offsets under the blend envelope, the same reading the existing landing shake uses, with the roll sign random per hit.
- Whether the cooldown starts on every hit or only on a played roll. AimVal starts it on a played roll.
- Per hit versus per shot for shotguns (several pellets share the 0.75 s window anyway).

Searched and not found: openVaim (`.upstream/open-aim` `app/site/next/js`, `app/site/local`) has no hit reaction on the local camera; `enemyShot` events only feed stats (`damageTaken`) and the death replay. In VALORANT data nothing referenced a camera shake from `BaseController`, `FXC_CameraControl`, `BaseShooterCamera` (an empty scene root) or the third person `TP_Core_HitReact_*` animations (those are what other players see). A name search for flinch, camera anim, camera effect, damage flash and hurt found no victim camera asset. Not exhaustively searched: every blueprint that might call `ClientPlayAimpunchSimple` (only the asset reference graph, which lists the five classes above).

AimVal: Duels learn of damage from `HitEvent` with `victim == seat` (`apps/client/online_session.cpp`, drives `DrillShotEffects::damage_from` for the HUD) and Drills from `DrillEnemyShot` (`apps/client/drill_session.cpp`). The model is `HitRollShake` in `engine/render/viewmodel/procedural.hpp`; it feeds the same camera roll and pitch path as `LandingCameraShake`.

Implemented 2026-12-09: `hit_roll_kind(weapon, headshot)` picks the class (Odin headshot plays the Rifle roll, any other Odin hit the machine gun roll, Ares has no body roll), `HitRollShake::on_hit` holds the 0.75 s gap (started only by a played roll) and `on_land_tagged` plays the landing roll scaled by the landing curve. Blend in and out multiply as in a UE legacy shake, pitch and yaw are constant offsets at full scale 1, the roll keeps its amplitude with a random sign per hit. `CameraShakeDamageScalar` is not used (not proven). Both sessions call it from the hit that lands on the local player, and `camera()` adds the pitch, yaw and roll to the view. Capture: `tools/ui/capture-victim-camera.ps1` (`AIMVAL_TEST_HITROLL`) saves a still before the roll and one at its 0.05 s peak. No server or protocol change: the roll is client side and only reads the existing `HitEvent` and `DrillEnemyShot`.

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
