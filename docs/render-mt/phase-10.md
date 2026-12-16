# Phase 10 — regression and acceptance gates

Status: **partial / portable synthetic implementation tested; native acceptance blocked**.
Integration base: 499e5a4701badafd328c35d5468c4203f8889f2d.
Worker: render-mt/10-regression-acceptance.
Tested source implementation head: 386f7195a33fba670b9309c042fd74863eb55081.
The final PR head and link are in PR metadata; this note cannot contain its own commit SHA.

## Contract and ownership

Reviewed Phase 00 #75, Phase 01 #76, Phase 08 #83 and Phase 09 #84; all open at inspection. Reused Phase 01 manifest/analyzed report schema v1 (including raw steps arrays, effective settings, invalid_reasons and run metrics); Phase 08 ScheduleResult fields/status and five CPU-node masks; Phase 09 marker order/owner semantics and actual admitted CPU backlog concept. No predecessors copied or merged. Phase 08 CPU node masks are not Phase 00 installed-stage masks. No runtime capture adapter is installed by this phase.

New files only: tools/render_mt/render_acceptance.py, test_render_acceptance.py, render_acceptance_visual.py, test_render_acceptance_visual.py, this note and a narrow CI workflow. No engine, assets, input, queue, shader, settings/default or dev edits.

## Run the portable tools

    python -m unittest discover -s tools/render_mt -p 'test_render_acceptance*.py' -v
    python tools/render_mt/render_acceptance.py bundle.json
    python tools/render_mt/render_acceptance_visual.py baseline.rgb.json candidate.rgb.json --heatmap diff.ppm

Exit codes: 0 diagnostic PASS, 1 FAIL, 2 BLOCKED. Native acceptance and activation are always BLOCKED in this version regardless of diagnostic results. A synthetic PASS is not an acceptance of the engine. For visual comparison the input is decoded RGB8 JSON {width,height,rgb,metadata}; rgb is flattened row-major RGB; metadata must match scene, camera_replay_sha256, resolution [width,height], fov, animation_seed, animation_time, asset_sha256 and settings_sha256. Exact by default; nonzero --tolerance needs --justification, and even within tolerance any changed pixels require review and return BLOCKED. Heatmap is binary PPM red-channel maximum RGB delta; raw images remain local. Native screenshot decoding and capture are Phase 11 work.

## Bundle format (proposed adapter, not a new runtime schema)

Root: schema_version=1, kind=synthetic/warp/native_hardware/physical_latency, cpu_backlog_bound (actual admitted CPU frames), checks (CHECKS names in script; true/false/null), baseline and candidate. Each side: mode (legacy_threaded, legacy_single, parallel_cpu, parallel_deferred), manifest (copy Phase 01 manifest; additionally resolution, fov, camera_replay_sha256, animation_seed, animation_time, asset_sha256, latency_method), runs (all declared Phase 01 analyzed run JSONs in order). Extend each run with pair_id=1..N, fallback boolean, and metrics critical_path_ms, gpu_ms, latency_median_ms, latency_p95_ms only from verified measurements. Extend frames with cpu_backlog and for candidate schedule={status,serial_nodes,dispatched_nodes,completed_nodes}. Unavailable fields are null or omitted; never synthesize native values. Pair IDs must not be cherry-picked. Effective present/lag/Reflex settings match, with pipeline alias excluded; candidate assumed threaded submission (explicit owner mapping still needed at integration). Run metrics are supplied by the adapter, not independently recomputed by this draft; use Phase 01 analyzer against raw traces and audit correspondence before native review. Use the fixture in test_render_acceptance.py for an example synthetic-only bundle. Checks are declarations, not evidence verification.

## Policy

