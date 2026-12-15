# Phase 07 — native regression gate (review candidate)

This augments the existing compare.py starter, without changing game or shader code.
Python 3.11+, install requirements-phase07.txt. All native inputs and reports
must live outside the repository. The gate validates supplied evidence; it does
not drive the game or acquire screenshots/telemetry automatically.

## Local reviewer steps

1. Fetch latest dev and integrated candidate, use separate clean Windows worktrees.
   Run cmake --preset release, cmake --build --preset release, ctest --preset release
   in both. Record exact commands, exit codes and hashed logs. Verify active HLSL,
   embedded shader bytecode and compiler manifest with the actual project tooling.
2. Capture ordinary Valorant screenshots only; use matching AimVal views and
   record exact installed build, assets, video settings, FOV axis, position,
   yaw/pitch and shared coordinate system. Do not attach tools to Riot.
   No rescaling, implicit color conversion, or automatic alignment. Review
   pose/geometry and color pipeline locally. Use RGB PNGs normalized to SDR sRGB
   D65; record the normalization path. Create binary grayscale PNG masks
   (255 included, 0 excluded) for reviewed static, edge, alpha, decal, agent,
   weapon and essential VFX ROIs. Exclude UI and unmatched geometry; use separate
   matched pose ROIs for dynamic objects. Never tune against holdouts.
3. Use a private importer checkout with the reviewed
   tools/validation/renderdoc/inspect_capture.py and report.schema.json.
   Run the importer's test_inspect_capture.py separately. In RenderDoc 1.39's
   compatible Python environment, run:
   python inspect_capture.py C:/private/aimval.rdc --origin aimval --event 123 --expect C:/private/rules.json --gpu-timing --out C:/private/replay.json
   Replace event 123 and rules with observed, reviewer-approved selections for
   baseline and candidate; never guess binding expectations. Use only AimVal
   captures. Record API, capture hash, replay report hash and pinned schema.
   Native replay compatibility remains to be tested.
4. Capture at least three independent 60-second runs per role at 1920x1080
   and 2560x1440, warm and cold, fixed route and 1v1 route. Use native CPU/GPU
   timing and frame records, without RenderDoc/capture overhead. Same device,
   driver, clock policy and route. Record cold reset and load time. Keep all
   traces local. Review outliers and any exceptions manually; this gate does
   not automatically waive the 5% budget.
5. Review every required native check and phase, including both settings UIs,
   stale inputs, migration, restart and device reset, plus agent visibility and
   essential effects. Prelude to Chaos is excluded from changes; verify unchanged.
   Expand representative remaining-map coverage with additional scene IDs
   prefixed map- and a reviewed all-map-coverage artifact. Save the suite.
6. Run python phase07_gate.py C:/private/suite.json --out C:/private/report.json.
   Exit 0 PASS, 2 FAIL, 3 BLOCKED. Output is exclusive-create. Inspect all
   per-test statuses and report hashes. A synthetic suite can never PASS overall.
   Only share a manually sanitized summary of status/counts; detailed reports
   contain private provenance and commands. Do not publish raw captures, masks,
   logs, shaders, or asset identities. Check current PR head and dev before merge.

## Manifest contract (schema 2)

All evidence objects are {"path":"relative/path","sha256":"64 hex characters"}.
Paths must resolve inside the private manifest directory; no absolute outside paths.
Each execution entry includes evidence, command (exact string), exit_code (integer).
Use an omitted entry for NOT_RUN; mismatched or invalid evidence is BLOCKED.
The suite contains schema_version:2, evidence_kind:"native" or "synthetic",
reviewer, builds:{reference:actual Riot build, baseline:40 hex commit,
candidate:40 hex commit}, settings:{reference:{...},baseline:{...},candidate:{...}},
assets:{reference:version,baseline:version,candidate:version}, visual:[],
benchmarks:[], renderdoc:{}, native_checks:{}.

Visual entries include scene plus execution fields; evidence is a case JSON
with scene, map, pose, holdout (boolean), resolution ([1920,1080] or [2560,1440]),
camera:{position:[x,y,z],yaw,pitch,fov,fov_axis:"horizontal" or "vertical",
projection:"perspective",coordinate_system:...}, color_space:"sRGB SDR",
alignment_review:"PASS", visibility_review:"PASS", threshold_review:"PASS",
captures:{reference:...,baseline:...,candidate:...}, rois:[{id,class,mask:evidence}].
Each capture combines an evidence object with camera, resolution, color_space,
color_path, build, asset_version, settings and origin ("ordinary_screenshot"
for reference; "aimval_screenshot" for AimVal). All matched provenance must
agree with suite and case. Minimum scenes are SCENES in visual_gate.py;
holdouts include haven-foliage and other-map-holdout. Review positions and
capture authenticity manually; hashes alone are not proof of native origin.

Benchmark entries include resolution, cache ("warm"/"cold"), scene
("fixed"/"duel") and execution fields. Evidence JSON contains evidence_kind:
"native", resolution, cache, scene, condition:{gpu,driver,clock_policy,route_id},
baseline and candidate each {commit,asset_version,settings,condition,runs:[...]}.
Run records contain duration_s, capture_overhead:false, cpu_ms, gpu_ms,
frame_ms (aligned numeric arrays), peak_vram_bytes, draw_calls, shader_variants
(positive integers); cold runs also load_ms and cache_reset. Median of
per-run p95 is compared for CPU/GPU/frame; report all p50/p95/p99 and worst
1% mean FPS (1000 / mean slowest 1% frame ms). No FPS claims from replay timings.

Renderdoc entries keyed baseline/candidate contain execution fields (evidence
may be the report), commit, report:evidence, capture:evidence, schema:evidence,
binding_review:"PASS". Schema pinned to the reviewed importer blob.
Native check entries keyed by NATIVE in phase07_gate.py include execution
fields, commit, reviewer, status. Evidence must be the actual run log or
review artifact. The gate cannot independently authenticate manual attestations.

## Metrics and limitations

CIEDE2000 from sRGB D65 Lab; linear Rec.709 luminance MAE; 7x7 uniform-window
SSIM with only full mask windows; fraction of pixels with any channel at 255;
edge gradient MAE within each mask. Alpha/decal metrics apply to composited
RGB, not recovered alpha textures. Report separately by ROI classification.
Proposed thresholds ΔE median <=3, p95 <=8, SSIM >=.95, luma MAE <=.03; candidate
luma and edge MAE cannot regress relative to baseline. Locally approve thresholds.
Neither screenshot similarity nor synthetic tests establish native parity.
CI uses authored fixtures only. Native capture automation, actual frame telemetry
export, shader manifest validation and end-to-end Windows acceptance are still
open and must be completed by the final local reviewer.
