# Menu migration spec

Status: partial inventory against AimVal 00c17186 and openVaim 91eb5be on 2026-12-08. Screen-by-screen interaction and visual comparisons, including v1.5.1 changes, remain to be performed before this is an implementation-ready parity checklist.

## Finding

AimVal already ports portions of the upstream interface. `game/screens/player_screens.cpp` lines 90 to 107 maps screens to RmlUi documents. The lobby, pause, results and loading documents cite upstream sources, and `screen_collection.cpp` and `screen_creator.cpp` cite upstream behavior. A migration therefore needs a comparison of actual current behavior, rather than a wholesale replacement based on screen names.

## Screen inventory

| AimVal document | Upstream reference or comparison target | Known difference or research needed |
|---|---|---|
| `lobby.rml` | `app/match-lobby.js` and `app/match-lobby.css` | Existing port; compare map selection, drill cards, navigation and states. |
| `settings.rml` | Settings bundle and `app/video-settings.js` | Compare every category and interaction; settings import gap is in `GAMEUSERSETTINGS_WIZARD_SPEC.md`. |
| `collection.rml` | `app/collection.js` | Catalog differences are recorded in `WEAPON_SKIN_COVERAGE_SPEC.md`; compare visual and interaction details. |
| `agent_picker.rml` | `app/agent-picker.js` | Compare agents, selection, artwork and navigation. |
| `creator.rml` | `app/studio/studio.js`, `studio.css` and `view3d.js` | Existing native creator ports parts of the Studio; compare editing and preview paths. |
| `pause.rml` | `app/theme-esports.css` pause rules | Both expose pause controls; compare availability, placement and keyboard behavior. |
| `results.rml` | `app/theme-esports.css` results rules and bundle | Compare data, records, playlist flow and layout. |
| `loading.rml` | WorkshopLoading in `app/site/next/js/ChJ6FlD4.js` and `app/theme-esports.css` | Known loading differences and call sites are in `LOADING_SCREEN_SPEC.md`. |
| `buy_menu.rml` | BuyMenu in `app/site/next/js/OkAdunfX.js` | Layout, groups and mode behavior are specified in `DUEL_BUY_MENU_SPEC.md`. |
| `combat_report.rml` | Upstream in-game report bundle | Compare presentation and content; image issue is in `DUEL_COMBAT_REPORT_ICONS_SPEC.md`. |
| `online.rml`, `servers.rml`, `duel_lobby.rml` | Upstream multiplayer entry and lobby, if equivalent | AimVal has room, server and party controls; establish the upstream equivalent before defining parity. |
| `duel_setups.rml` | Upstream Studio and multiplayer setup, if equivalent | AimVal has a map, setup list and fields. Correspondence is unverified. |
| `duel_summary.rml`, `online_hud.rml`, `match_overlay.rml` | Upstream match, results and HUD equivalents | Identify exact components and compare both modes; correspondence is unverified. |

These 17 documents account for the RmlUi screen files in `game/screens/documents`. Upstream also has playlist, workshop and Studio surfaces in `app/playlist.js`, `app/workshop-layout.js` and `app/studio/`; whether each has a complete AimVal equivalent is unverified. Include dialogs and overlays that are created dynamically in C++, not only standalone Rml files.

## Target behavior

Match upstream's layout, interaction, navigation, states and content where the same feature exists, while retaining AimVal's native drill and Duel capabilities. Use sentence case and the project's title rules. Keep controls usable at supported window sizes, with keyboard access and visible failure states.

## Batches

1. Build a comparison for every row above and every upstream surface without an AimVal document. Record upstream file and function, native file and handler, visual differences, state transitions and missing behavior. Inspect actual screens at the same size, including empty, populated, disabled and error states. Mark unmatched surfaces explicitly.
2. Align shared navigation, theme, typography, control states and settings. Preserve existing settings and import behavior. Verify focus and navigation from lobby and pause.
3. Align lobby, Collection, agent selection, playlists and results. Complete their data and asset dependencies before treating matching screenshots as feature parity.
4. Align Creator, Duel entry, server list, room and setup screens with the verified upstream equivalents. Keep AimVal-specific room controls reachable.
5. Align in-game pause, buy, report, match overlay, loading and summary. Coordinate with their dedicated specs and test both drills and Duels.
6. Capture each finished screen at supported sizes and compare it with upstream. Exercise mouse-independent keyboard navigation, scrolling, failures, active gameplay and return paths. Recheck after 1.5.1 upstream changes are integrated.

## Parity check

Check each shared screen from a drill and from a Duel where it is reachable. Mode-specific screens need their own tested entry and exit paths. Visual and behavior parity are unverified until the comparisons and captures are complete.

## Open questions

1. When AimVal has a Duel-specific screen without a direct upstream equivalent, should it use the closest upstream visual language? Recommended: yes, while preserving its room controls.

## Comparison results (2026-12-08)

Method: AimVal captures at 1600x900 before and after, plus a read of upstream CSS for the settings import, pause and dialog rules. Upstream screens were not captured side by side, so 1:1 visual parity is not established for any row.

| AimVal document | Changed | Still open |
|---|---|---|
| `valorant_import.rml` | New, ported from `app/valorant-import-ui.js` | Native file drop and detect not exercised by hand |
| `settings.rml` | Import tab replaced by wizard button, saved note and long hints removed, three new toggles | Category by category comparison with upstream |
| `lobby.rml` | Uppercase and eyebrow labels removed from playlist cards | Cards, navigation and states not compared |
| `creator.rml` | Letter spacing removed | Editing and 3D preview not compared |
| `combat_report.rml` | Sentence case, no letter spacing | "Killed by" line above the name kept |
| `pause.rml`, `match_overlay.rml`, `results.rml`, `agent_picker.rml` | Shared dialog styling | Keyboard behavior not exercised |
| `online.rml`, `servers.rml`, `duel_lobby.rml`, `duel_setups.rml`, `duel_summary.rml` | Shared dialog styling where it applies | No verified upstream equivalent; `duel_lobby.rml` not captured |
| `online_hud.rml` | None | Not compared |
| `collection.rml` | None | Not compared |
| `loading.rml`, `buy_menu.rml` | Excluded, owned by other work | |

Upstream playlist and workshop surfaces were not compared. Batches 2 to 6 are only partly done: styling and Hard ban fixes, no keyboard, scrolling, failure state or window size checks.