At least three paired runs. Median of paired signed degradation, with maximum observed absolute deviation from that median as a conservative noise band (not a confidence interval). PASS only when the entire band fits the threshold, FAIL when the entire band exceeds it, otherwise BLOCKED. FPS and 1% low decline >3%, p95/p99/p99.9 frame time, critical path and GPU time increase >3%, and comparable latency median/p95 increase >0.25 ms are gates. Meaningful CPU-bound target: >=5% FPS increase or p99 reduction outside observed noise; CPU-bound qualification requires native evidence. Fixed proposed thresholds, no override implemented. Fallback blocks gain claims; this draft treats observed fallback as a diagnostic FAIL, so GPU-bound/low-core fallback needs a separate nonregression evaluation, not a candidate activation. No stage-specific automatic acceptance: run one bundle per requested stage configuration and review the explicit rollback recommendation.

## Phase 11 runbook (all steps below not executed)

- Coordinator first reconciles and integrates #75–#84 and this draft; use isolated pinned baseline/candidate worktrees/build dirs. Record full source SHA, executable hash, driver, hardware, asset manifest, settings hash, exact commands, cap, Reflex, lag, resolution/FOV, deterministic camera/animation replay and map. Keep raw files local. Build native Release and run existing tests and portable suite.
- Use Phase 01 render_baseline.py capture with identical --settings, --scene, --hardware, --driver, --warmup, --duration, --frames, --runs (>=3), --build-sha and executable per build. Supply existing real-time scene arguments after --; do not use fixed-step/offscreen benchmarks as real-time evidence. Separate baseline legacy --pipeline valorant and --pipeline lowest; compare against same threaded pacing candidate only once available. Candidate request via --candidate-arg=--render-mt --candidate-arg=cpu_parallel:15, or deferred_experimental:31 only when supported; rollback via legacy:0 or omission. Do not assume these stages are installed. Alternate paired run order on the same hardware; retain all runs and exclusions. Capture across Ascent/Haven, CPU-bound, GPU-bound, low-core, online/offline, load/menu/reload/resize/focus/device-loss/shutdown, Reflex Off/On/Boost and unsupported GPU.
- Reconcile Phase 01 actual raw frame ID coverage, warmup/exclusions, settings and SHA provenance; integrate Phase 08 schedule output, actual installed/requested/effective stage masks, Phase 09 backlog, actual owners, fallback and native marker/sleep errors. Distinguish CPU admitted frames from GPU/DXGI queue; independently prove unchanged bounds and no input moved earlier. Verify GPU query validity/frame association, critical path and physical input-to-photon using repeatable hardware measurement; do not substitute driver markers or CPU timing for physical latency. No missing mandatory metrics, unsupported GPU or invalid capture can pass native acceptance.
- Visual review matched captures, draw/pass ordering, deterministic replay, no new D3D11 debug errors, races, stale generations, hangs, resource lifetime or shutdown regressions. Compare WARP correctness separately from native GPU performance. Keep defaults unchanged until Phase 11 evidence and coordinator approval. Run each stage in isolation before combining; if FAIL, roll back stage and rerun legacy; if BLOCKED, retain legacy and resolve evidence. No claim of Riot implementation parity.

## Tests executed

Linux Python portable source copies: 12/12 unittest tests passed, including paired regression/noise/missing data, invalid frame IDs, marker owner/order, schedule masks/cancellation, backlog/fallback, visual exact/tolerant/mismatch and CLI heatmap. Four Git blob hashes matched local tested sources:
- render_acceptance.py f1e8a9e8913fba41a0757c4b75b895e531f4c763
- test_render_acceptance.py a2bf8310fcf28714ce7b252ca825795401eb961d
- render_acceptance_visual.py a3754c2117cadba9c854f9b75d6f783035ca7e1b
- test_render_acceptance_visual.py 237d8c6a36bc7569f825cd4decc04be6d34eee5a

CI workflow authored but its remote execution has not been verified. No full repository checkout/native build, GPU or physical latency measurements, hardware captures, deterministic live replay, stage activation, or native acceptance tests performed. Dependent adapter, provenance/metric reanalysis, stage-mask telemetry, GPU-bound fallback handling and native lifecycle validation remain blocked; Phase 11 owns completion. No merge.
