# Killfeed Valorant parity pass

Make the Duel killfeed match VALORANT's own killfeed widget. Every color, size, texture and rule
must come from the game files (UMG widgets, materials, textures) through the headless extractor or
FModel. Do not invent styling and do not copy third-party recreations. When a value is not in the
exports, say so in the handoff and keep the current value.

Current capture: `build/validation/killfeed/crop-feed.png`. Ryan's report: the yellow highlight shows
on rows where it should not. In VALORANT the yellow "me" treatment belongs only to the local player's
own participant (the half that is you), and only on rows where you are the killer or the victim.

## Exports already on disk

JSON for these packages was exported on 2026-12-09 to
`build/tmp/killfeed-json/ShooterGame/Content/UI/InGame/HUD/KillCallout/` (VALORANT 13.09 mappings):

- `KillFeed_Assists/KillFeed_Participant.json`: participant widget tree (the half of a row).
- `KillFeed_Assists/WBP_KillFeedParticpant_Base.json`: participant logic and functions.
- `KillFeed_Assists/KillFeedRow.json`, `WBP_KillFeedRow_Base.json`: row tree, palettes, anims.
- `KillFeed_Assists/KillFeedColorPalette.json`, `KillFeedRowInfo.json`.
- `KillFeed_Assists/Textures/KillFeedGradient.json`, `KillFeedGradient1Extended.json`,
  `M_UI_KillfeedBorder.json`, `KillFeedCharacterPortrait.json` (UI materials).
- `Textures/Ares_Killfeed_Widgets-assets/TX_Hud_Killfeed_gradiantBG_128.json`.

`node build/tmp/killfeed-json/umg-summary.js <file.json>` prints each widget with its brush, tint,
size and slot padding. Re-export with:

```powershell
cd build/tmp/skin-extract/bin/Release/net10.0
$env:AIMVAL_FMODEL = 'C:/Users/Ryan/source/repos/AimVal/FModel'
./Extract.exe json '<regex>' <outdir>       # JSON
./Extract.exe export '<regex>' <outdir> ue  # textures to PNG
```

Run `node tools/game-guard.mjs` first and stop if VALORANT is running.

## Facts read from the exports

KillFeed_Participant (one per half, the victim half mirrored):

| Widget | Source | Notes |
|---|---|---|
| BGGradient | material `KillFeedGradient`, brush height 32, tint `#F15B56` default | team plate, fills the participant |
| TopGradient, BotGradient | texture `tx_LtoR_Gradient` (`/Game/UI/Screens/OutOfGame/Pregame/CharacterSelectV2/Assets/`), 10x2, color `#E7EC77` | inside overlay `MeBorder`; top and bottom lines |
| Left | solid brush 2x32, tint `#E7EC77` | inside `MeBorder`; edge bar |
| MeDiamondImage | `TX_Killfeed_MeBorder` 24x24, color `#E7EC77`, slot padding left -18 | inside `MiddleDiamond` (slot padding left -5) |
| Portrait | material `KillFeedCharacterPortrait`, 68x34 | |
| PlayerName | TextBlock, typeface Medium, size 12, outline 1 px black at alpha 0.1 | in a SizeBox 160 wide |
| WeaponImage | 512x96 texture, RenderTransform scale X -1, SizeBox 125 wide, slot padding 5/5 | |
| HeadshotImage | `TX_Kilfeed_Headshot` 64x64, scale X -1, SizeBox 125, padding 5/5 | |
| WallPenImage | `TX_Kilfeed_WallPen` 64x64, SizeBox 125, padding 5/5 | |

Participant functions that decide the look: `SetParticipantColor(ParticipantColorPalette,
SubjectPlayerState)` (compares the subject to the local controller and selects a color),
`SetUseAllyColor(IsAlly)`, `UpdateMeBorderVisibility(SubjectPlayerState)` (shows `MeBorder` only when
the subject is the local player). Row function `Get Participant Colors(SubjectPlayerState,
bIsBothParticipantsSameTeam, bIsRight)` picks the palette per half; `SetArrowColor` colors the arrows.

WBP_KillFeedRow_Base palettes (Primary, Secondary, Tertiary, Accent):

