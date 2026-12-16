# Agent 11 — LOCAL WINDOWS INTEGRATION AND ACCEPTANCE

**Coordinator authorization:** proceed on the user's Windows PC immediately. The source-combination gate is complete; the compilation, runtime integration, hardware and default-activation gates are not. This is a development handoff, not a validated release.

## Pinned source and scope

- Repository: https://github.com/xBambooz/aimval
- Original target: proper-multithreaded-rendering, at 499e5a4701badafd328c35d5468c4203f8889f2d at handoff.
- Handoff branch: render-mt/11-pc-handoff
- Combined worker source checkpoint: 257461ed1126dcf26d112005b7025e72d49193e6
- Checkpoint tree: 0bb5ec0ed1d58d903eb6be4a881bc31cb8c40a54
- This document and preflight runner are subsequent coordinator commits; use the pinned final handoff HEAD provided by the coordinator, verify the source checkpoint is an ancestor, and start a fresh local worker branch render-mt/11-native-validation.
- Do not reset, clean, stash, overwrite or otherwise alter the user's existing checkout, uncommitted work, assets or unrelated branches. Use separate worktrees and build directories. Do not modify Prelude to Chaos, shaders, unrelated gameplay, competitive-low visuals, input/network timing, assets, dev or any saved defaults.
- Prior agent instruction was no PR merges. Accordingly all original PRs remain open; combined source is in a separate branch, not merged into the target. Do not merge PRs or update the integration target without explicit coordinator authorization. Prepare at most one reviewable Phase 11 PR against proper-multithreaded-rendering, including the combined changes; keep draft while any mandatory gate is blocked. Existing worker PRs are review/provenance records; do not independently reapply them on this combined snapshot.

The coordinator compared all eleven worker heads against the same base, found 72 distinct changed paths, no overlapping filenames, no deletions or renames, and assembled their exact file blobs in a tree derived from the original base. The combined commit preserves all worker heads as parents. The resulting compare contains exactly 72 added/modified files. This is not a semantic compatibility review or a native build. Full checkout was unavailable in the web sandbox (GitHub DNS failed).

| Phase | PR | Pinned worker HEAD |
|---|---|---|
| 00 | #75 | 78a1aa28adfe0fc754646eb3682e847aa929cfae |
| 01 | #76 | bcde3645cb65480db326337ff8f169ba2dfce356 |
| 02 | #77 | d045ef298a690ff3868611249c3cb2e568b10f11 |
| 03 | #78 | e8bf22da13e1289e31ed4a3374f48832cc6739ae |
| 04 | #81 | ab194a62a7b3ed02720da1ef51d5cd773852d110 |
| 05 | #80 | 992ae15de179ce6b482203caa5b41f1e07f54558 |
| 06 | #79 | 040b3c13b0bbd6dfb4668e9e84a8de3b467c2195 |
| 07 | #82 | 2be7243c99511ccb0f8a9919412a386edbfe4d43 |
| 08 | #83 | 792f63c30e9f0578f30670c39c3c6b72477668a9 |
| 09 | #84 | 5c5d4a9f8222754fc3a244aa413a353909d55574 |
| 10 | #85 | 6d1550fbf41037880c9c50d0d6b83cba56b55b1e |

## 1. Start safely and verify provenance

From the existing AimVal repository in an x64 Visual Studio developer terminal, run git status --short and git worktree list. Choose NEW worktree paths; do not reuse a dirty checkout. Verify that the origin URL is the intended repository. Fetch the handoff and target. Confirm the pinned final SHA with the coordinator message before checkout:

    git fetch origin proper-multithreaded-rendering render-mt/11-pc-handoff
    git rev-parse origin/render-mt/11-pc-handoff
    git rev-parse origin/proper-multithreaded-rendering
    git worktree add -b render-mt/11-native-validation ../aimval-render-mt-11 origin/render-mt/11-pc-handoff
    git worktree add --detach ../aimval-render-mt-baseline 499e5a4701badafd328c35d5468c4203f8889f2d

If the target has advanced since handoff, inspect its diff and reconcile on your worker branch; do not reset it. If the handoff has advanced, stop and compare against the coordinator's pinned SHA before choosing a checkout. Verify every worker head above with git merge-base --is-ancestor HEAD_SHA HEAD. Verify original source checkpoint diff includes the expected 72 paths. Inspect the full repo, CMakePresets.json, docs/render-mt/README.md and all phase-00.md through phase-10.md; their specific contracts and TODOs are mandatory. Do not confuse installed stage bits with schedule node bits. Do not treat this source assembly as a reviewed integration.

## 2. Run preflight, repair real failures, and baseline the legacy paths

Prerequisites: Windows 10/11 x64, installed MSVC C++20 toolchain and Windows SDK (D3D11), CMake >=3.25, Ninja, Python 3, Git, existing project's vcpkg dependencies. Check VCPKG_ROOT and existing project setup; do not install/update drivers or dependencies blindly. Record actual hardware (expected user's machine is 7800X3D / RTX 5070, verify), OS, driver, display/resolution/refresh, compiler and executable hash. Keep raw outputs private/local.

