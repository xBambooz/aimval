# Handoff

## Rules for this file

- Leads only. Workers never edit this file; they put results in their final report and the lead writes one short entry.
- Under 15 KB, enforced by `tools/git-hooks/pre-commit`. When a round closes, move its finished sections to the top of `docs/HANDOFF_HISTORY.md`.
- Entries hold state, open items, commands and blockers. Keep evidence paths, drop narration.

## Current state 2026-12-10

- Dev 0.1.0-dev.8a18abca5f37 (dev ff782e3d plus devtools 8a18abca): A1, A2, A7, A8 live. Game server on devtools 8a18abca, AV19. Lobby `lobby.mjs` from 8a18abca (Node 24 body fix, backup `/home/ubuntu/backups/aimval/lobby.mjs.f3ee5c24`). Live 0.1.0 with GitHub release `v0.1.0`.
- Fix round 2026-12-10, specs in `build/specs/2026-12-10/` (git-ignored, main checkout). Done: A1 to A8 (A4 verified, no change), B1 to B4, C1, C2, C4 to C9, D1 to D3, sccache. HQ posted for every item. Open: A1b, C3 (waits on Ryan).
- A1b (Ryan: with the devtools wireframe on at A site, B site and mid still draw): branch `t3/a1b-pvs-culling` in `AimVal-wt/a1b-pvs`, not merged. Cause: 920 of 1083 map groups get no PVS bits because only 163 of 357 upstream merged batch names match (`al-cluster:` merges, `__vc` suffixes), and bitless groups always draw. Fix in progress: install the object bake `<map>.pvsobj.json.gz` beside the merged bake (zlib), object bits first. Dev baseline at Ascent A main: 991 drawn, 513 batches past 50 m. Union WIP 08df805b had 0 holes on Ascent and Lotus but drew more (671 far). Part 4 on Codex Sol low. The shared `content/maps` ascent, triad and jam packs are WIP bakes until A1b merges (the client rebuilds packs, Dev is unaffected).
- Dev sync failures today: dev into devtools conflicts (merged by hand, 5f54c60d), then Release ctest crashed in drill tests because sccache direct mode served a `drill_spawn.cpp` object from another worktree without the devtools Bot fields. Fixed by `SCCACHE_DIRECT=false` in the compiler launcher (dev ff782e3d).
- Game server deploy: `node tools/game-guard.mjs`, then from devtools `tools/server/build-linux.ps1` and `tools/server/deploy.ps1 -ServerId 38 -Uuid 07af3c9f-b166-4404-a096-63bf1776bf5b -WhenIdle`. The lead deploys server and lobby only after the client change is on Dev.
- `tools/check-public-repo.mjs` reports 235 findings that predate 2026-12-10 (tracked AGENTS.md, handoffs, specs). They do not block pushes; new work adds none.

## Known test failures

These fail in every worktree today. Do not investigate them inside another task.

- `map PVS never culls a visible batch at sampled positions` (`apps/tests/render_pvs_tests.cpp:112`) now skips maps without a pack (dev 85ca9174) and finds real culling holes on Ascent, Bonsai, Infinity and Haven. A1b owns it. It stops the Live publish gate (`tools/release/publish.ps1` and `test-install.ps1` run `aimval_tests`).
- Flaky under load: the DrillSession angle aids timing case.

## Open for Ryan

- Upload the Discord `logo` art asset (application 1580635420859826340, Rich Presence, Art Assets).
- C3 glitched visor sheet reference.
- Tung model source URL and license. `tung.pack` must not reach Live until then.
- Whether the Lotus A tree "rocks" means `Rock_6_CoverBlockB` (kept solid per VALORANT data).
- New launcher build for zstd blobs.
- M7 to M10 decisions under Next action.

## Queue

1. A1b (above). When it merges, rerun the PVS pixel test so the Live publish gate passes.
2. Known test failures and wait-idle ssh done (dev 85ca9174, 82935516); the Debug shadow segfault did not reproduce.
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
