# FPS and culling spec

Status: measured 2026-12-08 on the installed build 0.1.0-dev.64c6caca1f08 (code at a91229c), RTX 5070, Ryan's video settings (MSAA 4, AF 16, shadows on, SSAO on), Ascent, pose A Main.

## Finding

The gap is real in live play, and the PVS that upstream 1.5.0 added is close to inert in AimVal.

- Upstream 1.5.0 changelog (`git -C .upstream/open-aim show 91eb5be^:CHANGELOG.md`): "Maps draw only what you can actually see: about 25-50% less work on most maps." 1.5.1 adds nothing to culling.
- AimVal loads the same bake but matches only 163 of 357 baked names. `--verify-pvs ascent` reports 194 unmatched names. At A Main the probe drew 991 batches, the frustum hid 1276 and the PVS hid only 87.
- On top of that, `engine/render/src/static_map.cpp` lines 785 to 795 force every blend, mask and bias batch, and every batch with a radius under `pvs_min_radius` (3 m, line 43), to stay visible whatever the PVS says.

## Measurements

### Offline bench

`aimval.exe --bench ascent --hold-bench-poses --msaa 4 --af 16`, p50 over 720 frames:

| Pass | GPU ms |
|---|---|
| Median GPU frame | 1.33 to 1.70 (595 to 751 fps) |
| map_draw (main forward pass) | 1.04 (p99 1.96) |
| cascade0 | 0.050 |
| cascade1 | 0.119 |
| cascade2 | 0.108 (redrawn on 27 of 720 frames) |
| ssao_depth | 0.124 |
| ssao_ao | 0.100 |

Per frame: about 898 batches drawn, PVS hides 64, frustum hides 1392, 791k triangles. CPU frame 0.25 to 0.64 ms.

Same bench with MSAA 1: GPU 1.474 ms, map 0.945 ms. With PVS off: GPU 1.646 ms, 925 drawn, 830k triangles. Both are inside the run to run noise, so PVS gives no measurable gain today and MSAA is not the main cost.

### Live client

`aimval.exe --play-test ascent-a-main-attack-pre-aim-easy.json --smoke --frames 3000` at 2560 by 1440, background fps cap off:

- Frame p50 1.48 ms (676 fps) in one run and 2.62 ms (382 fps) in another. The 382 matches Ryan's report.
- Render thread: submit 0.60 to 0.68 ms, present 0.04 to 1.2 ms.
- Sim thread: drain to input_sample takes 1.0 to 1.6 ms. That is the test-only `drill->scripted_input` autopilot, so this harness cannot isolate render cost below about 1.5 ms.
- Toggles (same harness, noisy): no PVS 519 fps, no shadows 379, no SSAO 384, half render scale 509, no map VFX 326.
- Live culling: 591 drawn, frustum hid 1702, PVS hid 61, 660k triangles.

Earlier reference: `docs/HANDOFF_HISTORY.md` lines 37 to 65 (2026-12-04, Release 1440p): map draw 0.799 ms, GPU frame 1.218 ms.

### What the numbers support

- The GPU is not the limit at 380 fps (2.6 ms): the GPU frame is 1.3 to 1.7 ms. The swing between 676 and 382 fps in identical runs points at CPU side stalls (present wait, sim to render handoff, or other processes; other agents were building at the time). A live per-pass profiler is needed before any claim about Ryan's exact spot.
- To reach 800 fps (1.25 ms) the GPU frame has to drop by roughly 0.1 to 0.45 ms and CPU stalls have to go. The map pass (1.04 ms) is the only pass big enough to give that.

## Batches

### B1: live per-pass profiler (prerequisite)

`MapGpuProfiler` already times passes with GPU timestamps, but only `--bench` uses it.

- Add `--profile-passes` and a settings toggle under Video (label "Pass timings") that runs `MapGpuProfiler` in the live client and draws a small table in the perf overlay: each pass in ms, p50 and p99 over the last 240 frames, plus CPU sim, submit, present wait and total.
- Write the same numbers into the `--out` report as `passTimings`.
- Files: `engine/render/include/av/render/map_profiler.hpp` line 38 (class), `engine/render/src/static_map.cpp` line 1280 (draw takes an optional `MapGpuProfiler*`) and lines 1685 to 1800 (impl), `apps/client/map_offscreen.cpp` line 279 (the only current user, the bench). Create one profiler next to the renderer in `apps/client/frame_loop.cpp` and pass it to the map draw call there (the call that reads `options.pvs && video.map_culling` near line 573). Draw the table in the existing perf overlay in `apps/client/frame_loop.cpp`.
- Expected gain: none. It turns Ryan's spot into numbers. Ask Ryan for a capture with the overlay on at the spot where he sees 380.

### B2: fix PVS name matching

