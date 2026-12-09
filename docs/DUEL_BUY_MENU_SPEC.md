# Buy menu spec (drills and Duels)

Status: research done 2026-12-08 against AimVal a91229c and upstream openVaim 91eb5be (1.5.0). The buy menu code in upstream v1.5.1 is unchanged, so this spec also holds after a pin bump.

## Finding

The report "B does nothing in Duels" is real, and the gap is wider than Duels.

1. Duels: B only works in rooms created with the `any` weapon, during the freeze phase.
   - `apps/client/frame_loop.cpp` lines 1730 to 1755 open the menu only when `online && duel->anyLoadout && duel->phase == freeze`. Every other room ignores the `buyMenu` bind.
   - `engine/net/src/duels.cpp` lines 466 to 471 reject `DuelControl::buyWeapon` unless `anyLoadout_` is set, the phase is freeze, and `rules_->loadoutArmor` has the id.
   - `engine/net/src/duels.cpp` lines 597 to 624 overwrite `seatWeapons_` at every scene start for non-`any` rooms (from `loadoutChoice_` or a random tier). A pick could not persist even if it were accepted.
2. Drills: there is no buy menu at all.
   - `engine/sim/src/lobby_data.cpp` line 1576 computes `plan.buy` (`extras.buyMenu && weapon != melee`), but nothing reads it.
   - `apps/client/drill_session.hpp` `DrillLoadout` has slots and `select()`, and no buy method.
   - `docs/MODES.md` line 205 says "Bind Buy menu N/A (no buy phase)". That line is wrong for upstream, where drills have the menu.
3. The look is not upstream's. `game/screens/documents/buy_menu.rml` is a 760 px panel of flex groups. Upstream is a fixed 1116 by 677 stage with five weapon columns, an armor column and a details panel with stat bars and a damage table.
4. No armor can be bought, and no pick carries into the next scene or run.

## Upstream behaviour to copy

Source: `.upstream/open-aim` at 91eb5be. Read the bundles with `git -C .upstream/open-aim show 91eb5be:app/site/next/js/<file>`.

### Layer and keys (`app/site/next/js/OkAdunfX.js`, near byte 360000 to 368000, component `BuyMenuLayer`)

- Running phase: B pauses the drill and opens the menu.
- Paused phase: B opens the menu from the pause screen.
- Clicking a gun buys it and resumes play at once.
- Clicking armor buys it and keeps the menu open.
- B closes the menu. Escape goes back to the pause screen.
- When buying is refused, the notice is "Detained: you cannot change gear now".

### Groups (`app/site/next/js/Dc2Dm9E6.js`, constant `zi`)

| Column | Items |
|---|---|
| 1 | Sidearms: classic, shorty, frenzy, ghost, bandit, sheriff, headhunter |
| 2 | SMGs: stinger, spectre. Shotguns: bucky, judge |
| 3 | Rifles: bulldog, guardian, warden, phantom, vandal |
| 4 | Snipers: marshal, outlaw, operator, tourdeforce. Machine guns: ares, odin |
| 5 | Armor: light, regen, heavy |

### Geometry (`OkAdunfX.js`, `BuyMenu`)

- Stage 1116 by 677, scaled uniformly to fit the window, centered.
- Column x and width: (20, 136), (174, 200), (379, 225), (609, 205), (832, 122).
- Details panel: x 966, y 37, w 144, h 593.
- Rows run from y 37 to 630 with a 6 px gap.
- Split columns (2 and 4): the upper group ends at y 335, the second group header sits at y 345, and its first row starts at y 373.

### Tile

- Chip top left: "In use" for the gun in hand, "Equipped" for an owned item that is not in hand, "Default" on the scene's original item.
- Icon box: top 18 %, left 12 %, width 76 %, height 44 %. Armor icons use 46 % height.
- Name bottom left, 13 px, weight 600.

### Details panel

- Name (24 px bold), category (11 px), icon.
- Gun bars: Fire rate in rounds/s (max 16), Body damage (max 150; shotguns show `AxN` for pellets), Magazine (max 50), Run speed (max 5.74). Reload in seconds as text.
- Damage table: Distance, Head, Body, Legs, one row per range band.
- Armor bars: Armor value as points of 50, Damage absorbed as percent.
- Armor note, regen: "Armor takes damage first; 3 s after leaving combat it refills from a N-point regeneration pool." Plain armor: "Armor absorbs X% of each hit and breaks after absorbing N points."
- Footer: "Using this one", "Already equipped", "Click a slot to switch" or "Click a slot to equip".

