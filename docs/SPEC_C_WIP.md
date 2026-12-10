# Spec C 2026-12-09c, work in progress

Branch t3/render-stability-c (WIP, nothing merged to dev, nothing verified end to end).

## C1 shadow pop
- Offscreen A/B (ascent, 120 fps, 180 frames, forward walk): base, cascade_reuse=0, caster_cull=0, depth_stream=0, no far cache, no cascades all give identical step stats. Cascades are engaged (4 shadow passes; 1 with --no-shadow-cascades). The pop did not reproduce offscreen, so no cause is established.
- Added render_ab switch `caster_cull` (default on) in static_map.cpp.
- Next: reproduce live (--auto-walk, PrintWindow sequence), then A/B each switch.

## C2 blur and jitter in third person (DONE, see below)
- Code fact, not a verified cause: devtools frame_loop builds the 3P self model from the latest tick state while the camera uses an interpolated pose.
- Added MovementPose::crouch, MovementRules::interpolate fills it, OnlineSession::render_pose(alpha) and DrillSession::render_pose(alpha). The devtools frame_loop edit and the trace A/B are NOT done.
- Added a MovementRules interpolation test for feet and crouch. This does not exercise the session accessors or establish the jitter cause. The before trace, devtools change, after trace and secondary-monitor capture remain required.

## C3 decor collision
- tools/map/generate-decor-collision.py: a mesh with a solid profile but no simple collision (no AggGeom and not complex-as-simple) becomes ignorePawn; glob now *_Art*.json. data/map_decor_collision.json regenerated (jam +51, triad +20, others more). Built and loads.
- aimval_tests --walk-spot <collision.json> x y z yaw_deg ticks [unfiltered] added in apps/tests/sim_trace.cpp.
- Open: Lotus A tree rocks (Rock_5_SmChunkB, ISM instances with stripped export, mesh is complex-as-simple) are not covered; walk traces there showed at most 0.12 m rise. Haven C cable not identified (Tech_4_RebelExposedCableA is complex-as-simple, at -137,11.7,-24, not near C site). Lotus C mound rubble was already ignorePawn.
- Not done: before/after rise traces, unit test, --check-scenes counts, server redeploy (required once merged).
- Added a Python classification test for BlockAll with and without simple collision. This is not the requested real-map instance test. The trace runner was added in the WIP, so compare against baseline collision rules with the same trace runner. Do not merge the WIP until map-specific evidence and scene counts are complete.
- Release --check-scenes on repository drafts: infinity 14/14, ascent 13/13, duality 14/14, rook 13/13, triad 13/13, port 14/14, jam 16/16, pitt 8/8, juliett 10/10, bonsai 14/14, plummet 14/14. These are not website scene counts and have no comparable baseline yet. The main checkout Release test binary did not recognize --check-scenes and started the normal test suite; it was interrupted.

## C4 refocus hang
- Evidence only: Application Hang events for aimval.exe including 2026-12-09 21:29 on 0.1.0-dev.de793c989f11 (after the earlier fix); installed logs have no watchdog lines, so the hang is outside the covered waits. Candidate untested: latency.configure on focus change in frame_loop.cpp. No repro or dump yet.

## Update 2026-12-10

C2 is finished and landed: render pose accessors on dev, the frame_loop self model change on the private devtools branch. Trace and frames: build/validation/blur-3p.

C3: added `aimval_tests --scan-floor <collision.json> x0 z0 x1 z1 step` and `--walk-points <collision.json> <points> <ticks>` (sim_trace.cpp). Compare rule sets with `AIMVAL_DECOR_COLLISION_FILE=<origin/dev json>` for the before run. Results in build/validation/decor-collision (cmp.py). Whole map walks, 40 ticks, 4 headings: jam 300636 walks, 11156 rise >= 5 cm with dev rules, 536 of them below 2 cm with the new rules; triad 183220 walks, 12327 rises, 6 fixed. The named spots are NOT located: scenario coordinates do not map to map coordinates reliably, so no walk near the Lotus A tree rocks, the Lotus C long mound or the Haven C cable is proven fixed. Do not merge the data and generator change until each named spot has a located instance and a before and after walk, and the 536 jam changes are spot checked (rises up to 1.4 m changed, which may be legit geometry).
Next for C3: from FModel exports find the actors by name near each spot (tools/fmodel_inspect.py on the level JSON, ISM transforms), put the pawn on them in map coordinates, run walk-points on a 3 m grid around each.

