# Phase 02 — Persistent render jobs

Status: implemented independently; portable tests authored but unexecuted; telemetry integration partial; native verification pending.
Base SHA: 499e5a4701badafd328c35d5468c4203f8889f2d (verified integration head at branch creation).
Implementation head before this note: b1c95794bcbc9f19ee02f24bdc15c277cc339900.
Branch: render-mt/02-render-jobs; target: proper-multithreaded-rendering.
PR: #77 — https://github.com/xBambooz/aimval/pull/77. Initial PR head: 4c43e4923ceaf0e8037205dceead7af41363cdf5; final note-only commit SHA is in PR metadata.

Phase 00 PR #75 was open, not merged. Its contracts and telemetry headers were inspected; no predecessor files or Phase 01 profiling files copied or modified. Baseline existing apps/client/render_thread.hpp is a single frame submission owner, not a worker pool. Loading/upload synchronization is not a worker API.

## Implementation
- engine/render/include/av/render/render_mt/render_jobs.hpp: persistent CPU workers; fixed ring queue; synchronous frame-scoped parallel_for; deterministic contiguous range indices; caller participates and handles overflow; explicit worker count and thresholds; lane-local reusable byte scratch; mutex-based completion and visibility; cancellation via Phase 00 FrameCancellation token and private shutdown flag; nested dispatch and shutdown from callbacks rejected; exceptions propagate after draining. A callable must not block waiting on other tasks and must eventually return.
- apps/tests/render_mt_jobs/{CMakeLists.txt,render_jobs_tests.cpp,render_jobs_bench.cpp}: standalone C++20 test and synthetic benchmark, no engine dependencies.
- No shared CMake files changed while Phase 00 owns test registration. Phase 08 can add_subdirectory(render_mt_jobs) from apps/tests, use RenderJobPool as a persistent coordinator member, pass FrameCancellation::token(), check can_publish on owner after join, and stop/drain before resource invalidation. No live flags or settings changes. Rollback: do not instantiate pool; zero workers is synchronous serial execution.
- Explicit worker default zero; no pinning. Benchmark sweeps 0/1/2/3/4/6 workers. Choose worker count on native evidence, not utilization.
- JobMetrics exposes task/executed/skipped counts, peak queue depth, service/queue/wait ns, inline and overflow counters. apply_job_metrics maps timing fields to Phase 00 WorkSample; service and queue times are summed across jobs, wait is final owner blocking time. Extended counter serialization remains with Phase 01/08 (WorkSample currently has no matching fields).
- Queue, worker handles and scratch allocate at construction, not per dispatch. Group mutex/CV and exception machinery may allocate on some platforms; allocation-free steady state is NOT yet measured. Scratch cannot escape the callback; immutable input and disjoint output are caller obligations. No GPU access, extra frame queue, changed latency markers, or changed gameplay/assets.

## Validation
Run from repository root:
```sh
cmake -S apps/tests/render_mt_jobs -B build/render-mt-jobs
cmake --build build/render-mt-jobs --config Release
ctest --test-dir build/render-mt-jobs -C Release --output-on-failure
```
Run av_render_jobs_bench from the build directory (Release subdir on multi-config generators). CSV is synthetic CPU work, not engine FPS or latency.
Tests cover zero/odd/tiny/large sizes, repeatability, no duplicate or missing jobs, visibility of disjoint writes, scratch reuse, exception recovery, nested dispatch rejection, pre/during cancellation, bounded saturation, active shutdown with zero and multiple workers, repeated construction and stopping.
GitHub connector cannot execute shell/CI; local git DNS failed. Tests and benchmark not executed. No Windows build, native GPU run, allocation measurement, latency, FPS, or parity claims. Coordinator should run portable tests and sanitizer stress, measure allocations and synthetic benchmark, then native Windows integration. Phase 08 owns live integration; no self-merge.
