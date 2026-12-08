# VALORANT settings import spec

Status: research against AimVal 00c17186 and openVaim 91eb5be on 2026-12-08. The 1.5.1 importer still needs a separate comparison before implementation.

## Finding

AimVal has an importer and a preview, account discovery, backup and undo workflow. It accepts `GameUserSettings.ini` but never parses it, so accepting that file alone produces no imported display settings. `game/services/valorant_import.cpp` dispatches only Riot settings and backup keybinds at lines 317 to 323. The settings screen calls the preview and apply functions in `game/screens/screen_settings.cpp` at lines 1430 to 1492. The ImGui fallback calls the importer in `apps/client/menu_settings.cpp` at line 329.

## What upstream does

`app/valorant-import.js`, functions `ini` and `parse`, reads three independently selected files. `RiotUserSettings.ini` contains mouse sensitivity, ADS and scoped sensitivity, the active crosshair profiles, master volume, weapon hand, invert mouse, default walk, minimap rotation, tracers and enemy highlight color. `GameUserSettings.ini` supplies VSync, letterbox or fill, and resolution. `BackupKeybinds.json` supplies supported action overrides, with two binding slots. Invalid and unsupported values are skipped or reported. The parser limits input to three files and each to 2 MB.

`app/valorant-import-ui.js` provides a file picker or drop target, accumulates files, previews changes and warnings, offers crosshair profile selection, applies with backup and provides undo. It shows once per session on startup unless disabled, and exposes a button in settings. `app/valorant-import-ipc.js` restricts the file names, opens selected files read only and checks their size. The upstream UI says applying reloads the trainer and ends a drill; VSync requires an app restart.

Keybind import excludes agent-specific entries, modifier combinations, unsupported actions and axis mappings. Upstream clears conflicting keys from other actions when applying imported bindings. A partial bindings file must not erase an absent secondary slot. Upstream preserves trainer values for missing or unsupported input.

## AimVal today

`game/services/valorant_import.cpp` imports the three sensitivity values and the selected crosshair from Riot settings, plus supported action overrides. It checks allowed filenames, one account, size and whether VALORANT is running, and opens files read only. `game/screens/valorant_preview.cpp` detects account files and builds a before and after preview, saves a backup and restores it. Existing tests are in `apps/tests/ui_settings_tests.cpp` and `apps/tests/ui_rml_screens2_tests.cpp`.

AimVal's importer does not currently dispatch the display file. Its Riot parser also does not implement the other upstream settings listed above. Crosshair profile selection, import warning detail, startup presentation, conflict resolution and fallback parity must be checked against the complete UI before claiming they are absent or complete.

## Target behavior

Make the existing settings import workflow cover the upstream fields that have a verified AimVal equivalent. Show proposed changes and unsupported values before applying, preserve absent values, and retain backup and undo. Display imports must use the actual AimVal display setting and application path, including any required restart. Do not write VALORANT files.

## Batches

1. Trace `PlayerSettings`, its serialization and the display application path. Map each upstream field to an actual supported target and record unsupported fields. Inspect `screen_settings.cpp` and the ImGui fallback for existing selection, warnings and startup behavior before changing either.
2. Parse the ShooterGameUserSettings section in `GameUserSettings.ini`. Match upstream's VSync boolean, letterbox flag and paired resolution validation where AimVal supports them. Surface rejected and unsupported values in preview. Do not claim resolution support until the renderer and persistence path are verified.
3. Add supported Riot settings and profile selection. Preserve existing settings on malformed or missing fields. Keep keybind slots and handle conflicting keys consistently with upstream after checking AimVal's binding loader.
4. Wire preview, apply and undo in both settings surfaces. Add a startup entry only if it does not interrupt loading or an active drill, with a persistent opt-out. Cover display parsing, malformed input, partial bindings, conflict handling and backup restoration with focused tests.

## Parity check

The same imported settings must apply to drills and Duels through the shared settings path. Verify active input, sensitivity and display behavior in both modes, including restart behavior where needed. The current gameplay application of each proposed field has not been traced in this research.

## Open questions

1. Should the wizard open automatically on first launch, as upstream does, or only from settings? Recommended: first launch with an opt-out.
2. When a display setting needs restart, should applying defer the restart? Recommended: show the requirement and let the player restart.
