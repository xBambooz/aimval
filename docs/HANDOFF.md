# Handoff

## Spec E audio and third person WIP 2026-12-10

- Audio investigation and live bus capture instrumentation are in progress on `t3/spec-e`. Measurements and WAVs are in `build/validation/audio-quality` in the main checkout. A float decode of footstep 7187671 exceeds full scale before PCM16 export; four direct PCM16 decodes match the local WAVs byte for byte. No audio fix is verified yet.
- The shipped agent rig has only unarmed, Vandal, and Vandal ADS variants. Pistol and melee clips must be imported before weapon class selection can show the requested poses. No third person fix is implemented yet.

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
- Routing update (Ryan, 2026-12-10): Terra for C and E, Sonnet medium for A, B, D. C had already started on Sonnet and keeps running. E goes to Terra medium on Codex Jimmy (Ryan and Sysco at 100% weekly). B started on Sonnet. C failed twice (Sonnet hit its turn limit, then Terra on Jimmy quit with no frame loop change); WIP on `t3/render-stability-c` c724512f, notes in its `docs/SPEC_C_WIP.md`. Lead read the code: on devtools `frame_loop.cpp` (about line 3520) the 3P self model takes `local->position` (latest predicted tick) and `camera.yaw`, while the camera eye comes from `render_pose(interp).eye` (`online_session.cpp:1427`, `drill_session.cpp:1073`). The fix is to place the self model from the same `render_pose(interp)`; `AIMVAL_CAMERA_TRACE` (frame_loop.cpp:717) logs eye and the first agent, so it can show the tick sawtooth before and after. 2026-12-10 05:40: A done (17aefb42, nginx `.zst` blob rule applied on bambooz.dev, backup `/etc/nginx/aimval-backup/bambooz-aimval.conf.20261210-063711`, HQ posted). B, C, D workers all hit the Claude Ryan 5-hour limit at once; relaunched split across Claude Ryan (D) and Claude Bambooz (B, C). Dev sync is BLOCKED: merging dev into private devtools 3f4566f6 conflicts in frame_loop.cpp, Dev stays at 0.1.0-dev.de793c989f11 until the D worker pushes t3/d-tools (dev already merged) to private devtools. After Dev has AV18, the lead redeploys game server (D4 hit shapes, D5 model rule, C3 decor) and lobby together. Queue for free slots: E, then F (openVaim gap research, Sonnet, read-only, output `build/specs/2026-12-09/F-openvaim-gap-research.md`).

## Parity round lead 2026-12-09 (Opus lead, Claude Ryan Sonnet workers)

Ryan asked for six VALORANT parity subjects (openVaim first, then FModel 1:1), a killfeed matching the real game, and an in-client update notice. Research notes: `docs/PARITY_SPECS_2026-12-09.md`.

- Done on dev: killfeed (18eb6bde, checked against an in-game screenshot at build/validation/killfeed/valorant-reference.png), minimap from openVaim (3af17732), update notice (5f834c7a), Prelude inspect in Duels (0206bb06), ADS spray viewmodel placement (ddb29842, playfix ran clean in its fast check). Each has an HQ post. Surface footsteps and landings: clips follow the GLB material under the pawn (`CollisionWorld::step_surface`, no pack change, design in the Surface audio section of `docs/PARITY_SPECS_2026-12-09.md`). Real Lotus checks: doctest plus a scripted Release client walk, `build/validation/surface-audio/lotus-steps.log` shows Water then Concrete steps.
- Hit slow done (6bf126d6): VALORANT resets the slow on a repeat hit and never stacks, AimVal already matched; docs and a doctest only.
- Done after the usage limit reset: bullet impact sounds per surface (168772a3, Lotus client log 22 Water, 46 Concrete, 26 Wood) and victim camera headshot hit roll (c2fc575b, client only, captures build/validation/victim-camera). All six parity subjects are on dev with HQ posts.
- Dev publish fixed (28aaab6c, published by the 21:20 sync): parallel installer test runs mistook each other's stand-in processes for a running game; names now carry the test pid. publish.mjs ships `media/footsteps` and `media/impacts` (25.6 MB). The whole parity round is on Dev. Round closed.
- Known fast-check failures that predate this round: the 3P packs test and the map PVS test (missing weapon-bandit.pack and aimrush1.pack).
- Routing: implementers on Claude Ryan Sonnet (Ryan, 2026-12-09). Codex accounts were out of usage at 14:00.