Stats come from `kp()` in `Dc2Dm9E6.js` (fields `firingRate`, `magazine`, `pellets`, `reloadSeconds`, `runSpeed`, `ranges`). AimVal has the same fields in `data/rulesets/upstream-weapons.json`. Armor values: `data/rulesets/upstream-drills.json` `combat.armor` = light [25, .66, 0], heavy [50, .66, 0], regen [25, 1, 50]; regen waits 3 s then refills 10 per second.

### Page footer

"Clicking a gun equips it and resumes play; buying armor keeps the menu open; [B] closes, Esc goes back to pause". Below it, the carry text from `Cp()`: either "Guns and armor you buy here carry over to this task's next run" or "Next run starts with: <items>. Pick the items marked scene default to switch back".

### Carry-over (`Dc2Dm9E6.js`, functions `Wi`, `wa`, `$l`)

- Key `drill-loadout-v1` (version 1), one entry per drill id: `{gun, other, hold, armor, at}`.
- At most 200 entries; the oldest `at` is dropped first.
- `aimSide()` decides whether the bought gun replaces the primary or the secondary slot.
- The next run of the same drill starts with the stored gun, other slot, held slot and armor.

### Look (`app/theme-esports.css` lines 2644 to 2773, `buy-menu-v1`)

RmlUi has no CSS variables. AimVal's tokens are classes in `data/ui/theme.rcss` (lines 6 to 49), linked as `/ui/theme.rcss`.

