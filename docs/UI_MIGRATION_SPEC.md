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

## Remaining for 1:1 (2026-12-08)

Reference: openVaim 1.5.1 (`e2f5531`) rendered headlessly at 1600x900 by running `app/main.js` with a stubbed Electron and injecting its own CSS and scripts. Pause, results, combat report and loading were compared from CSS and source only, because they need a running round. Paths below are under `app/`.

Items marked Done were implemented in this pass. Items marked Open still differ.

Captures (before, after, upstream, side by side): `build/validation/ui-1to1/` in the main checkout. RmlUi has no `calc()`: size the rest of a page with a column flex body and `flex: 1 1 0`.

### Deviations that stay (Hard bans win)

| Upstream | AimVal |
|---|---|
| ALL CAPS, condensed italic, letter-spaced tabs, titles and buttons | Sentence case, no letter spacing |
| "Collection" eyebrow over the weapon name and "24 skins, applied the next time" under it (`collection.js`) | Weapon name only |
| "Variant" and colour name under the skin name | Swatches only |
| Settings rail intro sentence, "Categories" label, per category description (`local-customization.js`) | Category name and number only |
| Section heading side notes ("Sensitivity and scope, as on the game's General page") | Section title only |
| "Changes save automatically" footer | None |
| English name under each language card | English name on the same line |
| "Killed by" line above the killer name | One row: Killed by, name, agent |
| Discord support card, openVaim wordmark | AimVal name or logo, no card |

### Top bar (`lobby-bar.js`, `theme-esports.css` `.hall-tabs`)

Upstream: 64 px, `#0c0e13`, 2 px `#ff4655` bottom rule, wordmark in a 194 px column, 15 px bold muted tabs 40 px high, active tab white on a slanted red block, Favorites, Tools and a Sens box at the right.

- Done: one bar for lobby, Settings and Collection with those sizes, slanted active tab and a Sens box with steps.
- Open: Creator, Online, Servers and Duel screens keep their own bar. Favorites and Tools menus are absent. Training history and Community Workshop have no AimVal screen. AimVal keeps Played, Duels, Quick start, Updates and Quit.

### Map picker (`match-lobby.js`, `match-lobby.css`)

Already matches: slanted divider, map rows with icon and count, large map name.

- Open: title and map name are sentence case (ban). Upstream shows a Create row under Playlists.

### Lobby drill list (`match-lobby.js`, `match-lobby.css`)

Upstream: 400 px column, 144 px banner with 58 px map mark and 36 px name, 15 px type tabs, 67 px rows with 19 px names, selected row red wash and left bar, search and sort at the bottom, flat plan, foot with 34 px drill name, tool icons, weapon picker, round stepper, enemy rank and a slanted Start training button.

- Done: column, banner, tab, row and foot sizes.
- Open: foot weapon picker art, enemy rank emblem, slanted Start training button, plan colours (upstream darker, solid dots).

### Settings shell (`local-customization.js`, `video-settings.js`, `theme-esports.css` `.st-*`)

Upstream: 240 px rail with title, search, seven categories (icon tile, name, number) and one bordered page 20 px in from the edges. Sections start with a red slash. Rows are flat, label left and control right.

- Done: rail with title, icon tiles and numbers; General and Controls names in upstream order; one framed page; flat rows; red section bar; Import button under the categories.
- Open: settings search; Visuals category (AimVal keeps those options under Video); sliders for numeric rows (AimVal keeps minus, value, plus); on/off switches (AimVal keeps On and Off buttons); minimap section.

### Settings tabs

- General: open: slider rows, minimap section. AimVal keeps DPI, conversion tools and movement rules.
- Controls: open: single column list with a section per group and Restore defaults (AimVal uses a two column grid).
- Crosshair (`crosshair` lab in `local-customization.js`): open: wide map preview on top, code import and export row, then Editor and Presets tabs.
- Video (`video-settings.js`): open: preset buttons with render percentages and a resolution list.
- Audio: open: Master, Hit and Kill sections, hit sound cards, switches.
- Language (`language.js`): open: flags, radio indicator, "What is translated" list.

### Collection (`collection.js`)

Upstream: no panels, large render, skin name and variant swatches at the right with a 44 px Equipped button, bottom strip with filled red weapon tab and 196 by 122 tiles showing variant count and Equipped.

- Done: panels and status line removed, weapon name top left, larger render, filled tab, tile size and labels.
- Open: upstream order of weapon tabs, 3D turntable render, red wash on the selected tile is lighter than upstream.

### Pause and match overlay (`theme-esports.css` lines 866 to 906)

Upstream: near black panel, 4 px red top, cut corner, 15 px actions with a 3 px left bar on hover, slanted primary action.

- Done earlier: panel, red top, colours.
- Open: hover left bar, cut corner, slanted primary, inline sensitivity field in the pause menu.

### Dialogs and results (`theme-esports.css` lines 931 to 936, 1112 to 1140)

- Done earlier: square panel with red top.
- Open: verdict splash and entry animation, result graphs and rank records layout.

### Combat report

- Done: no eyebrow line.

### Loading

Owned by `LOADING_SCREEN_SPEC.md`; not compared in this pass.

### AimVal only screens

Online, servers, Duel lobby, Duel setups, Duel summary, buy menu and agent picker have no captured upstream equivalent here and keep the shared theme.
