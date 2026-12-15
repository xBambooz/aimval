# Offline Competitive Low screenshot gate (Phase 07 starter)

Use Python 3.11+ with Pillow. From this directory run `python -m unittest -v test_compare` then `python compare.py C:/local/manifest.json --out C:/local/metrics.json`. Keep screenshots and manifests outside the public repository. No interaction with game processes. The operator attests ordinary SDR sRGB reference screenshot and manually matched camera/geometry. Only RGB PNGs with equal dimensions accepted. The reported SSIM is a single-window ROI measure, not full local-window SSIM. Delta E, masked pixel regions, native GPU and shader validation, exact settings matching and human review are outstanding; this is not a full parity gate.

Example manifest shape (illustrative only):
```json
{"schema_version":1,"capture_color_space":"sRGB SDR","reference_origin":"ordinary_screenshot","reference_build":"record actual","aimval_commit":"record exact SHA","settings":{"material":"low","resolution":"record actual"},"camera":{"map":"ascent","pose":"record matched pose"},"reference":"reference.png","baseline":"baseline.png","candidate":"candidate.png","rois":[{"id":"wall","rect":[100,100,200,200],"limits":{"max_luminance_mae":0.03,"min_global_ssim":0.95}}]}
```
Exit 0 metrics passed, 2 failed, other errors nonzero. No output overwrite. Run separately for each held-out view. Always separately verify native runtime, lighting correctness, essential effects and performance. Never attach RenderDoc to Valorant; use AimVal-only captures. Synthetic unit tests do not establish visual parity.
