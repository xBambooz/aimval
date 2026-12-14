# Phase 04 — render features (partial, review only)

Base: aimval dev 650d91888dee16956256b48133a6a630c4666f7e. Branch phase/04-render-features.
Importer repo Phase 01 seed PR is still open; no importer writes. This PR adds only standalone code, synthetic tests and proposals; no existing shader, manifest, descriptor, simulation or skin is modified.

## Evidence from current source
- CMake builds D3D11/DXBC shader library from engine/render/shaders/manifest.json. vfx/shader.inc is a separate older embedded copy; do not edit it as if it were the active shader.
- viewmodel.cpp resize uses D24_UNORM_S8_UINT DSV-only texture, potentially MSAA. It clears to 1 and uses perspectiveRH_ZO with 0.01 m near and 20 m far. World depth cannot be substituted; projections differ. Hardware LESS_EQUAL and no depth writes are used for translucent particles unless authored no_depth.
- system.cpp begin_hdr snapshots the existing color target (resolve if MSAA), clears an R16G16B16A16_FLOAT effect target and binds the original viewmodel depth. Draws emissive meshes then effects in descriptor order. Existing premultiplied ONE/INV_SRC_ALPHA blend (additive output alpha 0), five bloom levels, threshold/knee, AgX and sRGB output in vfx.hlsl. Existing UV distortion is not scene refraction.
- scene_target.cpp uses R8G8B8A8_UNORM color. The background is not a full linear HDR scene; current composite uses a hybrid AgX/linear attenuation. No claim of correct Unreal exposure or full-scene HDR. Do not change legacy look or apply global bloom changes.
- skin_fx.cpp uses separate straight-alpha/additive blends and depth states; it must not blindly consume premultiplied output.

## Delivered
- CPU reference for finite perspective depth reconstruction (normal and reverse Z), soft fade and pixel displacement clamp. Reference rejects invalid required data and disables fade at zero.
- Opt-in D3D11 single-sample D24 depth snapshot adapter, with resize and stale-view invalidation. Caller must unbind conflicting views. CopyResource cannot report failure directly; D3D debug-layer and actual device validation pending. MSAA is explicitly unsupported.
- HLSL helpers for depth fade and bounded refraction with shifted foreground rejection. Refraction needs a separate immutable linear scene snapshot and linear output target, not the current effect-only overlay. No ordering or pass scheduling is wired.
- Proposed capability contract for Phase 3/8/10; runtime flags remain false for new features. No canonical schema revision. Existing HDR/bloom flags are source observations only.
- CPU test covers same-plane intersections, behind geometry, full visibility, large/zero fade, reverse projection and invalid inputs, clamp/zero resolution/one-pixel resolution. Actual depth-space mismatch must be prevented by the caller, not inferred from a number.

## Verification
Portable C++ reference locally passed:
```
g++ -std=c++20 -Wall -Wextra -Werror -pedantic apps/tests/render_features_reference_tests.cpp -o /tmp/phase04-tests
/tmp/phase04-tests
```
Not run: Windows compile, DXBC shader compile/reflection, GPU/debug layer, visual fixture/resize/MSAA, HDR/overbright/sRGB capture, Prelude screenshots, GPU/CPU timing p50/p95, importer regression (source seed pending). No Windows or DX shader toolchain here. No active rendering path changed; idle cost of this unhooked code is zero, enabled cost unknown.

## Integration gate
1. Owner/Phase 6 approve an adapter call at the existing effect pass boundary (after opaque 1P depth, before effects, only for active material requests). Phase 3/8 agree on proposed units, slots, validation, per-material request and missing-data behavior. Bind same projection and viewport; never feed world depth to viewmodel effects. Keep hardware depth testing; multiply both premultiplied RGB and coverage by fade. Unbind SRV before resize/copy.
2. Compile new helpers as opt-in shader variant; do not change existing shader variant or manifest until owner coordinates. Supply separate MSAA depth policy/implementation before enabling for MSAA. Validate D24 copies on Windows; alternatively allocate typeless DSV+SRV and use read-only DSV after approval.
3. Refraction requires a non-aliasing scene-color source, linear target, proper ordering among transparent objects, and depth-aware edge sampling. Existing pre-effect background may only support an explicitly approximate opaque-only mode after conversion; do not advertise general refraction. No full-screen pass when inactive.
4. Create synthetic scene with opaque plane, intersecting quad, foreground silhouette, overbright patch, sRGB swatch. Run fixed capture with 1P projection, zero/large fade, resize, feature off, MSAA and ordered translucency. Compare Prelude fixed screenshots without descriptor changes. Measure paired CPU/GPU p50/p95 (same resolution, AA, scene, warm-up and exposure) for Phase 12.
5. Request from Phase 3: actual material depth fade distance and units (including scalar parameter overrides), Refraction mode/IOR or pixel-normal offset inputs, normal/texture color space, blend mode, opacity and emissive values. From Ryan: reference glow, smoke intersection and heat/water distortion clips with matched exposure. No raw assets needed in Git.

Status: partial implementation, not runtime-ready. Keep strict requests unsupported until actual pass validation. No merges.
