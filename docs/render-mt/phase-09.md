# Phase 09 — Reflex, frame pacing and video settings

Status: **partial**, independent code implemented; candidate runtime integration blocked.
Base: `499e5a4701badafd328c35d5468c4203f8889f2d`. Implementation commit: `45ca716e211468d2361c24c46e90aa907c5a95d5`.
Worker: `render-mt/09-reflex-pacing`; target: `proper-multithreaded-rendering`.
PR: [#84](https://github.com/xBambooz/aimval/pull/84) (draft). Final PR head is recorded in GitHub metadata (a commit cannot contain its own SHA).

## Implemented
- apps/client/menu_settings.cpp: replace misleading VALORANT / Lowest latency display names with Legacy threaded / Single-threaded; same bool, indices, defaults, and saved keys. Existing CLI aliases remain untouched.
- apps/client/render_thread.hpp and engine/latency/include/av/latency/cpu_frame_backlog.hpp: measure actual queued frame objects plus executing draw (under existing mutex), retain peak per worker lifetime, emit watchdog and worker-stop diagnostics. IDs are not counts. This is CPU admitted work, not DXGI/GPU queue depth. No extra frame, wait, per-draw lock, or change to admission.
- engine/latency/include/av/latency/latency.hpp and engine/latency/src/module.cpp: move existing FrameTrace validator inline, unchanged semantics, so portable tests exercise production validator.
- apps/tests/render_mt_pacing/{CMakeLists.txt,pacing_tests.cpp}: standalone C++20 tests of valid serial/threaded sequences, optional flash, duplicate/missing/reordered (timestamp)/wrong owner/extra events and CPU backlog peak/drain.

## Baseline source audit
- main.cpp:333–339 maps valorant to threaded and lowest to serial. client.hpp:192 respects explicit override. data/latency.json lag=1. render_thread.hpp waits on completed id through id-lag-1, and begins worker when started >= pending.id+lag. No changes to either rule.
- frame_loop.cpp:2346–2395: slot wait (or serial DXGI wait), sleep, begin, simulation start, window pump, input marker and first drain; actual marker uses frame.id (line 321). The code states window pump leaves WM_INPUT queued; native trace still needed. Frame warp has an additional late sampling path; don't conflate ordinary trace with camera sample.
- frame_loop.cpp:451–490 and 919–938: threaded DXGI wait precedes submission start; render and UI work complete before submit end; Present start/end surround Present. Candidate CPU joins are not wired yet. 3842–3862: optional flash, simulation end, owner handoff, then increment id after submission/draw. Skipped online iterations can emit simulation markers without a matching submitted frame; need a deliberate policy, not an artificial completion marker.
- frame_loop.cpp:1668–1708 and 3085–3101: background online simulation clock advances separately from background presentation admission. Focus reconfigure can happen while prior threaded draw remains in flight; Latency::mark gates on live foreground and availability, so transitions may yield incomplete driver marker pairs. Do not fix by blocking or moving input earlier without native verification.
- engine/render/src/module.cpp:157 sets DXGI maximum latency 1. wait_for_frame returns early if minimized/occluded, throws on WAIT_FAILED, but 250 ms WAIT_TIMEOUT falls through; timeout behavior must be reviewed with renderer owner and native fault tests. Existing render worker waits are bounded, pump messages, propagate errors, and fail fast if driver cannot safely stop. No changes to watchdog policy in this PR.
- Latency::configure/sleep retains Off/On/Boost, focus fallback, software cap and driver-sleep failure fallback; real NVAPI behavior is not verified.

## Tests actually run
Copied the four portable source/build files into Linux sandbox; git blob hashes matched GitHub implementation commit exactly (latency.hpp 735db9b2308c1ce282d9c526b7a6ba71081da36e, backlog header 7e0418e98c08cdbbc11eaa821dcb385589541298, CMake 930f3b82b86324c3685f1eaa6840f3a3118157b1, test 88e4cb167d3f0b7028c6ceba55e013dca5a31713).
```sh
cmake -S apps/tests/render_mt_pacing -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```
GNU C++ 14.2.0: configure/build succeeded, 1/1 CTest passed. This tests synthetic sequence validation and backlog arithmetic only, not actual frame IDs, runtime queue wiring, NVAPI or input-to-photon. No full repo checkout (sandbox DNS unavailable), Windows build, CI, GPU, or native runtime executed. Existing config tests not executed.

## Integration and native test gate
Phase 00 PR #75, Phase 01 #76 and Phase 08 draft #83 (head 792f63c30e9f0578f30670c39c3c6b72477668a9) are unmerged at inspection. Phase 08 only exposes CPU dependency scheduler, no live draw integration. Coordinator must merge dependencies first, reconcile the Phase 00 config resolver on live pipeline changes, wire actual worker joins and frame IDs into trace/Phase 01 captures, output active mode and actual worker count for all paths, implement transition-safe marker accounting and config round-trip/focus/occlusion integration tests. Candidate remains disabled. Existing mode names are aliases only; don't claim Riot parity.

On Windows, run the standalone tests plus full existing aimval_tests; build and capture both legacy threaded and serial before candidate. Compare same map/skin/competitive-low settings, cap, VSync, lag=1 and DXGI max latency=1 across Off/On/Boost and unsupported GPU. Run focused, unfocused online/offline, minimized/occluded, resize/reload, menu transitions, quit and forced wait failure/timeout; trace actual raw drain, frame IDs, worker join, simulation, submit and Present with owner IDs. Check skipped/aborted frames separately; confirm no extra admitted/buffered frame and no starvation/deadlock. Use NVAPI per-frame reports with valid IDs, record marker/sleep errors and GPU validity, collect CPU backlog separately. For physical input-to-photon use LDAT or supported hardware analyzer with fixed display, polling, action and sensor position, repeated trials, report distributions and invalid samples; do not equate CPU or driver marker durations with physical latency. Compare candidate only after live wiring and under identical conditions. No performance claim until native evidence; Phase 11 decides defaults.

Rollback: revert this PR or retain unchanged legacy mode via original CLI / settings; new candidate unavailable. No dev modifications, assets or unrelated settings changes.
