# P1 — Prove map VFX load and render in gameplay
Observed: engine/render/src/static_map.cpp constructs MapVfxSystem and owns draw resources; engine/render/src/map_vfx.cpp updates it. Code existence does not establish actual asset presence or draws.
## Implementation
- Trace authoring/export/pack manifest through load, placement, materials/textures, spawn/update, density, culling and actual D3D11 draws in drills, solo, online and map transitions.
- Add opt-in per-map counters: discovered/supported/unsupported/loaded/active/culled, emitted particles/draw calls, missing dependencies and reasons. Validate known low-settings-visible effects against official manual reference; don't enable high-only clutter indiscriminately.
- Seeded fixed camera/time screenshot/video and RenderDoc draw proof; cover map changes, hot reload, reset, device recreation, PVS and settings. Distinguish deliberately hidden effects from broken ones.
- Coordinate with ongoing weapon/Cascade importer; reuse only proven compatible schema/runtime.
## Gates
Known low-visible effects visible in every relevant mode; no silent empty manifests, diagnostics explain unsupported/missing assets, no leaks or frame time regression.
