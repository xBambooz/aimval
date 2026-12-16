# Phase 05 — CPU agent pose preparation

Status: partial / independent implementation; live parallel activation and native verification outstanding.
Base SHA: 499e5a4701badafd328c35d5468c4203f8889f2d.
Implementation head: 6803d221cf22d4c79395fb44329bc5ad2eeb6683 (before note).
Branch: render-mt/05-pose-preparation; target: proper-multithreaded-rendering.
PR: #80 — https://github.com/xBambooz/aimval/pull/80. Initial PR head: b83f07c01632f396020b99c0d73a67f8899c63bc; final note-only head is in PR metadata.
Phase 00 #75 and Phase 02 #77 were open; their contracts and PRs were reviewed, not copied.

## Implementation
- engine/render/agents/pose_preparation.hpp: shared native stage, matrices, pitch, head alignment, palette and muzzle socket functions. Native Renderer::draw uses the same functions in its unchanged serial ordering.
- engine/render/agents/pose_batch.hpp: bounded reusable result slots, duplicate actor ID rejection, immutable resolved pose input, one output per id/born, deterministic input order, cancellation/exception invalidation and frame/generation matching; counters requested/completed/cancelled/elapsed_ns. Missing rig yields a hole, never a prior pose.
- engine/render/agents/agent_renderer.cpp: extracted only existing math; GPU uploads, mutable gait/clip/face state, culling, x-ray cache and weapon resource loads remain submission-owner operations. Existing active palette entries computed in same order; inactive tail not overwritten.
- apps/tests/render_mt_pose: standalone synthetic C++20 tests. apps/tests/render_agent_tests.cpp: actual rig math and muzzle comparison against legacy sequence when local rig assets are present.
- 1P Viewmodel::Impl::prepare (2640 onward) mutates graph/procedural history and gun socket caches; public prepare/draw and late-camera/muzzle order remain serial. No gameplay hitbox, weapon asset, VFX, settings or frame-loop changes.

## Phase 08 hookup
After #75/#77 merge, instantiate ActorPoseBatch<av::render_mt::FrameKey> with explicit bounded capacity and keep it owner-local. Resolve existing animation decisions and copy the final Pose, position/yaw/scale/roll, pitch, head shapes, active inverse binds, id/born into ActorPoseRequest values on owner. Freeze the rig after add_clips; no mutable cache or GPU resources in worker capture. Dispatch with a generic lambda forwarding (n, fn, stop) to RenderJobPool::parallel_for; use compute_actor_pose on disjoint output slots. For small groups use serial path or configure pool grain/inline threshold for agent count, not map mesh count. Do not move x-ray or duplicate-ID animation evaluation across original order; duplicate IDs or over-capacity go through legacy before state is advanced. Preserve active palette tail semantics; apply output only to matching id/born and frame key, with Phase 00 can_publish. Keep owner-only model/face/gun operations and exact socket calculation/draw order. Join before releasing rig or resource generations; invalidate after resize/reload/device loss/shutdown. Do not retain result spans past prepare/invalidate. Stage::animation bit 4 remains unavailable until coordinator wiring/native parity. Omit --render-mt or use legacy:0 for rollback; current branch has no candidate dispatch installed. Counters can be reported by Phase 08/01; elapsed is group wall time, not summed worker service.

## Validation
From repository root:
```sh
cmake -S apps/tests/render_mt_pose -B build/render-mt-pose
cmake --build build/render-mt-pose --config Release
ctest --test-dir build/render-mt-pose -C Release --output-on-failure
```
Synthetic fixture covers deterministic frame/entity identity, serial vs two-thread results, missing pose, generation changes, small/empty batches, duplicate IDs, exceptions and cancellation. Native doctest covers sampled crouch/ADS transition, reload/equip overlays where present, roll, matrices, active palette and muzzle socket, missing rig and invalidated generations. Native test requires local rig.pack; a missing pack is a skip, not parity. Real death clip/inspect/rapid skin swaps, actual renderer state and full draw-input parity still require native integration and private assets. Test dispatcher is synthetic, not Phase 02 pool. GitHub connector cannot run shell/CI and local git DNS failed; tests authored but not executed. No FPS, native build, latency or visual parity claims.
