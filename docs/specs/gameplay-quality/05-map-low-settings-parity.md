# P1 — Map lighting and material fidelity to VALORANT all-low
Repro anchors: Bind B Long ground and Lamps walls; audit all maps. Native D3D11 material uploads, lightmap atlases and transforms live in engine/render/src/static_map.cpp and map_data.cpp.
## Implementation
- Build fixed camera/exposure/resolution capture suite; manually capture official game at all-low in permitted practice/custom mode, same map revision and views in AIMVAL. No process injection or Vanguard interaction.
- Audit authorized local FModel material instances, UV scale/offset, texture channel packing, normal encoding/green channel, tangent handedness (mirroring/nonuniform transforms), lightmap UV/atlas, linear/sRGB, compression, mipmaps, roughness/AO, vertex colors, decals and variants. Inspect available scalability configs and flags; FModel alone cannot prove runtime low-quality visibility.
- Isolate albedo/normal/tangent/roughness/lightmap/vertex color/depth/material-ID debug views. Fix shared importer/shader issues, not per-map paint-over or global brightness hacks. Calibrate direct/indirect lighting, fog, exposure, tone map and detail suppression against reference.
- Deterministically rebuild derived packs; no proprietary assets in Git. Track per-map material coverage, fallback counts, image metrics and human visual signoff. Preserve collision and p95 GPU budget.
## Gates
Bind B Long ground no degraded tiling/blur, Lamps walls no crushed/deep-fried shading, all maps capture pass, no missing materials or unintended high-settings effects. Before/after images and diagnosed root causes.