C1: still no repro. Next: live repro with `--auto-walk strafe` on Lotus or Ascent, frame dump at 240 fps, luma diff over a shadow crop, then A/B caster_cull, cascade_reuse, depth_stream, far cache.
C4: still no repro or dump. Next: PostMessage refocus sequence script on the secondary monitor after 10 minutes inactive, procdump -ma on a hang, read all thread stacks; first suspect latency.configure on the focus change in frame_loop.cpp.

## Update 2026-12-10 (C3 landed)

Cause found for the generator gap: Instanced static mesh actors (2000+ per map set) export no `StaticMesh` or `BodyInstance`, so `tools/map/generate-decor-collision.py` never classified them. It now takes the mesh asset's own BodySetup, found by the actor's base name (`classify_collision(profile, enabled, None, profile, simple)`), and has two new lists, `noCollisionIsm` and `ignorePawnIsm`, for GLB nodes named `<mesh>#<id>` without `__c` (read in `terrain_load.cpp`). Inputs: `Extract.exe json` of the 11 maps' `*_Art*.umap` and of every mesh package named in the GLBs (build/tmp/decor-umaps, git-ignored).

Named spots, max rise attributable to each instance (rise with the mesh minus rise with the mesh ignored, same walks, 40 ticks, 4 headings, 0.5 m floor grid; dev rules vs new rules, build/validation/decor-collision, `attr.py`):
- Haven C site back: `Rocks_2_GroundAlphaB` (IgnoreOnlyPawn, was solid for its `#id` instances) 0.168 m on 81 walks before, 0.003 after. `Tech_0_CargoStrapSingleA` is BlockAll complex-as-simple and causes at most 0.004 m. The `Tech_4_RebelExposedCableA` cable is not near C site.
- Lotus C mound: `Prop_0_VinesTechCablesLeafsA` 0.102 m on 4 walks before, 0 after (now ignorePawn: BlockAll without simple collision). Rubble tiles and pots there cause 0.
- Lotus A tree: `Rock_5_SmChunkB` causes 0.000 m. `Rock_6_CoverBlockB` causes up to 0.085 m on 10 walks and is BlockAll with complex-as-simple in VALORANT's data, so it stays solid (rule: a mesh blocks the pawn only through simple collision, AggGeom or complex-as-simple, and the profile must block Pawn). Ryan to confirm whether the cover blocks are the "rocks".

The remaining region maxima (0.67 m at the mound, 0.37 m at Haven C) are shell geometry (ramps, steps), not decor. One flip: `Shell_0_AtkSpawnPlungerVineB` (BlockAll, no simple collision) is now ignorePawn, so 4 walks at (49.6..51.1, 10.6, -56) heading 180 pass a vine and climb the roof slope behind it (0.626 m, a surface, not decor).

Scene counts: `--check-drafts` 143/143 before (dev rules via AIMVAL_DECOR_COLLISION_FILE) and 143/143 after. Test `Haven Rocks_2_GroundAlphaB instances use the mesh's IgnoreOnlyPawn profile` passes (maxY 2.01) and fails with the dev rules (2.171). `check.ps1 -Fast`: 573 of 576 pass; the 3 failures are `all Duel weapons have 3P packs`, `map PVS never culls` (both known) and `D13 scene result records first shot` (fails identically with the dev decor rules; not caused by this change). Bullets: NoCollision meshes leave the projectile world too (art triangles are stripped before the projectile world is built); IgnoreOnlyPawn and pawn-only meshes stay for bullets. Game server and lobby redeploy required (same collision world).

## Update 2026-12-10 (C4 refocus hang, no repro)

