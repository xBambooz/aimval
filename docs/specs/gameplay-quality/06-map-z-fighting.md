# P1 — Remove distance-dependent map texture fighting
Observed: engine/render/src/map_data.cpp:318 already documents overlapping variants with different baked lightmaps/tints causing z-fighting; existing dedup is a starting point, not proof of current coverage.
## Implementation
- Capture fixed camera sweeps at multiple distances/angles, Bind and other maps. Inspect AIMVAL only in RenderDoc, using depth/material/object IDs and draw calls to locate competing surfaces.
- Distinguish duplicate variants/instances, intended decals, coplanar mesh, LOD overlap, depth precision. Audit dedup keys/transforms/atlas/material and LOD choice. Never globally bias geometry or delete solely on AABB match.
- Choose canonical visible variant from source metadata/low-quality rules; explicit decal depth/layer policy for intended overlays. Change projection precision only when measured.
## Gates
Synthetic duplicates, coplanar and intended overlays, mirrored and LOD regression tests. Camera sweep image diffs and map-wide duplicate report; no distance flicker, holes, missing decals, collision changes or frame-time regression.
