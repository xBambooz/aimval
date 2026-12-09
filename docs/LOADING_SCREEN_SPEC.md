# Loading screen spec

Status: research against AimVal 00c17186 and openVaim 91eb5be on 2026-12-08. Upstream timing constants and the 1.5.1 version of this screen have not yet been verified.

## Finding

AimVal already shares one RmlUi document for loading and connecting, but its connecting branch hides the progress row and writes `Connecting to room...` into the title. The drill branch shows a static status and progress track. See `game/screens/player_screens.cpp` lines 97 to 98 and 864 to 920, and `game/screens/documents/loading.rml`. The ImGui connecting fallback displays a centered message in `apps/client/menus.cpp` lines 1598 to 1607. `Menus::draw_loading` and `draw_connecting` return without drawing when RmlUi is disabled, at lines 1656 to 1690.

## What upstream does

`app/site/next/js/ChJ6FlD4.js` builds the workshop loading view with a title, map art, optional agent, minimap, pins, progress, stages, failure state and exit availability. Its splash selection uses `duel.cover.webp`, `aimrush.cover.webp`, `fastaim.cover.webp` or a map cover based on the task. `app/theme-esports.css` lines 1810 onward defines a dark split screen: a left information column, minimap and stage checklist, with the map art filling the right. `app/match-lobby.css` lines 214 onward hides the separate agent art for the three special covers and defines their crop.

Assets are under `app/site/local/loading/maps/`, including `duel.cover.webp`, `aimrush.cover.webp`, `fastaim.cover.webp` and map covers. The bundle derives a stage and percentage from loading state, and exposes failure and back behavior. Exact phase durations, progress interpolation and minimum display time remain unverified. Do not invent a delay or claim parity until those constants and transitions are traced in the bundle.

## AimVal call sites

- `apps/client/frame_loop.cpp` lines 501 to 506 draws connecting while an online room is not ready, before revealing the map.
- Lines 1339 to 1355 draw connecting before asynchronous room connection and map work. Lines 1357 onward consume the result and clear the connecting state.
- Lines 1003 to 1019 draw loading before a local map change. Another loading draw appears near line 1480; trace its caller and success and failure paths before editing.
- Lines 1943 to 1973 stage an online Duel map while its phase is loading. Confirm actual presented frames for this path before assuming it uses the same loading screen.
- `game/screens/player_screens.cpp` lines 864 onward selects a cover for connecting or the selected drill for loading. Verify that local map changes and Duel map changes pass the requested destination, rather than the prior selection.

## Target behavior

Use the upstream split composition and appropriate art for drill load, initial Duel connection, room readiness and Duel map changes. Show actual available progress or an indeterminate state, and retain actionable failure and cancellation behavior. Keep the map hidden until the existing room-ready condition is satisfied. Respect the project's title rules by omitting upstream's eyebrow and subtitle.

## Batches

1. Trace every `draw_loading` and `draw_connecting` caller, worker lifetime, present, error and cancellation path. Record the exact upstream loading timing and stage transitions, including v1.5.1, before choosing timing. Identify which progress events AimVal can report without reading the D3D immediate context concurrently.
2. Extend the existing `loading.rml` and `player.rcss` with the upstream left column, minimap, checklist and right art. Resolve covers through the established file layers and use a visible fallback. Map special drill and Duel covers explicitly.
3. Pass the actual task and destination map into a shared loading view state. Connect the existing asynchronous room and map readiness transitions. Do not make percentage claims for work that does not expose measurable progress. Keep message pumping and the room-ready gate intact.
4. Cover the ImGui fallback or provide an equivalent safe fallback if RmlUi initialization fails. Exercise fast and slow loads, failed connections, local map changes and Duel map changes. Capture on the secondary monitor with the repository's approved capture path, then compare against upstream.

## Parity check

| Case | Current evidence | Target |
|---|---|---|
| Drill load or local map change | RmlUi split screen with static status | Upstream composition and truthful stages |
| Initial Duel connection and room ready | Connecting branch hides progress | Same composition and connection state |
| Duel map change | Async staging exists; presentation not verified | Loading state until destination is ready |
| Failure or missing artwork | Full presentation not verified | Actionable failure and visible fallback |

## Open questions

1. If upstream enforces a minimum screen duration, should AimVal match it even when loading completes sooner? Recommended: match only after measuring the upstream behavior.

## Results, 2026-12-08

Upstream timing (`ChJ6FlD4.js` at 91eb5be): the bar fills no faster than 900 ms (`z7`) and the screen holds 280 ms (`j7`). AimVal holds drill starts and local map changes for the same 1180 ms. Duel loading has no hold because the room-ready wait owns it. No percentage is shown; minimap pins and the agent art are not ported.
