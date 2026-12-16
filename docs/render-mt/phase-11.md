# Phase 11: local Windows validation

Status: **partial**. The combined phases 00 to 10 build and pass tests on native Windows and match the legacy renderer in speed and output. No candidate stage is wired into the live renderer, so there is no multithreaded speedup to measure, and default activation stays BLOCKED.

Branch `render-mt/11-native-validation`, created from `render-mt/11-pc-handoff` at `45e777702bed80fbd95c02238805f76f95858aa1`. Integration base `proper-multithreaded-rendering` is unchanged at `499e5a4701badafd328c35d5468c4203f8889f2d`, which is also `origin/dev` on 2026-12-15, so dev has not diverged. The final PR head is in PR metadata.

## Provenance

All eleven pinned worker heads are ancestors of the handoff head, and each one equals its open PR head (#75 to #85). The combined checkpoint `257461ed` changes 72 paths relative to the base. No worker PR was merged or modified.

## Environment

Ryzen 7 7800X3D (8 cores, 16 threads), 31.6 GB RAM, RTX 5070 on driver 617.42, Windows 11 Pro build 26300, power plan "Bambooz Performance". MSVC 19.44.35229, CMake 3.31.10, Ninja 1.13.1. Primary display 2560x1440 at 480 Hz, secondary display 1920x1080 at 240 Hz. Every client run used the secondary display. Other sessions' `aimval_tests.exe` runs were active during some measurements. Treat them as CPU noise.

| Build | SHA256 of Release `aimval.exe` |
|---|---|
| Baseline 499e5a47 | D27EF1E8211BC265D60640CDE1940342C4E7DE6A18BA188CDBFD23B032585C26 |
| Candidate 45e77770 | 8EC9D4A008DF9E6297F42551219D7564B76CCACB5B8F867E62751C4FADD781DD |

## Build and tests

| Check | Baseline | Candidate |
|---|---|---|
| Release build | PASS | PASS |
| Debug build | PASS | PASS |
| Full doctest (Debug) | 820/821. The WebRTC Quick Host two-peer case failed under load | 822/822 |
| `ctest --preset dev-fast` | not run | 21/24 passed, 3 unfinished under machine load (incomplete, not a pass) |
| `phase11_preflight.py` (9 standalone suites and Python) | n/a | 32/33 PASS, 1 BLOCKED |

In the preflight, the Python suite ran 17/17. All nine CMake suites configured and built, and their CTests passed. The native DirectXMath visibility fixture and the pose batch fixture executed. `av_deferred_d3d11_tests` exited 77 with `SKIP: D3D11 debug layer unavailable`, because the Windows Graphics Tools optional feature is not installed. The WARP and debug-layer gate for Phase 07 is therefore BLOCKED. MSVC reports C4244 (int to float in `std::pair`) at `mesh_packets_tests.cpp:58` and `visibility_tests.cpp:121`. These are warnings only.

## Code review of always-on changes

Phases 05, 06 and 03 moved live code into shared helpers: `prepare_particle`, `prepare_pose_matrices`, `pose_world_socket`, `ground_caster`, `append_map_emitter`, `sort_map_draws` and `pvs_visible`. Each body matches the code it replaced. The one added condition, the early return for `density <= 0` in `append_map_emitter`, cannot change output, because `static_map.cpp` only calls `MapVfxSystem::update` when `map_vfx_density > 0`. The Phase 09 backlog counter runs under the existing render worker mutex and adds no wait. The Pipeline menu labels now read "Legacy threaded" and "Single-threaded", with the same indices and saved keys.

## Runtime results

Release builds, `--monitor secondary`. Evidence is under `C:\Users\Ryan\source\repos\AimVal-wt\rmt-evidence` (local only).

Drill sweep A/B, legacy threaded, 5 interleaved runs per build, 6000 frames, uncapped (`ab-drill-sweep-1`). Values are the median (min to max) in ms.

| Metric | Baseline | Candidate | Delta |
|---|---|---|---|
| Frame p50 | 0.8360 (0.8288 to 0.8406) | 0.8358 (0.8226 to 0.8397) | -0.02% |
| Frame p99 | 1.9917 (1.9172 to 2.0526) | 1.9636 (1.9183 to 2.0290) | -1.41% |
| Frame p99.9 | 3.2634 (3.1206 to 3.3187) | 3.2029 (3.1273 to 3.2919) | -1.85% |
| GPU frame p50 | 0.8233 | 0.8244 | +0.14% |
| Peak working set | 1.923 GB | 1.924 GB | +0.07% |

Mean FPS derived from p50 is about 1196 on both builds (the report has no mean). The marker order gate passed.

Ascent free camera with Reflex On, 5 strictly alternated pairs, 4000 frames, uncapped (`reflex-2`):

| Metric | Baseline | Candidate | Median paired delta |
|---|---|---|---|
| Frame p50 | 1.1570 | 1.1656 | +0.96% |
| Frame p99 | 1.5693 | 1.5686 | -0.17% |
| Reflex `pc_latency_ms` | 2.956 | 2.965 | +0.008 ms |

Reflex Off, On and Boost (2 runs each per build, `reflex-1`) all reported `marker_order_ok`, Reflex available, an effective mode equal to the requested one, and `marker_errors` 0. `pc_latency_ms` was 2.90 to 3.13 ms on both builds. These are driver marker intervals, not click-to-photon latency.

Phase 01 capture overhead (candidate, 3 runs per side, `overhead-1`): with `AIMVAL_RENDER_BASELINE=1` the frame p50 median was 1.1906 ms, against 1.1977 ms without it. The difference is within noise. Every capture had a `render_baseline` block with 6000 frames and `dropped_records` 0.

`--render-mt` fallback (candidate, `fallback-1`):

| Request | Logged result | Exit code |
|---|---|---|
| `cpu_parallel:15` | `effective=legacy:0 fallback=stage_unavailable` | 0 |
| `cpu_parallel:15` with `--pipeline lowest` | `effective=legacy:0 fallback=serial_pipeline` | 0 |
| `legacy:0` | `effective=legacy:0 fallback=none` | 0 |
| `cpu_parallel:99` or `bogus` | Parse error written to `client-error.txt`, no window left behind | 1 |

Visual parity (`visual-1`), compared with `pixel-diff.py` against a second baseline run to measure self-noise:

| Pair | Baseline vs candidate | Baseline vs baseline |
|---|---|---|
| Ascent and Haven (`triad`) offscreen poses 0, 3, 6 | 2307 px, max 12/255 | 1708 px, max 11/255 |
| Agent 3P holds with ground shadow (Vandal, Classic, three stances) | 0 px | 0 px |
| Omen smoke VFX, 6 phases | 0 px | 0 px |
| Drill with HUD and viewmodel, 179 fixed-step frames | 94,785 px, max 216/255 | 88,209 px, max 213/255 |

The differences between builds match each build's run-to-run noise (MSAA and timing in the drill). The agent and VFX pairs are bit-identical.

Stability: one capture launch stalled once for 200 s with no report and was killed by PID. 20 later launches (10 per build, including the same error-then-run sequence) all finished in 6 to 7 s, so the stall could not be attributed to either build.

## Gate ledger

| Gate | Result |
|---|---|
| Provenance and scope | PASS |
| Native Release and Debug build | PASS |
| Full doctest | PASS (candidate 822/822) |
| Standalone render-mt suites | PASS, except the Phase 07 WARP fixture, which is BLOCKED (no D3D11 debug layer) |
| Legacy threaded nonregression (drill sweep, Reflex On) | PASS, all deltas within 3% and inside run spread |
| Latency marker nonregression | PASS, driver marker interval only |
| Fallback honesty | PASS |
| Capture overhead | PASS, within noise |
| Visual parity of legacy output | PASS, within self-noise |
| Candidate stage activation and CPU-bound gain | BLOCKED: no stage is wired into `frame_loop` |
| Worker count sweep, stage toggles, deferred recording | BLOCKED: same reason |
| Online duel, 8-player load, Haven route and combat, 30 min soak, resize, device loss | Not run in this round |
| Physical click-to-photon latency | BLOCKED: no LDAT or high-speed camera |

## Not done and next steps

- Live wiring: Phase 08 `schedule_frame` and the Phase 02 pool are not called from `frame_loop.cpp`. Phase 03, 04, 05 and 06 outputs feed nothing at runtime. The Phase 00 availability mask stays 0. This work belongs in a separate implementation PR, one stage at a time, starting with visibility (bit 1) and measured with this same A/B harness.
- Phase 07 needs the D3D11 debug layer (Windows Graphics Tools optional feature) on this PC, or another machine, before its WARP gate can run.
- Public repo hygiene: the worker branches force-added `docs/render-mt/` and `tools/render_mt/`, which `.gitignore` excludes from the public repo. Before any promotion to `dev`, strip them or move them to the private repo, along with `.github/workflows/render-mt-acceptance.yml` if it depends on `tools/`.
- The baseline Quick Host WebRTC failure appeared once under heavy load and passed on the candidate. Rerun it before treating it as a defect.

## Flags and rollback

No defaults or saved settings changed. Omit `--render-mt` or pass `legacy:0` to roll back. The candidate binary renders through the legacy path in every mode.
