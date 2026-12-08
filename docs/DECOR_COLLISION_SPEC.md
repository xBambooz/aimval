# Small decoration props should not lift the player

Ryan's report (8 Dec 2026): small props on the floor (rocks, debris) collide with the player and push them up. In VALORANT they do not.

## What the code does now

- Map collision loads from the map pack: `engine/net/src/map_assets.cpp` 125 `sim::CollisionWorld::load_map(path)`, built in `engine/sim/src/map_collision.cpp` and `collision.cpp`. Movement in `engine/sim/src/movement.cpp` steps up over low geometry, so a small prop under the capsule raises the camera.
- Since 8 Dec the upstream movement values apply (the valorant.json overlay was removed), so step height and capsule match upstream.

## Investigation

Investigation in progress: `CollisionWorld::load_map` expands the sidecar's `walkSets` and
combines them with eligible render triangles through `filter_terrain_art`. The art loader
excludes the sidecar's `noCollision` names. The pinned Ascent and Sunset sidecars both use
the `pawn` walk set and contain 2090 and 2082 exclusions respectively. For example, the
Ascent pebble instances `Gravel_0_PebblesRocksSmall__c506` through `__c510` are already
listed as excluded. This does not identify the reported colliding props or prove their cause.

Two scripted Ascent routes completed with pinned collision data. The debris route recorded
128 ticks from y=4.000 to y=4.147 m, near unexcluded `Rubble_3_RoofDebrisA__c2435` and
`Rubble_3_RoofDebrisB__c2438` render bounds. The fish route recorded 128 ticks from
y=1.000 to y=1.125 m near unexcluded fish meshes. Bounds overlap does not prove a contact;
compare the same routes with the candidate instances excluded before attributing the rise.
Logs and the bounding-box diagnostic are under `build/validation/decor-collision/`.

The locally cached VALORANT 13.09 `Rubble_3_RoofDebrisA` BodySetup reports `BlockAll`
and complex-as-simple collision, so its name or size alone cannot justify excluding it.
The cached `ARubble_0_BrokenTilesA` BodySetup reports `NoCollision`; all 13 matching
Ascent GLB instances are absent from the pinned sidecar's `noCollision` list. Their
component-level overrides and the effect on the reported walk have not been verified.
The cached `Fish_0` BodySetup also reports `NoCollision`, and the nearby
`Fish_0__c3085` and `Fish_0__c3086` instances are not in that list. The full bounded
metadata inspection is in `build/validation/decor-collision/source-collision-metadata.log`.
The fish route reaches its maximum height at z=19.291 m, within the x/z bounds of
`Fish_0__c3086`. A bounds match does not distinguish that mesh from adjacent collision.
The headless movement trace runner replayed the same 128 forward ticks with and without
`Fish_0__c3085` and `Fish_0__c3086`. Maximum rise was 0.125492 m with them and
0.000100 m without them. Both controls omit the surface table to avoid a stale triangle
count when exclusions change. This confirms those art meshes cause the rise in that
route; the cached mesh default is `NoCollision`, while actor overrides remain unchecked.
The two trace summaries are `trace-baseline.log` and `trace-excluded.log` in the same
validation folder. Their test exits are 1 because the synthetic tape uses dummy x/z
expectations; compare the reported `player.position.y` maxima.

Implementation constraint: `walk_surfaces` validates its baked triangle count against
the expanded art. Adding names to `noCollision` before surface decoding makes that
table stale and silently falls back to unlabelled surfaces. A production fix must retain
the original triangle-to-surface alignment while removing the selected art triangles.

1. Find which meshes go into our collision (the pack's collision blobs and how the map importer chose them) and whether upstream uses the same set. Check upstream's map loader and collision build in the bundles (`app/site/next/js`, search for collision, BVH, `noCollision`, `Collision`, `BlockAll`, `NoCollision` profiles) and its 1.4.x "Less stutter from movement and collision" change in CHANGELOG.md.
2. Check how VALORANT marks decorative meshes in the local extraction (collision profile names such as NoCollision or OverlapAll, `bUseComplexAsSimple`, or no simple collision on the static mesh) through repo tooling only (tools/asset_index, the valorant-assets MCP). Never touch VALORANT, the Riot Client or Vanguard.
3. Reproduce: walk over three known props on Ascent and Sunset with the scripted walk on `--monitor secondary` and log the camera height per tick.

## Change

1. Exclude meshes VALORANT does not collide with from the player collision world, by the same rule VALORANT uses (collision profile or missing simple collision), when building or loading the collision world. Keep them for bullets only if VALORANT keeps them for bullets.
2. If upstream already filters them, port its rule exactly instead.
3. Same collision for drills, Duels and the game server (server and client must load the same filtered world, or prediction will fight the server). Bump the protocol or map data version if the server needs new data.
4. Re-run Duel scene validation after the change (docs/DUEL_SCENE_COVERAGE_SPEC.md), since spawns on props may now pass or fail differently.

## Verification

Camera height logs before and after over the same props, captures under build/validation/decor-collision/, and the movement and collision tests passing.
