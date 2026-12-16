# Phase 01 — profiling and baseline
Status: **partial / native-unverified**. Independent implementation on base `499e5a4701badafd328c35d5468c4203f8889f2d`; Phase 00 PR #75 was open at inspection. No shared Phase 00 files touched. Implementation commit `54f66890b40b112b3f9a87fee6ab665fd1de6abf`; [draft PR #76](https://github.com/xBambooz/aimval/pull/76). Final head recorded in PR metadata (a commit cannot contain its own SHA).

## Changes
- apps/client/frame_profile.hpp: p99.9 alongside existing frame-time summary.
- apps/client/frame_report.hpp/.cpp: presenting-owner bounded capture (65,536 records, no overwrite, explicit dropped count), frame IDs, original Reflex steps, wall spans and validity; JSON v1 extension of existing latency report. Null means unavailable.
- apps/client/frame_loop.cpp: session opt-in via AIMVAL_RENDER_BASELINE=1 and existing --latency-report. Capture timings for normal slot wait, DXGI wait, enqueue-to-draw wait, coarse preparation/scene/viewmodel/finish/UI/post-Present. No queue/pacing or marker order changes; no new GPU query or synchronization.
- tools/render_mt/render_baseline.py and test_render_baseline.py: capture runner, versioned manifest, windowed metrics, JSON/CSV and strict comparison; tests synthetic only.

## Run on Windows
Use repo release preset (`cmake --preset release`, `cmake --build --preset release`) and locate actual client executable. Existing CLI accepts --free-camera MAP, --frames N, --pipeline valorant|lowest, --reflex on|off|boost, --fps-cap N, --latency-report, --out FILE. Provide an actual settings snapshot, build SHA, GPU/CPU and driver, scene and identical camera/settings on both runs. Example (substitute local paths/map ID):
```powershell
python tools/render_mt/render_baseline.py capture --exe PATH_TO_CLIENT --output baseline-run --settings PATH_TO_SETTINGS --scene Ascent --hardware "CPU/GPU/RAM" --driver "VERSION" --build-sha SHA --warmup 3 --duration 10 --frames 20000 --runs 3 -- --free-camera MAP_ID --pipeline valorant --reflex on --fps-cap 0 --profile-passes
python tools/render_mt/render_baseline.py compare baseline-run candidate-run
python -m unittest discover -s tools/render_mt -p "test_*.py"
```
Candidate can use a different build; pass only the Phase 00 render mode pair with --candidate-arg=--render-mt --candidate-arg=MODE:MASK after it merges. Capture requires an explicit bounded --frames 2..65536. Keep common args identical. Capture runner verifies the supplied settings file did not change, not that this was necessarily the client's active settings file; verify this on PC. Frame budget must cover warmup and duration; a high FPS run may require increasing it up to 65,536. A full buffer, missing coverage, invalid selected frames or effective-setting mismatch rejects comparison. Raw native records stay local. Mean FPS = 1000/mean frame interval; one-percent low = 1000/mean of slowest ceil(N*.01) valid intervals; nearest-rank tails, conventional median. Existing aggregate GPU pass timings are uncorrelated, not zero or per-frame data.

## Attribution and remaining work
Compare CPU submission/scene/prepare vs simulation and DXGI/queue wait and independently inspect asynchronous GPU pass aggregates. These are overlapping wall spans; do not sum them into CPU work. Present interval is not input-to-photon latency. No worker groups exist yet. Capture excludes early resize/connecting returns; ID gaps/invalid marker order invalidate selected intervals; online alternate pacing paths are not fully instrumented. GPU samples have profiler-local IDs; correlation, pending/disjoint per-frame status, queue depth/high water, true draws/state changes/allocation counters, split visibility/packet/pose/effects timers, worker sum and Phase 00 FrameMetrics wiring remain to implement after coordinator merge. Scene metadata is final loaded map, so use stable single-scene runs. The existing trace timestamps are not GPU timestamps. No claim of profiling overhead, native compilation, parity or FPS improvement.

Rollback: omit AIMVAL_RENDER_BASELINE (or --latency-report); existing pipelines and profile-passes behavior retained.

Tests: Python synthetic unit tests authored; native and portable tests not executed in this connector session. Local git checkout failed DNS; no Windows/D3D11 hardware. Coordinator must run tests and review the unresolved native work. No assets or unrelated settings modified.
