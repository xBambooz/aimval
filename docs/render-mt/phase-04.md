# Phase 04 — cached static-map mesh packets

Status: **partial / independent implementation**, not installed. Verified integration
base `499e5a4701badafd328c35d5468c4203f8889f2d`. Initial implementation
`1817317d61b8ecafe15885f0cdc3a508365500cd`. Final head is recorded in PR metadata; a commit cannot contain its
own SHA. Branch `render-mt/04-draw-packets`. Phase 00 #75, 02 #77 and 03 #78 were open at branch
creation; inspected their actual interfaces without copying their commits.

## Implementation

- engine/render/include/av/render/render_mt/mesh_packets.hpp: immutable generation
  and settings-revision cache, native-shaped freeze adapter for batches and both
  material lookup tables, stable mesh/material IDs, indexed draw range, stream,
  shader, raster, blend, depth, material binding and topology keys. CPU metadata
  only; no COM handles, no immediate/deferred-context calls, no per-frame cloning
  of geometry or textures.
- MeshPacketWorkspace serial and synchronous Phase 02-compatible parallel
  builders consume Phase 03 visible lists in exact legacy order; coarse jobs
  write disjoint output slots, no merge by worker completion. Owner reusable
  workspace; reserve at load. Incomplete/stale/cancelled results are rejected.
- Pass-local metrics: cache hit/miss, elapsed CPU ns, planned indexed draws and
  logical state runs (NOT actual D3D calls or hardware timing).
- apps/tests/render_mt_packets: asset-free C++20 fixtures for fixed expected
  pass traces, descriptor/state fields, decal and transparent tie order, material
  variants, cache copy/invalidation/lifetime, revision, invalid ID/nonfinite
  distance, cancelled and stale inputs, empty/10,001-batch maps and parallel
  repeatability. Test-only dispatcher, plus conditional real pool and shared
  FrameKey/VisibilityResult fixtures after predecessor merge.
- No changes to existing native draw, defaults, shaders, material assets,
  gameplay, shared build files or Phase 03 ownership. No claimed FPS increase.

## Native integration proposal for Phase 08 / Phase 07

Baseline static_map.cpp 931–938 resolves material_index using visual_enabled;
1126–1140 builds the immutable normal and visual tables and PVS exemptions.
After construction and at generation publication, freeze_map_meshes(m.batches,
m.draw_materials,m.visual_materials,m.materials,owner_geometry_id); publish
the descriptors to MeshPacketCache<Generation> with owner generation and
revision. A failed freeze must keep the legacy path. Use distinct owner-assigned
stable geometry identifiers across resources; batch and material IDs are
generation-local indexes, not raw pointers. Bump generation/revision and
invalidate cache on map/device/resource rebuild and relevant shader/material/
settings changes. Pin actual map, shader, buffers, views and state resources
using existing owner lifetime; the shared cache handle pins **metadata only**.
Do not rely on it to keep COM resources alive. Existing StaticMap::Impl is
unique-owned, so stop admission, cancel and join before destruction/reload
and ensure submission/GPU lifetime via existing D3D ownership. No worker COM
access. No extra GPU wait or queued frame.

Call reserve at map publication. On the owner resolve exact effective
visual_enabled, valorant_lighting, depth_stream, depth_lean, prepass, and
screen_space_ao. Same material variant MUST be used by Phase 03 and packet
builder. Consume Phase 03 result only after its complete/can_publish gate.
For each actual pass call serial or parallel(pool,cache,key,visibility,pass,
options,lifetime.token()); verify result.complete, cache.current(result.snapshot)
and can_publish again immediately before consuming. Result belongs to the
workspace until next prepare: use one workspace per concurrently retained
pass or consume/move output before reuse. The pool joins before return; on
exception discard any partial result. Do not fall back to stale frame inputs.

Exact baseline trace (static_map.cpp 2420–2580, 1721–1759):
- SSAO: when lean/stream enabled, solid original order, then cutout original
  order; otherwise original opaque order. Prepass solid only. Position stream
  only for solid with depth_stream; cutouts always full stream.
- Lit opaque order unchanged, including depth-biased/decal last-wins behavior.
  Transparent descending std::pair<float,unsigned> (descending ID on depth
  tie), not stable-by-input tie. No sorting by material or additional draws.
- Shadow for each actual cascade redraw uses shadow_all when depth_stream off;
  otherwise shadow_solid then shadow_cutout. Shadow shader only on masks;
  legacy (not valorant) material bindings, shadow-specific raster. Reused
  cascades do not build/draw; preserve caster cull and clear/bind behavior.
- Preserve existing GPU pass boundaries, shader/global constant bindings,
  reset previous material exactly where baseline does, and carry valid state
  across lit/blend only as legacy. State key is a semantic descriptor, not
  permission to skip mandatory binds or reorder passes. Phase 07 may consume
  the same packets but must independently prove command-list compatibility.
- Keep existing stats actual submission counts and diagnostic batch recording.
  Compare exact baseline trace including binding calls and native output before
  enabling. Wire pass metrics to Phase 01/08 telemetry, distinguish planned
  draws/state runs from actual draw/material calls. Stage bit 2 remains
  unavailable until dependency/native verification; rollback legacy:0 or omit.

## Validation

Run from root:
```sh
cmake -S apps/tests/render_mt_packets -B build/render-mt-packets
cmake --build build/render-mt-packets --config Release
ctest --test-dir build/render-mt-packets -C Release --output-on-failure
```
Tests authored, not executed: local checkout failed DNS; connector can write
repository files but cannot run shell/CI. Native baseline trace comparison,
D3D11 build, GPU execution, map reload/device recreation lifetime, actual state
bind counts, performance, allocation and visual/latency parity remain unverified.
Standalone test checks expected synthetic legacy traces; it is not a live map
trace. Run again after #75/#77/#78 merge for conditional real API fixtures.
No stage activation, no self-merge.

PR: [#81](https://github.com/xBambooz/aimval/pull/81) (draft; coordinator review).
Head at PR creation: `0343b5b0372b1b18046625a1773f158079232095`; final note-only head is in PR metadata.
