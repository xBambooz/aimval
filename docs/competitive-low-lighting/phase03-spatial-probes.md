# Phase 03 candidate — spatial ambient probes

Base dev: b4d063677acbf31a7492c820afc8dcfa68eb1e86. Importer tree inspected: 71ad7a73a4209f9caa02663aecec4c73ed9ebc81. No native map volumetric lightmap package/layout identified from repository path census; authorized local map data was unavailable. This is an approximation from the existing baked surface atlas, not reconstructed UE volumetric SH. No sky occlusion invented. Existing atlas decoder semantics are retained pending Phase 02 verification.

The scene-local sparse 2 m cell index selects up to eight representatives per cell; queries are bounded to 343 cells, 32 sorted candidates, four visible contributors, 6 m reach. An opaque render-geometry BVH rejects cross-wall candidates; missing candidates yield invalid and use existing shader fallback. Alpha-tested/blended geometry is not a verified occluder. Room/portal IDs are not available; line of sight is a conservative substitute, not proof of complete room separation. Sampling is in renderer world metres. The viewmodel uses existing camera-eye convention (reference sample point unverified). Exact stationary-eye cache, no motion smoothing. No GPU layout changes. Existing Prelude family uses the original constants; developer rollback macro AV_COMPETITIVE_LOW_LEGACY_LIGHTING disables the new route; coordinate with Phase 01 flag before merge.

Limitations: 3P agents and 3P weapon sampling not wired yet; the shared StaticMap::spatial_lighting API is intended for Phase 06 integration. Existing legacy surface sampler is still evaluated for the excluded skin and rollback; cache avoids repeated stationary reads, but moving-frame overhead and map-load BVH cost must be profiled. Candidate cutoff may cause discontinuities. No native probe data, authored room boundaries, real map captures, Windows build, memory profile or CPU comparison available. No shader bytecode regenerated because no shader source/binding changed; native consumer remains untested.

Portable synthetic test command:
`c++ -std=c++20 -O2 -Iengine/render/include apps/tests/spatial_lighting_probe_standalone.cpp -o probe-test && ./probe-test`
Test uses an ideal visibility callback, not the engine BVH; native two-room BVH and real Ascent/Haven fixtures still required. Test execution not performed on this connector-only checkout.

Do not merge before local Windows reviewer verifies compilation, integration with Phase 02/06, shader route, Prelude exclusion, actual wall/doorway tests, stationary and moving cost, and captures.
