# Phase 08 — dependency coordinator

Status: **partial / blocked live integration**. Draft PR [#83](https://github.com/xBambooz/aimval/pull/83).
Base: `499e5a4701badafd328c35d5468c4203f8889f2d`.
Implementation commit: `727609c77321eabe6cf8dcd125516976e44661bf`.
Final head is reported in PR metadata (a commit cannot include its own SHA).

## Implemented
- `engine/render/include/av/render/render_mt/frame_dependency.hpp`: fixed three-wave dependency scheduler (visibility/pose/effects -> tracers -> packets -> owner submission). Bounded five CPU nodes, no frame queue; disabled parallel nodes run on owner. Generic key accepts Phase 00 FrameKey without duplicating it.
- `apps/tests/render_mt_coordinator/{CMakeLists.txt,frame_dependency_tests.cpp}`: standalone C++20 synthetic tests for all 32 dispatch masks, owner identity, dependency joins, frame rejection, cancellation, stale generation simulation, failed prep, and snapshot lifetime.
- Per-frame result masks indicate serial attempts, dispatched nodes and joined completed nodes. These are not draw counts or timing measurements. Submission callback is a placeholder *integration boundary*, not a live call site; no installed stages claimed.

## Verified branch audit and integration gates
All PRs #75–#82 open at inspection; integration head unchanged. Reviewed Phase 00 contract, Phase 02 synchronous parallel_for (no nested jobs), PR file lists, and packet/pose/VFX/deferred PR descriptions. Adapt the existing pool with a bounded indexed node range, configure appropriate granularity, and do not call module parallel_for from worker callbacks. A fixed graph is used instead of arbitrary edges; no cycle insertion API.

Baseline frame_loop.cpp:65–115 owns vectors but has shared mutable viewmodel and agent skin views into remote_skins; freeze resolved values and prove pinning before dispatch. At 448–505 draw reads menus/settings, waits for latency, resizes, and can return for connecting UI: snapshot on appropriate owner and bypass experimental preparation on early-return paths. At 585–656 tracer resolution, drill render_blocks, map draw opaque callback, mutable ability effects, flash_blocked callback require explicit lifetime/concurrency review; retain existing map and drill pass ordering. At 920–953 preserve Present and marker ordering. At 2340–2405 preserve slot wait, latency sleep, simulation and input sampling order. Existing RenderThread flush pumps window messages and joins; keep it unchanged. Loading/upload ownership exception remains governed by existing mutex. Do not use it as a worker context API.

After predecessors are accepted, rebase/reconcile without importing other worker commits, create owning per-frame immutable snapshots, pin actual resource generation, adapt pool and stage flags, wire prepared outputs into existing map/actor/VFX/draw paths, preserve stateful 1P and effect RNG serial paths, verify muzzle/tracer ordering, and use deferred lists only for validated opaque/depth cases. Actual ordered pass graph, runtime stage telemetry, fallback reasons, lifecycle handling and real call-site reachability remain incomplete. Generation acceptance must serialize with owner submission; cancellation requires join before releasing resources. If preparation fails before GPU side effects discard outputs; never replay a partially submitted frame.

## Tests
Authored standalone tests; not executed at publication. Run:
```sh
cmake -S apps/tests/render_mt_coordinator -B build/render-mt-coordinator
cmake --build build/render-mt-coordinator --config Release
ctest --test-dir build/render-mt-coordinator -C Release --output-on-failure
```
GitHub connector does not execute builds. Windows/D3D11, actual pool adapter, native offline/online, menu/pause/loading/resize/device loss/reload/shutdown, visual/latency parity and performance remain unverified.

## Flags and rollback
No runtime flags or defaults changed. Phase 00 installed stage mask must remain zero until verified activation. No edits to frame_loop.cpp, render_thread.hpp, drill_draw.*, shaders, assets, or dev. Legacy unchanged. Do not accept Phase 08 as complete or unblock dependent native activation from this draft.
