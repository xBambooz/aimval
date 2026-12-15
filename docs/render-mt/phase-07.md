# Phase 07 — Experimental D3D11 deferred recording

Status: partial / independent implementation; portable policy test passed; native recorder and WARP fixture unverified; no live activation.
Base SHA: 499e5a4701badafd328c35d5468c4203f8889f2d (verified again immediately before branch creation).
Implementation/test head: dac84f2dacceeecc872e858452ea8cca2de52cac.
Branch: render-mt/07-deferred-recording; target: proper-multithreaded-rendering.
PR: [#82](https://github.com/xBambooz/aimval/pull/82) (draft).
Head at PR creation: bfb718ee1f908768d6a393dc365f0790164b5869.
Final note-only head recorded in PR metadata; no self-merge.

## Dependency and ownership

Phase 00 #75, Phase 02 #77, Phase 04 #81 were open when inspected. Read
Phase 00 README/config, Phase 02 RenderJobPool/JobRange and Phase 04 note.
Inspected existing module.cpp device creation, d3d11_renderer.hpp, upload_context.hpp,
static_map.cpp 2410–2585. No predecessor code copied, no renderer, shared build,
shader, asset, gameplay, settings or frame-pacing modifications.
Header-only module fits existing render include tree; no CMake registration conflict.

## Implementation

- engine/render/include/av/render/render_mt/deferred_policy.hpp: capability policy,
  bounded contiguous plan (32 chunks, 64 lanes maximum), fallback decision.
  DriverCommandLists and successful feature query are required, single-threaded
  device rejected. DriverConcurrentCreates is informational because creation
  remains on owner; driver support never overrides explicit validation.
- engine/render/include/av/render/render_mt/deferred_recording.hpp: query actual
  D3D11_FEATURE_THREADING and adapter description/driver version where available;
  format diagnostics for owner logging. Persistent deferred contexts per
  exclusive lane (including caller lane 0), allocate once per device generation.
  All chunks bind complete state from scratch, FinishCommandList(FALSE);
  failed callback/list or stale generation discards all lists before Execute.
  Failed finish/dispatch invalidates context pool after join. Execute in chunk
  ordinal order on immediate owner, TRUE restores existing immediate state;
  no serial retry after submission starts, including device removal.
  Record wall/service, Execute and total CPU ns, submitted list and packet counts;
  planned packet count is not actual hardware draws. No GPU timing on workers.
- apps/tests/render_mt_deferred: standalone CMake/CTest policy fixture and
  Windows-only WARP debug-layer fixture with full-screen synthetic triangles,
  reversed recording completion, deterministic ordered execution, viewport
  restoration, callback failure and stale/no-submit, reset and default-off.
  WARP explicitly bypasses driver command-list performance gate for fixture only.
  Actual CreateDeferredContext and FinishCommandList failure injection not yet
  exercised (invalid lane limit and synthetic incomplete-result policy covered).

## Phase 08 wiring proposal (blocked until predecessors merge)

Construct recorder on whichever thread owns immediate submission, not the game
thread by default. Read renderer.device()/context() only on owner, and query/log
describe_deferred_device(info) there. If owner changes, drain and reconstruct.
Do not use upload_context_mutex as a worker API. Do not set installed bit 16
before native parity and measured benefit; production initialize defaults false.
Use effective deferred_experimental mode and bit 16, explicit validated flag,
lanes=pool workers + 1 (bounded by max_record_lanes), and measured chunk size.
Phase 02 default min_grain=64/inline_threshold=128 is unsuitable for dispatching
at most 32 chunk indices; use a persistent appropriately configured pool with
min_grain=1 and low inline threshold, or an agreed Phase 02 scheduling adapter.
Do not create a pool or D3D context per frame. Dispatch contract is synchronous,
each index once and each lane exclusive:

    auto dispatch = [&](std::size_t n, auto callback) {
        pool.parallel_for(n, [&](const auto& range) {
            for (auto i=range.begin; i<range.end; ++i) {
                if (range.stop_requested()) break;
                callback(i, range.lane);
            }
        }, stop);
    };

Use Phase 04 complete/current packet output and Phase 00 can_publish after join.
Packet handles pin metadata only: owner must freeze immutable COM resource
references, material variants and constants, pin actual map/targets/shaders and
buffer lifetime through submission, and perform dynamic uploads before recording.
Select only large stable solid depth or opaque groups. No transparency, VFX,
queries, readback, dynamic maps, clears, pass-wide mutation or resource creation
inside callback. Rebind all shaders, IA geometry/index/topology, viewport,
targets, global and material constant buffers, SRVs/samplers, raster/blend/depth
states and stencil reference for each command list; never inherit previous
immediate state/material cache. First prove native bindings and hazards, do not
capture the baseline draw_batch lambda (mutates previous/stats/recorded_seen).
In particular static_map.cpp has separate SSAO/prepass streams, clear boundaries,
opaque material cache and subsequent transparent draw. Execute(TRUE) restores
the pre-list state, not last opaque state: owner must reset/rebind previous
material and appropriate state before legacy transparent pass. Keep original
profiler begin/end on owner; map actual submitted packet draw counts and existing
diagnostics only after successful execute. Do not change order or clears.
A failed list may use exactly one legacy pass only on serial_fallback; stale
requires rebuild/abort; device_lost routes existing recovery; invalid_owner is
an ownership error. No retry after any Execute. On reload/resize/device loss,
cancel, join, reset/release lists/contexts before resource destruction, advance
generation, recreate owner-side and leave stage unavailable if initialization
fails. No extra GPU wait or queued frame. GPU timing belongs to existing
owner-side profiler; report missing timing as not_available until correlated.

## Validation

Commands (from repository root):
    cmake -S apps/tests/render_mt_deferred -B build/render-mt-deferred -DCMAKE_BUILD_TYPE=Release
    cmake --build build/render-mt-deferred --config Release
    ctest --test-dir build/render-mt-deferred -C Release --output-on-failure

Executed locally on Linux GNU C++ 14.2.0 using byte-identical copies of the
three portable files (verified Git blob hashes 9901b8461edbc733149283b057efc009a4f270ee,
4affecfcd7bc7af2cf78cf2711b938c6b41330e6, c49075f3180218a7008601670f07fadc5aabe123).
Configure/build succeeded; CTest 1/1 passed. Only the portable policy was built,
not the native header. GitHub connector cannot execute CI; no Windows SDK/GPU
available here. Native compile, debug-layer WARP run, actual driver failure
injection, Phase 02 integration, native map trace, GPU timing, FPS, latency,
visual parity and allocation measurements are outstanding. WARP skip code 77
is not a pass. Phase 11 must measure hardware CPU record/execute/restore cost
and GPU/latency/visual parity; leave bit 16 off if slower or unverified.
Rollback: omit --render-mt or use legacy:0; no production call site installed.
