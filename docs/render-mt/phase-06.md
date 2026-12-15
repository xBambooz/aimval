# Phase 06 — VFX, lighting and shadow CPU preparation

Status: partial — real serial-path CPU extraction implemented; parallel dispatch and native verification pending.
Base: 499e5a4701badafd328c35d5468c4203f8889f2d.
Implementation head (before this note): 028d4e70e7d16f159f899ffc323baff1f52cbeac.
PR: [#79](https://github.com/xBambooz/aimval/pull/79) (draft).
Branch: render-mt/06-vfx-lighting; target: proper-multithreaded-rendering.
The final documentation-only commit is identified in the PR head metadata.

## Changes
- engine/render/include/av/render/vfx_cpu_preparation.hpp: pure map emitter expansion, stable depth sorting, world particle draw math, ground caster filtering and range sampling for frozen spatial lighting index.
- engine/render/src/map_vfx.{hpp,cpp}: original serial map update now uses the same CPU kernel proposed for range jobs; no timeline or blend order change.
- apps/client/agent_world_fx.cpp: existing serial draw loop uses particle preparation; RNG, lifetime aging/removal, resource selection and draw calls remain owner-thread.
- engine/render/agents/ground_shadows.cpp: existing serial caster filtering uses CPU helper; buffer creation and update remain owner-thread.
- apps/tests/render_mt_vfx/{CMakeLists.txt,vfx_cpu_tests.cpp}: standalone portable tests; no shared build files changed.

## Integration and limits
Phase 00 #75 and Phase 02 #77 were open/unmerged at base inspection; their contracts and job pool signatures reviewed. No copied scheduler or feature config. No new runtime flag; Phase 08 must connect the Phase 00 VFX stage to Phase 02 persistent pool only after dependencies merge. For map emitters snapshot compact POD inputs and frame parameters, partition contiguous emitter ranges, build private vectors, join and concatenate by range index, then stable-sort on owner. Reuse scratch, skip tiny batches and use the existing serial path by default. Particle preparation can write one output per input; preserve original particle order and owner-only RNG, texture binding and resource lifetime. Ground casters can write one optional output per original instance, compact in input order; typically too small to justify dispatch. Spatial lighting range is not wired: prove actual visibility callback and captured geometry read-only/reentrant before enabling; do not change index or shader math. Keep cascade fitting and static traversal under existing ownership; three cascade fits alone are unlikely to amortize jobs without measurements. Weapon System::draw mixes D3D updates and CPU work; material pulse RNG is mutable, so leave it owner-thread. GPU-bound HDR resolve/bloom and uploads are not CPU job candidates; no GPU timing measured.

Phase 08 must check cancellation/generation on owner after join and discard entire stale output, including disable, map/skin change, shutdown/resize/device loss; no job or borrowed scene data may outlive join. Helpers are stateless and hold no resources. Record task count, eligible items, fallback reason, queue/service/wait times using Phase 00/02 metrics; no runtime counters wired yet. No extra frame queued, no shader/asset edits, no Prelude to Chaos changes. Rollback: keep serial stage disabled (default); revert this PR to restore original inline formulas.

## Validation
Run from repo root:
```sh
cmake -S apps/tests/render_mt_vfx -B build/render-mt-vfx
cmake --build build/render-mt-vfx --config Release
ctest --test-dir build/render-mt-vfx -C Release --output-on-failure
```
Fixtures cover original map expansion vs split ranges, stable transparent tie order, empty/one/many emitters, density disable/re-enable and replacement inputs, particle age/fade/seed forwarding, ground caster inclusion/exclusion, split spatial samples vs direct serial calls. Synthetic test threads are not the production scheduler. Actual generation cancellation, seeded RNG sequence, native Windows build, runtime telemetry and visual parity remain unverified. Local git access failed DNS; GitHub connector cannot execute shell or CI, so these tests are authored but not executed. No FPS, latency, GPU-bound measurement or parity claim. Phase 08 integrates, Phase 11 captures; coordinator runs tests and reviews before merge. No self-merge.