- Repro: `tools/focus-repro.py` (decoy window takes foreground via AttachThreadInput, then SetForegroundWindow(game), plus posted WM_MOUSEACTIVATE, WM_NCLBUTTON*, WM_ACTIVATEAPP, WM_ACTIVATE, WM_SETFOCUS; WM_NULL ping for 8 s, hung = 5 failed pings or IsHungAppWindow; comsvcs MiniDump on a hang). `tools/focus-repro-matrix.sh` runs the matrix. No real input is used.
- Result: menu and Solo Duel (ascent), borderless and windowed, 10 of 10 cycles each (15 s idle), worst ping 3 to 10 ms, no hang. Two cycles with 600 s idle (solo borderless): worst ping 30.7 ms, no hang, client-error.txt absent. Logs: build/validation/focus-hang-2/.
- Not covered: drill mode (no CLI entry, `--play-test` forces no_activate), exclusive fullscreen (the client has no SetFullscreenState or ResizeTarget path, so it does not exist).
- procdump is not installed (not installed by me); the script uses `rundll32 comsvcs.dll, MiniDump <pid> <file> full`. No dump was taken because nothing hung.
- Unproven suspect: `latency.configure` (NvAPI_D3D_SetSleepMode) on the main thread at every focus change in frame_loop.cpp while the render thread calls NvAPI_D3D_Sleep. Not changed, since no stack shows it.
- Windows logged 6 Application Hang events for aimval.exe (2026-12-08 13:45 to 2026-12-09 21:29), none with stacks.

## Update 2026-12-10 (C1 map shadow pop, fixed)

Repro: rook, `tools/render/shadow-pop-capture.ps1 -Map rook -Spawn '19.1,4,-29.4' -Yaw 1.5708 -Walk left -WalkPitch -5 -Seconds 2.5 -Crop '0,700,2560,1250'`, 240 fps fixed step dump. At frame 223 a large lit floor shadow on the right vanishes in one frame while the camera moves smoothly (step 5.2 luma against a median of 2.3). Lotus and Ascent paths did not show it.

Evidence (one variable per run, same deterministic path, build/validation/shadow-pop):
- No pop change with caster_cull=0 (pixel identical to base), cascade_reuse=0, depth_stream=0 or the far cache off (shadow-pop.py contrib transient 1.48 in all five).
- `--no-shadow-cascades` (single map shadow) removes the pop (transient 0.30). Dev switches skip_c0 (pixels of cascade 0 use cascade 1) removed it (step 2.32); skip_c1 kept it (5.22). Cascade depth stats per frame (coverage and mean) are smooth across the pop, so the depth content does not change; the fit matrix moves by texels only.
- A shader debug view (out of range cascade coordinates in black) showed the vanished region leaving the cascade 0 box at frame 223, and far floor patches outside the box earlier in the walk.

Cause: `fit_shadow_cascade` set `BoundingFrustum::Near` and `Far` to positive distances after `CreateFromMatrix(..., rhcoords=true)`. DirectXMath returns negative Near and Far for right handed coordinates (the view looks down -z), so the slice was the point mirror of the real slice behind the camera. The box only covered the real slice near the eye; receivers in front left the box while moving and the clamped sampler returned lit. The old unit test built its corners with the same sign, so it passed.

Fix: `engine/render/src/shadow_cascades.hpp` uses `Near = -split` and `Far = -start`. The unit test now builds the slice corners from the projection's half angles in -z and also checks the slice center; it fails 52 assertions with the old sign and passes with the fix.

After (same path, build/validation/shadow-pop/rook-p2-before-after.png and .json): contrib transient max 1.48 to 0.32, step at 222 to 223 5.2 to 2.34, no out of range coordinates in any frame of the debug run. The remaining spikes at frames 255 to 258 are the end of the walk (no shadow runs show it too).

Frame time (fps-ab.ps1 drill-sweep, ascent drill, 5 runs each, interleaved, build/validation/shadow-pop/fps-ab.log): fixed p50 1.321 ms (median of runs; range 1.308 to 1.339), old fit 1.268 ms (1.258 to 1.270). The fix costs about 0.05 ms (4 percent) because the cascades now draw the casters of the real slice, which the mirrored slice partly skipped. The earlier fps gains (reuse, caster cull, depth stream) are untouched.