- Self: `#EEED89`, `#CACD99`, `#F9FF61`, `#EBEEB2`
- Ally: `#66C3A9`, `#A3E3CF`, `#D1FFF0`, `#EEC686`
- Enemy: `#F15B56`, `#E29796`, `#FFCFCE`, `#EEC686`

Row widgets: `ArrowLeft` is `TX_Killfeed_Point` 8x34 (tint `#F15B56` default), `ArrowRight` is a
solid 8x34 brush (tint `#66C3A9` default), `AnimateIn` is the white flash overlay. Timing in
`KillFeedRow` is already implemented in `apps/client/killfeed.hpp`; do not change it.

## Open questions to answer from the game files

1. Which palette and which palette slot (Primary, Secondary, Tertiary) tints BGGradient, the names,
   the arrows and the MeBorder pieces for self, ally and enemy. This lives in the Kismet bytecode of
   `SetParticipantColor`, `SetUseAllyColor`, `Get Participant Colors` and `SetArrowColor`. The JSON
   above has no bytecode. Get it with CUE4Parse's Kismet serialization (add a `kismet` mode to
   `tools/skins/extract/Program.cs` if needed, the class exports carry `ScriptBytecode`) or FModel
   with bytecode display on. Write the resolved mapping into the header comment of `killfeed.hpp`.
   The note at `docs/HANDOFF.md` says name colors are guessed today; replace the guess.
2. The KillFeedGradient shape. The cooked material has its graph stripped; `FunctionInfos` shows it is
   built from `LinearGradient` and `SmoothCurve`. Export `TX_Hud_Killfeed_gradiantBG_128` and
   `tx_LtoR_Gradient` as PNGs and check whether either is the plate falloff. If neither is, check
   the material's cooked shader parameters or `KillFeedGradient1Extended`. Use a texture from the
   game whenever one matches instead of a procedural ramp.
3. How the victim half is mirrored (render transform on the second participant in the row tree) and
   which arrow shows for which side.

## Code to change

- `apps/client/killfeed.hpp`: palettes and the resolved color mapping. Keep `killfeed_colors` and
  its export-palette test. Add whatever per-widget color lookup the bytecode shows.
- `apps/client/ingame_hud.cpp`: `IngameHud::draw_killfeed` (line 543) and `load_sprites`. Today it
  draws a dark backing rect, a guessed two-band gradient, and the self marker drawn as lines. Replace
  those with the exported pieces: BGGradient from the game texture or the resolved ramp, MeBorder from
  `tx_LtoR_Gradient` plus the 2x32 Left bar plus `me_border.png`, placed by the slot paddings above.
  Draw MeBorder only on the half whose participant is the local player (`KillFeedSide::self`).
- `tools/skins/extract-killfeed.ps1`: add any new textures (for example `tx_LtoR_Gradient`,
  `TX_Hud_Killfeed_gradiantBG_128`) to the export and copy list, into
  `assets-local/ui/hud/killfeed/`.
- `apps/client/online_session.cpp`: in the `AIMVAL_TEST_KILLFEED` samples (around line 1508) replace
  the oldest row with an `ally` killer and `enemy` victim ("Teammate", "Opponent", "sage", "neon",
  "phantom", headshot). That row must show no yellow anywhere.
- `apps/tests/killfeed_tests.cpp`: tests for the resolved mapping, including that MeBorder shows only
  for `self` and never on the Teammate row.

## Verify

1. `cmake --build --preset dev`, then `build/dev/apps/tests/aimval_tests.exe -tc="*Killfeed*"`.
2. `powershell -NoProfile -ExecutionPolicy Bypass -File tools/check.ps1 -Fast`.
3. Release build, then capture with `AIMVAL_TEST_KILLFEED=1` and `build/tmp/kf-capture.ps1` (solo
   Duel, secondary monitor, never Ryan's mouse or focus; game-guard first). Save
   `build/validation/killfeed/killfeed-1080.png` and the crop `crop-feed.png`, open the crop and
   check: yellow only on your own half of your rows, none on the Teammate row, plates and names in
   the colors the bytecode gave.
4. Stop the client by its PID. Merge to `main`, push, and update the killfeed bullets in
   `docs/HANDOFF.md` with what is now sourced from the exports and what is still a guess.
5. Append a 2 to 3 line rule to `.agents/skills/valorant-ue-vfx/SKILL.md` if the bytecode or the
   stripped material needed a non-obvious step.
