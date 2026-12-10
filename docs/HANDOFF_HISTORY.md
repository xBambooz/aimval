# Handoff history

## A2 2026-12-10 map textures (t3/map-textures-source-size, merged into dev)

- Maps now build packs from source-size base color and normal textures. `tools/map/import-map-textures.py` resolves each GLB material to its VALORANT material instance, exports Diffuse and Normal at authored size (Ascent HerringBone 256 to 1024), flips the DirectX normal green channel and writes UASTC KTX2 into `assets-local/aim-maps-hires`; `aimval_import` applies the manifest and compacts replaced GLB textures (`apps/import/sources.cpp`).
- All 11 packs rebuilt: total 2.1 to 4.0 GB (1.9x). Ascent 179 to 409 MB (2.3x), Corrode 226 to 383 MB (1.7x); the per pack range is 1.5x (Pitt) to 2.4x (Bind). No pack came near the 4x stop point. Import takes 2 to 9 s per map; a first install adds a few minutes.
- Ascent VRAM with `--bench ascent`: 484 to 715 MB (+231 MB), measured from nvidia-smi memory used minus the idle baseline.
- Captures `build/validation/map-textures/*-before.png` and `*-after.png` for the Ascent herringbone floor, the Corrode courtyard wall and the Haven stone wall plus pebble floor. Haven shows the clearest gain; the Ascent plaster wall gains fine mortar and cracks.
- `assets-local/aim-maps-hires` (959 MB, 4248 KTX2) is listed in `tools/release/publish.mjs` and ships as `data/overrides`; a Dev publish is needed. No game server change, the server reads collision only.

## A7 and A4 2026-12-10 (t3/a7-a4-ao-melee-fixes)

- A7 done: `bind_depth_stream` never bound the map index buffer. The SSAO depth pass reused the previous pass's buffer (a 16 bit one) whenever no shadow cascade redrew, which is exactly the standing still case, so the AO depth went nearly empty and AO vanished. Moving refit the cascades and rebound it. `AIMVAL_AO_TRACE` logs the pass state, camera step, AO depth coverage and AO image mean. Release, same pose: still 320 valid depth probes and `ao_mean 0.9994` before, 29936 and `0.9432` after; moving 29932 and `0.9442` before, 29928 and `0.9444` after, so only the still case was broken. Captures `build/validation/map-ao/{still,moving}-{before,after}-corner-1280.png` and `still-diff-x8-corner-1280.png`.
- A4 verified, no change: the 1P melee mounts the knife at `R_WeaponPoint` with the pack's attach q (0.5, 0.5, 0.5, -0.5) and camera (0, -0.0771, 167.3119) cm. The game's idle pose (`FP_Core_Melee_S0_Tactical_IdlePose`) puts the socket at (57.75, -22.55, 147.66) cm, 10.4 cm from the wrist bone and 0.09 cm below it in Z, inside the palm; the projected socket (996, 671) lands in the fist. The shipped `knife.pack` manifest is byte-identical to the current upstream data, and the melee idle additive has a zero `R_WeaponPoint` delta at frame 0. Prelude to Chaos has no melee in the game data. Captures `build/validation/melee-pose/{default-knife-idle,default-knife-idle-marked,default-knife-idle-hand-1280,default-knife-grip-marker-1280,kuronami-idle,xenohunter-knife-idle}.png`.
- Checks: Debug and Release build clean, the live before and after Solo Duel runs exit 0, and the traces above are from those builds. The full Debug suite is 321 of 322 cases; the one failure is `aimval_shadow_rendering` (`Agent shadow config loads and caster uploads follow the selected mode` segfaults inside `GroundShadows::prepare` on Debug only). Release passes it, and it reproduces with this item reverted, so it predates A7 and A4. The two known pack cases passed. No server, lobby, protocol or Dev publish change.

## Spec D README, site, GitHub release 2026-12-10 (t3/aimval-release-readme-site, merged into dev)

- D3 done: GitHub release `v0.1.0` on xBambooz/aimval with AimValSetup.exe as its only asset (the Live bootstrapper, sha256 52c18bb0..., byte-identical to the file bambooz.dev serves). `https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe` downloads it. `release-live.ps1` now creates or updates the release on every Live publish, with this version's `PATCH_NOTES.md` section as the notes; the update path ran on v0.1.0, the create path is untested end to end. Installer evidence: `aimval_installer_tests` and `aimval_installer_coexistence` pass. The full `tools/release/test-install.ps1` cannot start because `publish.ps1` stops on `aimval_tests`, which fails the melee 3P fallback assertion (the built `weapon-melee.pack` is in the shared content) and the missing `aimrush1.pack`, the two known cases. The same gate will block the next Live publish until those are dealt with. Log `build/test-install.log`.
- D1 done: README on the openVaim model (centered icon, title, one line, badges, stable download link, five captures) with the measured latency table from `docs/INPUT_LATENCY.md`. Captures are 1600 px in `docs/images/`: hero Haven, a Haven site hold drill, a Solo Duel on Ascent, the lobby and the sensitivity settings. `tools/ui/capture-readme.ps1` reproduces them on the Release client (secondary monitor, angle aids off, throwaway APPDATA, loopback Solo Duel). Build and developer notes moved to `docs/BUILDING.md`. Render check `build/validation/spec-d/readme-desktop.png` and `readme-phone.png`.
- D2 done, one deploy left: page at https://bambooz.dev/aimval/ (site repo 8662e59, 922adf3; deploy log `vps-pages/shared/DEPLOY_LOG_2026-12-10-aimval.md`). nginx adds the page, `/aimval/images/` and the cached GitHub release proxy `/aimval/api/release.json` (cache zone in `/etc/nginx/conf.d/aimval-cache.conf`); manifests, blobs and setup still serve. Captures `build/validation/aimval/live-desktop.png` and `live-phone.png`; the Download click fetched the v0.1.0 asset (732160 bytes, sha256 matches).
- Lobby: `GET /aimval/lobby/online` returns `{"players":n}` for parties, matches and the arena, cached 10 s, with no names or codes; lobby tests 27 of 27. Lobby redeploy needed before the Players online section shows a number; until then the page reads "Live count unavailable". No game server or protocol change.

## Spec B 1P animations and Prelude VFX 2026-12-10 (branch t3/fix-1p-anim-vfx-spec-b)

- B3: the sim zooms during the draw clip (upstream rule, `update_weapon_zoom` has no equip gate) while the viewmodel stayed in the draw pose, so FOV was in ADS and the gun and sight were not for the clip length (about 1.5 s on the Vandal). Fix in `Viewmodel::Impl::prepare`: ADS during equip latches `equip_ads_cut`, which ends the draw pose until the next equip. Test `viewmodel ADS during the draw clip reaches the ADS placement` fails without the latch. `capture-ads-spray.ps1` now also saves `vandal-<mode>-equip.png` (signal `adsequip` at 0.9 s).
- B2: the drill does not advance under the match overlay, and `DrillSession::resume()` and `OnlineSession::step` (input inactive) cleared the inspect clock. Both keep it now; the drill clip pauses with the sim and continues on resume, online keeps playing because the sim runs. Shots, reload, ADS and switches still cancel it. Test: `Gun inspect obeys equip and action cancellation in a drill`.
- B1: root cause found by trace. `OnlineSession::predict` returned early in phases other than freeze, fight and active post-kill (death, result) without stepping the weapon, and `gun_.tick` is the viewmodel clock, so the 1P clock froze for the result phase of every round and jumped back at the swap. Fix: `CombatLoadout::idle()` ages the weapon in both early returns. `AIMVAL_VM_TRACE=<file>` (frame_loop.cpp) writes the per-frame viewmodel clocks. Release trace before: 195 flat frames, longest run 57, 6 backward jumps; after: 1 flat frame, 0 backward (`build/validation/round-swap-anims/trace-before.csv`, `trace-after.csv`). Test: `Combat loadout idle ages the weapon so the viewmodel clock keeps running`. Not measured: fire and restore deadlines during frozen server phases.
- B4: the Prelude descriptor lacked every inspect and reload effect. `tools/skins/merge-generated-fx.cjs` copies translated effects into the hand descriptor (`--prefix inspect-,reload- --skip -elecstone,-debrishard,-debrishardburst`), `demonstone-vfx.cjs` resolves their textures and meshes through `fx-translate.cjs` (needs `assets-local/_work/dsauto`), then `import-demonstone-vandal.cjs --work assets-local/_work/dsauto --skip-sounds` and `aimval_import --viewmodel <id>` for the four chromas. Left out: ElecStone (its only texture is the Debug number strip, drew digits), debris sprites (4x4 flipbook, drew a solid quad; the sprite type has no subUV), equip effects (not asked), inspect beams (`CoreBeam` beam type data).
- Captures: `build/validation/b3-ads/vandal-ads-equip.png` (sights up 0.9 s after equip), `build/validation/prelude-dome/rel-<chroma>-<inspect|reload>.png` and `sheet-release.png`. No live Esc inspect capture (B2 covered by the unit test) and no PNG series of three swaps (B1 covered by the traces).
- Packs are content: the Prelude packs need the Dev publish. No server, lobby or protocol change.
- Public push check reports 235 findings in existing tracked files; this work adds none.

## Spec C UI, devtools, Discord 2026-12-10 (t3/spec-c-dev, merged into dev)

