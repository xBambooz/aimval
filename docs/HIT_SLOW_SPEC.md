# Movement slow when hit (tagging)

Ryan's request (8 Dec 2026): make sure we have the movement slow when a player is hit by a bullet, like openVaim.

## What exists

- Upstream openVaim slows bots, not the player: `.upstream/open-aim/app/site/next/js/CnrSARj_.js` applies `ZI(z, bA.get(z.templateId)?.hitSlow===!0, ...)` on a non lethal hit and scales bot movement with `speedScale` from `qI`/`$I(h, Z.hitSlow===!0, U)`. The scene field is `hitSlow` on a bot template (validated in `D_iGclxB.js`). No player slow on hit was found in the bundles.
- Ours: drill bots support `hitSlow` (`engine/sim/src/drill_round.cpp` 686, `scene_doc.cpp` 1094, `studio_compile.cpp` 1412). `engine/sim/src/weapons.cpp` 63 uses `taggedStance` and `taggedSpeed` only for accuracy error, not movement. Duel players are never slowed.

## Investigation, 8 Dec 2026

- The installed 91eb5be bundle's heavy, far shotgun and wall penetration curves use the same duration, starting scale and Hermite tangents as `data/rulesets/upstream-drills.json`. The C++ `tag_scale` uses the same polynomial and `player_shot` uses the same 10 m far-shotgun boundary and stronger-slow replacement rule. Upstream uses `qI` and grounded time when `movement === "game"`, otherwise `$I` uses elapsed ticks. The shipped upstream app selects `game` (see `docs/WEAPONS.md`). Its grounded predicate `zP` checks path and cross airborne state. AimVal also paused the timer for replay and jump airborne state; `drill_behavior.cpp` now follows `zP`, with a regression test. The non-game upstream tick-time mode is not implemented or verified here.
- Searched `C:/Users/Ryan/source/repos/AimVal/assets-local` recursively in `*.json`, `*.ndjson` and `*.txt` for `TaggingInfo`, `tagging.?slow` and `tagging.?multiplier`. The only matching file was `_work/dsauto/json/ShooterGame/Content/Characters/_Core/Comp_CharacterFalling.json`, which references `CallFunc_GetCharacterTaggingSlowPercent_SlowPercentage`; `tools/fmodel_inspect.py` identifies it as a character falling blueprint, not weapon tagging data. No per-weapon values were found by this search. Player tagging remains open.

## Change

1. Bot parity: compare our `hitSlow` bot slow with upstream `ZI`, `qI` and `$I` (duration, strength, recovery curve, per tick) and port any difference.
2. Player tagging, for drills and Duels alike, matching VALORANT: on taking bullet damage the player's max speed is scaled down and recovers over a short time. Use VALORANT's per weapon tagging values from the local extraction (weapon data TaggingInfo or equivalent) through repo tooling only; never touch VALORANT, the Riot Client or Vanguard. If the values cannot be found, stop and report rather than inventing numbers.
3. Duels: the slow is part of the shared movement prediction (`predict_movement` in engine/net, `move_player` in duels.cpp 710), driven by server hit events, so client prediction and the server agree. Add the tag state to the snapshot and bump the protocol version (Rust codec included).
4. Tagging also feeds the existing accuracy `taggedStance` and `taggedSpeed` so both effects use one state.

## Tests and verification

- Unit tests for the slow curve and for server and client prediction agreeing under hits.
- Real client, Solo Duel and a bot drill that shoots the player, log speed per tick around a hit, under build/validation/hit-slow/.
