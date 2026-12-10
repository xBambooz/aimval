# AimVal Agent Router

Custom C++20 / D3D11 Valorant aim trainer and duel client.

## Git

- GitHub `dev` is the Dev launcher channel and GitHub `main` is the Live launcher channel. Every agent works on `dev`. Never commit, merge or push to `main`; only Ryan's `publish-live.bat` (`tools/release/release-live.ps1`) moves `main`, and it raises the version by one.
- Before starting, run `git fetch origin` and fast-forward `dev` when the tree is clean, so you never work on or report a bug that `origin/dev` already fixed.
- Branch or worktree from the latest `origin/dev`. When the work is built and verified, merge it into `dev`, push `origin dev`, then delete the branch and worktree. Do this for every finished task without waiting to be asked. The sync task publishes `dev` to the Dev channel within about 10 minutes; docs-only pushes skip the build.
- Dev tools (the backtick panel, `apps/client/devtools/`) live only on the `devtools` branch of the private GitHub repo `xBambooz/aimval-devtools`, never on the public repo, `dev` or `main`. Local remote name: `devtools` (`git remote add devtools https://github.com/xBambooz/aimval-devtools.git`; the `gh` credential helper authenticates). Branch dev tools work from `devtools/devtools` (`git fetch devtools`), merge it back into `devtools` and `git push devtools HEAD:devtools`. Merging `dev` into `devtools` is fine; never merge `devtools` into `dev`, and never push `devtools` to `origin`. The Dev channel builds the private `devtools` with `dev` merged in at sync time (`sync-dev.ps1` reads the URL from the local `devtools` remote), and `publish-live.bat` refuses a `dev` that contains `apps/client/devtools`. Build and deploy the game server and lobby from the `devtools` branch (they carry the dev tools auth and commands); the server deploy ships a `git archive` of the local commit, so the VPS needs no GitHub access. Live clients never send those messages.
- If `dev` moved while you worked, merge `origin/dev` into your branch, rebuild and rerun your checks before merging back.

## Build, Test, and Run

```powershell
# Configure and build (Debug / Release)
cmake --preset dev
cmake --build --preset dev
cmake --build --preset release

# Fast check (skips bootstrap and slow map/net tests)
powershell -NoProfile -ExecutionPolicy Bypass -File tools/check.ps1 -Fast

# Focused unit tests
ctest --preset dev-fast
build/dev/apps/tests/aimval_tests.exe -tc="*vfx*,*registry*,*skin*,*Kuronami*,*Prelude ADS*"

# Build and launch client (sets AIMVAL_PACK_ROOT, AIMVAL_UPSTREAM, AIMVAL_ASSETS)
powershell -NoProfile -ExecutionPolicy Bypass -File tools/launch-aimval.ps1 -Preset release
```

## Working Efficiently

Cost is context size times turns, and most turns go to searching. A one-issue fix should land in well under 40 turns.

- Find code with `node tools/codemap.mjs <words>` (definitions as path:line, then tests) or `node tools/codemap.mjs --outline <file>` before grepping; with no words it prints the subsystem table. Read line ranges, never a whole file over 300 lines.
- Put independent searches and reads in one turn as parallel tool calls. Trust the facts and file:line pointers in your brief: read those lines instead of searching again. Make the first edit as soon as the cause is located.
- Build and test in the foreground with `tools/build.ps1 [-Preset release] [-Target <t>] [-Tests "<doctest filter>"]`: it loads the dev shell, logs to `build/logs` and prints only the result, the first errors and the test summary. No sleep or polling loops.
- Test what you touched with `-Tests "<your cases>"`, then one `tools/check.ps1 -Fast` before merging. The cases under Known test failures in `docs/HANDOFF.md` are not yours; do not investigate them.
- Workers never edit `docs/HANDOFF.md`. Report in the final message (about 30 lines: commits, checks, evidence paths, open items); the lead records it on `dev`, never on the devtools branch (dev tools notes go in `docs/DEVTOOLS.md`). `tools/git-hooks/pre-commit` enforces that and the 15 KB limit (enable once per clone: `git config core.hooksPath tools/git-hooks`).
- New worktree: `tools/worktree-setup.ps1` (sccache makes the first build about 1 minute). Finished worktree: `powershell -NoProfile -ExecutionPolicy Bypass -File tools/worktree-done.ps1 -Path <worktree>` checks the merge, stops its sccache server, unlinks the junctions and deletes the folder and branch.
- Dev and Live channel state (what each serves, unpublished commits, why the last sync stopped, dev into devtools conflicts): `node tools/release/dev-status.mjs [commit...]`.
- Before a multi-step procedure, look for a helper: `node tools/codemap.mjs --scripts [word]`. A procedure you do by hand twice (several commands or a throwaway script) becomes a `tools/` script with a purpose comment and a usage line, committed with the work.

## Context Routing (Read Only What Matches Your Task)

`docs/HANDOFF.md` holds current state and next actions. Never read `docs/HANDOFF_HISTORY.md` in full (100+ KB); search it with line ranges.

| Task Area | Read First |
|---|---|
| Skin importing, textures, materials | `docs/SKINS_ADDING.md`, `.agents/skills/valorant-ue-vfx/SKILL.md` |
| Finding a skin's codename, files or effect facts | `docs/ASSET_INDEX.md` (`tools/asset_index/`, MCP `valorant-assets`) |
| Skin VFX descriptors and shader math | `docs/SKINS_VFX.md`, `engine/render/vfx/descriptor.hpp` |
| Upstream drill, map, viewmodel formats | `docs/CONTENT_FORMATS.md` |
| Weapon stats, recoil, spread, ADS | `docs/WEAPONS.md` |
| Architecture and product decisions | `docs/DECISIONS.md` |
| Visual parity targets | `docs/VISUAL_PARITY_SPEC.md` (relevant section only) |

## Mandatory Valorant Asset Rule

Before importing or debugging any Valorant weapon, knife, skin, animation, or UE VFX, ALWAYS read `.agents/skills/valorant-ue-vfx/SKILL.md` and run `python tools/fmodel_inspect.py <path>` on FModel JSON exports instead of reading raw JSONs.

## Anti-Hallucination & Self-Improvement Rules

1. Never guess C++ struct fields, file paths, or shader uniforms: search or read the real header first and compile to verify.
2. Never commit Riot assets (`assets-local/`) or introduce em dashes (`U+2014`) or en dashes (`U+2013`) in `docs/`, `engine/`, `apps/`, `game/`, `tools/`, or `data/` (`tools/check.ps1` enforces both).
3. Whenever a non-obvious skin/VFX bug or UE node quirk is solved (e.g., ribbon arcs, spinning orbs, custom anim notifies), append a concise 2 to 3 line rule to `.agents/skills/valorant-ue-vfx/SKILL.md`.
