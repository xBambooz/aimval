# Phase 03 — parallel visibility / culling

Status: **partial** (prepared CPU stage, not installed). Base inspected and branched at
`499e5a4701badafd328c35d5468c4203f8889f2d`. Implementation/tests at
`e65ee33600e6e2a6c214d958ffdb9aeb8d402038`; final PR head is recorded by GitHub.
Predecessors #75 (00) and #77 (02) were open when this branch was created.
No predecessor commits copied. Branch: `render-mt/03-parallel-visibility`.

## Changes

- `engine/render/include/av/render/render_mt/visibility.hpp`: pure per-batch
  classification, reusable owner workspace, disjoint coarse range output
  slots, stable index compaction, color/solid/cutout/transparent candidates
  and independent shadow caster lists; counters and CPU elapsed nanoseconds.
- `engine/render/src/map_visibility.hpp`: immutable metadata adapter and
  native DirectXMath frustum, box-gap, projected distance, caster overlap.
- `engine/render/src/map_pvs.cpp`: delegates existing bit test to shared
  pure predicate; no mask-cache, bake-format or fallback behavior change.
- `apps/tests/render_mt_visibility/`: standalone C++20 CTest target,
  deterministic boundary, missing/unknown mask, force/frustum, material
  variant, transparent tie, cutout, shadow, cancellation, empty and 128
  randomized viewpoints over 1,024 batches; real Phase 02 and Phase 00
  checks enabled when corresponding headers exist. Windows-only native
  DirectXMath fixture. Test-only range dispatcher is not a production pool.

## Phase 08 integration (after #75 and #77)

1. Own a VisibilityWorkspace<FrameKey> on the submission/coordinator owner;
   reserve on generation publication. Freeze batch metadata once after
   StaticMap::Impl material construction/PVS exemptions (static_map.cpp
   baseline 1130–1140); freeze both draw_materials and visual_materials
   variants. Rebuild on map/material generation changes, never per frame.
   Do not allow jobs to access Impl, D3D, material cache or Pvs::mask.
2. On the owner resolve the exact current camera/frustum, eye, forward,
   extra_batch, visual_enabled, near_radius and Pvs::mask(camera.eye).
   Pvs::mask mutates its cached vector even on a const object: freeze/pin
   the returned mask through synchronous join (copy mask bytes if another
   owner may mutate it; serialize the mask call itself). No full geometry copy.
   Keep use_pvs=false as empty mask, do not change PVS neighbors.
3. Call workspace.serial(input, NativeVisibilityOps{}) as reference, or
   workspace.parallel(pool,input,ops,lifetime.token()) with the Phase 02
   RenderJobPool. Dispatch is synchronous, not an extra frame queue.
   The pool uses its configured inline_threshold for small maps; tune that
   threshold with measurements (not yet measured). Never create a pool per frame.
4. After join, on owner check result.complete AND Phase 00
   can_publish(lifetime,result.key,current_key), before consuming lists.
   Stale/cancelled output must be discarded, not reused or drawn. Do not
   release or mutate backing storage before join. On exception clear/fallback
   only for a still-current frame. Invalidate generation on map reload,
   resize/device loss as specified by Phase 00; do not share workspace between
   in-flight calls. No new frame or input sampling.
5. Compare result.opaque and transparent (original order, same projected
   distance, sort descending pair as existing) against static_map.cpp
   baseline 2470–2492. Keep prepass solid-only, SSAO solid plus cutout
   and draw order as baseline 2493–2580. MapStats::drawn and triangle counts
   remain actual submission counts, not candidate metrics. Preserve diagnostic
   recording and existing settings. Color candidates include cutout/transparent
   PVS exemptions already baked into the frozen bits.
6. Shadow pass: existing render_shadow (1721–1759) skips non-casters and
   optionally tests the cascade caster box against cached light-space bounds
   (2185–2190); it does not use camera PVS/frustum. For each actual cascade
   redraw (not reused), request shadow candidates and pass the frozen caster
   box and matching light_bounds only when existing caster_cull is enabled.
   No caster box means no caster bounds test. Use shadow_all when depth_stream
   is off, otherwise shadow_solid followed by shadow_cutout. Keep cascade
   reuse, rasterizer, shader, material binds on owner. Current prepared
   API evaluates color plus optional one cascade; avoid redundantly running
   color for every cascade in production, e.g. add shadow-only dispatch
   before enabling this path. No changes to actual shadow draw yet.
7. Keep visibility availability bit zero until native parity checks. Candidate
   configuration is Phase 00 visibility bit 1; rollback legacy:0 or omission.
   Existing serial/threaded draw paths unchanged except identical PVS bit helper.
   Phase 04 may consume prepared IDs after owner publish; do not let packets
   borrow workspace storage beyond next prepare.

## Validation / limitations

Run:
```sh
cmake -S apps/tests/render_mt_visibility -B build/render-mt-visibility
cmake --build build/render-mt-visibility --config Release
ctest --test-dir build/render-mt-visibility -C Release --output-on-failure
```
Tests authored, **not executed**. Local git DNS failed; connector permits
repository edits but not shell/CI execution. Synthetic dispatcher is not the
actual pool; actual pool and FrameKey tests require merged predecessors.
Native fixture authored, not compiled. Full Windows D3D11 build, Ascent/Haven
visual checks, cancellation/lifetime under actual reload, real metrics and
threshold measurements remain unverified. Existing render_pvs_tests/map verify
tool not modified; run --verify-pvs with existing assets in Phase 11.
No FPS, latency or parity claim. No shaders/assets/gameplay/defaults changed.
PR: see branch comparison at
https://github.com/xBambooz/aimval/compare/proper-multithreaded-rendering...render-mt/03-parallel-visibility
(coordinator review; no self-merge).