In the new candidate worktree, run the coordinator preflight runner with a NEW output directory outside both worktrees:

    python tools/render_mt/phase11_preflight.py --output ../aimval-render-mt-preflight --generator Ninja --jobs 4

It runs both Python suites and nine independent CMake configure/build/CTest suites, retaining logs/report.json. A skipped WARP test or missing test is BLOCKED, not PASS; inspect every test log, including native rig fixtures which may report missing assets. The runner itself was authored on web but not executed against the full checkout. Do not claim success from the script's existence. If Ninja is not installed, select a verified local generator. Fix issues with real tests and commit scoped changes. Rerun with a new output path. Run sanitizer/race stress where available, including pool saturation, cancellation, repeated shutdown, exception/dispatch lifetime, allocation behavior; unsupported sanitizer is not equivalent to verified race freedom.

In EACH isolated worktree, use existing native Release presets, from the x64 developer terminal:

    cmake --preset release
    cmake --build --preset release
    ctest --preset release

Inspect actual CMake targets, native Windows fixture availability and dependency/asset setup; verify the full aimval_tests, Windows replay tests where configured, native DirectXMath visibility, rig/pose fixtures and WARP/debug-layer tests. If missing proprietary assets, locate the user's existing private asset installation and use project-supported local configuration; do not upload or commit it. Ensure baseline and candidate use identical assets/configuration. Preserve legacy threaded and single-thread behavior before candidate integration. Run real-time baseline scenarios with original CLI aliases (--pipeline valorant / lowest), with Reflex Off/On/Boost, and use Phase 01 capture on the assembled build with candidate omitted or legacy:0. Original base lacks Phase 01 raw capture; compare original legacy separately with existing baseline metrics and use assembled capture-off/capture-on controls. Record instrumentation overhead. Do not mislabel original base metrics as full Phase 01 captures. Baseline results must be measured, never fabricated.

Known previously executed isolated evidence only: Phase 07 portable policy CTest 1/1, Phase 09 portable CTest 1/1 and Phase 10 Python 12/12. Phases 00–06 and 08 reported authored but unexecuted portable tests. No combined build, combined test suite, native client, native GPU or hardware latency was verified by web agents.

## 3. Complete the live runtime implementation (not just benchmark)

The worker drafts are partial. Phase 08 presently provides a fixed synthetic coordinator, not a live renderer call path. Phase 00 resolve defaults installed=0; current candidate requests fall back. Do not simply change installed bits to 31. Complete integrations in small reviewable commits and add real call-site tests. Use the actual symbols in worker headers, no duplicate scheduler or telemetry schema.

- Phase 00: maintain singular immediate-context/swapchain ownership, immutable frame inputs, owning resolved skin/pose/settings/map snapshots, generation/FrameKey validation, stable handles and cancellation/join-before-release. Do not treat shared_ptr<const T> as sufficient if referenced data is mutable. Stage availability remains zero until an actual tested opt-in implementation exists.
- Phase 02: one bounded persistent RenderJobPool, synchronous coarse ranges, deterministic per-index reduction, no nested dispatch, no pool creation per frame, no additional admitted frame. Integrate and measure actual WorkSample/FrameMetrics, allocation behavior and useful grain sizes.
- Phases 03/04: integrate deterministic visibility/culling and cached draw packets, exact native frustum/PVS/near-eye and separate depth/SSAO/opaque/cutout/transparent/shadow ordering; preserve stable ties, draw counts, bindings and resource pinning. Verify Ascent/Haven --verify-pvs where supported, decals/vines, near camera and moving actors. Do not optimize by dropping visible content or downgrading shaders.
- Phases 05/06: freeze resolved animation/pose inputs, parallel CPU preparation only; preserve stateful 1P and RNG updates on owner, muzzle sockets before tracer generation, stable VFX/particle sorting and lighting/caster behavior. Confirm real asset rig, equip/inspect/reload/death/skin-swap parity. Do not edit weapon assets.
- Phase 08: wire actual frame_dependency.hpp schedule_frame and Phase 02 dispatch to real frame_loop/render paths. Visibility/pose/effects -> tracers -> packets -> owner submission. Explicitly map config stage bits visibility=1, packets=2, animation=4, effects=8, deferred_recording=16 to CPU nodes visibility, pose, effects, tracers, packets (different bit meanings). Join before ownership publication; validate current generation immediately before submission; if failure before GPU side effects discard and use one legacy path; never double-draw or retry after partial GPU submission. Respect stateful effects, shared skin views, menus/early returns, loader upload synchronization. Test live reachability and forced cancellation/reload/resize/device-loss/quit.
- Phase 07: optional deferred contexts exclusive to persistent recording lanes; only safe immutable opaque/depth draws with complete state per list, ordered all-or-nothing submission and correct immediate context restoration. D3D capability is not performance proof. Test WARP debug-layer, native hardware, command list failures/stale generation, no double draw; leave bit 16 unavailable if unsupported, slower or unverified. CPU-only candidate can remain independent of deferred.
- Phase 09: preserve legacy serial and threaded bool/saved settings/CLI semantics, lag=1 and DXGI max frame latency=1. Do not move input earlier or change frame admission, extra queue, VSync or cap to inflate FPS. Capture actual input drain/marker ordering and owners including focus/minimize/background/online skipped-frame paths and DXGI wait timeout; do not fabricate completion markers. Count CPU admitted frames (pending+executing) separately from GPU queue. Recompute requested/effective/fallback on live settings transitions. Verify NVAPI Off/On/Boost, unsupported GPU, watchdog/quit, errors and actual driver reports.
- Phase 01/10: add actual raw per-frame stage counters, worker sum vs critical path, queue high water, draw/state/alloc counters, timestamp association and explicit GPU validity; complete adapter to raw Phase 01 captures and Phase 08/09 results. Verify build/scene/settings/executable/asset/replay provenance and raw-to-analyzed metric derivation, dropped records, invalid rows and coverage. Do not conflate driver/CPU intervals with physical click-to-photon latency. Complete separate GPU-bound/low-core fallback nonregression, per-stage bundles and test evidence. The draft evaluator always reports native_acceptance/activation BLOCKED; do not bypass this guard by fabricating a PASS. Record native evidence separately and revise any acceptance promotion mechanism only after actual validation and explicit coordinator approval.