| Upstream token | Value | AimVal class to use |
|---|---|---|
| `--vb-text` | #ece8e1 | `.es-text` (#f4f5f7) |
| `--vb-dim` | rgba(236,232,225,.55) | `.es-muted` (#9aa1ae) |
| `--vb-line` | rgba(255,255,255,.07) | `.es-line` (#272d39) |
| `--vb-own` | #22ffc4 | add `.es-owned`, `.es-owned-wash` and `.es-owned-chip` to `data/ui/theme.rcss` with the values below |
| `--vb-red` | #ff4655 | `.es-red`, `.es-red-bg` |

- Stage background rgba(8,11,15,.8). Tile rgba(0,0,0,.6) with a 1 px inset line. Hover rgba(236,232,225,.1) with a .5 inset.
- Owned tile: gradient rgba(34,255,196,.2) to rgba(34,255,196,.06), inset .7. Chip background #22ffc4, text #06231b.
- Font: Bahnschrift through `.es-head`.

## Batches

### B1: RmlUi port of the upstream layout

Files:
- `game/screens/documents/buy_menu.rml`: replace with an absolutely positioned 1116 by 677 stage. Five columns, group headers, tiles and the details panel at the coordinates above. Scale the stage with a transform from C++ (RmlUi supports `transform: scale()`), computed as `min(w/1116, h/677)`.
- `game/screens/player_screens.cpp` lines 1557 to 1578 (`update_buy_menu`): build tiles per group from the table above instead of `duel_buy_groups()`. Add chip state (In use, Equipped, Default), the details panel bound to the hovered tile, and the footer lines.
- `game/screens/player_screens.cpp` lines 1515 to 1518: keep the `buy-weapon` action, add `buy-armor`, keep `buy-close`.
- `apps/client/menus.cpp` lines 698 to 830: keep the ImGui fallback working with the same groups (the existing `duel_buy_groups()` becomes the full upstream grouping).
- Icons: see B4.

Done when `--menu-screen buy_menu --monitor 2` shows the five columns, the details panel with bars and the damage table, and the owned teal state, matched side by side with upstream's drill buy menu.

### B2: drill buy

Files:
- `apps/client/drill_session.hpp` and `.cpp`: add `buy_weapon(id)` and `buy_armor(kind)`. A gun replaces the slot chosen by the same rule as upstream `aimSide()` (sidearms go to secondary, everything else to primary), equips it and resumes. Armor calls the drill sim's armor setter (the armor kinds are already modelled in `engine/sim/src/drill_round.cpp` lines 257 to 262, 513 to 520 and 738 to 745; add a setter if none is public).
- `apps/client/frame_loop.cpp` around lines 1730 to 1755: when a drill is active and `plan.buy` is true, B in running phase pauses and opens the menu; B in paused phase opens it; Escape returns to pause. Gun pick resumes; armor pick does not.
- `engine/sim/src/lobby_data.cpp` line 1576: keep `plan.buy` as the gate.
- Player data: add a `drillLoadouts` map in the player settings JSON (where other per-drill data lives), same shape and 200 entry cap as upstream `drill-loadout-v1`. Apply it in drill setup before the first spawn.
- Notice "Detained: you cannot change gear now" when buying is not allowed (melee-only drills, or a drill with `buyMenu` off).

### B3: Duel buy in every room

Server (authoritative):
- `engine/net/src/duels.cpp` lines 466 to 471: accept `buyWeapon` in every room during freeze, not only `anyLoadout_` rooms. Validate the id against the room's allowed list: all guns for `any`, the tier's list for tier rooms, and the full upstream list for fixed rooms (Ryan wants B to always work; see open question 1).
- `engine/net/src/duels.cpp` lines 597 to 624: keep a per-seat `boughtWeapon_` and `boughtArmor_`. At scene start, use the bought value when set, otherwise the existing room choice. Clear them when the room's weapon setting changes or the seat leaves.
- New `DuelControl::buyArmor` with the armor kind in the same string field. Set armor from `combat.armor` and play the equip foley the same way as guns.
- `engine/net/include/av/net/duel_state.hpp`: add `buyArmor` to `DuelControl`. Replace `anyLoadout` with `buyOpen` (true during freeze) or keep both.
- `engine/net/include/av/net/moves.hpp` line 52: also send the string for `buyArmor`.
- `engine/net/include/av/net/transport.hpp`: bump `gameUdpVersion` from `AV14` to `AV15`.
- `rust/av_net_codec`: mirror the new control and field. Run the codec round trip tests.

Client:
- `engine/net/src/client.cpp` lines 320 to 328: drop the `anyLoadout` gate, keep the freeze check, add `buy_armor`.
- `apps/client/frame_loop.cpp` lines 1730 to 1755 and around line 956: open on B whenever a Duel is in freeze. Outside freeze show the "Detained" notice. Route armor picks to `online->buy_armor`.

### B4: icons

`assets-local/ui/hud/weapons` lacks bandit, headhunter, warden, tourdeforce and the armor icons. Upstream has every one at `app/site/local/equipment-icons/<id>.png` (including `light.png`, `regen.png`, `heavy.png`, `tour-de-force.png`). The file layer order already resolves `/local/equipment-icons/<id>.png` from upstream, so:
- In `update_buy_menu`, use `/local/equipment-icons/<id>.png` first and `/ui/hud/weapons/<id>.png` as the fallback (`has_asset` at `player_screens.cpp` line 452).
- Map `tourdeforce` to `tour-de-force.png`.
- `apps/client/ingame_hud.cpp` lines 494 to 503 already try both folders; no change needed there.

### B5: tests and docs

- Unit test: server accepts `buyWeapon` and `buyArmor` in a tier room during freeze, rejects outside freeze, and the bought weapon survives the next scene start.
- Unit test: drill loadout store caps at 200 and evicts the oldest.
- Codec round trip for AV15.
- Play test: a drill with `buyMenu` true, scripted B, gun click, check the slot and that the next run starts with it.
- Update `docs/MODES.md` line 205 and the Duel section of `docs/HANDOFF.md`.

## Parity check (drills and Duels)

| Behaviour | Drill | Duel |
|---|---|---|
| B opens the menu | running or paused | any scene while alive |
| Gun pick | equips and resumes | equips, server confirms |
| Armor pick | stays open | stays open |
| Carry | next run of the same drill | next scene of the same room |
| Refused | Detained notice | Detained notice |

## Open questions

1. Fixed-weapon Duel rooms: should B allow any gun, or only the room's gun plus armor? **Recommended**: any gun, since Ryan asked for B to work in Duels and the pick persists per seat.
2. Upstream labels are uppercase with letter spacing. Ryan's hard ban 4 forbids that. **Recommended**: sentence case, no letter spacing, everything else 1:1.
