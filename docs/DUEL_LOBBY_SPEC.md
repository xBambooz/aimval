# Big Duel lobby spec

Future mode for when AimVal has real players: 1 or 2 public servers, each one lobby of up to 50
players on one map, where everyone plays 1v1 Duels against one opponent at a time, like CS2 duel
and arena plugins. Ryan's answers from the 2026-12-09 questionnaire.

## Base

The always-on arena (`docs/NETCODE_DUELS.md`, Always-on arena, AV17) is the starting point: a
container of two seat pods on one map, where players only see, hear and hit their current
opponent. This mode grows it from 8 to 50 sessions and adds map rotation, lobby UI and moderation.
The game server stays C++; no Rust rewrite.

Memory: one loaded map per server (Ascent peaks near 430 to 560 MB) plus one staging slot during a
map swap. Two servers fit in 4 GB. CPU for 25 pods at 128 Hz is not measured yet: run
`node tools/server/smoke-duel.mjs build/release` for the per-room tick cost before setting the cap,
and check the Pelican CPU limit.

## Map pool

- Only real VALORANT maps. The empty arena, Creator maps and custom maps never load on these
  servers.
- Active pool mirrors Riot's current competitive rotation. It lives in one server config list and
  is edited by hand each act. Every other real map AimVal has is in the inactive pool.
- Maps AimVal has today: Ascent (`ascent`), Split (`bonsai`), Bind (`duality`), Abyss (`infinity`),
  Lotus (`jam`), Sunset (`juliett`), Pearl (`pitt`), Summit (`plummet`), Icebox (`port`), Corrode
  (`rook`), Haven (`triad`). A map needs approved Duel scenes (`data/duels/<map>.json` or the scene
  feed) before it can enter either pool.

## Map rotation

- The map changes every 30 minutes, or early after a passed RTV.
- Map vote: 2 minutes before the timed switch, a panel at the left middle of the screen lists 5
  maps, picked with keys 1 to 5. The 5 slots are 4 random active maps plus 1 random inactive map,
  never the current map. Players can change their vote until it closes.
- Most votes wins. Ties pick randomly among the tied maps. With no votes, the server picks randomly
  among the 5.
- RTV: a player types `rtv`. It passes at 60% of the lobby (3 of 5, 30 of 50), counted against
  current players so leavers drop out. A passed RTV opens the same 5 map vote for 30 seconds, then
  switches. Assumption: Ryan accepted "60% then vote of 3" and then described the 5 slot panel, so
  RTV reuses the 5 slot vote. RTV is locked for the first 5 minutes on a map and while a vote is
  open.
- Switch: the server loads the winner into the staging slot while the vote runs. At the switch,
  every pod ends, all players move to the new map together with a VALORANT loading screen
  (`docs/LOADING_SCREEN_SPEC.md`), and pairing starts again. Session stats carry over.

## Pairing

- Random opponent every scene: after each kill (or a draw), both players go back to the unpaired
  set and get a new random opponent. Keep the arena rule that avoids your last opponent when
  another choice exists.
- Weapons: player choice. Each player fights with their own pick from the buy menu.
- Odd player out sits out one scene and spectates, rotating so the same player never sits twice in
  a row.
- Challenge a player: send a duel request to a named player (scoreboard or chat command). On
  accept, the two pair as soon as both finish their current scene.
- Rematch: after a scene, both press a key within a few seconds to stay paired for one more scene.
- Avoid player: you are never paired with players you blocked. Lasts for the session.
- Duel a friend: two players lock a pair for as long as both want; either can unlock it, which
  returns both to random pairing.

## Lobby UI

Every lobby screen is 1:1 VALORANT, built from FModel exports the same way as the killfeed
(`docs/KILLFEED_VALORANT_SPEC.md`) and the HUD work.

- Scoreboard: VALORANT's Tab scoreboard with all lobby players, kills, deaths, headshot percent,
  ping and current streak.
- Text chat: VALORANT's chat box with all chat and whispers. Reuse the lobby chat transport where it
  fits.
- Killfeed: the existing 1:1 killfeed shows only your own kills and deaths, plus lobby wide entries
  for any player on a streak of 5 kills or more without dying. From the 5th kill on, each of that
  player's kills shows with a Roman numeral that keeps counting like VALORANT Deathmatch and Team
  Deathmatch: V, VI, VII, VIII and up.
- Spectating: VALORANT's observer view. Used while sitting out, and any player can choose to
  watch any pair from the scoreboard.

## Servers and joining

- Server browser only: the main menu lists both servers with map, player count and cap, ping and
  time to the next map change. No quick play button.
- Both servers run the same rules.

## Stats

- Session stats (scoreboard) live in the game server and reset when it restarts, either for a new
  version or a full restart. Map switches keep them.
- Lifetime leaderboard: kills, deaths, headshot percent and scenes won, stored by the lobby service
  and shown in the lobby and the main menu.

## Moderation

- AFK kick: kick a player with no input for 90 seconds or 3 scenes in a row.
- Admin commands (from the server console and in game for Ryan): kick, ban, mute, change map, end
  the vote, set the map pool.
- Player report: report from the scoreboard with a reason. Reports go to a log Ryan reviews,
  with the reported player's recent session stats.
- Vote kick: a player starts it from the scoreboard; it passes at 60% of the lobby, cannot target
  an admin, and each player can start one per 5 minutes.

## Open questions

- Player identity for the lifetime leaderboard, bans and avoid lists. Today players only have a
  display name (`docs/NETCODE_DUELS.md`, Identity), which anyone can copy. Discord sign-in is the
  noted later option.
- Lobby cap per server: 50 is the target; confirm after the CPU measurement.
- AFK and vote kick numbers above are proposals.
- Whether a scene that ends in a draw (trade) counts for streaks.
