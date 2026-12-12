# Building and testing AimVal

Use a full checkout of this repository. A source patch or a folder containing only changed files is insufficient. The CMake presets use Ninja, C++20 and a bootstrapped vcpkg installation. Set `VCPKG_ROOT` to the directory that contains `scripts/buildsystems/vcpkg.cmake`. CMake reads the dependencies from [vcpkg.json](vcpkg.json).

## Windows client

Use an x64 Visual Studio Developer PowerShell with MSVC, the Windows SDK, CMake 3.25 or later, Git, Ninja, Rust with Cargo and Node.js on PATH. Use a Node release that includes `node:sqlite`. The service suites have been exercised on Node 24.11.1. Start in the repository root.

```powershell
cmake --preset dev
cmake --build --preset dev
ctest --preset dev-fast
ctest --preset dev
```

The fast preset excludes tests labelled `slow`. The full preset adds map, network and simulation checks. The corresponding optimized configure, build and test preset is `release`. Use a dedicated test desktop for native runs. Some input, rendering and installer checks exercise Windows APIs and can affect mouse capture or foreground windows.

The source build and asset installation are separate steps. Some tests use locally installed packs. The [animation reference check](apps/tests/render_viewmodel_reference.mjs) looks for the pinned upstream checkout in `.upstream/open-aim` or `AIMVAL_UPSTREAM` and reports a skip when the graph is absent. See [upstream.lock.json](upstream.lock.json) for the pin. The reload tests include synthetic poses and an optional pack loop. Check that the intended files actually exist under the local pack root's `viewmodels` directory before treating a pass as skin coverage.

## Linux server

Use a C++20 compiler, CMake 3.25 or later, Ninja, Git, Cargo and vcpkg. The server-only preset omits the Windows client and rendering tests.

```sh
cmake --preset linux-server
cmake --build --preset linux-server-check
ctest --preset linux-server
```

Use `cmake --build --preset linux-server` when only the server executable is needed.

## Service tests on either platform

The JavaScript suites use temporary data, loopback listeners and test accounts. No live service credentials or native build are needed.

```sh
node --test --test-concurrency=1 services/lobby/test/lobby.test.js services/workshop/test/workshop.test.js
```

The [Workshop service contract](services/workshop/README.md) describes the public catalog and drill downloads. Both the HTTP test and native Creator test read [the same synthetic drill](apps/tests/fixtures/workshop-drill.json).

## Checking a migration

Work on disposable copies with both clients closed. Point `--profile` at a copy of the openVaim profile and `--root` at a separate copy of the AimVal profile. Omitting either option uses the corresponding default location.

```powershell
$tool = '.\build\dev\apps\data_tool\aimval_data_tool.exe'
& $tool migrate-preview --profile .\test-profiles\source --root .\test-profiles\destination
```

Inspect warnings, conflicts, `playlistsToAdd`, `playlistsSkipped` and the existing migration marker before using `migrate-apply` with the same paths. Existing playlist IDs win. A previously applied source can require `--force`, which also reapplies supported settings. Back up the destination first. Playlist imports copy references to drills. They do not fetch missing content.