## Branches and channels 2026-12-09

- GitHub `dev` = Dev launcher channel, GitHub `main` = Live launcher channel. Agents push to `dev` only. Ryan runs `publish-live.bat` to raise the version by one and move `dev` to `main`.
- The `AimVal Dev sync` task (every minute) publishes `main` to Live (`build/github-live`) and `dev` to Dev (`build/github-dev`). Docs-only pushes skip the build. Live versions are plain (`0.1.0`) and never repeat.
- Live needs no access key or code (nginx gate removed for channels.json, the Live manifest, blobs and the lobby). The Dev manifest still needs the Dev access code. Setup no longer has an Access key field.
- Release ctest runs 4 jobs; the installer tests run alone (RUN_SERIAL).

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

## Next action

Overnight run: follow [OVERNIGHT_2026-12-03.md](OVERNIGHT_2026-12-03.md), its run list and its audit gate. It orders [DUELS_POLISH.md](DUELS_POLISH.md) items D1 to D14 behind the contracts A1 to A4 and adds the main menu Duels panel (M1), Network RTT (M2) and VALORANT coexistence (V1). Publishing Dev and deploying the lobby service (D1) still need Ryan's go.

M10: Ryan decides the 24 open parity rows listed in the M10 section, then plays the one-week
routine gate. `node tools/parity/check.mjs --complete` is the M10.1 check. The M10.2 sync is
complete at `f74986c` (1.4.3, newest tag `v1.4.3`).

M9: Ryan decides the M9.3 upstream read client after the 2026-12-04 00:01:53 UTC retest (200
JSON for health, catalog and scene; 404 on the legacy path; no CORS header; no published
terms) and creates an AimVal Workshop Discord application before `services/workshop` is
deployed. M9.2 needs a decision on the sensitivity/DPI conflict policy and whether to add a
first-run import prompt. A live M9.4 check needs `node tools\game-guard.mjs`, a published
launcher with the new protocol parser, and two installed Dev versions so the Updates button
can be compared against the running version.

M8 follow-ups: capture upstream ability traces by extending `tools/trace` (ability state and
normalized ability inputs) and then replace the self-check fixtures; wire the Jett, Neon and
Chamber HUD, audio and ability viewmodels in the client; and extend PvP input, snapshot and
server authority before abilities are usable in Duels.

M7.2 and M7.3 still need the copied take recording in a recording round, the wave playback controller
in `DrillRound`, the textured Detailed view, and the manual upstream play pass for the M7 gate.
Online rooms and the Duel setup editor are ready in the local Dev build. Ryan reviews and approves
Duel drafts before they are copied to Pelican. M1 fullscreen independent flip and the Valorant
latency and feel calibration remain open for Ryan. See INPUT_LATENCY.md.

M7 gate play pass (manual, needs Ryan's real mouse and a window; run
`node tools\game-guard.mjs` first):

1. Build with `cmake --build --preset dev`, open Creator in `aimval.exe`, open one drill from
   `apps/tests/fixtures/studio/drills` with Import drill, and click Export. The file lands at
   `%APPDATA%\AimVal\creator\creator-range-<name>.json`.
2. Copy that file into `.upstream\open-aim\scenarios\`. `node scripts/build-scenarios.mjs --check`
   already accepts AimVal exports (2026-12-03: 4 scenarios OK, including a start trade and a wave trade),
   but that is only the schema check, not a play.
3. In `.upstream\open-aim\app` run `npm install` once, then `npm start` (prestart rebuilds the lobby
   scenarios). Play the copied drill in upstream openVaim and confirm bot spots, the start trade, the
   trade swings, respawns and score.
4. Reverse: take an upstream Creator saved draft (`{item, drill}`), use Creator > Import drill in
   AimVal, then Play. Confirm the same spots and trades.
5. Record the result here with date, screenshots under `build/validation/m7/`, and then tick M7.1 and M7.4.

Before building anything heavy or launching a window, run
`node tools\game-guard.mjs`.

## Upstream clone

`.upstream/open-aim` (git-ignored, about 1.4 GB) is already cloned on Ryan's PC, `origin` = `unkwsr/open-aim`, shallow history checked out at the lock commit. The tools use it by default and create it on a fresh machine.

## History

Dated records (movement, visual parity, D1 to D14, M8 to M10, services, state on 2026-12-02) are in [HANDOFF_HISTORY.md](HANDOFF_HISTORY.md).