- `engine/render/src/map_data.cpp` lines 441 to 549 build `batch_key` names and merge singles into `al-merged:...` names. 194 of the 357 baked names do not match.
- Dump both lists: add `--verify-pvs <map> --dump` that writes baked names and AimVal batch keys side by side. Find the rule that differs (most likely the merged single names and the material suffix in the key).
- Match on the same key the bake uses. If the bake keys on upstream mesh groups that AimVal splits further, map each AimVal batch to its source group name at load time and look that up.
- Goal: `pvs_unmatched` 0 on every map in `tools/server/generate-map-catalog.mjs` output. Add a unit test that loads Ascent and asserts fewer than 5 unmatched.
- Expected gain: upstream claims 25 to 50 % less work. Measured upper bound today: the frustum already hides 1392 of about 2350 batches, and PVS would act on the 898 survivors. If PVS hides a third of those, map_draw drops by about 0.3 ms (1.04 to about 0.7 ms) and triangles by about 250k. This is the largest single gain.

### B3: revisit the forced-visible rules

- `engine/render/src/static_map.cpp` lines 785 to 795. Blend, mask and bias batches are forced visible, plus every batch under 3 m radius.
- Upstream does not force these. Let PVS hide them too, and keep only the small-radius rule for batches that straddle a cell edge (test the batch bounds against the neighbour cells that `Pvs::mask` already ORs in `engine/render/src/map_pvs.cpp`).
- Measure with B1 before and after. Expected gain: 0.05 to 0.15 ms of map_draw, depending on how many of the 898 are forced (count them first with a debug counter).

### B4: main pass cost

Only after B2 and B3, using B1 numbers.

- Count draw calls and state changes in map_draw; sort batches by material to cut binds.
- Check the shadow filter cost in the main pass shader (shadows off gave no change live, so the filter is likely cheap; confirm with B1).
- Expected gain: unknown until B1 data exists. Do not start without it.

### B5: CPU stalls

- With B1 on, check present wait p99 and the sim to render handoff. The swap chain in `engine/render/src/module.cpp` already uses `DXGI_SWAP_EFFECT_FLIP_DISCARD` (line 70) and tearing when supported (lines 53 to 56, 180). If present wait dominates, add a frame latency waitable object (`DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT`, `SetMaximumFrameLatency(1)`) and wait on it before input sampling.
- Expected gain: this is where the 676 vs 382 swing lives. Up to about 1 ms per frame if a stall is found.

## Drills and Duels

All batches touch shared render code, so drills and Duels get the same gain. Verify each batch on one drill (`ascent-a-main-attack-pre-aim-easy.json`) and one Solo Duel on Ascent, with the B1 overlay on.

## Open questions

1. Where exactly does Ryan see 380 fps (map, spot, drill or Duel, resolution)? **Recommended**: ship B1 first and ask him for one overlay screenshot.
2. The live harness's scripted input costs 1 to 1.6 ms on the sim thread. Should the perf play test use a no-input mode? **Recommended**: yes, add `--perf-idle` that holds the pose without the autopilot.

## Results, 2026-12-08

- B1 shipped: `--profile-passes`, the "Pass timings" setting, `passTimings` in `--out`, and `--perf-idle` (no autopilot, no frame cap).
- B2 not done. 151 of the 193 unmatched Ascent names are `al-cluster:` names from upstream's texture-array merge (`BiMsX6Xn.js`, `fF`, `AF`, `__aimSplitMapBatch`). Matching them means porting that batcher, including shared geometry identity (instance counts differ today).
- B3 tried and reverted. Forcing only blend and bias batches passed the 106 default probes on 9 maps, but 2410 Ascent probes showed changed pixels in 19 views against 5 with the old rules, and frame time did not move (median p50 1.302 to 1.294 ms).
- B4 and B5 not started. `--verify-pvs <map> --dump` lists both sides of the name mismatch.

## Results, 2026-12-08 (render fps pass)

Release, RTX 5070, 2560 by 1440 buffer, MSAA 4, AF 16, shadows, cascades, SSAO, Valorant lighting,
`--play-test ascent-a-main-attack-pre-aim-easy.json --perf-idle --smoke --frames 3000 --profile-passes`.
Each change was measured A/B on one binary, interleaved, 3 rounds.

- The frame is GPU bound. Pass timings now include `gpu_frame` (whole GPU frame) and the
  `viewmodel`, `finish` and `ui` passes. Baseline: GPU frame 1.44, total 1.39, present 0.76
  (the present wait is the CPU waiting on the GPU), map_draw 0.77, cascade1 0.21 to 0.33,
  cascade0 0.06, SSAO 0.18, viewmodel 0.15, submit CPU 0.55.
- Cascade reuse: an identical texel-snapped fit skips the near cascade redraw. GPU frame 1.43 to
  1.31 ms. Only frames whose view did not change gain.
- Solid depth prepass before the lit map pass: map_draw 0.77 to 0.55 ms, frame p50 1.31 to
  1.04 ms. With MSAA 4 it changes about 2,700 edge pixels per 1280 by 720 frame, almost all by
  1/255 (run to run noise is about 170). MSAA 1 shows zero diffs.