## 4. Execute Phase 11 hardware acceptance

Read phase-10.md runbook and phase-01.md exact capture invocation. Determine actual executable/map identifiers and settings location from local build/CLI; do not assume executable paths or settings. Use same settings hash, assets, driver, resolution/FOV, cap, VSync, map, seed, deterministic camera/animation replay, warmup and capture window across compared runs. Ensure actual settings file is the one being read. Disable unrelated overlays/recorders only if user agrees and record state. Prefer at least three alternated paired runs per case, retain all runs/exclusions and use adequate frame budget. Run legacy single and legacy threaded controls separately; compare candidate against same threaded pacing. Compare CPU-only stages individually (1,2,4,8), combined mask 15 and deferred mask 31 only after those stages really exist and are safe. CLI syntax: --render-mt cpu_parallel:15, --render-mt deferred_experimental:31; rollback --render-mt legacy:0 or omit. For CPU-only stage isolation use cpu_parallel:MASK with appropriate mask. Unsupported bits must honestly fall back, not activate.

Test Ascent/Haven with real assets, sparse/heavy scene, CPU-bound and GPU-bound, low-core/worker-count sweep, online/offline, menu/pause/loading, focus/minimize/occlusion, resize, map/skin reload, device loss and clean quit. Verify actual effective config, no stale generations, deadlocks, debug errors, races, visual regression, input ordering, unexpected fallback, CPU/DXGI queue change or gameplay regression. Use deterministic visual capture and exact comparison first; justified tolerance requires manual review. WARP is correctness-only, not a native performance result. Measure physical latency with LDAT or equivalent if available; if unavailable leave physical gate BLOCKED and request evidence, never substitute CPU/driver estimates.

Acceptance policy: meaningful CPU-bound gain >=5% mean FPS or >=5% p99 improvement beyond noise; mean FPS and 1% low regression <=3%, p95/p99/p99.9, critical path and GPU time regression <=3%, comparable latency median and p95 increase <=0.25ms beyond measured noise, no added queue depth, no unexplained visual changes or mandatory correctness regressions. Thresholds are project proposals not Riot requirements. Unsupported/missing/inconclusive mandatory measurement blocks default activation. If a stage fails, roll it back, retest legacy and report; optional deferred remains disabled if unsupported or nonbeneficial. Do not change default rendering settings, even after a local pass, without coordinator approval.

## 5. Deliver actual results

Commit implementation/test fixes on the local Phase 11 branch only. Add docs/render-mt/phase-11.md with exact SHA(s), native build/test results, commands/log locations, all known caveats, metrics including p95/p99/p99.9/mean FPS/1% low and latency distributions, worker counts/stage masks, visual evidence summary, pass/fail/blocked ledger, fallback behavior and rollback. Keep raw logs, screenshots and assets local; commit only source/tests/docs and sanitized summary. Open at most one draft PR targeting proper-multithreaded-rendering if authorized by this handoff; leave all worker PRs untouched. Do not merge or promote defaults. Give the coordinator the final head, PR link, tests and remaining blockers. No claim of full multithreaded rendering, speedup, native acceptance or Riot parity unless verified with real evidence.

**Begin now. You are the local implementation and validation agent, not just a reviewer. Do not stop after generating another plan; run the build and tests, fix actual failures, implement the missing live wiring safely, and execute the hardware gates you can.**
