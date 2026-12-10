# Building AimVal

AimVal is C++20 and Direct3D 11 on Windows. Everything a developer needs is in this document. Players install the game with the setup exe and never see any of it.

## Requirements

- Windows 10 or 11, 64-bit.
- Visual Studio 2022 with the "Desktop development with C++" workload.
- Git. Node.js is needed for the release and upstream tools only.
- About 20 GB of free disk space for the build, the vcpkg packages and the imported content.

## Get the source

```powershell
git clone https://github.com/xBambooz/aimval.git
cd aimval
git checkout dev
powershell -NoProfile -ExecutionPolicy Bypass -File tools/bootstrap.ps1
```

`tools/bootstrap.ps1` downloads CMake, Ninja, sccache and vcpkg into `.tools`, which is ignored by Git. `tools/devshell.ps1` puts them on `PATH` for one shell and points sccache at a shared cache in `%LOCALAPPDATA%\aimval-sccache`, so a new worktree reuses compiled objects instead of rebuilding them. Run the build and test commands from a PowerShell window after dot-sourcing it.

## Build and test

```powershell
. .\tools\devshell.ps1
cmake --preset dev
cmake --build --preset dev
ctest --preset dev-fast
```

The `release` preset builds the same targets optimized. `tools/check.ps1` runs bootstrap, the Debug build, the full test suite and the upstream inventory check in one go; add `-Fast` to skip the slow cases (map terrain, traces, network).

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/check.ps1 -Fast
```

Known failures on a checkout without the full content: `all Duel weapons have 3P packs` and `map PVS never culls`. They need `weapon-bandit.pack` and `aimrush1.pack`, which the release pipeline builds.

## Content and upstream

AimVal keeps no Riot assets in the repository. Maps, agents, viewmodels and audio come from the pinned upstream commit in `upstream.lock.json` and from the player's own files:

- `.upstream/open-aim` holds the pinned [openVaim](https://github.com/unkwsr/open-aim) checkout. `tools/upstream` pulls and syncs it.
- `assets-local/` holds local inputs (extracted skins, HUD textures, generated packs) and is ignored by Git.
- `content/` holds the imported packs the client reads through `AIMVAL_PACK_ROOT`.

`tools/launch-aimval.ps1` builds a preset and launches the client with `AIMVAL_PACK_ROOT`, `AIMVAL_UPSTREAM` and `AIMVAL_ASSETS` set for the checkout. `aimval_import --all` builds the packs from upstream.

## Layout

| Path | Contents |
|---|---|
| `apps/client` | Client, menu screens, drill and online sessions |
| `apps/server` | Linux and Windows Duel server |
| `apps/import` | Content importer |
| `apps/setup`, `apps/launcher` | Installer and launcher |
| `engine/` | Platform, input, render, sim, net, audio |
| `game/` | Screens, HUD, weapons, player settings |
| `services/lobby` | Node lobby service for Duels |
| `data/` | Maps, weapons, rulesets, UI documents |
| `tools/` | Build, capture, release and content scripts |

## Documentation

| Doc | Content |
|---|---|
| [docs/SPEC.md](SPEC.md) | Decisions, architecture, content model, verification |
| [docs/PLAN.md](PLAN.md) | Milestones and tasks in build order |
| [docs/INPUT_LATENCY.md](INPUT_LATENCY.md) | Frame loop, raw input, Reflex, sensitivity |
| [docs/UPSTREAM_SYNC.md](UPSTREAM_SYNC.md) | Pulling new upstream releases |
| [docs/CONTENT_FORMATS.md](CONTENT_FORMATS.md) | Upstream file formats |
| [docs/NETCODE_DUELS.md](NETCODE_DUELS.md) | Duel server and Duels |
| [docs/SKINS_VFX.md](SKINS_VFX.md) | Skins and VFX |
| [docs/DISTRIBUTION.md](DISTRIBUTION.md) | Setup exe, launcher, Live and Dev channels |
| [docs/DECISIONS.md](DECISIONS.md) | Reasoning and open questions |
| [docs/parity/INVENTORY.md](parity/INVENTORY.md) | Generated list of everything upstream ships |

## Release

`tools/release/README.md` describes the Live and Dev publish flow, the local install test and the server layout. Agents push to `dev`; `publish-live.bat` moves `dev` to `main` and creates the GitHub release.
