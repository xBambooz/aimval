# Duel scene coverage: every edited scene is played

Ryan's report (8 Dec 2026): playing a bot, some scenes made in the Duel editor never come up.

## What the code does now

- The live game server has no scene URL and starts with `--dev-duel-drafts`; its volume holds draft scenes. The in-game editor (`game/screens/screen_duel_setups.cpp` 22 to 24, 152 to 176) writes `%APPDATA%/AimVal/duels/<map>.json` and `.draft.json` locally. Those local files are not the server's scene set.
- `engine/net/src/duel_setup.cpp` `validate_duel_list` (198 to 236) silently drops a scene and only calls `invalid(id, reason)` when: a spawn fails collision or kill volume validation (`check_spawns`), spawn capsules overlap, or the ID repeats. The movement capsule changed on 8 Dec (the valorant.json overlay was removed, so upstream capsule and step values apply), and the decoration collision work (docs/DECOR_COLLISION_SPEC.md) can change which spawns pass.
- `engine/net/src/duels.cpp` `refresh_deck` (555 to 580) and `begin_round` (583 to 592) shuffle a deck of all valid scenes and play each once before repeating, and keep new scenes when the list refreshes mid session. A session ends at `sceneLimit` (50, 100, 200 or the rules default), and a map change clears the deck (line 541).

## Likely cause, to confirm first

Investigation in progress: `scene_list` logs each rejection to server stderr, and
`fetch_scenes` keeps a fetched revision only when validation leaves at least one scene.
Ryan confirmed on 8 Dec 2026 that the live server has no scene URL and starts with
`--dev-duel-drafts`. The volume holds drafts, so use the repository's
`data/duels/*.draft.json` as the live scene set for this investigation. The local
validation below did not reject any of those scenes.

Confirmed from this configuration and `load_duel_scene_lists`: the server reads the
volume's local scene file when loading a map. `poll_scenes` returns immediately when
the scene URL is empty, so the server does not automatically fetch website edits.
An external copy or restart could change the volume; neither has been checked here.

## Draft validation results

On 8 Dec 2026, `node tools/duels/check-drafts.mjs` used the pinned 91eb5be upstream
data and the current network movement rules. All 143 repository draft scenes passed;
none were rejected. The validator emitted no rejected IDs or reasons. Counts below
come from each draft file. The log is `build/validation/decor-collision/draft-validation.log`.

| Map | Total | Valid | Rejected |
|---|---:|---:|---:|
| ascent | 13 | 13 | 0 |
| bonsai | 14 | 14 | 0 |
| duality | 14 | 14 | 0 |
| infinity | 14 | 14 | 0 |
| jam | 16 | 16 | 0 |
| juliett | 10 | 10 | 0 |
| pitt | 8 | 8 | 0 |
| plummet | 14 | 14 | 0 |
| port | 14 | 14 | 0 |
| rook | 13 | 13 | 0 |
| triad | 13 | 13 | 0 |

Scenes rejected by `validate_duel_list` on the server. Confirm by:
1. Fetching the scene list the server uses for a map (the scene URL in the server config, read only) and counting scenes.
2. Reading the server's invalid scene messages from the Pelican console or log for the same map (read only; do not restart the server).
3. Running `validate_duel_list` locally on that JSON with the current movement map and rules (add a small CLI or test fixture, for example in tools/duels or an apps/tests case) and listing each rejected ID with its reason.

## Change

1. Surface rejected scenes: the server reports rejected IDs and reasons through the existing scene flag path (`duel-flag-outbox`, tools/duels/forward-flags.mjs) or the lobby health detail, so the website editor can show them. The in-game Duel editor shows the same reason next to the scene.
2. Fix the validation where it is wrong: if spawns fail only because of small decoration collision or the new capsule step height, fix the root (docs/DECOR_COLLISION_SPEC.md) or nudge spawns up to the floor the way VALORANT places them, instead of dropping the scene.
3. Keep the deck rule (each scene once before repeats). Add a log line per round with the scene ID and the deck size.

## Tests and verification

- A test that a list with one bad spawn keeps the other scenes and reports the bad one.
- A test that 20 rounds with 10 valid scenes play each scene exactly twice.
- Run the local validator on every map's live scene list and paste the counts (total, valid, rejected with reasons) into this spec's results section.