- C1 done (devtools 7e2da920). C2 done on devtools 630a4992 (not in dev): `OnlineSession::dev_crosshair_point()` falls back to 12 m ahead plus a floor drop when the crosshair hits the sky. Two-human Duels still reject bot commands on purpose (spawnBot would teleport the other human, every bot DevOp is `botRoom` gated). Live proof: `build/validation/spec-c2/baseline.png` and `server.log` (spawn request, sent and server lines agree). The sky fallback is build and unit test verified only. Server redeploy from devtools needed (lead).
- C3 not done. KAY/O is codename Grenadier. The glitched gamemode sheet (squares and X's) is not identified: only character select face sheets found (`ps_CS_faceExpression_01`, `tex_CSfaceExpression_*`, `m_HudGlitch`, `m_glitch_01/02`). Current face data: `data/render/agents/kayo-face.json`, `engine/render/agents/kayo_face.cpp`.
- C4 done: lobby color buttons show a baked KAY/O head and shoulders per color (`game/screens/player_screens.cpp`, `duel_lobby.rcss`), falling back to the old swatch when `ui/kayo_colors/kayo_0.png` is absent. Images come from `python tools/ui/bake-kayo-colors.py <aimval.exe> <assets-local>` (offscreen `--agent-shot`, team_tint 0 to 7) into `assets-local/ui/kayo_colors/`; they are not committed, a Dev publish must include them. Capture `build/validation/spec-c4/lobby-picker.png`.
- C5 done: team objective symbols (defenders left, attackers right, 20x20 per `TeamParticipantsWidget_v2`) drawn at the bar endcaps. Textures extracted by `tools/skins/extract-hud.ps1` (changed) into `assets-local/ui/hud/frames/symbol_*.png`. White tint and which side gets which symbol are provisional (Duels have no sides; widget export has no tint). Capture `build/validation/spec-c5/topbar.png`.
- C6 done: shield icon 38 px and number size 14 at the widget padding (`ArmorHUDElement_CharacterHUD`). The game font is DIN Next, not extractable, so Bahnschrift stays with a double draw for the Medium weight. Capture `build/validation/spec-c6/shield.png`. No VALORANT reference frame is on disk, the reference is the widget export.
- C7 done: `game/services/discord_presence.cpp` (pipe IPC, worker thread, retry every 5 s), toggle "Discord activity" at the end of the General settings tab (`discordPresence`). Live proof `build/validation/spec-c7/ipc.log` (READY, SET_ACTIVITY Main menu, cleared on exit). The reply carries no `large_image`: the `logo` art asset is not uploaded in the Discord application 1580635420859826340 (Developer Portal, Rich Presence, Art Assets). Needs Ryan.
- Checks: Debug and Release build clean after merging dev, doctest Discord 3 of 3, settings and lobby 30 of 30, `tools/check.ps1 -Fast` only the known 3P packs and map PVS cases. No AV bump and no protocol change; the Dev publish ships C3 to C7 (client and assets).

## Fix round 2026-12-10 lead (Opus lead, Codex Jimmy GPT-6.1 Terra medium workers)

- Specs: `build/specs/2026-12-10/` (git-ignored, main checkout). Baseline dev 0e1fcd45, devtools 95ce2209, Dev 0.1.0-dev.402d36d3b220, server AV19.
- Wave 1 started 2026-12-10 on Codex Jimmy (Ryan and Sysco at 100% weekly): A (maps, combat), B (1P anims, Prelude dome), C (UI, devtools C1 and C2, Discord). Wave 2: D (README, site, GitHub release) when a slot frees.
- Discord Application ID for C7: 1580635420859826340 (from Ryan, image key `logo`).
- Terra quit with research only on A (three times), C and B; per the brain Terra hard ban the rest goes to Sol. A5 went to Sol high. B WIP 8ba9a0bf on origin t3/fix-1p-anim-vfx-spec-b (B3 equip ADS candidate in viewmodel.cpp), held until Jimmy session use drops (52% at 17:40 UTC). C continuation on Terra from devtools t3/spec-c-devtools 12f17363.
- C1 done (devtools 7e2da920, HQ posted). C2 WIP devtools a0b3e567 on t3/spec-c-devtools (Solo Duel spawn works in a capture; two-human Duel test expects bot commands rejected; online fix and redeploy open). C3 to C7 not started. Jimmy 5-hour session at 91% at 17:45 UTC (resets about 22:15 UTC); no Codex account has room, launches held.
- 17:50 UTC: A5 Sol hit the Jimmy limit after writing the code (origin t3/a5-melee-damage 1845e518, unvalidated). Ryan chose Claude Sonnet medium: A and B on Claude Bambooz, C rest on Claude Ryan. D waits for a slot.
- Routing from 18:30 UTC (Ryan): new workers on DeepSeek V4.1 Flash 1017 variant high (opencode deepseek/deepseek-flash), Codex Sol low when Jimmy resets; running Sonnet A, B, C keep going. Batched testing per worker. Queue when slots free: D, sccache build cache, A7 (map AO only while moving), A8 (hit shapes follow 3P anims, server), C8 (aim assist stops after a kill) and C9 (through walls option, recoil control), both devtools. New items are appended to the spec files.
- 18:50 UTC: C done except C3 (dev b42e32d4, devtools 630a4992, HQ posted). Lead fix d66605db: publish.mjs ships ui/kayo_colors (Dev publish threw on the unlisted C4 portraits). Pending: game server redeploy from devtools for C2 (batch with A5 once the A report says whether AV changed), Ryan uploads the Discord logo art asset, C3 glitched visor sheet not found. D running on DeepSeek Flash high.
- 19:10 UTC: B done (dev b494f4f2, HQ posted; needs a Dev publish; B1 and B2 have no captures, the B3 capture the worker cited is missing). sccache worker started on DeepSeek. Running: A (Sonnet), D and sccache (DeepSeek). Queue: A7, A8, C8 and C9.
- check-public-repo reports 235 findings that predate the round (tracked AGENTS.md, handoffs, specs); workers add none, they do not block pushes.
- Lead deploys after the client change is on Dev: A3 (map data), A5 (game server), C2 (from devtools), D2 (lobby endpoint).
- sccache build cache: `tools/bootstrap.ps1` fetches pinned sccache 0.21.0 into `.tools`, `tools/devshell.ps1` shares one disk cache in `%LOCALAPPDATA%\aimval-sccache` (20G, one server per worktree), CMake sets the launchers and Debug `/Z7` only when sccache is found. Fresh-worktree cold Debug 298 s / Release 309 s drop to warm 56 s / 86 s (86% hit; every non-test object from cache, the 39 test TUs rebuild because `AV_TEST_SOURCE_ROOT` bakes the worktree path).
- 20:20 UTC: A partly done (A3, A5, A6 merged; A1, A2, A4, A7, A8 open; HQ posted). Dev sync was blocked by dev into devtools conflicts (frame_loop.cpp, combat_loadout.hpp); worker merge devtools 58b97d56, then lead merge f3ee5c24 (dev 2f3243bc, clean, lobby tests 27 of 27). Dev sync building. D done (dev 9f5739cf, a0f1ca16, d52fedcb, HQ posted); lobby.mjs from f3ee5c24 deployed to minecraft-server, `/aimval/lobby/online` returns 200. Live publish gate fails on the two known test cases (melee 3P fallback, aimrush1.pack). C8 and C9 running on DeepSeek. Game server redeploy (A3, A5, A6, C2) waits for the Dev publish.
- 20:30 UTC: Dev is 0.1.0-dev.58b97d564e32 (A, B, C included). The f3ee5c24 run failed its readback with ssh ENOBUFS (manifest base64 over 1 MB); lead fix 2a06bf44 raises maxBuffer, the next sync run should publish f3ee5c24 or later. Next lead steps: confirm channels.json moves past 58b97d56; game-guard, build-linux.ps1 from devtools, `deploy.ps1 -ServerId 38 -Uuid 07af3c9f-b166-4404-a096-63bf1776bf5b -WhenIdle` (Git usr/bin on PATH) for A3, A5, A6, C2; HQ post for the deploy. Queue: A7 plus A4 next (DeepSeek Flash high unless Jimmy has room), then A8, A2, A1. Round end: trim this file under 15 KB.
- 19:45 UTC (continuation lead): Dev is 0.1.0-dev.6607cdd01bb3 (dev 7943032d plus devtools), so 2a06bf44 fixed the readback. Game server redeployed from devtools f3ee5c24 (status reports commit f3ee5c24, AV19): A3, A5, A6, C2 live; HQ posted. A7 plus A4 running on DeepSeek Flash high; C8 and C9 and sccache still running from the previous lead. Queue: A8, A2, A1, C3 (needs Ryan's visor reference).

## Spec A maps and combat, 2026-12-10

- A5: primary and alternate knife swings resolve after 23 ticks using the current eye, posed hitboxes, map sight and target facing. Drills apply damage to bots. The Duel server schedules the hit after the click is released and reports it through the existing shot, damage and kill events. AV19 stays in use. A game server redeploy enables online knife damage.
- Proof: Debug and Release combat doctests and the loopback net smoke passed. The Release Solo Duel capture `build/validation/melee-damage/solo-duel-knife.png` shows the equipped knife, a knife icon in the killfeed, and a round win with 125 damage. The local Ascent fixture places a light-armored bot facing away from the player.
- A6 done: Classic right click uses the 13.09 burst stability (spread 1.9 deg first shot, 3 pellets, 2.22 per second cadence, move error from `BurstStability`), see `docs/WEAPONS.md` Classic right click. Doctest `Classic right click*`. Server and client share `step_weapon`, so the game server needs a redeploy for online Duels. No live burst capture taken (openVaim has no right click to compare).
- A3 done in code: Corrode (`rook`) had 16 `SuperGrid_Box` spawn barrier volumes (85 m tall planes, no art behind) in the projectile set that blocked and wall banged bullets; `projectile_world.cpp` now drops all `SuperGrid_*` volumes (16 to 0, other maps unchanged). Test `Corrode spawn barrier planes*` fails without the fix. Audit: `AIMVAL_AUDIT_VOLUMES=rook aimval_tests -tc=*audit*` (floating counts on triad, jam, ascent are unreliable). Game server redeploy needed. No live capture of a shot through the old plane.
- A2 not fixed: the map GLB (openVaim bake) textures are 2x to 4x smaller than the game (Ascent: 256 vs 512 for most, 256 vs 1024 for HerringBone brick, 256x128 vs 1024x512 for dark slatted wood). Loader and sampler are fine (anisotropic, no LOD bias). Next step: re-extract base color and normal at source size in the map import and rebuild packs (ascent.pack is 179 MB today, expect 2x to 4x), then measure VRAM.
- A4 not started (melee mount is `engine/render/viewmodel/viewmodel.cpp` near `melee_xform`, `offset`, `attachment`).
- A1 partly: PVS fallback test cherry-picked (d0d31b9d); code reading shows `Pvs::mask` returns an empty mask (draw all) outside baked cells and `Pvs::visible` treats short masks as visible. Frustum (`BoundingFrustum` vs batch box) and the depth stream (position only vb, same indices) not yet checked on real routes with `--bench --hold-bench-poses`.
- Batch checks: Debug and Release build clean, `tools/check.ps1 -Fast` only the two known failures (3P pack fallback, map PVS missing pack).

## Spec E1 scene smokes done 2026-12-10 (AV19, merged into dev)

- Data: `data/rulesets/smokes.json` (Omen, Clove, Brimstone, Jett, per-row source). Game SmokeDuration is Omen 14.7 and Clove 13.5, not the spec 15 and 14. Clove and Brimstone radius are provisional (hollow mesh scale, inferred). Astra is not confirmed and is left out.
- Server: scene `smokes: [{agent,x,y,z,delay}]` (`duel_setup.cpp`), armed per round in `duels.cpp` (form = round start tick + delay, the freeze counts), blocks sight in `duel_can_see` (reaction stats, Duel bot, client minimap). Wire AV19 carries up to 6 smokes; AV18 and AV19 reject each other, so game server and lobby deploy together. Tests `apps/tests/duel_smokes.cpp`.
- Client: smokes draw as a tinted Jett cloud sphere (stand-in with the real radius and timing, `frame_loop.cpp` after `presentation.emplace`, tint in `drill_draw.cpp`). Omen and Clove openVaim VFX are not ported. The scene has no side field, so no ally and enemy colors. `AIMVAL_SMOKE_LOG=1` writes `smoke-log.txt` beside the exe (age and phase per smoke, plus a CAPTURE block at the `--out` frame).
- Capture: `tools/server/local-duel.ps1 -SceneFile <scene>` swaps the map draft. Cloud textures need `<AIMVAL_PACK_ROOT>/effects/local/jett-smoke` (puff.png, wind.png from `.upstream/open-aim/app/site/local/jett-smoke`); a repo `content` junction has none, so a dev run draws no cloud until they are present (a scratch pack root with junctions to agents, audio, maps, viewmodels works). Player side is random per run (attacker at the Omen, defender at the Clove). Images in `build/validation/duel-smokes/` of the main checkout.
- Checks 2026-12-10: Debug and Release build clean, smoke, transport, Duel and Arena doctests pass (Release 91 of 92, the one failure is the known 3P packs case). `tools/check.ps1 -Fast` fails only the known 3P packs and map PVS cases (missing packs); the DrillSession angle aids timing case failed once under load and passes alone. The Debug Arena silent peer test overflowed the default 1 MB stack after AV19 (dev needed between 768 KB and 1 MB, now between 1 MB and 1.5 MB), so `aimval_tests` links with a 8 MB stack on MSVC.
- HQ Dashboard: Smokes panel in `public/duels.mjs` (HQ Dashboard repo, 2bd1f8f, 17e554e), deploy by the lead.

## Spec E audio and third person done 2026-12-10 (t3/spec-e, merged into dev)

- E2: pistol, autopistol, luger, revolver, slim and melee holds come from the game idle and crouch poses (ActorX PSA, `tools/agents/import-hold-poses.cjs` writes `data/overrides/agents/holds.json`; `aimval_import --agents` adds `<clip>:<hold>` clips). `weapon_hold()` and `resolve_hold()` in `engine/render/agents/agent_data.cpp` pick the class from the weapon pack id and log once when a class is missing, falling back to the rifle hold (unarmed for melee). Knife: socket and bone were right; the unarmed pose put R_WeaponPoint 30 cm from the hand and the gun attach rolled the blade downward. Fixed with the melee pose plus a melee attach in `apps/import/agent_sources.cpp`. Captures: `tools/agents/capture-3p-holds.cjs` (offscreen `--agent-shot`), sheet in `build/validation/3p-weapons/after-sheet.png` of the main checkout. A Dev publish rebuilds the agent packs from upstream, which also refreshes walk clips to the current bundle.
- E3: measurements are in `build/validation/audio-quality/notes.md`. Mixer, spatializer and conversion are transparent. Real causes: bus sum passed full scale in a burst (1.233 peak) and 143 of 571 exported WAVs had hard clipped samples. Fixes: master bus limiter in `engine/audio/src/mixer.cpp`, float decode with whole clip scaling in `tools/audio/wem-to-wav.mjs`. Regenerate footsteps and impacts with `tools/audio/extract-footstep-surfaces.ps1` and `extract-impact-surfaces.ps1` (set `AIMVAL_FMODEL`, pass `-Cue4ParseDir`). Record the bus with `tools/audio/record-bus.ps1`. Not done: Wwise volume offsets (-4 to +5 dB per random sequence) are not applied.

## Spec B in-game HUD 2026-12-10 (branch t3/hud-b, merged into dev)

- B1 done (874094da): kill banner tiers 2+ no longer land at random spots, captures `build/validation/kill-banner/after-k1.png` to `after-k6.png` and `after-sheet.png` (centered, aligned every tier, headshot on k6).
- B2 done (31796916): dark disc behind the minimap removed, `build/validation/minimap-bg/after-sheet.png` on Ascent, Haven and Icebox.
- B3 done (cc8525cc, 41454efb): VALORANT minimap centered, size, zoom and cones imported, fixed (noncentered) layout, `build/validation/minimap-import/fixed-crop.png`. No capture of the wizard preview itself; importer and settings are covered by unit tests only.
- B4 done: the weapon loadout panel now follows the game widgets (`WBP_WeaponWheel_PC` in `FirstPersonHUDPC`, `WBP_View_EquippableHUDElement_PC`): flush right, bottom 170 units above the bottom edge (it was at 54 percent of the height), icon right edge 104 from the right, 89 wide key box with the 28 wide ornament line and diamond, key cell, icon fitted into 185 x 40, name 10 pt and skin 8 pt, 2 units of row padding, scale = height / 1080. Layout is a pure header, `apps/client/weapon_wheel_layout.hpp`, tested at 1080p and 1440p in `apps/tests/weapon_wheel_tests.cpp`. Removed the invented highlight wash behind the equipped row (no such draw in the widget). Same icon size for every row (the widget has no larger equipped size).
- B4 proof: Release client on the secondary monitor with `tools/weapon-switch-capture.ps1 -Configuration release`, captures in `build/validation/loadout-panel/` (`after-sheet-1080p-overlay.png` draws the game-data positions over the capture, measured error 0.5 px on the line, 1 px on the bottom). No VALORANT screenshot of the panel exists on disk, so the reference is the extracted widget data. No 2560x1440 live capture (the secondary monitor is 1080p); 1440p is covered by the layout test.
- Unverified: the idle fade. The widget animation `InFadeOut` fades the element to alpha 0 between 3.135 s and 4.092 s, but the blueprint bytecode that decides when it plays was not read, so the panel keeps a 0.30 floor and only the timing is from the game.
- No server, lobby, protocol or launcher change from spec B; a Dev publish ships it.

## Spec D shared side done 2026-12-10 (AV18, branches t3/d4-shared, t3/d5-shared)
- D4: player hit shapes use `DrillBodies::player_pose` (rig yaw = view yaw + pi) on the server duel hit test and the client. Gameplay change: game server redeploy, no protocol change.
- D5: AV18 adds the player model id as 4th skin slot; server drops it unless `Peer.modelAllowed`; `tung.pack` built by `tools/agents/build-tung-sahur.cjs` and shipped by `tools/release/publish.mjs` (Dev and Live). Client Dev publish, game server and lobby redeploy together. Model license is unverified (no license file in the zip).

- D5 polish (branch t3/tung-sahur-3p-polish): the gun is drawn for every look (`R_WeaponPoint`, shared rig); the Tung hand sat 6 cm back with unweighted fingers, now arm joints on the measured bends, hand sized to the rig palm and finger-weighted (`tools/agents/tung-sahur-skin.py`). The Classic and knife "tear" was 168 open edges on the mirrored right arm rim, now closed by a hole fill (0 open). `rig-skeleton.cjs` reads base poses stored as models.bin parts. No protocol or server change. Captures `build/validation/tung-sahur/`. Remote view fixed and captured (`build/validation/tung-sahur/a-*.png`, `b-*.png`, `c-*.png`): the opponent's `Instance` look was a `string_view` into the frame's short `remote_skins` string, which no longer held "tung" when the renderer read it, so every observer saw the default agent; it is now the literal. Capture needs `node tools/server/capture-tung.mjs build/release <out> b-sees-tung b-sees-off b-nopack-tung` on `devtools` (test state `testApproach`/`testFace` walk A up to 3 m of B and turn B, because Duel spawns have no line of sight; do not set AIMVAL_PACK_ROOT or AIMVAL_ASSETS). `agent.skin` (frame_loop.cpp near the remote `Instance`) is the same kind of view into `frame.remote_skins` and is unaudited.

## Spec A menus, patch notes, launcher 2026-12-10 (worker)

- A1 done: Enter in the Duel lobby chat sends once and keeps focus (RmlUi raises a change with linebreak; the generic commit path blurred the field, and the keydown path also sent, which doubled the message). Proof: loopback lobby plus PostMessage, one chat line per Enter, field cleared and focused, build/validation/lobby-chat-enter/after.png.
- A2 done: the .maps and .map-card CSS was dead (no markup). The real defect was the home picker scene art (.ml-scene-img) fixed at 1660 px wide, so at 2560x1440 it stopped at 1920 and stretched. It now covers the stage from the 260 px fan edge to the right edge (fit_scene_image, refit every frame). Captures build/validation/home-maps/1080.png and 1440.png.
- A3 done: Dev notes are generated from user facing commit subjects since the previous Dev commit (tools/release/patch-notes.mjs, publish.mjs), release-live.ps1 writes a version section into PATCH_NOTES.md, Next release now lists the new features, the launcher notes box scrolls. Capture build/validation/patch-notes/launcher.png. Needs a Dev publish to show.
- A4 done: zstd blobs. publish.mjs writes blobs/<sha>.zst next to the raw blob (encoding zstd, packedSize), deploy.mjs verifies them, the launcher decodes with a pinned zstd 1.5.7 and falls back to raw. Skip-content install 32.2 to 12.6 MB (61 percent), 2.50 to 1.10 s, numbers in build/validation/launcher-speed/. VPS nginx needs the blob regex change in tools/release/server/aimval-nginx.conf (lead applies it) before the saving shows; until then the launcher falls back to raw.
- Not done: no old launcher binary was run against the new manifest (code reading only), and no clean install from the real Dev server (test launchers only reach loopback).

## Fix round 2026-12-09c lead (Opus lead, Claude Ryan Sonnet 5.5 medium workers)

- Specs: `build/specs/2026-12-09/` (git-ignored, main checkout). Wave 1 started 2026-12-10: A (menus, launcher), C (render stability), D (devtools, private repo first). Wave 2 when slots free: B (HUD), E (smokes, 3P anims, audio).
- Ryan was in Fortnite at the start; workers build and test, and hold live launches until `game-guard.mjs` clears.
- The lead deploys protocol bumps, game server and lobby after the client change is on Dev.
- Routing update (Ryan, 2026-12-10): Terra for C and E, Sonnet medium for A, B, D. C had already started on Sonnet and keeps running. E goes to Terra medium on Codex Jimmy (Ryan and Sysco at 100% weekly). B started on Sonnet. C failed twice (Sonnet hit its turn limit, then Terra on Jimmy quit with no frame loop change); WIP on `t3/render-stability-c` c724512f, notes in its `docs/SPEC_C_WIP.md`. Lead read the code: on devtools `frame_loop.cpp` (about line 3520) the 3P self model takes `local->position` (latest predicted tick) and `camera.yaw`, while the camera eye comes from `render_pose(interp).eye` (`online_session.cpp:1427`, `drill_session.cpp:1073`). The fix is to place the self model from the same `render_pose(interp)`; `AIMVAL_CAMERA_TRACE` (frame_loop.cpp:717) logs eye and the first agent, so it can show the tick sawtooth before and after. 2026-12-10 05:40: A done (17aefb42, nginx `.zst` blob rule applied on bambooz.dev, backup `/etc/nginx/aimval-backup/bambooz-aimval.conf.20261210-063711`, HQ posted). B, C, D workers all hit the Claude Ryan 5-hour limit at once; relaunched split across Claude Ryan (D) and Claude Bambooz (B, C). Dev sync is BLOCKED: merging dev into private devtools 3f4566f6 conflicts in frame_loop.cpp, Dev stays at 0.1.0-dev.de793c989f11 until the D worker pushes t3/d-tools (dev already merged) to private devtools. After Dev has AV18, the lead redeploys game server (D4 hit shapes, D5 model rule, C3 decor) and lobby together. 2026-12-10 06:00: C2 done (devtools f8f68c9c, dev 3f2de81f, trace offset 39.4 mm to 0, HQ posted); devtools now contains dev, the Dev sync builds again. C1, C3 (WIP `t3/render-stability-c` 61761839, local only, named spots not located), C4 remain. E split: E3 and E2 on Terra (Jimmy) now, E1 smokes later in its own brief. B done (e6b7a5dc, HQ posted). F research done: `build/specs/2026-12-09/F-openvaim-gap-research.md` (top gaps: Reyna, Raze, Iso kits; Kill Contract and Counter Raze drills have cards but no rules; rope climbing). E3 and E2 Terra quit with measurements only (WIP 799fc734 on `t3/spec-e`: bus never clips, converted WAVs match direct decodes); swapped to Sonnet on Claude Ryan per the Terra hard ban. C rest (C3 via minimap callout positions, C4, C1) on Sonnet, Claude Bambooz. D done except D5 polish (private devtools 7ba79073, dev 31f6b6c3 snapshot codec carries the 4th skin slot; HQ posted): the Tung model shows no held weapon and its arm tears on Classic and knife, the remote view is covered only by a net test, and the model's license is unconfirmed (closest match Sketchfab MakeCrow CC BY 4.0 at 1.3k triangles, not our 3.8 MB FBX), so tung.pack must not reach Live until Ryan gives the source. E1 smokes running on Sonnet (Claude Ryan). Lead deploys game server and lobby from private devtools once Dev publishes AV18 (watch on channels.json). 2026-12-10 07:15: E3 and E2 done on dev (f204a863: 9c7fbaec holds, f9e80dac knife, 1f83c2a2 bus limiter; HQ posted). Lead found a D4 regression: since 3418ae8b (`DrillBodies::player_pose` adds pi to the view yaw) the D13 duel test misses a straight shot; with the flip removed it passes. Server deploy is ON HOLD until a Claude Bambooz worker fixes D4 and merges to dev. HQ deploy also published the E1 smokes editor (HQ 2bd1f8f) before AV19 reached the server. Queue: D5 weapon hold and remote view (openVaim gap research, Sonnet, read-only, output `build/specs/2026-12-09/F-openvaim-gap-research.md`).

- Lead continuation state (2026-12-10 07:30, lead thread hit its turn budget):
  - Done on dev: A (17aefb42), B (e6b7a5dc), C2 (3f2de81f), C3 decor collision (a20bcdd3, 1b304d33, merge 46a68f22), C4 repro only (6e022234, no hang in 40 cycles, `latency.configure` NvAPI SetSleepMode stays an unproven suspect), D1 to D4 (D4 3418ae8b), D5 AV18 (ac9f855e, 31f6b6c3), E3 and E2 (f204a863). All have HQ posts.
  - Running: D4 regression fixer (Claude Bambooz Sonnet, child thread of the old lead, branch from origin/dev; check `git log origin/dev` for a D4 fix commit). E1 smokes continuation (top-level T3 thread "Spec E1 smokes continuation", branch `t3/spec-e1`, AV19, HQ editor already deployed as HQ 2bd1f8f).
  - Open: C1 shadow pop (worktree and branch `t3/render-stability-c` kept for it; notes `docs/SPEC_C_WIP.md`). D5 polish (Tung weapon hold, arm tearing on Classic and knife, remote view capture). Ryan to answer: Tung model source URL and license, and whether "the rocks" at Lotus A tree means `Rock_6_CoverBlockB` (kept solid per VALORANT data).
  - Server: still AV17. When Dev publishes AV18 AND the D4 fix is on dev: run game-guard, then `tools/server/deploy.ps1 -WhenIdle` for game server and lobby (covers D4, D5 rule, C3 collision). Redeploy again for AV19 after E1 merges. Dev sync was building at 07:11.
  - Round closed 2026-12-10 12:10 (continuation lead): D4 test fix 59c5e26a (3418ae8b was right), E1 smokes adfc5a72 (AV19, sphere stand in, openVaim Omen and Clove VFX port not done), C1 shadow pop b7eb7933 (cascades fitted to a slice mirrored behind the camera, frame time 1.268 to 1.321 ms), D5 polish 8bf43b0a, 7cec1341, remote look fix 74e8659f (same string_view pattern on the `agent.skin` line is unaudited; the fix uses the literal "tung", so a second custom model needs a real id). Dev was blocked 2026-12-09 21:23 to 2026-12-10 11:55: devtools dee07844 (JSON bool in bhop jump binds) and dev 43a08c55 (Tung build inputs local only). Dev 0.1.0-dev.402d36d3b220 published; game server deployed AV19 (sha256 69352a73, smoke clean), lobby files already matched and it reports AV19. `tools/server/wait-idle.mjs` spawns `ssh` by name and fails without Git usr/bin on PATH (deploy.ps1 falls back, wait-idle does not): small worker fix. Still open for Ryan: Tung model source and license (tung.pack must not reach Live until then), Lotus "rocks", new launcher build for zstd.
  - End of round: brain lessons from worker candidates (instanced mesh decor classified from BodySetup; per-mesh ablation over region max rise; focus repro needs a decoy window plus SetForegroundWindow with AttachThreadInput; use `--check-drafts`; AIMVAL_PLAYER_SETTINGS for volume; weapon-switch-capture refuses while any aimval.exe runs), one ntfy, final reply to Ryan per spec item with commits, the F ranked list (Reyna, Raze, Iso kits; Kill Contract and Counter Raze drills with cards but no rules; rope climbing), and the note that Terra quit on C2/C3 and on E3/E2 and both were swapped to Sonnet.
## Parity round lead 2026-12-09 (Opus lead, Claude Ryan Sonnet workers)

Ryan asked for six VALORANT parity subjects (openVaim first, then FModel 1:1), a killfeed matching the real game, and an in-client update notice. Research notes: `docs/PARITY_SPECS_2026-12-09.md`.

- Done on dev: killfeed (18eb6bde, checked against an in-game screenshot at build/validation/killfeed/valorant-reference.png), minimap from openVaim (3af17732), update notice (5f834c7a), Prelude inspect in Duels (0206bb06), ADS spray viewmodel placement (ddb29842, playfix ran clean in its fast check). Each has an HQ post. Surface footsteps and landings: clips follow the GLB material under the pawn (`CollisionWorld::step_surface`, no pack change, design in the Surface audio section of `docs/PARITY_SPECS_2026-12-09.md`). Real Lotus checks: doctest plus a scripted Release client walk, `build/validation/surface-audio/lotus-steps.log` shows Water then Concrete steps.
- Hit slow done (6bf126d6): VALORANT resets the slow on a repeat hit and never stacks, AimVal already matched; docs and a doctest only.
- Done after the usage limit reset: bullet impact sounds per surface (168772a3, Lotus client log 22 Water, 46 Concrete, 26 Wood) and victim camera headshot hit roll (c2fc575b, client only, captures build/validation/victim-camera). All six parity subjects are on dev with HQ posts.
- Dev publish fixed (28aaab6c, published by the 21:20 sync): parallel installer test runs mistook each other's stand-in processes for a running game; names now carry the test pid. publish.mjs ships `media/footsteps` and `media/impacts` (25.6 MB). The whole parity round is on Dev. Round closed.
- Known fast-check failures that predate this round: the 3P packs test and the map PVS test (missing weapon-bandit.pack and aimrush1.pack).
- Routing: implementers on Claude Ryan Sonnet (Ryan, 2026-12-09). Codex accounts were out of usage at 14:00.

## ADS spray parity done 2026-12-09 (merged into dev, b07cd1b6)

- Done and committed: evidence test `apps/tests/sim_ads_spray.cpp`, findings in `docs/PARITY_SPECS_2026-12-09.md` (ADS spray), fix `ads_placement` in `engine/render/viewmodel/procedural.cpp` (pop rotation plus kick back, numbers cited in `docs/WEAPONS.md` under ADS viewmodel placement). Bullet recoil and spread already matched VALORANT and openVaim, so no sim number changed. Debug and Release build clean; the sim and viewmodel doctests (180 cases) pass.
- Capture: `tools/ui/capture-ads-spray.ps1 -Mode ads|hip` (client hook `AIMVAL_TEST_SPRAY`, signals `spray8` and `spray`). Images in `build/validation/ads-spray/`: `vandal-ads.png`, `vandal-hip.png`, `vandal-ads-shot8.png`, `vandal-hip-shot8.png`. ADS: gun centred with the iron sights up, holes in a tight vertical column above the crosshair that drifts right. Hip: gun at the right, holes scattered wider, tracers climbing from the muzzle.
- Checks: `tools/check.ps1 -Fast` (log `build/validation/ads-spray/check-fast.log`) fails only the two missing pack cases (`weapon-bandit.pack`, `aimrush1.pack`) that also fail on dev. After merging origin/dev, Debug and Release rebuilt and the sim and viewmodel doctests pass (186 cases). Redirecting check.ps1 with PowerShell `*>` aborts it on build stderr (ErrorActionPreference Stop); redirect at cmd level instead.

## In-client update notification done 2026-12-09 (branch t3/in-client-update-notify)

- Toast and Updates red dot follow `docs/UPDATE_NOTIFY_SPEC.md`. Toast margins are 27px right and bottom (the lobby panel gutter). Captures: `build/validation/update-notify/menu-toast.png` and `duel-lobby-toast.png` (RmlUi, `AIMVAL_TEST_UPDATE_AVAILABLE=9.9.9`, Duel lobby needs a loopback lobby fixture plus a health stub). Sandbox end to end passed (watcher saw B, test hook handed off to the launcher, `current.json` and `played.json` show B).
- Fast check on 2026-12-09: only `all Duel weapons have 3P packs` and `map PVS never culls` fail (missing `content/agents/weapon-bandit.pack`), identical on a clean origin/dev build. Installer tests failed once under load and pass alone.

## Always-on arena done 2026-12-09 (AV17, branch t3/always-on-arena-pods-1)

- Protocol AV17 (snapshot `arenaWaiting`, one flags byte after `generation`). AV16 clients and servers reject each other, so the client (Dev publish), game server and Node lobby move together. `services/lobby-rs` is not updated.
- Server: `Rooms::enable_arena` pods and pairing (`engine/net/src/rooms.cpp`), `"arena": {"map", "weapon", "capacity"}` in `aimval-server.json` (needs the lobby secret and the map's Duel scenes). Lobby: fixed code `ARENA2` listed first with `arena: true`, `count` and `capacity`, join issues an ordinary token (`services/lobby/lobby.mjs`). Client: HUD status "Waiting for opponent", seat follows the snapshot, servers list shows count/capacity.
- Checks: `aimval_tests` Arena cases (14, in `apps/tests/net_arena.cpp`), `net_movement_snapshot` prefix test fixed for the flags byte, lobby node tests 26 of 26, `smoke-arena.mjs` (real server, 3 netbots, 2 paired and 1 waiting), `smoke-net.mjs`, `smoke-lobby.mjs`, `capture-arena.mjs` (real server, real lobby, real client on monitor 2 plus the Duel bot). Captures: `build/validation/arena/waiting.png` and `paired.png`.
- Dev aid: `AIMVAL_TEST_ARENA_SHOT=<folder>` makes the client save `waiting.png` and `paired.png` once those states have lasted 90 frames.
- Known limits: a timed-out peer is removed like a leave (no seat reservation); an arena server without the map's Duel scenes keeps pods solo (`NoPlayableScenes` is silent); pods have no scene limit. Full ctest on a worktree with the shared `content` junction fails 2 cases for missing packs (`weapon-bandit.pack`, map PVS pack), not related to the arena.

## Guardian reticle, duel collision, arena 2026-12-09 (branch t3/guardian-reticle-duel-collision-arena)

- Guardian "sight 110 px low" is by design, not a bug: the base red dot rig puts `ScopeTarget` 2.4 cm above the device body (reddot.json bones, Lens z 4.88, ScopeTarget z 4.55, body top 2.15), so the black body sits below the aim line after the ScopeTarget alignment. What was missing is the holo reticle: upstream draws it as Niagara systems (`vfx` in reddot.json, DXBC materials, not ported). Stand-in on main (b977926c): a ring with gaps and centre dot on the Lens bone (`red_dot_reticle_mask` in viewmodel.cpp), additive, slid to the eye ray through ScopeTarget. Captures: `build/validation/ads-recheck/sheet-t8.png` (Guardian, Vandal yellow skin, Phantom, Ares, Spectre; Operator is the old scope overlay, unchanged). Ring centre residual 5 px at 1080p (Guardian), ads_x and ads_y come from load time armsAds, not the runtime IK frame.
- Open: the real Niagara reticle (ADS_Base_Lines mesh, 64 vertices, stride unknown), the tritium glow and Kuronami reticle likely draw nothing (default `blend` has alpha 0 output, and Lens-space meshes skin with the inverse bind: same two fixes as the red dot, not verified on Kuronami).
- Item 2 done on main (4be56d9e): Duelists block as capsules, server (`DuelRoom::move_player`, movement room) and prediction (`OnlineSession::predict`), `player_blocker` in simulation.cpp. `apps/netbot` still predicts without blockers (test tool only).
- Item 3 arena: implemented on branch t3/always-on-arena-pods (WIP commit, not merged to main yet), see the next section.

## Reticles, killfeed, lobby chat round (branch t3/reticle-killfeed-lobby-chat-1, worktree t3-21e5267f)

- Item 1 reticles is on main (f9f9f59b): Gaia projected reticle, ScopeTarget aimed alignment (Guardian lens was 0.34 NDC low). The old branch t3/reticle-killfeed-lobby-chat and its worktree are removed. Remaining ctest failures (bandit 3P pack, missing-skin-blue registry, scenarios dir) fail the same on the old main build, so they predate this work.
- Item 2 killfeed, parity work in progress and captured at 1080p (`build/validation/killfeed/killfeed-1080.png`, crop `crop-feed.png`; Release build 0, killfeed and mode_presentation tests pass):
  - Model `apps/client/killfeed.hpp` (palettes from WBP_KillFeedRow_Base, InAnim and OutAnim timing from KillFeedRow, wallbang line test), `apps/tests/killfeed_tests.cpp`.
  - `OnlineSession::note_kill` builds rows from KillEvent; wallbang is inferred client side from contactOnly ShotEvents on the line before the lethal hit (no protocol change). `set_own_name` takes `menus->duel_name`. Rows clear on a new generation.
  - Drawing: `IngameHud::draw_killfeed` (ImGui pass), textures in assets-local/ui/hud/killfeed, shipped by the existing `ui/hud` rule in tools/release/publish.mjs. `tools/skins/extract-killfeed.ps1` re-exports them (verified byte identical to the committed set).
  - Capture aid: `AIMVAL_TEST_KILLFEED=1` fills the feed with five sample rows (`OnlineSession::presentation`); run `build/tmp/kf-capture.ps1` (solo Duel, secondary monitor) after a Release build.
  - VALORANT 13.09 bytecode: Get Participant Colors selects ally or enemy by team even for self and swaps primary and secondary on the right when both participants share a team. SetParticipantColor tints BGGradient with palette primary and sets the portrait fill to E7EC77 for self or palette primary otherwise; SetArrowColor uses each participant's primary and tints AnimateIn with the left primary. UpdateMeBorderVisibility compares the subject to the local player. MeBorder widget tint is E7EC77 and its lines use tx_LtoR_Gradient.
  - Still guessed: hold time 6 s, row cap 5, feed position (right 25, top 60), the procedural KillFeedGradient material, and name colors. The legacy TX_Hud_Killfeed_gradiantBG_128 is a linear alpha ramp, but no export yet links it to KillFeedGradient. Observer palette handling, portrait fill, arrow layering and exact MeBorder diamond placement still need implementation and visual verification. The current portrait PNGs are opaque, and the cooked portrait material graph is stripped; the bytecode establishes the fill color but not its rendered shape.
- Item 3 lobby chat and SFX done (Release build 0, lobby node tests 24 of 24, lobby_chat and audio Lobby sounds tests pass). THE VPS LOBBY SERVICE NEEDS A REDEPLOY for chat (old servers just never send chat, old clients ignore it). Service: `chat` party op in services/lobby/lobby.mjs (240 char cap, rate limit, 'chatSince' cursor on poll, `chatMax` in party state). Client: apps/client/lobby_chat.hpp model, chat section in duel_lobby.rml/.rcss, Enter sends. Aids: AIMVAL_TEST_CHAT_SEND (text sent after join), AIMVAL_TEST_CHAT_WAIT, `--menu-screen duel-lobby --join CODE --lobby URL` capture (build/tmp scripts are scratch). Capture: build/validation/lobby-chat/lobby-chat-1080.png. SFX: data/audio/lobby-sfx.json (join, leave, chat, match_found), `tools/audio/extract-lobby-sfx.ps1` stages WAVs to assets-local/media/lobby, publish.mjs ships `media/lobby`. Event to action mapping was guessed by Wwise event name; `ui event=chat played=true` confirmed in the client log with AIMVAL_AUDIO_TRACE=1.

## Duel spawns under the map and map z-fighting 2026-12-09

- Spawn cause (measured): the old snap accepted any floor within about 4.6 m of the authored height, moving 164 of 526 sides vertically (111 by more than 0.5 m, 24 by more than 2 m, mostly down to lower planes), and nothing checked the art mesh (`movement.projectiles`) overhead. Fix: `maxFloorSnap = 0.75`, `SpawnFault::headroom`, crowding check, same conditions in the runtime sampler (`duels.cpp`). Passing scenes: 311 total, 263 with the old snap, 156 now. The 155 rejected scenes need editor fixes (reasons per scene in `build/validation/duel-spawn-zfight/`). Check tools: `aimval_tests --check-scenes <map> <file> [--strict]`, `--diagnose-scenes`.
- Z-fight cause (measured): materials on the same plane tied the depth test (decals, blend and cutout trim, `__VB` variants, duplicated kits). `engine/render/src/map_depth_layer.hpp` gives each material a layer (surface, trim, paint) and a hashed sub step; `static_map.cpp` applies it as depth bias. `fan_overlapping_layers` (map_data.cpp) lifts coplanar layers 2 mm each. Audit: `aimval_tests --audit-map-overlaps <pack>`; tied coplanar pairs 162,913 to 24,826 over 11 packs.
- Server validation and spawn code changed, protocol AV16 unchanged: the live game server needs a redeploy after the client is published.

## Fix round 2026-12-09b (Opus lead, Terra and Sonnet workers)

- Dev sync re-enabled by Ryan's go at 0a549c64. Shared worker rules: `build/tmp/round-2026-12-09b.md` (git-ignored); workers merge into main themselves and flag server or protocol changes.
- Wave 1 running: combat (head hitbox 1:1, enemy tracer origin at 3P muzzle, blood FX follow the hit player), bugs (B buy switch freeze, Rogue Vandal movement, Switch map, missing reticles, duplicate openVaim Prelude Vandal, announcer voice), Duel spawns under the map on passing scenes (Haven, Sunset) plus z-fighting audit.
- Done 2026-12-09: Dev published 32ef47b8 (combat 3954cc31, bugs a9b90377, mouse 32ef47b8, announcer clips shipped by 371e10e0). Game server redeployed for the head hitbox (sha256 2210c04d, still AV16); hosted Solo Duel on Ascent joined room CLJGEW (build/validation/av15-dev/hosted-solo.png). Head margin below the chin is 0.062 m from Ryan's report, not game data; tune if headshots feel too generous.
- Open from wave 1: Gaia Vandal projected reticle and Guardian lens offset (resume worker), Duel spawn snap and z-fighting audit (resume worker, WIP was c6f775bb and 909c57ed).
- Reticles merged f9f9f59b: Gaia projected reticle verified in captures. Guardian is NOT fixed: build/validation/reticles/guardian-ads.png shows no reticle and the sight about 110 px below centre at 1080p after the ScopeTarget alignment; ADS framing of other sight guns also moved, check them. Killfeed (4987e64f, unmerged) and lobby chat/SFX continue in thread mcp:bbefaf62-ce7f-4b3e-9e5a-72c308130d00.
- 2026-12-09 morning: Dev published 21843227 (spawns 25317fd9, collision and Guardian ring 4e03ff24, killfeed continuation). Game server redeployed (sha256 f9665fd8, AV16); hosted Solo Duel joined room 3PABNT. FPS depth stream c3ddad0e reaches Dev on the next sync. publish.ps1 now only needs the built commit to be an ancestor of GitHub main (2377d735).
- Arena live 2026-12-09 (AV17, 67cd550c on Dev, game server and lobby deployed, lobby backup `/home/ubuntu/backups/aimval/lobby-20261209103752`). Pelican memory raised to 1536 MB (Ryan's choice). `aimval-server.json` now has `"maxLoadedMaps": 3` and `"arena": {"map": "ascent", "weapon": "vandal", "capacity": 8}` (backups `aimval-server.json.bak` on the volume and `/home/ubuntu/backups/aimval/aimval-server-<ts>.json`). Lobby lists ARENA2. Live checks: Dev client alone in ARENA2 shows "Waiting for opponent", a live `aimval_bot --join ARENA2` (needs `AIMVAL_LOBBY_HEADER_FILE` with the `X-AimVal-Key` header and the repo root as working folder) pairs it into Scene 1; a hosted Solo Duel on Haven (`triad`) ran next to the arena (room JETLHV). Captures: build/validation/arena-live.
- Arena limits: no seat reservation, no scene cap, a map with no Duel scenes leaves pods silent. The live server rejects 4 Haven scenes (see `status.mjs 129.213.52.52:7000` `rejectedScenes`).
- Lobby chat and lobby SFX (21843227) are live with the 67cd550c lobby. Killfeed hold time, row cap, position and colors are guesses.
- Codex Ryan and Sysco were out of weekly usage until about 2026-12-11; all workers ran on Sonnet.

## Website Duel scenes live 2026-12-09

- Cause: the live server had no `duelSceneUrl` and ran `--dev-duel-drafts`, so it played the 143 repo drafts and never the 311 website scenes.
- Server: `validate_duel_entries` (`engine/net/src/duel_setup.cpp`) snaps a failing spawn to the walkable floor under its centre (probe from 0.6 m above down to 4 m below) and shrinks the area toward its centre only as far as walls and kill volumes demand. Passing scenes are untouched. Rejects name the side and the fault (floor height, no floor within reach, wall, kill volume). Game protocol unchanged (AV16).
- Checker: `aimval_tests --check-scenes <map> <file> [--strict] [--out <file>]` prints every rejected scene with its reason and, with `--out`, writes the snapped passing scenes.
- Feed: HQ Dashboard serves `https://bambooz.dev/aimval/duel-scenes/<map>.json` (public GET, AimVal format only, `revision` is the save time in ms, ETag and 304). The volume's `aimval-server.json` has `"duelSceneUrl": "https://bambooz.dev/aimval/duel-scenes"`; the server polls each loaded map every 60 s and publishes a higher revision for the next room. Running rooms keep their scenes.
- Counts for the 311 website scenes: authored heights pass 99, snapped pass 263; the 48 left are listed by the checker (no floor within reach 37, wall 11). 20 sides were snapped 2.5 to 4 m vertically, review those scenes in the editor.
- Live: game server redeployed with `tools/server/deploy.ps1 ... -WhenIdle` (waits for 20 s without rooms before the stop), commit `1ae1cbe2`, sha256 `3ac61a10`, still AV16. Backups of `aimval-server.json`: `aimval-server.json.bak-20261209-feed` on the volume and `/home/ubuntu/backups/aimval/20261209-website-scenes/`. The volume also holds snapped `<map>.json` files; remove them to fall back to the drafts. The log shows `deck=37/37` for Juliett with website-only scene IDs, and `data/duels/<map>.cache.json` follows the feed revision.
- Restart the game server only with `-WhenIdle`: players rematch within seconds, so a single zero-room reading is not enough.

## Fix round 2026-12-09

- Done and on main, no server change needed: Fast Reflex lighting matches openVaim and border walls are render-skipped with collision kept (6bf8acc5); buy stall 3461 ms to about 50 ms, B and Esc close the menu (a11e7217); openVaim muzzle flash and wall decals ported (58e08008, docs/MUZZLE_DECAL_PORT.md). Evidence: build/validation/fastreflex, buy-fix, muzzle-decals.
- Done, no server change: moving target blur. Cause: drill bots were drawn at tick pose and tick clock (128 Hz) against the render time camera, so they stair-stepped on screen while tracked. Bots now draw at render time (`DrillSession::bot_draw_pose`, `render_seconds`, `OnlineSession::render_seconds` for agent animation). Single frame sharpness is the same static and moving, no TAA or motion blur exists. Evidence: build/validation/motion-blur/results.md. Dev aids: AIMVAL_FRAME_DUMP_FPS, AIMVAL_FRAME_DUMP_IDLE, AIMVAL_BOT_TICK_POSE.
- Done, no server change: Duel name persists (`PlayerSettings::duel_name`, `duelName` in settings.json) and the Duel summary shows median reaction, opponent reaction and difference with an IQR outlier rule (a8b23a09, build/validation/duel-name-reaction). KAY/O arm panels keep their color with skinned guns (`ps_emissive` uses `display_emission`), remote 3P weapons come from the remote loadout (`PlayerLoadoutRules::weapon_in_slot`) and the importer builds `weapon-melee.pack` (26eb4a0f, build/validation/duel-models). The melee 3P grip looks gun-like and no live Duel capture of a bot holding melee exists.
- Dev publishing is paused by Ryan (2026-12-09): the `AimVal Dev sync` scheduled task is Disabled and an in-flight sync of 6611d31a was stopped before publishing. Dev stays on 318dd76e. When Ryan says go: `Enable-ScheduledTask -TaskName "AimVal Dev sync"`, wait for `build/github-dev/published.txt` to reach main, then run `build/tmp/hosted-solo-check.ps1` and inspect the PNG. No protocol change is pending, so the server needs no redeploy for that publish.
- Live check 2026-12-09 05:43: hosted Solo Duel on Juliett with the 6611d31 sync client joined room Z7DX7U and exited 0 (build/validation/fix-round-live/hosted-solo.png). Ascent returned MAP_BUSY because another player held the single map slot (`maxLoadedMaps` 1).
- The scene feed worker set the game container CPU limit to 1 CPU during its remote build; tick health after the restart shows 0 late of 7680. Check the Pelican limit if lateness appears.
- Ryan rule: redeploy the game server with every Dev publish that changes server code, without asking.

## openVaim 1:1 menu pass 2026-12-08

- Done: shared top bar, settings page and rail, collection, lobby sizes, combat report heading. Open items per screen: "Remaining for 1:1" in `docs/UI_MIGRATION_SPEC.md`.
- Published to Dev with `d46ec32d`.

## Late run 2026-12-08

- Buy anytime merged (`a32bc691`) and the game server deployed through `tools/server/deploy.ps1 -ServerId 38 -Uuid 07af3c9f-b166-4404-a096-63bf1776bf5b -Port 7000` (sha256 `3ef03cec`). Still AV16, lobby unchanged. Captures from the Dev Release build: `build/validation/buy-anytime/duel.png` (scene 2 fight), `drill.png`, `hosted-solo-live.png` (live room 7GYUDZ).
- openVaim 1:1 UI pass merged (`d46ec32d`); what is left is in the "Remaining for 1:1" section of `docs/UI_MIGRATION_SPEC.md`. Captures in `build/validation/ui-1to1/`.
- `tools/game-guard.mjs` never matched Steam, Riot or Epic paths (unescaped backslashes) until `6dbe33c6`, so earlier Dev syncs ran during games.
- Dev published `d46ec32d`. `build/tmp/buy-capture.ps1` needs `AIMVAL_CONTENT` set to the main `content` folder for map packs and is run from `build/github-dev/source`.
- Known: the Dev Release client crashes in d3d11.dll (0xC0000005) when closed after a hosted Solo Duel capture, seen at 18:25, 20:40 and 22:10; the match itself runs.
- FPS work merged (`5b4a9baf`): depth prepass and near cascade reuse, Ascent A Main drill about 720 to about 930 fps; details in `docs/FPS_CULLING_SPEC.md`, evidence in `build/validation/render-fps/`. Ideas left: viewmodel prepass, cascade reuse on rotation, SSAO from main depth. Ryan's 380 fps spot still needs his Pass timings screenshot.
- Dev published `5b4a9baf`; a hosted Solo Duel on the live server joined room 4QU7AP with it (`build/validation/render-fps/hosted-solo-live-5b4a9ba.png`). All worktrees removed, HQ posted and deployed.
- FPS pass 2 (2026-12-09): position only depth stream for cascade, SSAO depth and prepass draws is on by default (`AIMVAL_AB=depth_stream=0` turns it off). Ascent drill sweep frame p50 1.368 to 1.266 ms, Haven Solo Duel 1.038 to 0.791 ms, pixel diff equals run to run noise on 20 poses. A/B harness `tools/render/fps-ab.ps1`, pixel compare `tools/render/fps-shots.ps1` + `pixel-diff.py`. Details in `docs/FPS_CULLING_SPEC.md`.

## Evening run 2026-12-08 (Opus lead, Sonnet medium workers on Claude Bambooz)

- Solo Duel fix: Dev had stayed on AV14 `64c6caca` while server and lobby went to AV15, because every Dev sync failed ctest. Fixed (DPI ACCESS_DENIED, unfiltered trace collision, S4U swap chain skip, publish asset lists). Dev `0.1.0-dev.8117ccdcb77b` published and joined a hosted Solo Duel (`build/validation/av15-dev/hosted-solo.png`).
- Merged `a243dc18`: openVaim 1.5.1 pin (`e2f5531`), Mystbloom Phantom, Phaseguard Splitter, Phaseguard Ghost fire audio, Collection lists every upstream weapon. Main `.upstream/open-aim` moved to `e2f5531`. Evidence: `build/validation/skins-151/`. Dev sync on `a243dc18` was running at handoff; check `build/github-dev/published.txt`.
- Left from 1.5.1 and weapon coverage: Frenzy model (VALORANT import), 1.5.1 module review (fast equip, melee timings, Oni, Gaia, Prime Kunai, playlist round length), Mystbloom kill icons, per-weapon equip/fire/reload/inspect checks.
- Merged into main as `941403d4` and published to Dev (`0.1.0-dev.941403d4923b`): buy menu (`f62555c6`, AV16 `buyWeapon` and `buyArmor`), FPS culling tooling plus loading screen (`16bdda4e`), GameUserSettings wizard plus partial UI migration (`5f1411fb`). Worktrees and branches removed.
- AV16 live: game server deployed through `tools/server/deploy.ps1 -ServerId 38`, lobby health reports AV16. Hosted Solo Duel with the Dev client joined room `KG6DSZ` (`build/validation/av16-dev/hosted-solo.png`).
- Known gaps: Culling B3 gave no gain (p50 1.302 vs 1.294 ms), B2, B4, B5 not done, render fps pass done (frame p50 1.39 to about 1.05 ms on the A Main drill, see `docs/FPS_CULLING_SPEC.md`); ask Ryan for a Pass timings screenshot at his 380 fps spot. UI migration not 1:1 yet; borderline Hard ban items: combat report "Killed by" above the name, status lines under Collection and Language card names.
- HQ: timeline posted and portfolio committed (`313cc02`), deploy skipped because Ryan was in a game. Run `deploy/deploy.ps1` in HQ Dashboard when the guard is clear.
- Running at handoff (Claude Bambooz delegates, worktrees, each merges into main itself): buy anytime in Duels and drills (Sonnet medium, reports whether a server deploy is needed), FPS boost research (Opus medium), openVaim 1:1 UI remaining spec plus port (Sonnet medium, new "Remaining for 1:1" section in `docs/UI_MIGRATION_SPEC.md`). Check `git log main` and `git worktree list`; deploy the game server only after Dev publishes the matching client.
- Worker environment: `build/tmp/cxf-common.md` (git-ignored) holds the shared brief, including the Dev sync test env (AIMVAL_UPSTREAM, AIMVAL_TOOLS, AIMVAL_RELEASE_ASSETS, no AIMVAL_PACK_ROOT). Workers still hit missing `maps/ascent.pack` in worktrees; the Dev sync ctest is the real gate.

## Spec run 2026-12-08 (Agy Ryan Hydrogen medium workers)

- Merged and pushed to main: Duel scene start, combat report icons and player hit slow (`54e825a8`); near-camera flicker fixes, Duel camera interpolation, SSAO radius clamp and fade, zero map MipLODBias, `playerSide` preview override (`e858709a`); decor collision from extracted UE BodySetup rules, Duel scene coverage with `rejectedScenes`, solo bot room timeout and `listRooms` (`9e4f8573`); death puck render, minimap pulse and tests (`5276f6f0`).
- Game UDP is now AV15 (player hit-tag slow state plus Duel lethal hit metadata). Deployed 2026-12-08: game server through `tools/server/deploy.ps1 -ServerId 38` (sha256 `f37caeca`, live `maxLoadedMaps` stays 1 in `aimval-server.json`), lobby `lobby.mjs` and `tools/server/rooms.mjs` to `/opt/aimval` with backup in `/home/ubuntu/backups/aimval/lobby-20261208214235`; lobby health reports AV15.
- Unit tests on merged main: 477 of 481 pass; the 4 failures are the known local ones (Switch map, PVS map pack, missing-skin-blue fixture, Creator detailed view).
- Not verified live: two-client AV15 Duel, live high-FPS flicker capture, Duel setups rejection UI capture.
- Focus hang recovery and ADS muzzle flash placement merged (`e3c6c442`).
- Next specs to dispatch: DUEL_BUY_MENU (its AV15 bump must now become AV16), FPS_CULLING, GAMEUSERSETTINGS_WIZARD, LOADING_SCREEN, UPSTREAM_151, WEAPON_SKIN_COVERAGE, UI_MIGRATION. Open decisions for Ryan: import wizard startup behavior, display change restart, upstream minimum loading time, Duel screens style.

## Buy menu (drills and Duels)

- `docs/DUEL_BUY_MENU_SPEC.md` is implemented on `t3/duel-buy-menu`, not deployed. Game UDP is AV16 (`buyWeapon` in every room, new `buyArmor`), so the game server and lobby must ship with the client.
- Drills: B pauses and opens the menu unless the drill has `buyMenu` off or is melee only; picks are stored as `drillLoadouts` in player settings (200 entries) and applied at the next run. Catalog and store: `engine/sim/src/buy_menu.cpp`.
- Duels: B opens in every scene for a living player (freeze, fight, death, result, paused); picks persist per seat across scenes. A live gun buy keeps the current armor; a live armor buy equips it fresh. Tier rooms still limit guns to the tier. Same AV16; the game server needs a deploy.
- Capture: `--menu-screen buy_menu`, or `--buy-menu` with `--solo-duel` and `--out` (opens in fight; `AIMVAL_TEST_BUY_SCENE=2` waits for scene 2) or with `--play-test` (drill). Live captures of the mid-scene menu are still pending (a game was running): run `build/tmp/buy-capture.ps1 duel` and `drill` from the main checkout after a Release build.

## HUD loadout, armor icon and kill banner tier

- H1 (weapon inventory column): `tools/skins/extract-hud.ps1` now extracts the 19 weapon HUD silhouettes (`assets-local/ui/hud/weapons/<id>.png`) and `weapon_ornament.png`. `IngameHudData::weapons` carries non-empty slots (melee, secondary, primary) with display name, equipped skin name, player keybind label (`hud_keybind_label`), and slot-change timing for the brief highlight and idle fade (`3.0` to `3.6 s`), with text-only fallback when an icon is missing. Captures inspected in `build/validation/h1/` (`switch-1-1080p.png`, `switch-2-1080p.png`, `switch-3-1080p.png`, `idle-fade-1080p.png`, `switch-1-1440p.png`, `missing-icon-1080p.png`, `drill-1080p.png`).
- H2 (in-game armor shield icon): `tools/skins/extract-hud.ps1` now extracts `TX_UI_HUD_Shield_ChannelPack` into `ui/hud/frames/armor_shield_outline.png` and `armor_shield_fill.png`. `IngameHudData` carries `ArmorType` (`none`, `light`, `heavy`) from `DrillRound::armor_max()` and `OnlineSession` `duels.json` `loadoutArmor`, keeping heavy shield damaged to 20 green (`#22FFC5` / `#2F8871` from `ArmorHUDElement_CharacterHUD_Standard`) and centering the armor value inside the shield at 1080p and 1440p. Captures inspected in `build/validation/h2/` (`heavy-50-1080p.png`, `heavy-20-1080p.png`, `light-25-1080p.png`, `none-0-1080p.png`, `heavy-50-1440p.png`).
- H3 (per-round kill banner tier in online modes): `OnlineSession` now resets `kill_streak_` on snapshot `generation` changes and counts kills per round instead of using a 3 s window, covering all banner families and kill sounds. Checks: Debug build, `aimval_tests.exe -tc="Online kill banner tier*"` (1 test case, 26 assertions passed), and `tools/check.ps1 -Fast` (23/23 fast ctests passed).
- H4 (top bar layout, team score boxes and portraits): Implemented the symmetric top-center HUD bar in `apps/client/ingame_hud.cpp` and `apps/client/ingame_hud.hpp` using UMG coordinates from `GameInfoHUD_Content_v2`, `TimerHUDElement_v2`, `TeamScoreHUDElement_v2`, `TeamParticipantsWidget_v2`, and `PlayerParticipantWidget_v2`: center timer plate, ally green and enemy red translucent angled score boxes, team portrait bars with white/dark status lines, center ornaments, and wing lines. Extracted `ui/hud/frames/healthbar.png` and `ui/hud/portraits/{jett,neon,chamber,kayo,bot}.png` via `tools/skins/extract-hud.ps1` into `assets-local/`. Wired `ally_portraits` and `enemy_portraits` in `DrillSession::presentation()` and `OnlineSession::presentation()`, including `drill_enemy_portrait_count()`. Checks: Debug build (`aimval`, `aimval_tests`), `aimval_tests.exe -tc="*H4*,*ability bar*,*D8*"` (13/13 passed, 307 assertions), `node tools/parity/check.mjs` (pass). Captures inspected in `build/validation/h4/`: `solo-duel-1080.png`, `solo-duel-1440.png`, `drill-bots-6.png`, `drill-bots-4.png`, `drill-bots-1.png`.
- H6 (server `maxLoadedMaps` and `mapBusy`, lobby retry and ready preservation): `smoke-net.mjs build/dev` measured Ascent (1,754,374 triangles) at `440056 KiB` (~430 MiB) server peak RSS. Raised default `maxLoadedMaps` in `apps/server/main.cpp` from 1 to 6 (~2.58 GiB, ~3.01 GiB with 1 staging slot, under the 4 GB cap). `MapCache::load` now throws `net::MapBusy` (non-staging) when all slots are held by open rooms; `Rooms::admin` returns `RoomError::mapBusy` (2); `tools/server/rooms.mjs` maps it to `MAP_BUSY`; `services/lobby/lobby.mjs` retries `create` once after `launchRetryMs` (250 ms), maps `MAP_BUSY` to HTTP 503 `"Another match is using the server's map slots. Try again in a moment."`, and preserves both players' `ready` state on server errors (only revision bumps clear ready). Checks: `aimval_tests.exe -tc="*mapBusy*,*server*"` (7/7 cases, 10160 assertions), `node --test "services/lobby/test/*.test.js"` (22/22 passed), `node tools/server/smoke-lobby.mjs build/dev` passed, `tools/check.ps1 -Fast` (23/23 fast ctests passed).
- H6 deploy steps (lead runs after Ryan approves; live server and lobby were not modified): (1) run `powershell -NoProfile -ExecutionPolicy Bypass -File tools/server/build-linux.ps1` and `tools/server/deploy.ps1 -ServerId <id> -Uuid <uuid> -Port <port>` to deploy the new `aimval_server` binary; (2) add `"maxLoadedMaps": 6` to `aimval-server.json` in Pelican Files and restart if needed; (3) deploy updated `services/lobby/lobby.mjs` and `tools/server/rooms.mjs` to `/opt/aimval` on `minecraft-server` and restart the lobby systemd unit.
- H7 (lobby roster names): proved with `build/validation/h7/before-fix.png` that `.duel-seat-name` (`display: flex; min-width: 0; overflow: hidden;` without `flex: 1`) hid the bare text node beside `.duel-swatch` in RmlUi 6.1. Wrapped the name and `" (you)"` in `<span class='duel-seat-label'>` in `game/screens/player_screens.cpp` and gave `.duel-seat-name` `flex: 1` and `.duel-seat-label` `flex: 1; min-width: 0; overflow: hidden; white-space: nowrap; text-overflow: ellipsis;` in `game/screens/documents/duel_lobby.rcss`. Inspected `build/validation/h7/before-fix.png`, `after-fix.png` (`HostAlice` and `Player (you)` visible), and `after-fix-rename.png` (`AliceRenamed` updated on lobby poll).

## Dev install content on 2026-12-04

- The signed Dev release includes the Duel HUD, all eight Prelude and Kuronami Vandal variants, eleven map skyboxes and 300 configured ambience clips. Publish reads the generated runtime assets from the signing PC and encodes ambience as deterministic Ogg Vorbis. Installed launchers include signed overrides in the import cache key and the importer builds skin packs inside the installed content root.
- The installed Duel smoke uses a pinned Git archive, performs two clean signed installs, verifies skin packs and HUD hashes, joins a PvP match through the launcher and captures a Gold bot Solo Duel with the installed Prelude skin and an ambience trace. Pelican deploys the tracked rulesets beside the server binary, including the loadout rules needed by Solo Duel.

## Overnight integration on 2026-12-04

- Integration checkout `dev`, baseline `a7e32f9`. `123b1e4` adds the shared Escape overlay and revisioned lobby settings. Party edits validate before mutation, roster changes clear stale ready state, and a stale asynchronous launch ends its unpublished room. Both menu backends expose host settings, kick and Copy invite. The lobby polls every 500 ms.
- The combined service contract is game UDP AV12, lobby HTTP v2 and admin UDP AV3. Freeze and fight limits carry 32-bit 128 Hz tick counts with an authored-default sentinel. Deployed together on 2026-12-04: game server `807e531` through `tools/server/deploy.ps1` (Linux smoke passed with 0 late ticks), lobby files, `StateDirectory` and the 2048 byte nginx body limit on `minecraft-server` (backup in `/home/ubuntu/backups/aimval/`), and Dev `0.1.0-dev.c4a58b3fa7c9`. A two-client hosted Duel on that stack is still untested.
- Dev publishing: the `AimVal Dev sync` scheduled task (S4U, every five minutes) runs `tools/release/sync-dev.ps1` from this checkout and skips while a game runs. `AIMVAL_IGNORE_GAME=1` lets an owner-approved publish run with a game open. Shipping launchers accept only `--play` and `aimval://` links, so an installed copy updates by opening the launcher window.
- Reserved Duels use a bounded reconnect deadline and reissue credentials for the same seat. Leave and host end resolve through the existing session, with an idempotent close and a results lookup grace period. Game rooms retain authoritative scene records for both seats. Clients recover missing records and retry unsuccessful SQLite writes. History and post-match share the same aggregator, and a rematch retains party settings and gets a new session ID.
- Hosts use the match overlay for pause, resume, map change and end. The shared resume countdown preserves remaining phase time. Map switches load for both seats before committing, with a visible failure message when the previous map is retained. Scene flags and skip votes identify the map generation and scene. The local flag journal retries transient website errors by stable ID. Loopback delivery to the opt-in HQ Dashboard route applied one note after a dropped acknowledgement. The live route still requires its deployment and explicit enablement.
- The client keeps the collision-aware back-and-up death view, adds normal-path capture sizing and injected look, and keeps the room code at top right. Blob shadows retain map shadow reception. Remote active-slot skins use an available local third-person pack or the stock gun. The optional KAY/O pack falls back to stock and only draws the visor projection when the actual mesh fits the calibrated topology. Master, Effects and Announcer gains are independent, and unresolved announcer events stay silent.
- The rejected Bind and Plummet visual registrations are empty. Replacement steam, sand, normal and specular passes remain open. At the Ascent standing reproduction pose, 1920x1080 PVS on and off captures matched byte for byte. Four rays through the gap hit no triangles in the source or original pack, and neighboring control rays agreed. An isolated pack with an AimVal render-only floor closed the gap beneath the brick wall at yaw 99 and 120. The floor uses a baked sample from the adjoining pavement. The remaining sky is beyond the building edge. The repaired pack was 179,282,651 bytes, 779 bytes above the original. Collision and PVS source data are unchanged.
- Release Solo Duel captures at 1920x1080 and 2560x1440 show the death camera, body, highlighted killer and combat report in two loopback Ascent rooms. Captures used the original Ascent cache and different scenes. Camera timing, paired killer views and the full map matrix remain open. See `build/validation/overnight-integration` for the captures and Ascent source diagnostics.
- Signed local Dev build `49f601b05143` passed `tools/release/test-installed-duel.ps1`. The isolated installed host and guest reached Ascent room HB82DF through Play, captured fight phase at 1920x1080 and exited with code 0. The guest frame used the original local map pack. The corrected Ascent floor was verified separately with a rebuilt pack. See `build/validation/overnight-integration/signed-duel-49f601b.log` for both reports and captures.
- The lobby, flag delivery and map-sidecar Node checks passed 31 tests. The Dev netbot simulation at 128 Hz recorded zero disconnects with 2% packet loss at 0, 40, 80 and 150 ms one-way latency. Simulated input converged 23 to 63 ticks after it stopped. Evidence is in `build/validation/overnight-integration/node-49f601b.log` and `build/validation/overnight-integration/f1-net-49f601b.json`.
- At `96f8315`, `tools/server/smoke-duel.mjs build/release` passed PvP and Solo with two scenes each, and `tools/server/smoke-lobby.mjs build/release` passed with both netbots, 60 s empty-room close and HTTP 404 after close. Evidence: `duel-bots-release-96f8315.log` and `lobby-smoke-96f8315.log` in the same folder. The Release bot folder has no fastgltf or meshoptimizer DLL, so the Duel smoke ran with the Release vcpkg `bin` folder on `PATH`. Against `build/dev` both bots time out because the Debug server needs about 32 s to load Ascent collision. Five Ascent draft scenes are skipped by spawn validation. The Debug ctests left unfinished at `49f601b` passed at `96f8315`. `aimval_trace_strafe` and `aimval_drill_traces` failed once when run in parallel and passed when rerun alone (`dev-traces-96f8315.log`).
- PvP room creation reads `data/rulesets` from the server working folder. When it is missing, the create throws past the admin handler and the lobby request waits until its 45 s timeout instead of getting an error. The lobby smoke now stages the rulesets. A typed admin error for this case is open.
- The release gate still includes the installed two-seat lobby control matrix, timing and camera evidence across modes, the 3P skin and KAY/O pose/color matrices, replacement Bind and Plummet effects, sourced round-cue mappings, and audio listening checks. Live distribution and the matching protocol rollout remain pending.

## Branch cleanup and KAY/O face merge on 2026-12-04

- `main` is the only branch. Every worktree and old branch was removed after its work was merged or integrated (the D9 to D14, opponent skin and Duel polish tips landed through `123b1e4` and `b27dadf`; the VP map effect retry was rejected).
- `work/grenadier-effects` merged at `783dd71` with fix `71749cd`. With `assets-local/content/agents/kayo.pack` and `assets-local/agent-effects/kayo-face.json`, KAY/O draws the local Grenadier body and the source visor mesh with per-state flipbooks (idle, fire, ADS, ADS fire, hit react; hidden on death). Without them, the stock KAY/O keeps the face projected onto its visor triangles. `aimval_import --agent-rig` writes the local body to `assets-local/content/agents/kayo.pack`.
- Checks: Dev build, 20 agent and KAY/O test cases (647 assertions), and offscreen captures of every face state on both paths in `build/validation/merge-kayo-fix2`.
- Open: `vfx Kuronami Vandal exposes equip, reload, fire and inspect effects` fails at `apps/tests/render_vfx_tests.cpp:286` because `228aff1` and `3844876` hand-tuned the Kuronami `muzzle-flash` without `axis`, while `tools/skins/lib/ninja-vfx.cjs` and the test still expect `axis: x`. Pick one and align the other two.

## Connecting screen and map-ready gate

- Room joins now show `loading.rml` with only "Connecting to room..." and the room map cover. The online and duel lobby UI is hidden while the room and map load.
- The client starts the map pack load beside the lobby and terrain work, reuses a loaded `StaticMap` for a rematch on the same map, and logs `Room <code> ready in <ms> ms (map <id>)`.
- The in-game draw path keeps the loading screen until the server reports a round, so a player is not revealed before every seat has acknowledged its map load. The server's existing `mapReady_ == 3` gate remains the authority.
- Loopback Ascent on the same PC: Debug client room ready 74596 ms, server collision 34674 ms (1754374 triangles). Release client room ready 9888 ms. The Release client reached Scene 11 in the captured match.
- Captures: `build/validation/connecting/connecting-copy.png` and `flow-ready.png`. The generic `capture-menus.ps1` PrintWindow returned white for this D3D screen; the inspected capture used CopyFromScreen with a nonactivating raise.
- Audio research: `docs/AUDIO_LOAD_SPAWN.md`, extracted clips in `assets-local/media/audio/match-flow/`. `Set_State_Music_Spawn_Into_Map` media 468014303 starts with the loudest transient, the likely first-spawn sci-fi noise.

## H5 survivor movement after Duel kill on 2026-12-04

- `DuelRoom::step`, `fire`, `finish_tick` and `continuing_burst` (`engine/net/src/duels.cpp`) now keep the living player moving, looking, switching weapons, reloading and firing tracers (with no hit or damage processing) through `death` and post-elimination `result`. The dead player stays still, and `timeout`, `skipped` and `paused` keep their existing freeze behavior.
- `OnlineSession::predict` and `OnlineSession::step` (`apps/client/online_session.cpp`) match server movement and weapon gating across every `DuelPhase`, so client prediction agrees with the server until the next `freeze` spawn. `DuelBot::input` (`engine/net/src/duel_bot.cpp`) keeps moving while alive after an elimination.
- Checks: Debug `duel_round.cpp` (29 test cases, 4855 assertions, including `Duel survivor keeps moving through death and result until next freeze`), `tools/check.ps1 -Fast`, Release `tools/server/smoke-duel.mjs` (PvP and Solo, 2 rounds each), and a two-client loopback Solo Duel capture sequence at `0.2 s`, `0.6 s` and `1.0 s` into the death camera (`build/validation/h5/death-0.png`, `death-1.png`, `death.png`) showing the KAY/O survivor walking forward during the victim's death camera.

Dated records moved out of HANDOFF.md on 2026-12-04. Search it with line ranges; do not read it in full.

## Movement calibration toggle on 2026-12-04

Owner: Sim and settings. Branch `overnight/movement`, base `88305a1`.

- `data/rulesets/valorant.json` is an overlay on `upstream.json`. `MovementRules::load_ruleset` selects `valorant` (default) or `upstream`, and rejects any other name.
- The setting is `movementRuleset` in `%APPDATA%\AimVal\settings.json`, shown as Movement rules in both settings menus (Sensitivity tab), with the CLI flag `--movement-ruleset valorant|upstream`.
- Drills and Creator play pass the selected ruleset into `DrillSession`. The only `apps/client/frame_loop.cpp` change is the two-line pass at the drill start.
- Online choice: one fixed server ruleset, the permitted fallback. `engine/net` compiles `upstream.json` plus the `valorant.json` overlay into `network_movement_rules()`. The server room simulation (`apps/server/map_cache.cpp`) and every client (`OnlineSession`) call that function, so solo Duels, online Duels and PvP rooms stay on VALORANT and cannot disagree. The host room setting was not built tonight; the local setting does not change Duel movement.
- Tests: named ruleset selection (sim_movement), setting persistence and invalid value fallback (ui_settings), drill ruleset selection (playfix), embedded network rules match the calibration and differ from upstream (net_duel), drill and Duel sessions share the calibration (mode_presentation), and the existing net, mode and movement cases.
- Slow suites were not run: the change adds a named loader and moves app selection, and does not alter `MovementRules::step`.
- Open: no capture of the two settings menus; the settings UI was built, not opened.
- Audit fixes on 2026-12-04: the game UDP protocol is `AV8` and the game server status reply names `movementRuleset` (commit `8733381`); `--movement-ruleset` is a session override that is never saved (commit `1167dc8`) and opens the menu path only when no non-menu mode is selected (commit `42caafd`); drill bots read the selected ruleset instead of raw `upstream.json` (commit `50c7189`).
- The F4 targets in `data/rulesets/valorant.json` (43 ticks to 5.4 m/s, 21 released ticks to stop, 3.06 m/s at tick 16) have no cited source. The values are simulation-fitted to those targets and stay provisional until Ryan's morning pass measures them in VALORANT. The values were not changed.
- Open: the game server status carries the ruleset id, but the lobby HTTP `health` reply still forwards only the three versions; a room setup field with the ruleset id and content hash remains open.
- Commits: `a67a752` setting, loader and drill path; `723f52d` compiled network ruleset and net tests; `e8ee00f` both settings menus, CLI flag and docs; `5e54de7` keeps the menu path when the flag is the only argument; `8733381`, `1167dc8`, `50c7189` audit fixes.


## Visual parity sections 4 and 5 checks

- Audit on `b641eab`: both pass on code. Captures and scripts are outside the repo in the run's `captures\vp-check` folder.
- Section 5: Yellow (Deuteranopia) exact mode samples RGB (255, 236, 3) over 245 outline pixels at 1920x1080, matching `#FFEC03`. HDR mode samples (247, 232, 157). Not sampled: Protanopia and both 2560x1440 captures (no opponent in view).
- Section 4: measured at 1920x1080, pitch 113, slot 93, icon 45, charge 96x20, row left 734, icon center y 1018, charge top y 1042, key center y 1066; at 2560x1440 the same layout scaled by 4/3. All match the spec table, and the key labels do not overlap the charge bar.
- Open lows: `render.yellow_outline_hdr` and `hud.ability_layout` are environment switches only; HDR on applies ACES to the whole body.

## Visual parity section 1 shadow audit

- `c197170` gates drill and Creator agent instances on a loaded agent pack. Primitive targets keep their fallback geometry and no longer cast humanoid capsule shadows.
- `761facf` caches the far cascade and reuses its projection while the eye stays within 1 m and the current cascade fits inside the cached bounds. A sun direction change, an animated alpha cutout, or a change that invalidates the cached material state forces a refresh. Light-space batch bounds avoid per-frame oriented-box tests. `--no-far-shadow-cache` restores an every-frame far cascade for A/B runs.
- Agents receive the map's sun shadow in the shared mapped draw path for drills, Creator play, Duels and PvP. The existing capsule, blob and off settings still apply. Capsules cast onto sun-facing walls and floors. The 512 px per-agent PCF depth map remains open. The analytical capsule strength, penumbra bounds and minimum sun elevation are in `data/render/agent-shadow.json` and marked provisional.
- Visibility now attenuates the lit color before emission is added. The WARP fixture matched every RGBA8 pixel by hash against the static map renderer and shader at `b641eab` for baked and unbaked packs without a sidecar. The baked fixture includes a material texture and a separate emission texture. Panners, automatic PBR and textured emission on baked materials apply to authored visual variants. The fixture also checks that capsules darken the wall, the blob leaves it unchanged, and the far cascade refreshes after a camera move.
- The Debug build and `ctest --preset dev -R "^aimval_shadow_rendering$"` passed, with 7 cases and 283 assertions. All 2560x1440 captures in `captures/vp1-fix` were opened. `ascent-on.png` and `ascent-off.png` switch both cascades and SSAO. `agent-wall.png` and `agent-wall-off.png` isolate capsule shadow on the wall and paving. `agent-wall-off.png` and `agent-map-shadow-off.png` isolate the map shadow on the agent with capsules off.

The offscreen Ascent benchmark used the RTX 5070 at 2560x1440, 1x samples, PVS on and a Debug client. It held each authored pose for a block of frames, warmed up for 80 frames and took the median across three runs of 240 frames. The baseline used `88305a1` with the same held-pose timing harness. The current command is `aimval.exe --bench ascent --hold-bench-poses --out <report.json>`. Add `--no-shadows --no-ssao` for the off run. GPU timestamps bracket the whole map draw and can include gaps from CPU submission.

| Run | GPU frame ms | CPU draw ms | Shadow passes per frame |
| --- | ---: | ---: | ---: |
| Before, shadows and SSAO on | 14.940 | 14.649 | 3 |
| Before, both off | 0.424 | 3.567 | 0 |
| After, shadows and SSAO on | 4.217 | 4.076 | 2.038 |
| After, both off | 0.450 | 4.199 | 0 |
| After, far cascade cache off | 4.209 | 4.236 | 3 |
| After, SSAO off | 3.973 | 4.211 | 2.038 |
| After, sun shadows off | 4.126 | 4.280 | 0 |

The on/off GPU frame difference fell from 14.516 ms to 3.767 ms in the Debug runs. That pair tracked CPU submission and is superseded by the Release pass timings below. The far cache removed almost one pass per frame in this run. Its GPU timing difference from the cache-off run was under 0.01 ms. The half-resolution depth prepass remains because the forward map shader needs SSAO before it shades and tone maps the opaque surfaces. Sharing depth would require moving the AO composite after the opaque draw while preserving linear lighting, emission, transparency and MSAA. Bind, 1920x1080, the 10 m cascade walk, and live checks for acne and shadow detachment remain unverified.

### Per-pass GPU cost, Release, 2560x1440

The earlier 4.217 ms and 0.450 ms numbers came from one timestamp pair per frame in a Debug client, so the pair measured CPU submission as much as GPU work. The map draw now records a timestamp pair per pass and one disjoint query per frame, through a 240-slot query ring read without blocking (`engine/render/include/av/render/map_profiler.hpp`, `engine/render/src/static_map.cpp`). The profiler is only constructed by the offscreen bench, so normal play records nothing.

Measured on 2026-12-04 with the Release preset on the RTX 5070 at 2560x1440, 1x samples, PVS on, three runs of 240 frames after 80 warmup frames. Command: `aimval.exe --bench ascent --hold-bench-poses --out <report.json>`, with `--no-shadows`, `--no-ssao` or `--no-far-shadow-cache` for the variants. Every run produced 720 of 720 samples with no skipped, disjoint or failed frames. Values are p50 / p99 ms per pass. The 4096 full-map shadow is drawn once at load, never during the measured frames, so it has no per-frame row. Cascade 2 with the far cache on redraws on 27 of 720 frames; its cell is per refresh, not per frame.

| Run | Cascade 0 | Cascade 1 | Cascade 2 | SSAO depth | SSAO AO | Main map draw | Median GPU frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Everything on | 0.047 / 0.301 | 0.112 / 0.998 | 0.109 / 0.509 (27 frames) | 0.124 / 0.570 | 0.101 / 0.105 | 0.799 / 2.682 | 1.218 |
| Shadows off | off | off | off | 0.093 / 0.669 | 0.101 / 0.106 | 0.439 / 1.560 | 0.708 |
| SSAO off | 0.047 / 0.221 | 0.111 / 0.750 | 0.108 / 0.315 (27 frames) | off | off | 0.725 / 1.826 | 0.864 |
| Shadow cascades and SSAO off | off | off | off | off | off | 0.366 / 1.280 | 0.360 |
| Far cache off | 0.047 / 0.241 | 0.112 / 0.617 | 0.160 / 0.738 | 0.126 / 0.424 | 0.101 / 0.105 | 0.791 / 1.628 | 1.328 |

Recommendation: keep `video.ssao` on by default. The half-resolution depth prepass is 0.124 ms p50, far under the 0.5 ms threshold, and the AO pass adds 0.101 ms. Keep the cascades on: the cascade depth passes cost 0.163 ms p50 per frame (0.159 ms from cascades 0 and 1 plus 0.004 ms amortized far cascade), and the whole shadow group is about 0.354 ms of median GPU frame. Keep `video.cache_far_shadow` on: cascade 2 costs 0.160 ms p50 every frame with the cache off and about 0.004 ms per frame amortized with it on. The 0.11 ms GPU frame difference is inside the 0.17 ms run-to-run spread. Shadows and SSAO together add about 0.86 ms over both off (1.218 against 0.360). That is over the 0.8 ms budget, and pairing the per-run medians gives 0.67 to 0.90 ms, so the budget is not met yet. Defaults stay on as a product choice. Per-pass p99 values come from different frames and cannot be summed; the frame span has no p99 yet. Most of the remaining shadow cost is in the main map draw (0.799 against 0.439 ms with shadows off), so the per-pixel shadow filter is the next target, not the cascade passes.

## D1 local Dev install

From the clean, committed worktree being tested, run the following command.
The check uses the secondary monitor and the pinned upstream mirror and cached
Ascent map pack prepared by the usual worktree setup and asset tools.

~~~powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/release/test-installed-duel.ps1
~~~

The local publisher signs Dev binaries with its test key and writes the site under
`build/tmp/install-test/duel-<id>`. Setup installs into two separate roots without
registering a shortcut or protocol handler. The signed test release omits content
downloads. Each install uses the local upstream and pack caches through junctions.
Warning: `build/tmp/install-test/duel-<id>` folders left by `tools/release/test-installed-duel.ps1`
contain junctions; remove them only with `cmd /c rmdir` on each junction first, never
Windows PowerShell 5.1 `Remove-Item -Recurse`.

The script starts the loopback stack with `tools/server/local-duel.ps1` and invokes
each installed launcher's `--headless --play` entry point. The host creates an
Ascent lobby. The guest lists it and joins by code. Both ready up through the
normal Duel menu actions and report after playing five seconds of a fight. The
script prints live client PIDs and executable paths for capture, then reports
the shared room code and log paths and stops the processes it started.

The commit in the signed version must match the worktree HEAD. The installer
verifies the signature, and the script checks the installed executable against
the signed hash and verifies the path and version selected by Play. Use the
two client reports under the install roots and the local stack logs for evidence.
The hosted Dev and lobby deployment checks remain on the morning list.

## Online captures

From the repository root, open `powershell -NoProfile -ExecutionPolicy Bypass`.
Build the Dev client and server with `.\tools\launch-aimval.ps1 -Preset dev -NoLaunch`.
Run the local stack and launch the built client using the same asset roots as the launcher.

```powershell
node tools/game-guard.mjs
if ($LASTEXITCODE -ne 0) { throw 'Game guard blocked the capture.' }
$stack = .\tools\server\local-duel.ps1
$env:AIMVAL_PACK_ROOT = Join-Path $PWD.Path 'assets-local/content'
$env:AIMVAL_UPSTREAM = Join-Path $PWD.Path '.upstream/open-aim'
$env:AIMVAL_ASSETS = Join-Path $PWD.Path 'assets-local'
$output = Join-Path $PWD.Path 'build/validation/solo-duel-rtt.png'
$client = Start-Process .\build\dev\apps\client\aimval.exe -PassThru -ArgumentList @(
    '--lobby', $stack.LobbyUrl, '--solo-duel', 'ascent', '--weapon', 'vandal',
    '--bot-rank', '0', '--monitor', 'secondary', '--no-capture',
    '--view-seconds', '2', '--out', ('"' + $output + '"')
)
"Client PID $($client.Id)"
```

The stack prints both service PIDs and log locations are available in `$stack.Logs`.
`--lobby` takes precedence over `AIMVAL_LOBBY_URL`. Omitting both uses the production lobby.
Solo starts with the lobby's default weapon and Iron unless you supply `--weapon` and
`--bot-rank` (0 for Iron through 8 for Radiant). With `--out`, the client is muted and
opens without taking focus, like the window in `tools\weapon-switch-capture.ps1`.
The delay starts once a round has a Network RTT sample. A cold Dev map can take over
a minute to load. If the client exits early, check `client-error.txt` beside the executable
and the logs in `$stack.Logs`. After the PNG appears, stop the three exact PIDs from this run.

```powershell
Stop-Process -Id $client.Id,$stack.LobbyPid,$stack.ServerPid
```

Verified on 2026-12-04 with the Dev client and server on loopback. The cold Ascent collision load
took 36.6 seconds, so loopback room creation uses the lobby's longer wait. The 1920 x 1080
secondary-monitor capture showed Round 1 with `Client FPS: 223` above `Network RTT: 8 ms`.

## Overnight run on 2026-12-03

Baseline at `5b16bb3`: dev build passed, `tools\check.ps1 -Fast` passed 14 of 14. Run prompt: no Dev publish and no lobby deploy, so every deploy step is on the morning list.

### Local skin pack import

- Landed the design in `docs/DISTRIBUTION.md` ("Local skin packs"), `apps/import/skin_plan.hpp` and `skin_plan.cpp` (`plan_registry_skins`), `aimval_import --skins` (with `--defer-for-valorant` and automatic inclusion in `--all`), and unit tests in `apps/tests/assets_pack_tests.cpp` and `apps/tests/installer_tests.cpp` covering the import plan, V1 coexistence deferral, and `CollectionCatalog` unlock.
- The no-hosting decision must name where the AES key and `.usmap` come from before the C++ port starts. Neither is present in any local Riot file, so the extractor cannot discover them from the install alone. The coexistence guard only scans `apps`, `engine`, `game` and `services`; the port must live under `apps/` or the guard must add `tools/skins`.
- Remaining for full clean-machine end-to-end skin extraction on installs:
  1. Discover the player's VALORANT `Paks` directory from Riot Client metadata (`%PROGRAMDATA%\Riot Games\Metadata\valorant.live\valorant.live.product_settings.yaml`) and resolve UE version, AES key, and `.usmap` in `Extract.csproj` without FModel's `AppSettings.json`.
  2. Port the `tools/skins/import-demonstone-vandal.cjs` transform to C++ inside `aimval_import` (or a self-contained helper) and decide how the CUE4Parse extractor is packaged or invoked on machines without Node.js or a `.NET 10` SDK.
  3. Wire `aimval_import --skins --defer-for-valorant` into `apps/installer_common/distribution.cpp` (or an explicit launcher action) and store locally built skin packs in a commit-independent layer if they should survive `upstreamCommit` updates.

### D9 first audio slice

- Master and Effects settings apply before ambience and during playback. Drills, Creator play, Duels and PvP use the same cue bank and local playback path. Online opponents use positioned D7 shot and Foley events. The room emits running footsteps from movement input and suppresses them during walk and crouch. Drill and Creator shooter actors use their sim pose and weapon state.
- `data/audio/duel-cues.json` marks the ranges, elevation pitch, occlusion gain and stock handling clips provisional. Compare occlusion with `spatial.occlusion_enabled`. Enemy equip defaults to silent and can be enabled with `spatial.enemy_equip_enabled`. Compare the stock equip and reload fallback with `fallback.stock_actions_enabled`.
- Freeze ticks, fight start, scene win and scene loss are routed. The bank had no official clips for these cues. Add the matching Team Deathmatch or Glitch files in step 21 and fill `round_clips`. Step 21 also owns Wwise range measurements, third-person directional gunfire variants and announcer lines.
- The build and the two audio ctests plus the mode presentation ctest passed. Both no-device Duel clients passed the D9 UDP loopback check. Set `AIMVAL_AUDIO_TRACE=1` and run `aimval_tests.exe --test-case=D9*` to append cue positions, listener positions and playback results to `build/validation/d9-loopback-audio.log`. The standalone netbot has no cue mixer. The loopback test used two actual online client sessions.
- Morning listening pass: move Master and Effects while a sound plays. Compare enemy equip with `spatial.enemy_equip_enabled` on and off. Check the 55 m suppressed range and the nearest audible reload at 15 m. Compare drill and Creator play gunfire with `spatial.drill_gunfire_linear_falloff` off (default, legacy curve) and on (90 m or 55 m cutoff). Listen to the new drill bot foley while it runs, walks, crouches, jumps, lands and reloads. Compare side and floor height on a real map and occlusion on and off behind a wall. Above or below is a pitch shift. True elevation remains open. Confirm skin fire and stock handling fallback. After adding official clips, check countdown, fight, win and loss timing and each side's result. Announcer selection and fit remain step 21.

### D2 Website scenes reach the game server live

- Commit `5d7acd4`. Game UDP protocol bumped to `AV5`, admin protocol bumped to `AV2`.
- `MapCache` (`apps/server/map_cache.cpp`) now uses `If-None-Match` / `ETag` (`data/duels/<map>.etag`) with HTTP 304 handling, fetches at session start (`MapCache::create`) and on save notification (`Kind::refreshScenes`), keeps `data/duels/<map>.cache.json` as the disk fallback (`net::load_duel_scene_lists`), and slows the background fallback poll from 5 s to 60 s.
- Random spawn sampling inside `[low, high]` with 32 validated retries (`engine/net/src/duels.cpp`), keeping `checkedSpawns` as fallback. Running `validate_duel_list` against all 143 draft scenes in `data/duels/*.draft.json` passed 99 / 143 (44 failed `Spawn fails collision or kill-volume validation`: `check_spawns` in `engine/net/src/duel_setup.cpp` requires all 27 lattice points of each spawn box to be grounded, clear of walls, and outside kill volumes; runtime skips and logs rejected scenes by ID).
- `aimval_netbot` (`apps/netbot/main.cpp`) now acknowledges any non-empty `duel->loadingMap` both before and after join.
- Website save notification contract: on scene save, the website backend must call `refreshDuelScenes({ host, port, secret, map })` from `tools/server/rooms.mjs` (admin protocol `AV2`, request kind `18`, payload `<len><map>`, authenticated with the shared lobby/server env secret `AIMVAL_LOBBY_SECRET`) against the game server's admin UDP port (default `7001`, override `AIMVAL_ADMIN_PORT`). The website's `aimvalFormat` change (stop forcing `rifle-heavy`) also stays in the website repo.
- Not verified tonight (morning check): live website save against a running server and two-client captures from each side. Morning steps:
  1. Deploy the updated `aimval_server` (without `--dev-duel-drafts`) and `services/lobby` (`AV5`/`AV2`), verify the website feed includes unapproved scenes, and ensure the website save handler calls `refreshDuelScenes({ host, port, secret, map })` on save (port `7001` by default, or `AIMVAL_ADMIN_PORT`, with `AIMVAL_LOBBY_SECRET`).
  2. Start a two-client Duel on a map (for example `ascent`) and note the current scene ID and spawn.
  3. Move that scene's spawn area on the website and save.
  4. With a shuffled deck, the edited scene can be up to a full cycle away (not necessarily the very next draw); play until that scene ID comes up again, and capture both clients showing both players spawning at the moved position.

### D3 Scene deck, sides and session length

- Widened `DuelState::score` from 16 to 32 bits (`duel_state.hpp`), added `sceneLimit` (50, 100, 200, or 0 for Unlimited; default Unlimited), removed `targetScore` from `DuelRules` and `data/rulesets/duels.json`, and updated `OnlineSession::status()` (`apps/client/online_session.cpp`) to display `Scene 37 / 100 | W - L` (or `Scene 37 | W - L`).
- Added `scenes` (`0`, `50`, `100`, `200`) to `services/lobby/lobby.mjs`, `tools/server/rooms.mjs`, and `MapCache::create` (`duels-<weapon>-<scenes>`).
- Fixed audit findings: pausing during `death` shifts `deathTick` alongside `nextFreeze` to preserve the 256-tick gap (`duels.cpp`); solo rooms commit a skip on seat 0's vote (`DuelRoom::set_solo`); `Rooms::step` keeps a room open past `emptyRoomTimeout` (60 s) up to `duelLoadTimeout` (90 s) while a joined client is in `DuelPhase::loading`.
- Checks: `aimval_tests.exe -tc="*Duel*,*UDP*,*lobby*,*server*,*OnlineSession*,*mode_presentation*"` passed 42 of 42 (196,922 assertions), including 300-draw 14-scene deck/sides/single-scene/mid-cycle-edit, disk fallback, invalid scene skip by ID, 32-bit score snapshot roundtrip, death pause 256-tick gap, solo skip, and >60 s loading room retention. `node --test services/lobby/test/lobby.test.js` passed 10 of 10.
- Audit: round 1 failed on cold-start error propagation (`"No playable scenes on this map"`), an ETag nit when `cache.json` is deleted while `.etag` remains, and three deck/edit test assertions. Fixed in `1326ab2` (`NoPlayableScenes` -> `Kind::roomError` -> `NO_PLAYABLE_SCENES` -> HTTP 503 `"No playable scenes on this map"`, ETag gated on both `cache` and `.etag` existing, final 6-draw membership, moved-scene coordinates, and empty-revision retention; 44/44 C++ tests and 11/11 lobby tests pass). Round 2 audit: pass.

### D4 KAY/O colors on both models (step 9)

- Step 9 applies the 8 Glitched (`Vulcan`) team tints from `Factions_Vulcan_VisualDataSet` (`data/render/kayo-tints.json`) and the 4 Enemy Highlight options from `SDA_Int_ColorBlindMode` / `TeamColorCollection` to the existing 3P `content/agents/kayo.pack` model and the existing 1P viewmodel arms through shader constants.
- Step 22 work: extract KAY/O 1P arms (`ShooterGame/Content/Characters/Grenadier/S0/1P/Models/FP_Grenadier_S0_Skelmesh` with `FP_Grenadier_S0_Vulcan_T{1..8}_P{1,2}_MI` materials and `FP_Grenadier_S0_Team_Mask`), retarget weapon viewmodel arm animations onto the KAY/O 1P skeleton, and capture all 8 team colors on both 1P arms and 3P model under all 4 Enemy Highlight options plus two-client installed checks.
- Audit: round 1 failed on unguarded `<img>` in the Duel lobby preview, missing `armTint` in `ps_emissive`, and uninitialized `duel_own_color` / ImGui picker parity (`03565f5`). Round 2 passed the preview fallback and `ps_emissive`, and caught a member init-order bug on `duel_own_color` (`menus.cpp:156`), fixed in the constructor body. Passed by lead after verifying the build and 36/36 touched C++ tests plus 12/12 lobby tests.

### D5 Opponent rendering and third-person animation (step 10)

- Snapshot state: `av::net::RemoteView` (`engine/net/include/av/net/client.hpp`, `engine/net/src/client.cpp`) now interpolates `velocity`, wrap-aware `yaw`, `pitch`, `grounded`, and `weapon.ads` (and forwards `weapon.zoom`, `weapon.reload`, `weapon.equip`). `apps/client/frame_loop.cpp` passes these into `av::agents::Instance` for online opponents.
- Gait and aim offset: `advance_gait` (`engine/render/agents/agent_data.cpp`) drives `stand`, `walk*`, `run*`, `crouch`, `crouchWalk*`, `jump`, `crouchJump`, `fall`, `crouchFall`, and `land` (with `:vandal` and `:vandal:ads` variants in `rig.pack`) from snapshot horizontal velocity, vertical velocity, grounded, crouch, and ADS/scope state. `Rig::pose` fixes crouch-air blending for `jump`/`fall`, and `Rig::apply_pitch` tilts `Spine2`..`Head` (and `R_WeaponPoint` with the 3P gun) before `align_head` while keeping feet stationary. Drills continue using position deltas when `has_velocity` is false.
- A/B switches on `av::agents::Instance`: `snapshot_gait` (default `true`, `false` uses legacy position-delta gait) and `aim_pitch_enabled` (default `true`).
- 3P weapon audit and fallback: all 10 Duel loadout weapons in `data/rulesets/duels.json` (`classic`, `ghost`, `sheriff`, `stinger`, `spectre`, `bulldog`, `guardian`, `vandal`, `phantom`, `operator`) have `weapon-<id>.pack` in `content/agents/` and decode cleanly. Missing 3P weapon packs: `melee` (no `weapon-melee.pack`) and per-skin 3P weapon meshes (step 22). `resolve_weapon_pack` (`engine/render/agents/agent_data.cpp`) falls back from skin ID or `melee` to `stock_weapon` / inferred base weapon / `vandal` / `classic` so online opponents always hold a visible 3P weapon.
- Step 22 feasibility check (CUE4Parse against installed paks, `node tools/game-guard.mjs` clear):
  - `TP_Grenadier_S0_Skelmesh.psk` (`ShooterGame/Content/Characters/Grenadier/S0/3P/Models/TP_Grenadier_S0_Skelmesh.uasset`) has 130 bones, matching all core `rig.pack` (117-bone) humanoid and weapon bones by name (`Skeleton`, `Root`, `Splitter`, `Spine1`..`Spine4`, `Neck`, `Head`, `Collar`, `L_Clavicle`..`L_Hand`, `L_WeaponPoint`, `R_Clavicle`..`R_Hand`, `R_WeaponPoint`, `Pelvis`, `L_Hip`..`L_Toe`, `R_Hip`..`R_Toe`, `MasterWeaponAim`, `MasterWeapon`), plus Grenadier piston/plate bones.
  - Because `TP_Grenadier_S0_Skelmesh` has 130 bones and `agent_data.hpp` sets `max_bones = 128`, step 22 must either raise `max_bones` (e.g. to 160) or retarget onto `rig.pack`'s 117 bones.
  - Shared 3P jump and AK reload sequences (`Characters/_Core/3P/Anims/TP_Core_Jump_LB.uasset`, `Equippables/Guns/Rifles/AK/S0/3P/Anims/TP_Core_AK_S0_Reload_UB.uasset`) target `Skeleton'Core_Skeleton'`. `Extract.exe export ... actorx` on those `UAnimSequence` assets alone exited 0 without writing `.psa` files, so step 22 should export with `Core_Skeleton` / `ueanim` or check ActorX animation export wiring.
- Open for later steps: per-weapon-class clips, 3P reload/equip/fire/flinch/death clips, and 3P skin meshes wait for step 22; 3P muzzle flash/shell ejection and online slot switching wait for D7; scripted netbot capture strips wait for the test worker / step 22.
- Audit: pass (`948d415`, 42/42 touched tests, 152,618 assertions). Four non-blocking low notes logged for later steps (round-change pose snap on `born` change, decoupling `aim_pitch_enabled` from `snapshot_gait`, direct `Client::remote_view` interpolation unit test in D6, and `melee` clip/weapon parity in D7).

### D6 Opponent sync, buffering, sight checks, minimap (step 11)

- Commits `1158f40`, `af3efbc`, `e1b05b6`, `724cdd5`, audit fixes `02a8c7f` (merged at `2280b33`). UDP protocol bumped to `AV6`.
- Server always sends opponent after first spawn; client keeps a 32-snapshot ring with `Network buffering` (Minimum 1, Moderate 2, Maximum 4 ticks) and 50 ms max extrapolation cap; `HitboxHistory::sample` logs explicit rewind rejections and flushes on scene/map change; own corrections default to `CorrectionMode::snap` (`blend` behind A/B switch).
- Shared `duel_can_see` + `SightTracker` (head/chest/feet, cone, range, glass, linger) drives `DuelBot`, server `firstSight_`, standalone `aimval_bot`, and client minimap enemy visibility. Server picks one-shot per-seat/scene `enemyPulse` offset.
- Audit: round 1 failed on `AV5` refs in `smoke-lobby.mjs`/`lobby.test.js`/`rooms.md`, `remote_view` `elapsedTicks` timing bug, missing wide/jiggle peek test at 0/40/80/150 ms 2% loss, standalone `aimval_bot` wall occlusion, vacuous staged-map load-failure test, and ImGui/MODES `Network buffering` parity. All six fixed in `02a8c7f` (58/58 touched C++ tests, 12/12 lobby tests, `aimval_netbot --simulate` pass with max peek jump `0.042 m`). Round 2 audit: pass.

### D7 Combat events and feedback (step 12)

- Audit round 1 fixes lobby validation for all three random-tier loadouts, clears pending slot requests when confirmed or on local death and PvP respawn, and honors the last slot key pressed before an input tick.
- Server shot events keep wallbang tracers pointed at the player impact and send wall contacts as decal-only events. This applies to online and solo Duels and PvP rooms. Drills and Creator play already use the same tracer endpoint through the local shot resolver.
- Focused tests cover lobby validation, slot commands with PvP snapshots, and wallbang tracer, hit, and decal events. Two-client captures of tracers, decals, both armor values, and the headshot banner remain the live acceptance check.

### D1b Own skin in Duels

- Cause: there is no Duels-only cause, and the report "my skin shows default in Duels" came from the install packaging gap (`tools/release/publish.mjs` only packages upstream `inventory.json` viewmodels into release `content`, while `game/screens/collection_catalog.cpp` previously listed `data/skins/registry.json` entries such as `prelude-chaos-vandal-*` without checking for a local `.pack`, so an installed build let players equip `prelude-chaos-vandal-blue` and fell back to `default-vandal.pack`). Evidence: running `--solo-duel ascent --weapon vandal` without `--no-capture` (so `apps/client/main.cpp` loads `settings_file` and `settings.ui.json`) against a temp copy of the profile with `"vandal": "prelude-chaos-vandal-blue"` and `AIMVAL_PACK_ROOT` set to `assets-local/content` shows Prelude to Chaos Vandal (Blue chroma) in first person on both the pre-fix parent `ceffe7a` (`pre-fix-solo-duel.png`) and the fixed branch (`post-fix-solo-duel.png`, which also shows HUD health). Earlier "default in Duels" captures used `--solo-duel` with `--no-capture` or `--out`, which skips `settings_file` in `apps/client/main.cpp` and loads empty `UiPreferences`.
- Fix: `apps/client/frame_loop.cpp` shares `preload_slot_viewmodels` between drills and online sessions with per-slot fallback to the default viewmodel in normal runs (rethrowing when `options.play_test` or `--viewmodel` is set) and records per-slot `slot_skins` and `slot_status` (`skin`, `fallback`, `error`) in the report JSON; restores `UiPreferences{}` fallback when `<out>.ui.json` is absent in play tests; `engine/render/viewmodel/viewmodel.cpp` treats `null` material map entries and `null` `iridescence.mode` as absent; `game/screens/collection_catalog.cpp` hides registry skins whose own `.pack` is missing (matching `select_drill_skin`, which does not fall back to `family`); `apps/client/online_session.cpp` sets HUD `health` from the local player snapshot; and `engine/sim/src/drill_history.cpp` documents legacy skipped row normalization.
- Checks: `aimval_tests.exe` passed for `*null materialMaps*` (1/1, 2 assertions), `*Collection catalog*` (2/2, 17 assertions), `*mode_presentation*,*OnlineSession*` (2/2, 34,344 assertions), and `*Duel history*` (2/2, 26 assertions). Drill switch-test capture on `overnight/d1b-fix` with `prelude-chaos-vandal-blue`, `smite-ghost` and `kuronami` in `<out>.ui.json` produced `drill-switch-report.json` proving `slot_skins` `["prelude-chaos-vandal-blue", "classic", "kuronami"]` (all `fallback: false`, `error: ""`) and captures `drill-primary.png` (Prelude to Chaos Vandal Blue), `drill-secondary.png` (Classic), and `drill-melee.png` (Kuronami). `smite-ghost` did not load in slot 1 because `data/rulesets/player-loadout.json` sets `"secondaryWeapon": "classic"`, even though `content/viewmodels/smite-ghost.pack` exists.
- Installed build: a signed local install of `4a06dd5` (`tools/release/test-installed-duel.ps1`) played a two-client Duel with `kuronami-vandal-black-red` equipped; the host report names that pack from the install's own content with no fallback, and the capture shows the Kuronami Vandal in the Black chroma in round 1.
- Open (cannot be done tonight): Prelude in an installed build needs its pack shipped (packaging decision on Ryan's morning list); Duel secondary and melee need slot switching online (D7); skin sounds and chroma VFX on the installed build need a live look and listen (morning audio pass). The installed Kuronami Vandal looks flat red with little shading; compare with the game.
- Audit: three rounds failed (Kuronami null maps crash, unproven cause, hidden load errors, a cleared drill fallback status, no installed capture). Round 3's two required items are done: the cleared status fix in `4a06dd5` and the installed capture above. Passed by the lead on that evidence.

### P1 All-modes parity

- Shared presentation for drills, solo Duels and online Duels, the modes matrix in [MODES.md](MODES.md) and its check; audit fixes in `4c20ab4`. Audit: pass after fixes.
- Open: live drill versus solo Duel HUD and audio captures were not taken; they go to a later test pass.

### D1 local part

- Commit `0bb79fd`. Client and server versions are checked on join; `tools/release/test-installed-duel.ps1` installs a signed local build and plays a two-client Duel through a local lobby.
- Checks on `0bb79fd`: build passed, fast 19 of 19, slow 10 of 10, lobby 10 of 10, installer tests pass. Local install run: signed manifest and installed `aimval.exe` hash match HEAD; both clients reached round 1.
- Open: 2 of 5 cold runs timed out one client because the room closes at 60 s while a cold second map load can take longer; queued in D2 and D3. The guest never shows both seats ready because its ready response already starts the session.
- Morning: deploy the game server, then the lobby, then publish Dev.

### Test stand-in processes

- Commit `36f74c4`. Tests that need a watched process now use `aimval-coexistence-stand-in.exe` and `aimval-installer-test-client.exe` through test-only overrides (`AIMVAL_TEST_WATCH_OVERRIDES`, `AIMVAL_COEXISTENCE_WATCH`, `AIMVAL_CLIENT_WATCH`). No test starts a process named like VALORANT. The installer tests no longer fail while another `aimval.exe` runs.

### M1 Duels panel

- Main menu Duels panel with lobby list, history and leaderboard; audit fixes in `7ad5ad5`, merged in `224226f`. Audit: pass after fixes. Build check and captures are in progress.

### A1 Protocol versions

- Commit `e349fe8`, merged in `557ff85`. Lobby `health` returns `lobbyApiVersion 1`, `gameUdpVersion AV2`, `adminProtocolVersion AV1`. The client checks before map download, token request and party ops, and shows "Update AimVal to join" on a missing or mismatched version.
- Checks on `557ff85`: build passed, fast 14 of 14, slow 10 of 10, lobby node tests 6 of 6, local `health` returned the JSON above.
- Audit: pass. Open: the client HTTP layer (404 and 503 paths, poll and leave skip) has no unit test; D1's local install check covers it. `health` probes the public address, so hairpin NAT on the host would fail every join; check at deploy.
- Morning: deploy the game server first, then the lobby, then publish Dev. A client from this main is refused by the current live lobby.

### M2 Network RTT

- Commit `fb6e19e`. `Network RTT: N ms` under Client FPS in online sessions, optional `Packet loss`, Settings Video Stats (RTT on, loss off), hidden in drills and Creator play.
- Checks: fast 14 of 14 at `fb6e19e`, slow 10 of 10 at `557ff85`. Captures: solo Duel at 8 ms (`solo-duel-rtt.png`) and a drill with no RTT line, copied out of the run's capture folder.
- Audit: pass. Open: the Creator duel preview takes the online branch and shows RTT; P1 adds the Network RTT and Packet loss rows to `docs/MODES.md`; a D14 reconnect that reuses a `Client` must reset the RTT ring and loss baseline.

### A2 Session lifecycle

- Commit `1c8b546`, merged in `7b9e688`; follow-ups `1cfa356`. Seats are lobby tickets and survive a reconnect from a new endpoint for 60 s; the lobby renews from the game server `status` (active, map generation, per seat wins, losses, draws) instead of the 180 s lease; rooms where only one seat ever connects close after 60 s; a leave after close returns that seat's summary.
- Checks on `7b9e688`: build passed, fast 15 of 15, slow 10 of 10, lobby 8 of 8. Captures: a solo Duel in progress; after killing and relaunching the client, the server kept the session active, but the relaunched client still showed "Connecting to room..." at 12 s (a cold Ascent load took 36 s earlier, so this is not proven a hang).
- Audit: pass. Client rejoin and "Waiting for" are D14; a reconnect is refused until the old session times out (up to 5 s), so the D14 client must retry.

### A3 Event wire format

- Commit `668ed6c`; follow-ups `ea6338c`. AV3, then AV4 with A4. Stance and weapon in snapshot deltas; shot, hit, kill, phase, pause, vote and flag events with IDs, acks, bounded resend, dedupe, 32 tick expiry for shot and Foley, full state resume. Event packing is byte aware with carry-over; worst case leaves 32 bytes of headroom.
- Checks on `7977e6e`: fast 18 of 18, slow 10 of 10, lobby 8 of 8, netbot simulator at 0, 40, 80 and 150 ms one way with 2 percent loss. Live capture skipped because VALORANT was running; it moved to the A4 pass.
- Audit: pass.

### V1 VALORANT coexistence

- Commits `997b1a2`, `8819ef9`, `8224968`, `531ff0c` (redesign of the update wait; states in [DISTRIBUTION.md](DISTRIBUTION.md)). Three audit rounds failed on the launcher wait before the redesign passed.
- Checks: fast 18 of 18 and slow 10 of 10 on `749408c`; fast 18 of 18 on `cebb41d`; background cap 30 FPS unfocused, p50 33.7 ms, p99 33.9 ms; launcher idle with Play enabled and the waiting line with Update now against a stand-in process.
- Open (minor): a content-only update holds the files lock for the whole import, so Play waits although the doc says it stays available; a join or auto Play queued during the VALORANT wait now waits for it to close or Update now (documented); the guard does not match `std::basic_fstream` opened for writing; a Play click in the short gap before `shared_import` is set shows the import message as an error.
- Morning: the real VALORANT side by side check from the morning list.

### A4 Duel scene state

- Game UDP is AV4. The server owns scene phases, map acknowledgments and skipped
  results. Same-map elimination goes to the next freeze after 256 unpaused ticks.
  A staged map changes the session generation after both seats acknowledge.
- The scene feed format and authenticated refresh helper are in
  [Lobby room API](../tools/server/rooms.md#duel-scene-feed). The website must
  expose that feed and call the helper on save. The live server's current
  draft-only configuration predates this feed. The worker did not deploy it
  or verify a live website edit, two-client map capture or death fade.

### Capture harness

- Commit `437a725`: `--lobby`, `--solo-duel`, `--weapon`, `--bot-rank` and `tools\server\local-duel.ps1` (section above).
- Seen in its capture, not investigated: ragged black edges on the wall left of the Ascent spawn.

### Visual parity section 3

- Video saves KAY/O arms in Duels at `viewmodel.kayo_arms`. `--kayo-arms` and `--no-kayo-arms` override the saved choice for that launch. The existing online session passes the choice to the viewmodel. Drills and Creator have no Duel team tint and keep their regular arms.
- The first enabled Duel draw loads the arms pack. Viewmodels on the same device and pack path reuse the rig, mesh and textures. Each weapon maps its own animation rig.
- The T2 P1 material export sets Emissive Brightness to 20.0. The importer uses 20.0. On the direct viewmodel pass, the shader fits masked emission into display range by dividing RGB by one plus its peak channel before applying the mask. The HDR emissive pass retains the exported gain.
- Front and top renders of UV0 through UV7 are in `captures/vp3-fix/mask-uv-front.png` and `mask-uv-top.png` in the overnight capture folder. UV1 through UV7 in the extracted GLB are all (0, 0), so each samples a single texel. On UV0, RGB labels group the shell surfaces and inverse alpha isolates the emissive insets at the forearms and knuckles. Inverse alpha above 0.5 covered 6.33% of the front view and 6.55% of the top view. The pack keeps inverse alpha on UV0.
- The default Vandal and KAY/O bind offsets agree to within 0.0002 cm across all 104 shared bones. The idle clip moves the left clavicle 32.8 cm from bind. Dropping that translation lifts the arm across the screen, as shown in `solo-duel-idle-rotation-only.png`. Retargeting preserves clip translation deltas where the bind offsets agree within 0.001 cm. Other matched bones keep the target bind translation and scale, and the 24 added hardware bones stay at their local bind transforms.
- The solo Duel PNG harness supports `--state idle`, `--state fire` and `--state reload`. Fire and reload hold the corresponding weapon poses for capture without sending gameplay inputs.
- Inspected the 1920 x 1080 Ascent solo Duel idle, firing, reload and switch-off PNGs in `captures/vp3-fix/`. The purple panels remain localized, the visible arms show no stretching, and the off capture shows the stock arms. The full eight-color 2560 x 1440 matrix and a mask-off PNG remain open.
- The Dev build and the three focused settings, retarget and GPU cache tests passed, with 41 assertions including manifest checks against the regenerated local pack. The test used a worktree-local output from `tools/agents/import-kayo-arms.cjs` and `aimval_import --viewmodel kayo-player-arms`. Regenerate the shared pack during integration to pick up the new gain.

### VP section 6 map visuals

- Optional `aim-maps/<map>.visual.json` files add material variants and effects to the existing map pack. The original material stays available for comparisons. Map visuals run in the common static map draw, including drills, Creator, Duels and PvP.
- For authored channels, use the GLB material's exact name. Supply tangent-space normals in glTF convention, MRA images with roughness in green and metallic in blue, and sRGB emissive images. `panner` accepts `baseColor`, `normal`, `mra` and `emissive`, in UV units per second. Place each referenced image beside the sidecar in the content layer.
- A `vfx` entry uses `kind: "card"` or `kind: "particle"`, a world-space `position` and `size` in metres, `color` as linear RGBA, and one or two `layers` with `texture`, `scale` and `speed`. Masks use red times alpha. `depthFade` is in metres. Particles reference a unique uninstanced GLB `mesh` and accept `rate`, `lifetime`, `velocity`, `displacement` and `frequency`. `node tools/map/build-map-sidecar.cjs <map>.visual.json <part.json> ...` combines authored sidecar parts.
- Applied in `88305a1`: `apps/client/frame_loop.cpp` copies the Map effects settings into `video` next to `video.ssao`:

  ```cpp
  video.map_vfx &= menus->settings().map_vfx; video.map_vfx_density = menus->settings().map_vfx_density;
  ```

- The official Bind sand, vent steam and Plummet crate assets were outside the implementation scope available to this worker. The tests use an original fixture. Those map captures, material and motion comparisons, and pack growth measurements require authorized or original map content.

### D8 combat report screen (step 26)

- Extracted the VALORANT combat report widget layout and textures from the paks (`CombatReportHUDElement_Desktop`, `CombatReportWidget_Desktop`, `KilledBy_Desktop`, `ParticipantCombatInteractionWidget_Desktop`) into `data/ui/combat_report.json` and `assets-local/ui/hud/combat_report/` (reproducible via `tools/skins/extract-combat-report.ps1`).
- Implemented the RmlUi panel (`game/screens/documents/combat_report.rml`, `Screen::combat_report`, `PlayerScreens::update_combat_report()`) driven by `CombatReport` and `CombatParticipantReport` (`game/screens/combat_report.hpp`), plus `--menu-screen combat-report` fixture capture support in `apps/client/main.cpp`.
- Verified: `combat_report_fixture` and `combat_report_layout_matches_export` ctests pass, and `build/validation/combat-report-2560x1440.png` renders the fixture at 2560x1440 on the secondary monitor.
- Audit: pass on round 3 (`1360650`) after two failed rounds. Colors and sizes cannot be traced to a raw widget export because none is saved. Shipped installs have no Riot-derived textures, so the panel shows text only there.

### D8 death presentation and combat data (step 14)

- Commits `d889d4b`, `e9f329f`, `41eca2c`, `1baa4fc`, `5489baf`. The victim camera settles on the killer's eye line, and the fade holds through a timeout or skip load and lifts at the next freeze.
- Drills and Creator play use sim hits and the lethal shooter on end-round death. Solo and online Duels use confirmed hits for hit zones, authoritative scene totals for damage and the kill event for killer HP, armor and weapon. PvP uses confirmed hits from the current life and retains the corpse for 256 ticks before respawn. The Duel lobby supplies the opponent name when present. Legacy rooms without a name use Opponent. Per-zone counts rely on the existing event history and can be incomplete after reconnect or event retirement.
- The victim camera drops and rolls while the weapon lowers. The killer stays highlighted. The third-person death falls back to a fall under the scene fade while matching clips are pending. The Duel client uses the server's death and freeze ticks. The final scene reaches completion after the death and result phases, and timeouts display Time.
- The report icon uses its intrinsic aspect at 28 px high. The paper doll parameters live in `data/ui/combat_report.json`, and the layout test checks later declarations.
- Checks: `cmake --preset dev` and `cmake --build --preset dev` passed. Focused `aimval_tests.exe -tc="*D8*,*combat_report*,*Scene AA*,*lethal hits*"` passed 9 of 9 cases (1,429 assertions). `aimval_tests.exe -tc=mode_presentation` passed 1 of 1 case (35,452 assertions). `ctest --preset dev-fast` passed 19 of 19 tests (142.70 s).
- Open: live captures belong to the overnight test worker under the run rules. After `node tools/game-guard.mjs` before each launch, pass `--death-shot <png> --view-seconds <seconds>` to the dev client. Use `--solo-duel ascent --bot-rank 8` or a `--duel-preview <setup.json>` with early line of sight. Use 0.15, 0.8 and 1.6 seconds for the drop, report and fade. For the drill report, use `--play-test ascent-a-main-attack-pre-aim-hard.json --out <report.json>` with the death capture flag. Save the images under `captures/d8data` and open each one. The visual teleport check remains open until that pass.
- Open: SSIM and a side-by-side comparison wait for Ryan's 2560x1440 Valorant reference capture. None exists in the repo.

#### Step 14 audit fixes (2026-12-04)

- Commits `8a6128d`, `a7a7058`, `dbd7255`, `b7568a7`, `96eae7f`, `296034d`, `277cfc5`, `7d733dc`. Stale hit events are dropped by generation, and Duel hit totals use the same current-life filter as PvP. The reconnect test replays retained hit history from the previous scene.
- The last scene keeps its fade through `complete` until the D13 summary replaces the world. Tests cover the fade through `DuelEnd::skipped`, a map change, a load timeout and the final complete snapshot.
- Drill actors accept an optional `armor` value. The drill report reads the bot health and armor and asserts both hit totals. Environmental deaths show `Environment` in the killer footer instead of hiding the block.
- Duel tests assert the killed-by health and armor from the kill event plus head, body and leg zones. A PvP test covers the current-life filter and clearing the report when the opponent changes. Killer health rounds to the nearest point and a simultaneous kill shows 1 HP, never 0. The Duel opponent agent id comes from `duel_agent_id`, shared with the renderer.
- Checks: `cmake --build --preset dev` passed. Focused `aimval_tests.exe -tc="*D8*,*combat_report*,*Scene AA*,*lethal hits*"` passed 17 of 17 cases (1,609 assertions). `aimval_tests.exe -tc=mode_presentation` passed 1 of 1 case (35,452 assertions). `aimval_tests` passed 269 of 269 cases (225,354 assertions, 1 asset-gated skip) inside `ctest --preset dev-fast`. `ctest --preset dev-fast` passed 19 of 19 tests in 149.41 s.
- Open: the complete-phase fade needs the D13 summary path to release it. Live death captures remain with the test worker.

## M10 parity sweep on 2026-12-03

Audit result: `docs/parity/parity.json` has 61 rows, 36 `done`, 16 `in-progress`, 5 `todo`,
3 `provisional`, 1 existing `deferred` (`port-flag`) and 0 `removed-upstream`. The 24 rows that
are not terminal are listed below. No row was deferred in this session; each open row names its
missing slice and needs Ryan's decision or follow-up work.

Rows left for Ryan:

- Missing player-facing features: `drill-list` (upstream's generated `training-set.json` and a
  Workshop scene feed), `map-ropes`, `round-replay`, `angle-aids`, `target-workshop`,
  `shooting-error` graph, `collection` sights, `tracers` advanced panel, `scopes` 2x key only mode,
  `creator-scene-shuffle`, and the missing `video-settings` controls (resolution, render scale,
  Potato, smooth aim, culling toggle, interface mode).
- Partial features with a named gap: `bot-creator-kinds` wave playback, `melee` inspect playback,
  `sounds` ability audio, `ads-graph` hand IK outside the WGO rig, `creator-core` textured Detailed
  view and minimap scale, `creator-copycat` recording rounds, `creator-export` upstream and reverse
  play pass, `updater` live foreground check, `workshop` deployment and read-client decision, and
  `duel-rooms` (AimVal extension) setup approvals and KAYO variants.
- Provisional: `jett`, `neon` and `chamber` still need an upstream ability trace before their
  self-recorded drift fixtures can become parity evidence.

The audit also corrected rows that were overstated: `viewmodel` no longer claims inspect playback,
`video-settings`, `collection`, `tracers`, `scopes` and `sounds` are no longer marked done with
missing slices, and `docs/PLAN.md` M5.3 and M5.5 are unchecked for wave playback, round replay and
the shooting-error graph.

A new `tools/parity/check.mjs` validates the ledger on every `tools/check.ps1` run: unique ids,
known areas and statuses, a `upstreamRef` that matches `upstream.lock.json`, notes on every row,
and a test, trace or artifact reference on every `done` row. `--complete` fails while any row is
open and is the M10.1 gate command.

Upstream sync: `node tools/upstream/sync.mjs --fetch` printed `Up to date at f74986c5b7`.
`main` is `f74986c` (1.4.3) and the newest tag is `v1.4.3`, so there is no newer release and
`upstream.lock.json` was not changed. The playbook run found these problems, now fixed:

- Step 1 promised a report even when the clone is already at the lock. The playbook now records
  the no-op and stops; the tool writes nothing for an empty range.
- Step 3 ran `aimval_tests --content`, which does not exist. It now runs `aimval_tests` and
  `ctest --preset dev` for the content, map, collision and PVS tests.
- Step 5 used a `.trace` extension. The fixtures are `.jsonl` and the flag is `--trace`
  (`--ability-trace` for abilities).
- The report task named `content/maps.json`; the map table is `data/maps.json`.
- The path rules sent readable logic to `ui` by default. `enemy-rank`, `drill-shuffle`,
  `angle-aids`, `shooting-error`, `target-workshop`, `advanced-tracers`, `frame-meter`,
  `frame-log`, `sniper-scopes`, the agent kits and local HUDs, map modules, local audio and
  weapon preparation now go to their owning parity areas. The inventory was regenerated.
- The drill checker treated `jump` and `path` as unknown bot behaviors and produced false
  blockers. Both are known schema behaviors.
- The report now has removed paths, unclassified paths and weak bundle pairs sections, plus tasks
  for them. `--accept` refuses a target that is not a descendant of the lock or has no changelog
  version, `--fetch` also fetches tags, report names use versions, and the playbook has a lock
  handling section that says proof comes before `--accept`.

Commands and results:

- `node tools/upstream/sync.mjs --fetch`: `Up to date at f74986c5b7`.
- `node tools/upstream/sync.mjs --from 673db92 --to f74986c`: 19 commits, 438 files,
  5 drills (0 problems), 3 maps and 8 bundle changes. The new removed path section rendered,
  the unclassified and weak pair sections stayed empty, and the temporary report was deleted
  after the read so `docs/sync` keeps only the real 1.4.0 to 1.4.3 example.
- `node tools/upstream/sync.mjs --accept --to 6892af2`: exit 1, `not a descendant of the lock`;
  `upstream.lock.json` unchanged.
- `node tools/parity/check.mjs`: 61 rows (36 done, 16 in-progress, 5 todo, 3 provisional,
  1 deferred), 24 open, ledger structurally valid.
- `node tools/upstream/inventory.mjs`: regenerated after the rule changes; only area and bucket
  summaries moved.
- `powershell -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1`: 24 of 24 tests passed
  (552.27 s), the inventory was stable, the parity ledger was structurally valid and
  `AimVal checks passed`. The first run after the rule change stopped at the inventory comparison
  because the regenerated inventory was not committed; the committed rerun passed.
- `node tools/check-slop.mjs` and `node tools/check-gotchas.mjs` on every edited file: clean.

Reviewer checks:

- Run `node tools/parity/check.mjs --complete`. It must stay red until every open row is done,
  removed-upstream or explicitly deferred by Ryan.
- Review the 24 open rows and the corrected `video-settings`, `collection`, `tracers`, `scopes`,
  `sounds` and `viewmodel` notes. Do not tick a row only because code exists.
- Review `tools/upstream/rules.mjs` and the regenerated inventory side by side; the area moves are
  the only inventory change.
- Review `tools/upstream/sync.mjs` lock handling and the no-op path, then run `--accept` against a
  deliberately older commit to confirm it refuses.
- The M10 gate is still open: Ryan plays a week of his normal routine in AimVal without opening
  openVaim, with the build, sessions and any failure recorded under `build/validation/m10/`.

## M9 defect closeout on 2026-12-03

A second plain launch, with no invite and no notes request, now forwards an empty
request file to the open window instead of returning false and falling through to
`run_window`. The receiving window raises itself and changes no state, so the second process
opens no second window and runs no `apply_release`. A join that arrives during the update
check is remembered and started after the worker releases the window, including when the
update check failed. `apps/tests/installer_tests.cpp` covers the plain-launch handoff.

A failed import now removes any settings file that did not exist before it, including when the
pre-import backup holds other categories and no settings files. `restore_player_bundle`
returns early in that case, so the old cleanup in the no-backup branch never ran. The new
regression test sets up no `settings.json`, a `creator/a.json`, and a directory at
`settings.ui.json`.

A skipped backup member is now listed by `aimval_data_tool backups` and written to the client
startup log, not only to `backup.json`.

The M9.3 retest and the plain-launch behavior are recorded in `docs/research/07-m9-workshop.md`
and the parity notes. Checks: `tools\check.ps1` 23/23, workshop node tests 14/14, the new
targeted doctest cases pass, check-slop and check-gotchas clean.

## Duel lobbies and HUD on 2026-12-03

Host duels opens a two-seat lobby with an editable display name, copyable match code
and ready controls. Servers lists open lobbies with player counts. The lobby service
allocates the game room once both players are ready. The online renderer uses the
same agent packs as Drills, with hitbox geometry as the missing-pack fallback.
The result phase now lasts one second, then the map's ready time runs on the loaded
scene. The round strip clears the timer and score plates, and the bottom HUD has no
ability backing overlay.

The client and service changes are local. A live test needs the updated Node lobby
and the game server's updated `data/rulesets/duels.json`. A development client can
target a loopback lobby through `AIMVAL_LOBBY_URL`.

## M9 review fixes on 2026-12-03

Closed the independent review findings without marking M9.3 or M9.4 done. M9.4 resolves the
running version from `av::executable_folder()`, skips `start()` for a notes-only launch, and
forwards join and notes requests in write-time order. M9.1 import restores backup folders,
compares duplicate paths without case, preserves a file after a double move failure, backs up
the other members around a corrupt live database, sanitizes reasons, and leaves no empty
staging folder. M9.2 previews sensitivity and DPI conflicts, warns when openVaim is running,
reports `shell-settings.json`, and restores pre-import settings after a failed UI write. M9.3
records the `error code: 1027` quota body, adds a moderator pending list and ban/unban,
assigns share codes server-side with collision retry, matches `mapId` to the scene map and
times out Discord calls. Open for Ryan: the conflict policy, the first-run import trigger and
the upstream retest after 00:00 UTC. Checks: `tools\check.ps1` 23/23; workshop node tests
14/14; check-slop and check-gotchas clean.

## Prelude VFX DXBC parity pass and muzzle flash alignment on 2026-12-03

- Backup branch pinned at `ac2247f` (`backup/prelude-vfx-20261203`), and worktree changes kept on
  `t3/prelude-vfx-pass4` (while `main` has dirty changes from another session).
- Audited all Prelude idle/fire FXCs, meshes (`_UE_COLOR_0`, `TEXCOORD_1`), and SM5 DXBC shaders
  (`UniformPreshaders` + `fxc`), closing the shader/packer gaps in `engine/render/vfx/` and
  `tools/skins/lib/`: `polar` (`4 * dist` + `SampleGrad`), `distort.srgb`, `fresnelSchlick`,
  `radial` (`1 - dist / R` from `0x16` `Rcp` + `VertexColor.a`), `uv1` mesh packing + `turbine`,
  `IridescenceVFX` `exponent`/`saturation`/`saturationMultiplier`, and `lut-v3-mflash`.
- Updated `data/skins/prelude-chaos-vandal.vfx.json` across all 12 effects / 4 chromas and aligned
  the Prelude muzzle flash (`rotate: 0.5` UV orientation, `rotation: [0, -4, 0]`, `location: [2, 0, -0.8]`,
  `extent: [8, 26]`, `pivot: 0.45`, `lifetime: 0.14`) plus bore-centered `muzzle-light` and `muzzle-arc`
  against `Prelude_to_Chaos_Finisher_EP_5_Showcase.mp4` frames 1-15.
- Repacked all 4 viewmodels (`import-demonstone-vandal.cjs` + `aimval_import --viewmodel`) into
  `assets-local` and `content`. Fast VFX unit/D3D11 tests passed (`aimval_tests --test-case="*vfx*,*Prelude*"`);
  full `tools/check.ps1` and live `--shot` visual captures were left for Ryan.

## Valorant lighting and wall texture quality on 2026-12-03

`PlayerSettings::valorant_lighting` (default `false`) adds a toggleable **Valorant lighting**
setting under Settings > Video (RmlUi `vid-valorant-lighting`, ImGui checkbox, CLI
`--valorant-lighting`), serialized as `"valorant_lighting"` in `settings.json`. When OFF,
`StaticMap` and `map_shader.inc` preserve the legacy openVaim rendering unchanged. When ON,
`StaticMap` generates thread-safe CPU mip chains for single-mip `rgba8` material textures
(keeping lightmaps single-mip), upgrades material samplers to 16x anisotropy with `-0.5` LOD
bias, and `map_shader.inc` enables normal-mapped `baked_diffuse`, micro-clarity and subtle
luminance-gradient normals on opaque walls without authored normal maps, safe GGX direct
specular (ignoring omitted glTF `metallicFactor` when no MR texture is present),
lightmap-modulated SkyLight IBL with `EnvBRDFApprox`, and highlight-desaturated ACES.
Built `dev` (`aimval` and `aimval_tests`) and verified `map_shader.inc` with `fxc`; runtime
visual testing and captures left for Ryan.

## M9 services and migration on 2026-12-03

M9.1 is done. `game/services/player_data.{hpp,cpp}` owns one inventory of `settings.json`,
`settings.ui.json`, `settings.import-backup.json`, `drills.sqlite3`, `creator/**/*.json` and
`duels/*.json`. `create_player_backup` snapshots into
`%APPDATA%/AimVal/backups/<reason>-<UTC>/` with a manifest written last, uses the SQLite
backup API for history, and prunes only launch backups to the newest 10. Manual, pre-restore
and pre-import copies are never pruned. The client calls the launch backup from `main.cpp`
before settings and history open; a failure logs a warning and startup continues.
`export_player_bundle` writes a versioned directory bundle (`manifest.json` plus the files,
SHA-256 and byte sizes), `validate_player_bundle` rejects unsafe paths, duplicates, unknown
versions, bad hashes, invalid JSON and a corrupt SQLite database, and `restore_player_bundle`
takes a pre-restore backup, moves each live file aside, and reverses every completed move on
failure. Import now also accepts a timestamped `aimval-backup` folder, so a pre-restore backup
can be restored with the same command. Duplicate paths compare without case (NTFS), backup
reasons and stamps stay one safe path segment, and a double move failure keeps the moved-aside
file under `restore-staging` instead of deleting the stage. A corrupt live `drills.sqlite3` is
listed in the backup manifest and skipped, so a launch backup still contains settings; the
empty `restore-staging` folder is removed after a rollback. The launcher access key, install
files and generated Creator PNGs are never included.
`apps/data_tool` exposes backup, backups, export, import, migrate-preview and migrate-apply
without a window. There is no in-game data panel yet.

M9.2 is done for the data openVaim stores. `game/services/migration.{hpp,cpp}` reads the
Chromium Local Storage LevelDB directory read-only: `.log` WriteBatches, `.ldb` tables with
snappy blocks, newest sequence wins, deletes are honored, keys are split on the Chromium
origin separator and values decode from UTF-16LE or Latin-1. It maps `al-sensitivity-v1`,
`es-mouse-dpi`, `aim-ui-lang`, `aim-agent` and the `es-*-skin` keys into `settings.json` and
`settings.ui.json`, takes a pre-import backup, and writes `migration.json` only after the
writes succeed. A rerun with the same source hash is a no-op unless `--force` is passed. On
this PC the preview found 41 keys and mapped 6: sensitivity 0.15, DPI 1600 and the vandal,
phantom, sheriff and melee skins. Crosshair (a code string), keybinds (different action ids)
and openVaim Workshop run history (Workshop ids AimVal does not store) are reported as
skipped. IndexedDB is detected and reported; openVaim source has no IndexedDB use and this
profile has no IndexedDB directory, so no mapping was invented. Detection is read-only and
the source file hash was compared before and after in the test.
The implementation deviates from `docs/research/06-m9-migration.md`: AimVal hand-decodes the
LevelDB files instead of using an upstream-side exporter, the trigger is the CLI only with no
first-run prompt, and `migration.json` stores one source hash. `--force` and a changed source
hash both repeat the whole merge and can replace newer AimVal values. `migrate-preview`
reports sensitivity and DPI conflicts with the current values and warns; the conflict policy
and the first-run trigger are still open for Ryan. The preview also warns when openVaim
appears to be running, reports `shell-settings.json` (vsync) as unsupported, and a failed
`settings.ui.json` write restores the pre-import settings instead of leaving a half import.

M9.3 has no remaining runtime blocker, but no permission either. On 2026-12-04 at 00:01:53 UTC,
plain GETs to `https://aimtrainer-workshop.aimtw-hub.workers.dev/v1/health` returned 200
`application/json` `{"ok":true,"mode":"auth-gated"}`, `/v1/workshop?page=1` returned 200
`application/json` (56778 bytes, `Cache-Control: public, max-age=30`) and
`/v1/scenes/917bd0f85b908064` returned 200 (4890 bytes). The legacy
`/prod-api/api/v1/public/val/aimlab/pw/items` path on the same host returned 404
`{"error":"Not found."}`. None had Retry-After or CORS headers. The `error code: 1027` quota
block from 22:16 UTC the day before is gone, so an anonymous read client is technically
viable, but the path is undocumented, has no terms and shares a quota that ran out the day
before. Ryan decides whether to use it; this record does not approve it. A research pass over
the upstream README and GitHub issues at f74986c found no documented or authorized third-party
client access, so do not add a scraper or mirror.
The AimVal half is built in `services/workshop`: SQLite storage, Discord PKCE authorize URL
and code exchange, opaque session tokens stored as SHA-256 hashes, pending publish with a
100 KB schema 2 document limit, a map allowlist that must match `doc.environment.map`, ten
uploads per account per day, a moderator token for approve, reject and hide, a moderator
pending list, ban and unban by public id, idempotent likes and top five plus own best
leaderboards. Share codes are assigned server-side and retry a collision, so a client cannot
squat an upstream code. Discord token and profile calls time out after 10 seconds. Scene
authors are shown by display name and a random public id, never the Discord id. Banned
accounts cannot publish, like or score, and the rate limit keys on the nginx client address.
Fourteen node tests pass. It is not deployed because no AimVal Workshop Discord application
exists, so there is no client id, secret or redirect URI. Deploy files and runbook are in
`services/workshop`. The C++ browse screen is not written.

M9.4 code is landed. The lobby (RmlUi and ImGui) has an Updates button that calls
`running_build_version(av::executable_folder())`, reads
`<install root>/versions/<slot>/version.json` with a `current.json` fallback for the same slot,
and opens `aimval://updates/<version>`. The launcher parses `aimval://join/<code>`,
`aimval://updates` and `aimval://updates/<version>` with a bounded version token, saves signed
notes per version under `<install root>/notes/<version>.json` at install time, and shows that
exact version's notes. A notes-only request skips `window.start()`, so it does not check for
updates, write install files, use the network or restart; a bare `aimval://updates` shows the
installed version's notes. A second protocol launch forwards both join and updates requests to
the open window through a named mutex, a registered window message and request files named
`.request-<write time>-<pid>-<n>.txt`, so requests apply in arrival order and a join invite
starts the game. A second plain launch with no invite or notes also forwards, and the open
window only raises itself, so it never opens a second window or repeats the update check. A
join that arrives during the update check starts after the worker finishes. The live
foreground handoff on the secondary monitor is not verified yet.

Review fixes on the same day: a failed SQLite snapshot no longer copies a database with a live
WAL; export still fails, while a launch backup records the corrupt member in `errors` and keeps
the rest. An incomplete restore rollback keeps its staging folder and names it in the error,
including when the old file cannot be moved back. Protocol launches write time-ordered unique
request files so concurrent or reordered requests cannot overwrite each other; each version
slot keeps a `version.json` so a running older build reports its own version after
`current.json` moves on; the launcher dispatch accepts any scheme case; the workshop service
rejects banned accounts on likes and scores, shows scene authors by a random public id, keys
its rate limit on the nginx client address, exposes a moderator pending list, bans and unbans
by public id, assigns share codes server-side and enforces `mapId` against the document. The
workshop tests grew to 14.

Commands and results:

- `powershell -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1 -Fast`: 13 of 13
  tests passed, `AimVal checks passed`.
- `powershell -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1` (full, after the M9
  verification fixes): 23 of 23 tests passed, `AimVal checks passed` (597 s).
- `node --test services/workshop/test/workshop.test.js`: 14 passed. The same test runs as
  ctest `aimval_workshop_service`.
- `aimval_data_tool migrate-preview` against this PC's `%APPDATA%\AimTrainer`: 41 keys, 6
  mapped, 0 IndexedDB databases, three unsupported warnings.
- `aimval_data_tool backup`, `export` and `import` on a scratch profile restored both files
  byte for byte and left a `launch-<UTC>` backup in the source profile. Import also restored a
  `pre-restore` backup folder through the backup.json path.
- Added tests: `apps/tests/player_data_tests.cpp` (backup inventory and hashes, launch
  retention with manual and pre-restore copies, export/import round trip, restore from a
  timestamped backup, case-insensitive duplicate rejection, zero-byte member rejection,
  corrupt live database per-file backup, double move failure preservation, reason and stamp
  traversal rejection, corrupt bundle rejection before mutation, restore rollback, SQLite
  snapshot while history is open, snappy, LevelDB log and table decode, migration preview,
  conflict and shell-settings warnings, UI write failure restore, removal of a half import
  whose pre-import backup has no settings category, process detection, one-time
  apply, Updates URI and running version from the executable folder).
  `apps/tests/installer_tests.cpp` checks the join and updates URI grammar, the forwarded
  launcher request encoding for join, notes, both and invalid payloads, and the plain-launch
  handoff to an open window.
- `tools/release/test-install.ps1` was not completed. The publisher refuses a dirty tree,
  and another agent was editing `PATCH_NOTES.md`, `engine/render/viewmodel/viewmodel.cpp` and
  a new viewmodel test script during both attempts. Its Release configure still ran the full
  23 of 23 tests green. Rerun the harness on a quiet merged tree.

Reviewer checks:

- Run the full `ctest --preset dev` (slow traces included) on the merged tree.
- Read `player_data.cpp` restore rollback and retention, then rerun the corrupt bundle and
  double move failure cases.
- Decide whether M9.1 needs an in-game panel; export and import are CLI only today.
- Decide the M9.3 upstream question after the 2026-12-04 00:01:53 UTC retest (200 JSON, 404 on
  the legacy path) and create the AimVal Workshop Discord application before deploying
  `services/workshop`.
- Decide the M9.2 conflict policy (keep AimVal, take openVaim, or prompt per field) and whether
  a first-run import prompt is wanted. Neither is chosen.
- Verify M9.4 live with `node tools\game-guard.mjs` first: install two Dev versions, click
  Updates from the lobby with the launcher open, closed and offline, and confirm the notes
  match the running build. The currently installed launcher rejects `aimval://updates` until
  the new launcher is published.

## In-game HUD and minimap on 2026-12-03

`apps/client/ingame_hud.hpp` and `ingame_hud.cpp` add the Valorant-style in-game HUD and
rotating circular minimap for both Drills and Online Duels, using the exported FModel HUD
textures (`tools/skins/extract-hud.ps1` -> `assets-local/ui/hud/`) and the packed
`<map>.minimap.png` / `<map>.minimap.json` transforms from `content/maps/<id>.pack`.

The layout is taken from the shipped UMG widgets at the 1920x1080 reference size instead of
hand-tuned offsets: `Widget_BottomHUD` (844 px content row, 206x56 side outlines, 432 px
ability strip), `HealthHUDElement_CharacterHUD` (36 pt health, 14 pt shield), the
`AmmoHUDElement_CharacterHUD` readouts (36 pt loaded, 16 pt reserve, 24 px fire-mode glyph), the
`GameInfoHUD_Content_v2` timer and score plates (124x45 timer, 88x38 score chevrons, 441 px
wing lines) and the `AresMinimap_V2` backing (280 px circle at 12,12). Ability elements use
45 px icons on a 108 px pitch with 96x20 charge bars and 10 pt key labels. Verified in a live
Release capture on Ascent (`build/validation/hud/hud-vandal-5.png`) and with
`ctest --preset dev -LE slow` (13/13 passed). Debug `aimval.exe` link was skipped because an
existing `--menu-flow` process held `build/dev/apps/client/aimval.exe` open.

## M8 agents and abilities on 2026-12-03

M8.1 to M8.3 are implemented for the simulation. `engine/sim/abilities.hpp` and
`abilities.cpp` add the shared state, normalized input, ordered event list and view; each
player owns `AbilityState` beside movement and weapon state. Values live under `abilities`
in `data/rulesets/upstream.json` with no compiled fallbacks, and the scene keys
`rules.agent` and `rules.abilities` select or disable a kit and now round trip through
`to_json`. `DrillOptions::agent` carries the Collection choice, and `DrillSession` passes it
and maps the ability1/2/3/ultimate and held jump edges.

- Jett (M8.1): Tailwind prime, 7.5 s primed window, 0.45 s dash with the 45 m/s curve times
  the 0.945 gain, acceleration, 0.85 braking start, 0.15 s stop and the 50 degree wall stop.
  Every push tick is forced movement, so ground acceleration and friction do not run and the
  held speed is 25.515 m/s. Updraft 11.5 m/s on the ground down to 7 m/s two metres up,
  0.1 to 0.35 s force and 0.6 s recovery. Glide force is applied inside the movement step
  after gravity against the pawn collision, the 0.36 m ray returns `max(0, hit - 0.01)` and
  air acceleration is skipped while gliding. Blade Storm keeps five knives because upstream
  forces the kit unlimited and restores all five after every throw. Cloudburst is outside
  M8.1.
- Neon (M8.2): High Gear on E with the 0.6 s equip delay, 1.35x on 6.75 m/s unarmed speed,
  0.2 s holster on toggle or fire, alt-fire slide after the 0.1 s buffer at 3 m/s minimum,
  fixed 12 m/s for 0.6 s with forced crouch, no jump and sprint end. Fast Lane and Relay Bolt
  do not exist in the pinned upstream kit and were not invented.
- Chamber (M8.3): Headhunter on ability2 and Tour de Force on ultimate, temporary over the
  held gun, same or other ability key or a weapon slot returns it, independent magazines
  across swaps. Any round with a non-melee gun enables Chamber, including static drills.
  Uses are unlimited as upstream ships them. No kill refill was added because the readable
  kit defines none.
- Kit gating matches upstream again: Jett and Neon need a movable non-melee round or their
  own `rules.jett` / `rules.neon` scene object, and Chamber needs a non-melee weapon. The
  previous `playerMovable || staticChamber` check enabled every kit in a movable melee drill.
- A fall respawn resets position, velocity, grounded false, stationaryTicks 0, the jump
  start and peak to the spawn height, and clears the land slow, matching upstream b5. The
  initial spawn still starts grounded, matching upstream v5. A respawn no longer puts away
  an ability weapon or clears Tailwind, Updraft and glide state. A weapon-key cancel keeps
  its end event for the next tick instead of losing it to the event clear.
- The glide floor ray runs only while glide is held, the player is airborne and vertical
  velocity is below zero, so the first tick after walking off a ledge stays unlimited. Its
  0.5 minimum normal now lives in `data/rulesets/upstream.json` as `floorRayMinNormal`.
- `AbilityRules::load` throws when the `abilities` object is missing instead of silently
  disabling every kit. The unused `ability_reset` was removed; a fall respawn does not reset
  ability state.

Tick order is ability weapon toggle, Updraft and glide flags, Neon, the Tailwind push,
movement and collision, ability post-movement timers and wall stops, weapon fire, damage and
kill recharge. Damage and ammo reuse the existing weapon rules, so Blade Storm and both
Chamber guns keep their extracted cadence, damage, ADS and penetration values.

Verified: `apps/tests/sim_abilities.cpp` covers the data timings, the missing-`abilities`
error, per-agent melee gating, Tailwind phases and forced movement flag, Updraft charge and
height curve, glide force handoff and floor gate, Neon equip/slide/holster, Chamber requests
and disabled state, and the fall respawn movement fields. `apps/tests/sim_scene_doc_tests.cpp`
checks the agent and abilities scene round trip. All eight `traces/ability-*.jsonl` fixtures
replay through `DrillRound` with exact ability state and event comparison, and ctest reports
22/22. The dash fixture holds 25.515 m/s and the Blade Storm fixture stays at five knives.

Self-recorded: the ability fixtures are drift traces generated with
`aimval_tests --ability-record`. Missing upstream capture: `tools/trace` still records only
movement, weapon and drill state, with no ability state or normalized ability inputs, so no
upstream golden ability trace exists. For that reason the M8 boxes in `docs/PLAN.md` stay
open and the jett, neon and chamber rows in `docs/parity/parity.json` are provisional.

Not wired yet: ability HUD, ability audio, the Blade Storm and Chamber viewmodel swap in the
client, and net snapshot or server authority for abilities in PvP. `ability_input_from_buttons`
lets the Duel bot emit ability edges, but `PlayerInput`, snapshot encoding and the server have
not been extended. Existing movement and drill traces still pass because a tick with no
ability input changes no velocity or weapon state.

## Muzzle flash patch on 2026-12-03

Branch `t3/fix-muzzle-flash-appearance-1`, baseline `c7e456d`. The importer previously discarded
the flash atlas RGB shading and retained only alpha, producing a filled silhouette. It now keeps
alpha in R and shading in G, and the shader uses the shading to blend the extracted low and peak
colors. The main sprite uses the extracted size after SizeScale (3.75 by 23.8 cm), a 0.4 pivot,
zero muzzle offset and a 0.1 second lifetime. The muzzle glow is smaller and less opaque.
All Prelude chromas share this path. The default Vandal has no descriptor in this renderer.
Builds, tests, captures and fast checks are intentionally skipped at Ryan's request. Regression
assertions were added but not run. Rebuild content and the client, then compare firing, ADS and
left handed firing in game. No claim of verified visual parity. Integration belongs to the lead.

## State on 2026-12-02

M0 adds portable Windows tools, CMake module targets, core utilities and the test runner.
M1 adds the Win32 client, buffered raw input, D3D11 flip-model presentation, native NVAPI
Reflex, two frame pipelines and a Debug performance overlay.

Done:

- Specs: SPEC, PLAN, INPUT_LATENCY, UPSTREAM_SYNC, CONTENT_FORMATS, NETCODE_DUELS, SKINS_VFX, DECISIONS. Ryan's questionnaire answers are in DECISIONS.md and already applied to the other docs.
- `tools/upstream/inventory.mjs`, `sync.mjs`, `rules.mjs`: ran against upstream 1.4.3; inventory written to `docs/parity/`; a real 1.4.0 to 1.4.3 sync report is kept as `docs/sync/example-1.4.0-to-1.4.3.md`. `sync.mjs` finds the upstream remote by URL and refuses a target older than the lock.
- `docs/parity/parity.json`: 56 feature rows mapped to milestones.
- `upstream.lock.json` pins `unkwsr/open-aim` `f74986c` (1.4.3).
- `tools/bootstrap.ps1` installs CMake 3.31.10, Ninja 1.13.1 and the pinned vcpkg in `.tools/`.
  `tools/devshell.ps1` loads MSVC and adds the tools to the current shell.
- The 11 static library targets follow SPEC.md. `av_core` implements logging, assertions,
  the monotonic clock, PCG32, JSON readers and file layers. M1 implements `av_platform`,
  `av_input`, `av_render` and `av_latency`.
- `aimval.exe` reads data beside the executable. `data/latency.json` sets the game-to-render
  lag, cap and mouse-look parameters. The current render scene is one fixed world point.
- CMake fetches NVIDIA NVAPI at `51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e`.
  The headers and `nvapi64.lib` use MIT. The installed driver supplies the runtime.
  Keep NVAPI loaded until the D3D11 device is released.
- Run `powershell -NoProfile -ExecutionPolicy Bypass -File tools\smoke-client.ps1` after
  the repository check. It runs both pipelines on the secondary monitor without activation,
  and saves JSON and PNG evidence under `build/validation/m1/`.
- Run `powershell -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1` from the repo root.
  It builds and runs `aimval_tests`, checks inventory stability when upstream is available,
  and scans simulation includes and repo text. `tools\check.ps1 -Fast` skips bootstrap and the
  tests labelled `slow` (map collision, movement and drill traces, network simulator), about
  340 s of serialized map loading.
- Parallel workers: each checkout is its own git worktree. Run `tools\worktree-setup.ps1` inside
  it first: it links `.tools`, `.upstream`, `assets-local` and `content` from the main checkout and
  configures the dev preset. Verify with `cmake --build --preset dev`, the test executables for the
  touched code, and `tools\check.ps1 -Fast` once before committing. A change to `engine/sim`,
  movement, collision, netcode or traces also runs `ctest --preset dev -L slow`. Run the full
  `tools\check.ps1` once on the merged tree, not once per worktree. One inspected client capture
  per fix; long matrices and release checks wait for the merged build.
- Server hosting scaffold (F1.0, see `docs/SERVER_HOSTING.md`): headless `aimval_server`
  (128 Hz tick loop, UDP status query, console `status`, `stop`, `help`), ARM64 Linux build in
  Docker on `noodleserver` (manylinux glibc 2.28 to match the Pelican yolk, static libstdc++),
  custom Pelican egg, `create-server.php` and `deploy.ps1`. The `linux-server` preset is
  verified through that build.
- Live since 2026-12-02: Pelican server 38 "AimVal", UUID
  `<server-uuid>`, node 5 (`noodleserver`, <server-ip>), UDP 7000,
  512 MB RAM, one core. The deployed build is `723529c` (2026-12-03). `node tools/server/status.mjs
  <server-ip>:7000` from Ryan's PC returns the status JSON, so UDP reaches it from outside.
  Update it with `tools\server\build-linux.ps1` then
  `tools\server\deploy.ps1 -ServerId 38 -Uuid <server-uuid> -Port 7000`.

- Content import (M2.1, M2.2): `aimval_import --all` builds 11 map packs and 68 viewmodel packs
  (about 5 GB) and `--verify` checks them against the sources. The client and server catalog include
  Abyss from `base/aim-maps`; the server validates it against the pinned upstream digests.
- Upstream traces (M3.1): 16 repeatable traces in `traces/`, recorder and movement map in
  `docs/TRACES.md`. Upstream simulates at a fixed 128 Hz.
- F1 PvP uses Online to host and join code rooms in the Windows client. The launcher forwards
  invite links. Rooms use 128 Hz movement, client prediction, delta snapshots and rewind against
  the rendered opponent. The client and server use AV4 authenticated UDP. The encrypted transport
  and a two-human playtest remain open. See `tools/server/rooms.md`.
- Lobby: systemd unit `aimval-lobby` on `minecraft-server` (`/opt/aimval`, port 7410), public at
  `https://bambooz.dev/aimval/lobby/`. Its secret is in `/etc/aimval/lobby.env` and in
  `lobby-secret.txt` in the Pelican server's folder. A Pelican reinstall rewrites
  `aimval-server.json`, so add `adminOnGamePort` and `lobbySecretFile` again afterwards.
- Distribution (MD): setup, launcher and `tools/release/publish.ps1`. The signing key is
  `%USERPROFILE%.secretsaimval-release-ed25519.key` (set `AIMVAL_SIGNING_KEY` to that path to
  publish) and the friends access key is `aimval-access-key.txt` beside it. Server files are in
  `/var/www/aimval`, nginx in `snippets/bambooz-aimval.conf` and `conf.d/aimval-map.conf`.
  Access keys must be at most 32 hex characters (nginx map bucket size).

- Renderer (M2, gate passed 2026-12-03): Ascent SSIM against upstream at 10 poses mean 0.985, min
  0.972 (`tools/render/compare-shots.mjs`, upstream references from `tools/trace/shots`). Offscreen
  `--bench` at 2560x1440, Reflex off: 1386 (Abyss) to 2746 (Ascent) FPS. The D3D debug layer is not
  installed (Windows optional feature Graphics Tools), so `--d3d-debug` is unverified.
- Coplanar wall fix (2026-12-03): the pack carries legacy and current copies of some meshes at
  the same bounds with different lightmaps and vertex tints, which z-fought into a dotted lattice
  on flat walls. `--shot ascent 0 --eye -60 5.0 -49 --yaw 72 --pitch 12` reproduces it, and the
  pattern survived `--no-shadows` but vanished with a 2.0 near plane, so it was main pass depth.
  `map_data.cpp` now drops a legacy `__c` copy when a current copy of the same material occupies
  the same bounds. Ascent SSIM mean 0.9851 to 0.9874, min 0.9721 to 0.9738.
- Movement (M3, gate passed): all seven `traces/ascent-*.jsonl` replay with error at most 4e-11 m.
  `MovementRules::step` is the per-player tick for the netcode. Collision loads from the upstream clone
  in 1.6 to 3.1 s per map. sin and cos come from each platform's libm, so the server must stay
  authoritative rather than assume bit-equal client results.
- Weapons data (M4.1): `data/rulesets/upstream-weapons.json` from `tools/upstream/weapons/extract.mjs`,
  checked against the shot traces. Drills (M5.1): `scene_doc.hpp` loads all 104 drills.
- F2 has 143 draft setups in `data/duels/*.draft.json`, checked by
  `tools/duels/validate-setups.mjs`. Creator > Duel setups edits and duplicates spawn areas,
  runs one setup against the rank bot locally and saves Ryan's approvals to
  `%APPDATA%/AimVal/duels/<map>.json`.

- First playable (M4 to M6a, 2026-12-03): Play in the quick menus runs DrillRound with agents,
  viewmodel, crosshair and audio. Dev build `0.1.0-dev.dd5179a08695` predates agents and audio.
- F2 Duels includes human and solo rooms, seeded spawn swaps, live room loadout tiers, weapon controls,
  score, damage, time and reaction HUD, ranked bots and server results history. The matching lobby
  and server are deployed. The Windows changes are in the local Dev build. Live rooms need
  approved `data/duels/<map>.json`; Pelican's `deploy.ps1` copies the binary only. KAY/O emissive
  customization and the bot spectator debug view remain open.
- F1/F2 validation on 2026-12-03 passed all 19 `tools/check.ps1` tests. The Windows
  `smoke-duel.mjs --client-only` run joined PvP and solo Ghost rooms and ran a Creator preview.
  The headless Duel smoke finished a scored two-peer match and a scored solo match.
  The PvP smoke matched both scripted movement endpoints and shared one Ascent collision load.
  The draft validator checked all 143 setups. The Abyss Creator preview reached a fight.
  The production Abyss PvP join received 758 snapshots with valid marker order. The screenshots
  and the live join report are under `build/validation/f1-f2/`. Production rejected an Abyss
  Duel room because the map has no approved setup file.
- Skins: `docs/SKINS_ADDING.md`, first local skin Prelude to Chaos Vandal in `assets-local` (pass 2 and pass 3 merged 2026-12-03: Blender node-graph shader port, red dot on rail, rear hologram godray cone edge faded cleanly across all 4 chromas, DemonStone holographic ADS sight ring, 4 chroma Collection thumbnails, AgX + EEVEE bloom, runtime fire/kill sound wiring, idle orb/turbine motion preserved during equip/reload/fire, Ascent SSIM unchanged at 0.9851). 2026-12-03 follow-up: the godray flame layer turns a quarter turn so its cells run up the cone as rays instead of stacked rings, and `FileLayers` falls back to `<repo>/assets-local` when `AIMVAL_ASSETS` is unset, so a directly started client still shows the Prelude Collection art.
- Godrays (2026-12-03): the Prelude rear godray is an exact port of Riot's `DStone_IdleRune_Godrays_MAT` chain on all four chromas: UVRotate90 then non centered `(0.15, 1)` scale and `(-0.25, 0.1)` scroll into the sRGB `Z_FireShapeTile_TFX`, `pow(max(0, v * GradientMult), GradientPower)`, opacity `fire * gradient * StartAlpha * VertexColor.a`, LUT desaturation on v2/v3 and single sided rendering. The custom `grazingFade` and `rimFade` are removed; `addGlb`/`packStatic` now carry `_UE_COLOR_0` alpha and the mesh table marks it. Sheet: `build/validation/godray/round3/sheet.png`.
- Skin action audio (2026-12-03): registry skins may declare optional `audio.actions` (equip clips and reload rows with clip variants and millisecond offsets). Prelude to Chaos now draws and reloads with its DemonStone layers, with reload offsets measured from the reload animation; `DrillAudio::reset_equip` lets a weapon swap replay the draw cue.- Playtest fixes (2026-12-03): Collection equipped weapon skin/chroma wired into `DrillSession` (resolving `content/` and `AIMVAL_ASSETS/content/`), bullet tracers and surface-aligned persistent wall impact decals rendered in `drill_draw.cpp`, Pro Crosshair presets (TenZ, Demon1, Aspas, Yay, Classic) in RmlUi Settings, and multi-size AimVal `.ico` embedded in `aimval.exe`, `AimValLauncher.exe`, and `AimValSetup.exe`.
- Drill bot models (2026-12-03): `aimval_import --agents` writes `rig.pack`, `default.pack` and the agent packs to `content/agents`; the agent renderer finds them through `pack_root` and the `FileLayers` asset layer, and logs the expected path when they are absent. The enemy rim keeps upstream's ramp and defaults to the game's red `#ff1b00`, with upstream's colorblind yellow `#ffec03` selectable under Settings > Video > Enemy highlight color. Sphere actors stay primitives.
- Weapon switch (2026-12-03): `1`, `2` and `3` now draw primary, Classic and melee in a drill. `DrillSession` keeps the loadout (primary from the drill weapon, Classic secondary, melee overlay), reads edge-triggered `equipPrimary`/`equipSecondary`/`equipMelee` from `player.binds`, and swaps at the tick boundary with per-slot magazines. `data/rulesets/player-loadout.json` holds the slot rules and ready times; `upstream-weapons.json` `viewmodelEquip.readySeconds` gates fire and reload (melee 0.6 s). The viewmodel pack follows the Collection skin of the active slot with the draw clip starting at the switch, and `DrillAudio` sends one equip cue per switch. `--switch-test` with `tools/weapon-switch-capture.ps1` captures Classic, knife and Vandal on the secondary monitor.
- Hit feedback (2026-12-03): the red crosshair hit marker is gone; body and head hits keep upstream's separate sound pools, headshots play upstream's `aim-impact/headshots` 18-frame 0.18 s camera-facing sprite at the head hit point, and a bottom center kill banner (Settings > Video, default on, timings in `data/render/hit-fx.json`) uses the default or skin-family icon with a headshot skull. Icon textures come from `tools/skins/extract-killbanners.ps1` into the ignored `assets-local/ui/killbanner/<family>/`.
- Kill banner materials (2026-12-03): the banner composites FrameBG, RingBG, the family emblem and kill pips in UMG order. Frame and ring masks use the material's PrimaryColor (#47FFBF default, #FF1BFF DemonStone); the emblem and pips keep their baked texture colors, matching `AnimatedUMG_Mat` (dissolve only). The headshot badge uses the mature skull from `Kill_Counter_Icons/Icon_HUD_one_kill` instead of the crossed-out `Base_headshot`, and `data/ui/killbanner.json` holds the UMG IntroAnimation and HeadshotFlicker keys (global fade, 30 px settle, ring fade and scale, emblem squash, badge bounce, reticle shrink and the 0.05 s white/red flicker).
- Viewmodel motion and muzzle (2026-12-03): skin muzzle effects bind to the animated `Muzzle` bone (`MuzzlePoint` fallback) so the Prelude flash sits on the barrel tip and follows fire recoil, ADS and left handed mode, and axis locked sprites keep their axis in the camera plane so the flash aligns down the barrel. The procedural 1P motion (lean, lower, recoil, melee airborne, landing shake) and the graph's idle, walk, run, crouch, jump and land additive layers carry the locomotion; this branch's second authored locomotion track set was not applied because it would double apply the same clip weights. Upstream has no first person muzzle flash, so the stock Vandal still has none. Captures: `--state walk|run|jump`, measurement: `AIMVAL_VFX_DIAG=<path>`.
- RmlUi player screens (M6b.1 to M6b.5, 2026-12-03): D3D11 RmlUi backend with upstream `theme-esports.css` tokens (`data/ui/theme.rcss`), Lobby, Loading, Pause, Results, Settings (Sens tools, live crosshair preview, VALORANT import with preview/backup/undo), Collection (skins, melee, agents), in-round `N` Agent Picker, and EN/KO/JA/ZH translations with CJK font fallback. ImGui fallback remains selectable in Settings > Video (`--imgui-ui` / `AIMVAL_RML_UI=0`).
- Flash drills (M5.6, 2026-12-03): cross flash stops throw the Phoenix curveball (0.6 s pop) and the blind matches upstream (`drill_flash.cpp`): 1.1 s max scaled by the 50/65 yaw and 34/54 pitch curves, a 0.0675 floor, the 120 degree turn-away check and wall/smoke occlusion. The client draws the curveball, its burst and the whiteout with a hole toward the pop (`drill_draw.cpp`, `frame_loop.cpp`); `tools/ui/capture-flash.ps1` captures it through `--play-test`. Results carry `flashesFaced`, `flashesBlinded` and `flashBlindSeconds`. The two shipped flash drills complete in the headless run.
- Creator (M7, 2026-12-03): `engine/sim/src/studio_*.cpp` ports app/studio/drill.js and arena.js at `f74986c`
  (constructors, normalize, item names, compile, Dot cards, zones, trades, triggers, waves, copycat tracks,
  export/import). `aimval_tests --test-case="*Creator*"` compares 24 compiled range fixtures with docs generated
  by upstream `drill.js`: zones, random spots, start trades, trades with spots and wave trades are included, plus a
  peeker with a Phoenix flash and one with a flash, a zone and a spot. The curveball reach uses upstream's speed keys
  on normalized flight time f / 0.6, so the slowdown starts at 0.3 s and reaches x0.7 at the 0.6 s pop; the no-zone
  star lands at x -0.24, z 6.38. Zones are
  covered for a zone plus extra spots (with and without turn, far from the wall) and for a dot on a wall. The
  comparison is exact, random picks included, because `tools/studio/verify-upstream.mjs` pins Math.random to the
  same mt19937_64 stream AimVal uses. ctest runs it as `aimval_studio_upstream` against `aimval_drills
  --studio-compile`. `--studio-export`, `--studio-draft` and `--studio-import` are the tool entry points.
  Trades compile as an `afterKill` gate with `spawnDelay` and a top-level `afterKillFirst` (true or a window);
  trades with spots and trades in waves use the dispatcher form, which the runtime reads.
  Import accepts shipped `{item, scene}` scenarios and upstream's `{item, drill}` Creator drafts. It keeps one
  bot per per-bot dispatcher (spots merged back) and keeps independent spawners. All 104 shipped scenarios
  import without errors, and the checked counts match: the four Pearl peekers keep 4 dispatchers and 41 routes,
  and a 19-spawner pre-aim drill keeps 19 spawners plus its 3-route dispatcher. Wave dispatchers are rejected
  with an error instead of being merged.
  Import and export are stable from the first import: ctest `aimval_studio_roundtrip`
  (`tools/studio/roundtrip.mjs`) imports every shipped creator scenario, then exports and re-imports it four times,
  and compares the first import with every re-import, not only the later passes. It requires the same spawners,
  dispatchers, routes and actors as the shipped scene and every Creator field unchanged (generated item ids and the
  fields pointing at them are new on each import by design). A regression there fails the check, and it caught the
  first export moving data: peekers that do not respawn picked up route points and a back flag, a 49 point peek route
  shrank to 4, copycat tracks rose 0.3 m, a note grew when the generated summary differed from the shipped text, and
  an industrial block colour fell back from #48606d to #202024. Peek spots keep their spot instead of the end of the
  A-D strafe, speedScale keeps the Creator default as null, note/shareCode no longer grow or rehash, and a peeker's
  random strafe-or-hold stays random instead of doubling its spots; a Runner keeps the route on its extra spots.
  Zones sample hidden points at least 0.6 m apart (0.4 m on a wall, counting height) and follow the map floor
  when a floor lookup is passed, dropping points off the floor. The Creator screen and its export pass no floor
  lookup (null), the same as upstream's `tools/export-studio-drills.mjs`, so zone points on a map are not floor
  snapped until a caller passes a lookup.
  Wave drills now export too (actor names in wave dispatchers are "Holder 0" upstream, so the exporter matches
  them through the dispatcher id).
  RmlUi Creator screen (`game/screens/screen_creator.cpp`, `creator.rml`): packed minimap (a real PNG in
  `data/ui/creator/<map>.png`, regenerated when the map pack is newer or the file is not a PNG), start/item markers,
  cursor placement, bots, walls, every block shape, targets, smokes, routes and trigger lines, round settings,
  Runs library, save draft as `{item, drill}` in `%APPDATA%/AimVal/creator`, export and Play. `tools/ui/capture-menus.ps1
  -Only creator` writes `build/validation/m7/creator.png` (range and map variants kept as `creator-range.png`,
  `creator-map.png`). `drill_blocks` ports upstream `mt()`: openings default to half-size holes, rooms have six
  walls with the upstream thickness clamp, pillars are 16-sided cylinders, stairs default to 8 steps and arches
  use half of min(hole width, block width) as their rise.
  Play evidence: exporting the `range-holder` fixture and running `--play-test` completed a 60 s round with
  30 kills and score 32412 (`build/validation/m7/creator-play.json`).
  Gate state: compile is automated and exact against upstream's compiler, export is accepted by upstream's
  scenario checker, and import and export keep all 35 shipped scenarios identical from the first import. The M7 gate
  is still not passed. The missing gate piece is the human play pass in upstream openVaim (and its reverse),
  which needs a real mouse. Wave playback, in-game copycat take capture and the textured Detailed view are still
  M7.2/M7.3 work; the minimap is also still stretched to the stage. Repro steps for the play pass are under
  Next action.
- Online screen dropdowns and load hang (2026-12-03): RmlUi draws `selectbox` with no background unless the theme
  styles it, so the list showed through the fields below. `data/ui/theme.rcss` now styles `select.es-control selectbox`
  and its options (panel fill, red border, hover and checked rows). Map and drill loads used to run on the window
  thread, which stopped message dispatch: a probe pinging the window (WM_NULL, 200 ms timeout) saw it unresponsive
  for 6.5 s in Release and 58 s in Debug, and Windows logged an AppHangB1. `frame_loop.cpp` now runs the map,
  viewmodel, crosshair, drill session and draw setup in `load_off_window_thread` (a worker while the window thread
  pumps messages and drains input); audio stays on the window thread. Probe after the change: 0.26 s stall in Release
  (startup only), both pipelines exit 0. Open issue, not from this change (same result with synchronous loading): the
  Debug `--menu-flow --pipeline lowest` run exits with code -1 after a few seconds while Release passes.

Build order (Ryan): M0 to M5, then M6a quick menus together with MD (setup exe, launcher with Live and Dev channels; the first build Ryan plays is installed through it, plus the latency calibration), then PvP and Duels with the duel bot, then full parity (M6b to M10) and Valorant calibration, then skin VFX.