- Total: frame p50 1.39 to 1.04 to 1.11 ms (720 to 900 to 960 fps). Solo Duel GPU frame 0.94 to
  0.47 to 0.52 ms.
- Not done: rotation invariant cascade fit (sphere fit, changes shadow texel density), viewmodel
  depth prepass (0.15 ms), reusing the full depth for SSAO (changes AO), material sort for submit.

## Results, 2026-12-09 (render fps pass 2)

Release, RTX 5070, 1080p buffer, MSAA 4, AF 16, shadows, cascades, SSAO, Valorant lighting,
background fps cap off. `tools/render/fps-ab.ps1` runs interleaved configs of one aimval.exe,
5 runs each (4 for Haven), values are median of run medians with the run to run range.
Switches are chosen with the AIMVAL_AB environment variable (`engine/render/include/av/render/ab_switch.hpp`):
`prepass`, `cascade_reuse`, `depth_lean`, `depth_stream`.

- New nested pass timings under `map_draw`: `map_sky`, `map_prepass`, `map_lit`, `map_blend`, `map_post`.
- Ranking before the change (Ascent drill sweep GPU ms p50): map_lit 0.57, prepass 0.18, ssao_depth 0.12,
  ssao_ao 0.10, cascades 0.19, viewmodel 0.07, finish 0.04, sky 0.03, post 0.03, ui 0.02.
  Haven Solo Duel: map_lit 0.39, ssao_depth 0.26, prepass 0.24.
- Shipped, default on: `depth_stream`. Depth only passes (cascades, SSAO depth, prepass) bind a
  position only vertex buffer (12 bytes instead of 80) and a minimal `depth_vs` for solid batches.
  Masked batches still use the full stream. The clip position expression matches `map_vs`.
  `AIMVAL_AB=depth_stream=0` restores the old path. `depth_lean` alone (fewer state changes, full
  stream) showed no gain in the duel and stays off.
- Pixel compare (`tools/render/fps-shots.ps1` and `pixel-diff.py`): 20 fixed poses (ascent, triad,
  juliett, bonsai, port, poses 0, 3, 6, 9) at 2560 by 1440, MSAA 4. Base against a second base run
  differs in 6492 pixels in total (max 21/255, all at one spot in ascent 0). Base against
  depth_stream differs in 7140 pixels (max 21/255, same spot). Pixels over 2/255 across all
  20 frames (73.7M pixels): 25 for base against base, 41 for base against depth_stream, at most 28 in one
  frame. No holes or z-fight seen; the remaining difference is a few pixels at the noise level.

| Scene, metric | before | after (depth_stream) |
|---|---|---|
| Ascent drill sweep, frame p50 | 1.368 (1.363..1.376) | 1.266 (1.260..1.278) |
| Ascent drill sweep, frame p99 | 2.323 (2.276..2.370) | 2.238 (2.127..2.263) |
| Ascent drill sweep, gpu_frame p50 | 1.359 | 1.258 |
| Ascent drill sweep, ssao_depth p50 | 0.122 | 0.074 |
| Ascent drill sweep, cascade0 p50 | 0.067 | 0.059 |
| Ascent drill sweep, map_prepass p50 | 0.179 | 0.179 |
| Ascent drill sweep, map_lit p50 | 0.573 | 0.557 |
| Ascent drill static, frame p50 | 1.344 (1.202..1.367) | 1.170 (1.012..1.179) |
| Haven Solo Duel (pinned spawn), frame p50 | 1.038 (1.037..1.039) | 0.791 (0.782..0.795) |
| Haven Solo Duel, frame p99 | 1.797 (1.787..1.812) | 1.759 (1.754..1.828) |
| Haven Solo Duel, ssao_depth p50 | 0.260 | 0.057 |
| Haven Solo Duel, map_prepass p50 | 0.244 | 0.217 |

- Frame time is GPU bound in the drill and close to CPU bound in duels (submit about 0.5 ms), so
  the Haven gain shows up in the frame time because the GPU frame was the longer of the two.
- Not understood: with depth_stream `ssao_ao` p50 also dropped (static drill 0.102 to 0.026,
  Haven 0.032 to 0.010) although the AO shader did not change. The whole GPU frame drops by about
  the same amount as the sum of the pass drops, so the totals hold. The cause is unchecked.
- Harness notes: Solo Duel spawns are random, so `tools/render/fixtures/perf-duel-haven.json` pins
  the spawn through `--duel-preview`. `--perf-sweep` (with `--perf-idle`) replays a fixed yaw and
  pitch sweep so frames are comparable. The harness needs AIMVAL_PACK_ROOT, AIMVAL_UPSTREAM and
  AIMVAL_ASSETS pointed at the main checkout, and an absolute `-Out`.
- Not done: sky after opaque with a depth test (sky is 0.03 ms), viewmodel depth prepass (0.07),
  SSAO from the main depth (changes AO), submit CPU reductions.
