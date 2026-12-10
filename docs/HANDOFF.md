# Handoff

## Rules for this file

- Leads only. Workers never edit this file; they put results in their final report and the lead writes one short entry.
- Under 15 KB, enforced by `tools/git-hooks/pre-commit`. When a round closes, move its finished sections to the top of `docs/HANDOFF_HISTORY.md`.
- Entries hold state, open items, commands and blockers. Keep evidence paths, drop narration.

## Current state 2026-12-10

- Dev 0.1.0-dev.6607cdd01bb3 (dev 7943032d plus devtools). Game server on devtools f3ee5c24, AV19 (A3, A5, A6, C2 live). Lobby serves `/aimval/lobby/online`. Live 0.1.0 with GitHub release `v0.1.0` (AimValSetup.exe only).
- Fix round 2026-12-10, specs in `build/specs/2026-12-10/` (git-ignored, main checkout). Done: A2 (source-size map textures, packs 1.9x, Ascent VRAM +231 MB, ships with the next Dev publish), A3 to A7 (A4 verified, no change), B1 to B4, C1, C2 and C8, C9 (devtools fceb2d40), C4 to C7, D1 to D3, sccache build cache. A1 done as written (dev 29705953: batches within 8 m of the eye always draw; the PVS column-copy bake hid the deck under the player). Ryan then clarified A1 meant the opposite: with the devtools wireframe on at A site, B site and mid still draw. That is A1b in the spec file (Ascent PVS hides only 64 of about 960 batches); next worker. A8 done (dev 92781169: hit shapes sample the 3P gait clips at the server tick on server and client, gaps to 0 cm, AV19 unchanged; captures `build/validation/hit-shapes-anim/`). C3 waits on Ryan. HQ posted for every item.
- Dev sync blocked since about 21:30 UTC: dev into devtools conflicts in `apps/client/frame_loop.cpp`, `engine/render/src/static_map.cpp`, `docs/HANDOFF.md` (`node tools/release/dev-status.mjs`). A1, A2, A7, A8 are not on Dev yet. Next lead: merge dev into devtools (take dev's HANDOFF.md), build, push devtools, confirm Dev moves, then game-guard, build-linux and deploy the game server from devtools for A8.
- Worker lesson candidates not yet in the brain: shared sccache served an object built against another worktree's older `drill_body.hpp` (depfile pointed at `build/github-dev/source`) and hung Release room creation, so rebuild with `SCCACHE_RECACHE=1` after a header layout change; Node 24 `request.iterator({destroyOnReturn:false})` in `services/lobby/lobby.mjs` never yields locally (loopback rooms hang; `for await` works; not committed, needs a lobby deploy). Per item detail is in HANDOFF_HISTORY.md under the 2026-12-10 sections.
- Game server deploy: `node tools/game-guard.mjs`, then from devtools `tools/server/deploy.ps1 -ServerId 38 -Uuid 07af3c9f-b166-4404-a096-63bf1776bf5b -WhenIdle` with Git `usr/bin` on PATH. The lead deploys server and lobby only after the client change is on Dev.
- `tools/check-public-repo.mjs` reports 235 findings that predate 2026-12-10 (tracked AGENTS.md, handoffs, specs). They do not block pushes; new work adds none.

## Known test failures

These fail in every worktree today. Do not investigate them inside another task.

- `all Duel weapons have 3P packs and missing weapon or skin falls back to stock` (`apps/tests/render_agent_tests.cpp:620`) depends on which `weapon-*.pack` files the shared `content/agents` holds. The built `weapon-melee.pack` breaks its fallback assertion.
- `map PVS never culls a visible batch at sampled positions` (`apps/tests/render_pvs_tests.cpp:113`) requires a pack for every map in `data/maps.json`, and `aimrush1.pack` is not baked. `apps/tests/creator_map_tests.cpp` already skips when that pack is missing.
- Debug only: `Agent shadow config loads and caster uploads follow the selected mode` segfaults in `GroundShadows::prepare`. Release passes.
- Flaky under load: the DrillSession angle aids timing case.
- The first two also stop the Live publish gate (`tools/release/publish.ps1` and `test-install.ps1` run `aimval_tests`).

## Open for Ryan

- Upload the Discord `logo` art asset (application 1580635420859826340, Rich Presence, Art Assets).
- C3 glitched visor sheet reference.
- Tung model source URL and license. `tung.pack` must not reach Live until then.
- Whether the Lotus A tree "rocks" means `Rock_6_CoverBlockB` (kept solid per VALORANT data).
- New launcher build for zstd blobs.
- M7 to M10 decisions under Next action.

## Queue

1. Known test failures (one worker, Codex Sol low or DeepSeek Flash high): make the 3P weapon case and the PVS case skip or narrow when shared content lacks a pack, the way `creator_map_tests.cpp` does, so `tools/check.ps1 -Fast` and the Live publish gate pass. Then the Debug shadow segfault.
2. `tools/server/wait-idle.mjs` spawns `ssh` by name and fails without Git `usr/bin` on PATH (deploy.ps1 falls back, wait-idle does not).
3. The `release-live.ps1` GitHub release create path is untested end to end (the update path ran on v0.1.0).
4. E1 smokes use a sphere stand in; the openVaim Omen and Clove VFX port is not done.
5. openVaim gaps from `build/specs/2026-12-09/F-openvaim-gap-research.md`: Reyna, Raze and Iso kits, Kill Contract and Counter Raze drill rules, rope climbing.

## Branches and channels 2026-12-09

- GitHub `dev` = Dev launcher channel, GitHub `main` = Live launcher channel. Agents push to `dev` only. Ryan runs `publish-live.bat` to raise the version by one and move `dev` to `main`.
- The `AimVal Dev sync` task (every minute) publishes `main` to Live (`build/github-live`) and `dev` to Dev (`build/github-dev`). Docs-only pushes skip the build. Live versions are plain (`0.1.0`) and never repeat.
- Live needs no access key or code (nginx gate removed for channels.json, the Live manifest, blobs and the lobby). The Dev manifest still needs the Dev access code. Setup no longer has an Access key field.
- Release ctest runs 4 jobs; the installer tests run alone (RUN_SERIAL).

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
