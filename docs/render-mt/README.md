# Render MT contract v1 (Phase 00)

Integration branch: `proper-multithreaded-rendering`. Baseline inspected at
`499e5a4701badafd328c35d5468c4203f8889f2d` (merged competitive-low lighting #63).
No phase predecessor. Do not reset the integration branch or modify dev.
All candidate stages disabled until their implementation and validation.

## Actual baseline (line numbers at baseline SHA)

| Source | Existing behavior |
|---|---|
| apps/client/main.cpp:333–351 | --pipeline valorant selects threaded; lowest selects serial; explicit CLI overrides saved pipeline. Reflex CLI independent. |
| apps/client/client.hpp:20–26,169–195 | Options defaults threaded and Reflex on; apply_saved_video honors CLI override; live menu edits can change threaded/reflex. |
| apps/client/main.cpp:619–645; data/latency.json:2 | Settings.lag loaded/validated; configured lag = 1. Do not increase it. |
| apps/client/frame_loop.cpp:65–110 | Frame owns vectors and shared viewmodel, but shared object and skin views are not generally immutable worker inputs. |
| apps/client/render_thread.hpp:65–120,128–153,167–188,249–256 | One RenderWorker draws jobs from deque after started >= id + lag; wait_for_slot waits through id-lag-1; flush joins with window-message pumping. Existing queue is not a pool. |
| apps/client/frame_loop.cpp:449–452,935–949,1024–1029,2346–2395 | Threaded draw waits for DXGI; present and marker order preserved; game waits for slot before latency sleep, simulation marker, pump and input sample/drain. Serial path waits itself. |
| engine/render/src/module.cpp:157,301 | DXGI maximum frame latency 1; wait_for_frame uses existing renderer pacing. |
| engine/render/include/av/render/d3d11_renderer.hpp:52–53,83–88 | Immediate context and swapchain are renderer-owned COM pointers. |
| engine/render/include/av/render/static_map.hpp:20–55,76–78,138–154; apps/client/frame_loop.cpp:632–636 | MapCamera/MapVideo, existing baked PVS/frustum/near-eye statistics and map draw; competitive-low menus force PVS on. |
| engine/render/include/av/render/upload_context.hpp:7–9; apps/client/frame_loop.cpp:1320,1360,1711–1712,2052 | Asynchronous loading and map preload; current upload mutex arbitrates immediate-context commands with loading frames and resize. Exception to steady-state ownership, not a general worker API. |
| game/services/video_settings.hpp:87–119 | VideoSplitSettings and derived effects; do not bypass competitive-low settings. |
| CMakeLists.txt:55–57,270–303,338–339; CMakePresets.json:66–75; apps/tests/CMakeLists.txt:4,43,128 | C++20, D3D11/DXGI/d3dcompiler + av_sim, doctest target and CTest. Portable contract target has no additional dependencies. |

Existing game/frame rendering and loader pathways remain unchanged. Further
audit of mutable renderer caches and per-resource upload call sites belongs to
the relevant implementation phases. Existing loading synchronization is not proof
of worker-safe contexts.

## Ownership and lifetime

| Owner | Responsibility | Forbidden |
|---|---|---|
| Game/window thread | Input, simulation, UI, effective settings, publish owned snapshots; serial rendering or explicit loading ownership | Mutate published values or change input timing |
| Render/submission owner | Immediate context, swapchain, cache mutation, dynamic buffers, resource registry, merges, Present | Submit stale generations, share context with jobs |
| Persistent CPU jobs (phase 02) | Read only explicitly frozen data; disjoint job outputs, bounded scratch, cooperative cancellation | UI/gameplay access, COM context or renderer cache writes, shared buffer maps |
| Resource/device owner | Assign stable IDs, generation changes, device creation/uploads under existing handoff | Release resources while admitted work still references them |

Steady-state immediate-context owner is singular (game thread serial,
render thread threaded). Existing loading mutex provides an explicitly serialized
handoff; new CPU jobs must not use it. Deferred contexts, if implemented, are
exclusive to individual recording workers with separately owned resources,
never the immediate context. Driver capability alone is not proof of a win.

On resize/map or skin reload/device loss/shutdown: stop admission, request
cooperative cancellation, drain or join all work, invalidate generation before
publishing subsequent jobs, release or recreate resources on the owner. Never
join while holding a mutex needed by the job. The owner serializes invalidation
and final publish; generation checks are not a substitute for joining. Preserve
existing message-pumped RenderThread flush and driver-failure behavior.

## Shared APIs (freeze at merge)

Headers under engine/render/include/av/render/render_mt:
- contracts.hpp: FrameKey/Generation, value View (convert existing MapCamera),
  FrameInput<Settings> and PublishedInput (owning effective settings snapshot,
  not a pointer to PlayerSettings), DrawPacketKey, JobOutput, FrameCancellation,
  can_publish. Copy all input data or pin genuinely immutable generation-owned
  resources. Const shared pointers alone cannot freeze mutable internals.
  Stable resource IDs are assigned by owner, not pointer addresses. For transparent
  and other order-sensitive passes retain original serial ordinal; default key
  comparison is not a universal sorting policy. Merge by deterministic job index;
  packet indices/handles may not refer to recycled scratch. JobOutput is moved
  only after join and remains private to the producing job until then.
- config.hpp: Mode, Stage, Config, parse/serialize/resolve, Resolution. Explicit
  availability mask, default zero, entire request falls back to legacy if a
  requested stage is unavailable; serial pipeline always wins. Candidate mode
  alone with zero bits does not activate anything.
- telemetry.hpp: FrameMetrics and WorkSample schema version 1. Per-frame
  simulation/input/slot wait/queue wait/submission/Present and GPU time;
  pass/group CPU/worker wait/queue; allocation count/bytes, draws/material
  changes/visible/PVS/frustum counts; config, build SHA, hardware and driver.
  All durations ns; missing optional metrics serialize to "not_available",
  never zero; empty metadata strings must likewise be emitted as not_available.
  GPU validity is explicit; pending/disjoint/lost never produces usable time.
  Phase 01 owns collection and report serialization; no fake measurements.

CLI session request `--render-mt cpu_parallel:15` (bits visibility=1,
packets=2, animation=4, effects=8, deferred_recording=16).
`--render-mt deferred_experimental:31` is experimental only.
`--render-mt legacy:0` or omission is rollback. Unknown masks and syntax fail
at parse; no saved setting or new environment override. Existing --pipeline,
saved settings, Reflex, lag and unrelated environment overrides keep their
original precedence. Last repeated CLI request wins. Initial requested/effective
config and fallback are logged for explicit requests; offscreen benchmarks log
unsupported. No stage installed in Phase 00. Phase 09 must recompute on live
pipeline changes and record effective config in captures. No UI/default change.

## Proposed dependency / ownership matrix

Phase pack names from coordinator; each agent must honor its supplied assignment
if stricter. Independent work can proceed before wiring; coordinator merges
predecessors before dependent integration. Shared header edits require agreement.

| Phase | Owns | Needs for integration |
|---|---|---|
| 00 | contracts, opt-in parsing, docs, portable test bootstrap | none |
| 01 | profiling / baseline collection | 00 |
| 02 | persistent job system / bounded scratch | 00 |
| 03 | parallel visibility / culling | 00, 02 |
| 04 | cached draw packets / mesh prep | 00, 02, 03 |
| 05 | animation / skeletal prep | 00, 02 |
| 06 | effects / lighting prep | 00, 02 |
| 07 | D3D11 deferred recording | 02, 04 |
| 08 | coordinator / dependency graph | 02–07 |
| 09 | Reflex, frame pacing and settings | 01, 08 |
| 10 | regression gates | 01, 08, 09 for final gate |
| 11 | local Windows validation / final integration | 00–10 |

Coordinate independent test development ahead of dependencies, not duplicate
implementations. Use one PR per phase against integration base, no self-merge.
Each phase owns docs/render-mt/phase-NN.md, including exact base/source head,
PR, touched files, tests actually run, status, flags, rollback and unresolved
integration. A commit cannot contain its own SHA: record implementation commit
in note and exact final head in PR metadata. Prefer separate test fragments and
narrow build registration. Do not change shaders, assets, Prelude to Chaos,
gameplay, default graphics or input behavior.

## Portable validation

```sh
cmake -S apps/tests/render_mt -B build/render-mt-contracts
cmake --build build/render-mt-contracts --config Release
ctest --test-dir build/render-mt-contracts -C Release --output-on-failure
```

Existing full builds register the same target as a dependency of aimval_tests.
No private assets or Windows SDK needed for standalone test. Full Windows
build and runtime comparison are still required. Relevant principles:
Microsoft D3D11 multithreading, Epic threaded rendering, NVIDIA Reflex markers,
Riot VALORANT 1.01 and 6.04 patch notes describe public outcomes, not proprietary
implementation.
