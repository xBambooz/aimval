# PvP and Duels

F1 and F2 cover private online rooms and staged 1v1 Duels.

The headless deployment scaffold is documented in [Server hosting](SERVER_HOSTING.md).

## Rules `av_sim` follows from day one

- Inputs in, results out: a tick takes `PlayerInput { tick, buttons, moveAxes, yaw, pitch, shots[] }` per player and produces state. Nothing in the sim reads the platform, the clock or the renderer.
- Fixed 128 Hz tick for networked play, matching Riot's description of Valorant ("clients and servers always update movement, physics, and other related systems with a fixed timestep: exactly 128 times per second", [Peeking into VALORANT's Netcode](https://www.riotgames.com/en/news/peeking-valorants-netcode)).
- Seeded randomness owned by the room and the round, so client prediction and server agree on spread.
- A hitbox history ring buffer per player (32 ticks, 250 ms) exists in every build, even offline, so rewind code is exercised by tests early.

## Shape

```
client (Windows)                VPS
 aimval.exe  --UDP-->  aimval_server (Linux, one process, many rooms)
     |                         ^
     +--HTTPS--> lobby service (Node) -- creates rooms, issues join codes and room tokens
```

- Lobby service: `POST /rooms {map, mode}` returns a six-character code (no 0/O/1/I). `POST /join {code}` returns the map, mode, weapon, game endpoint and a short-lived room token. Rooms close when empty for 60 s.
- Game server: one Linux process hosts many rooms. Map collision is loaded once per map and shared read-only. AV12 uses authenticated UDP and signed join tokens. GameNetworkingSockets and encrypted game traffic remain open.
- Windows client: use Online to host a room or enter its code. The launcher forwards `aimval://join/<code>` to `aimval.exe --join <code>`. The HUD shows the code, phase, score and round results. Escape opens the match overlay with Resume, Settings and Leave.
- Identity: a display name at first; Discord sign-in later if the Workshop question settles on Discord.

## Netcode model

| Part | Choice | Valorant reference |
|---|---|---|
| Server tick | 128 Hz | Verified (Riot) |
| Client input | One input command per tick, sent redundantly (last 4 ticks per packet) | Riot describes a server move queue slotted by move number |
| Server move queue | Keep a small queue of upcoming moves, adjust the basis to stay healthy; if a move is missing, assume held keys continue | Riot: "we guess that they continued to hold down whatever keys were being held" |
| Own movement | Predicted on the client, reconciled on correction | Verified (Riot) |
| Remote players | Interpolated with a target of one buffered tick, user setting for more | Riot targets "one buffered frame of movement data for clients" and offers a buffering setting |
| Shots | Client sends shot with its tick and sub-tick fraction; server rewinds hitboxes to what the shooter saw (tick minus interpolation delay) and traces | Verified (Riot rewinds; no numeric limit published) |
| Rewind limit | 250 ms, a design choice, tunable | Riot says limits exist, no number |
| Snapshots | 128 Hz, delta compressed against the last acked snapshot | Design choice |

Duel snapshots carry player stance, active slot, ammo, zoom, weapon timers, health and armor.
The event stream shares the datagram and has its own cumulative acknowledgment. A room keeps up
to 64 events for up to five seconds and sends up to six pending events per snapshot, ordered by ID.
If the receiver falls behind retention, it gets a full snapshot and the remaining events.
Reconnect starts from a full snapshot and a fresh event cursor. Snapshots are authoritative for
the current scene, phase, scores and controls. Shot and Foley effects expire after 32 ticks and
are discarded after a scene change.

Tests before any human plays: a bot client with scripted inputs at 0, 40, 80 and 150 ms simulated latency and 2% loss; rewind tests that a shot at a strafing target registers with rewind and misses without it.

Network RTT appears below Client FPS in PvP rooms and in online and solo Duels.
Each new input acknowledgment measures the time from preparing its input packet for send to
receiving the server snapshot. A sample includes up to one server tick (7.8 ms) of waiting for that
snapshot. The overlay refreshes twice a second and shows the median of the last second of samples.
Packet loss estimates server-to-client loss from snapshot sequence gaps in the last five seconds,
with late arrivals filling gaps while they are in the window. Video > Stats defaults to Network RTT on
and Packet loss off. The two network stats are hidden in drills and Creator play because those modes
have no server.

## Duels

What Ryan described: pick a map, the server loads both players in and runs one realistic 1v1 situation after another, like Refrag's Duels ("Pick a map, and get thrown straight into consecutive 1v1 fights", [Refrag](https://refrag.gg/blog/refrag-modes-that-are-great-for-co-op-with-friends)). Refrag's exact rules are not public; the round flow below is AimVal's own.

Ryan's choices (2026-12-02): private rooms joined by code (no ladder); a duel bot that plays like a person and shoots back, with skill set by rank, for testing and solo play; setups drafted by agents and placed or pruned by Ryan in the Creator.

### Duel bot

The bot joins a room as a real client so it exercises the same netcode path as a friend would.

- Process: `aimval_bot --join <code> --rank <iron..radiant> [--seed N]`, headless, built on `av_sim` and `av_net`. The server can also spawn one itself for a solo room (`POST /rooms {map, mode: "duels", bot: "immortal"}`).
- It sends the same `PlayerInput` stream a player sends. It sees only what a client sees (snapshots after interpolation), so it is subject to peeker's advantage like a person.
- Skill profile per rank in `data/duels/bot-ranks.json`: reaction time (mean and spread from first visible pixel to first shot), flick model (time to target scaled by angle, overshoot chance and size), tracking error, first-shot accuracy, counter-strafe timing before shooting, spray control length, crouch and jiggle-peek habits, pre-aim quality (how close the crosshair sits to likely angles). Iron is slow and loose, Radiant is fast and tight; values are tunable data.
- Behaviors per setup role: hold an angle, peek wide, jiggle, swing late, reposition after a miss.
- Bot debug spectator view remains open.

Drills' `shooter` behavior keeps working for offline drills; the duel bot is a separate, player-shaped brain because it must move and peek, not stand and shoot.

### Setup data: `data/duels/<map>.json`

```json
{
  "map": "ascent",
  "setups": [
    {
      "id": "a-main-vs-site",
      "name": "A main push into site anchor",
      "sides": {
        "attacker": { "spawn": { "area": [[x,y,z],[x,y,z]], "yaw": [min,max] }, "loadout": "rifle-heavy" },
        "defender": { "spawn": { "area": [[x,y,z],[x,y,z]], "yaw": [min,max] }, "loadout": "rifle-heavy" }
      },
      "freezeSeconds": 1.5,
      "timeLimit": 15,
      "weight": 1,
      "tags": ["entry", "a-site"]
    }
  ]
}
```

### Round flow

AV12 carries the last settled scene with its own map, map generation, scene ID and round.
Reaction and active fight duration use 32-bit ticks, with `0xffffffff` reserved for a missing
reaction. The same scene records feed the server history and both seats' summaries.
The lobby can fetch missed records by session and seat, in pages of up to eight.
A reconnect abandons the interrupted scene and draws a fresh one. The initial
map grace is 90 seconds after the first peer joins. A later disconnected
seat has a separate 60-second reservation.

Pause and its three-second resume countdown hold the phase clock. At the end of
the countdown the same phase resumes with its remaining ticks. Death and fade
keep their shared origin. Host and guest use the same terminal summary.

1. Pick a setup by weight, skipping the last two used when possible, and randomly assign sides with the room seed.
2. Freeze: both players placed at random points in their areas with random yaw in range; movement locked for `freezeSeconds`, mouse look allowed.
3. Fight until one dies or `timeLimit` passes (draw).
4. Short result card (winner, damage, time to kill, reaction time), then the next setup. No buy phase.
5. The session ends at its scene limit or by leaving. Per-setup outcomes and reaction stats go to history.

Solo Duels: the same room flow with the duel bot as the opponent at the rank the player picks.

### Authoring setups

Both ways, per Ryan:

- Agent drafts: `tools/duels/draft-setups.mjs <map>` proposes setups from the map's minimap callouts, the spawner positions in that map's drills (pre-aim spots are real angles), and collision line-of-sight checks so both sides can actually meet. Drafts land in `data/duels/<map>.draft.json` with a reason per setup.
- Ryan's pass: Creator > Duel setups opens bundled drafts and local edits. Select a setup and side, click the map to move its spawn area, then use the height and yaw fields. Test against bot runs that setup in-process at the selected drill rank. Approve setup writes the map's approved set to `%APPDATA%/AimVal/duels/<map>.json`. Copy that file to `data/duels/` in the server's working directory and reload the cached map to publish it. Live rooms read approved setups only.

### Player collision

Duelists block each other like Valorant capsules (radius 0.42 each, so contact at 0.84 m, height
1.96 m minus the crouch drop). `sim::MovementBlocker` carries an explicit radius and height; the
drill bot clip keeps its scale rule. `DuelRoom::move_player` and the movement room build the other
seat's blocker from the positions at the start of the tick (so both seats see the same obstacle and
a dead player never blocks), and `OnlineSession::predict` builds it from the latest snapshot. A
blocked player loses only the velocity into the other capsule and is pushed out at up to 12 m/s,
so a diagonal approach slides around instead of sticking. Tests: `apps/tests/net_duel.cpp`
("Duelists block each other..."): head on, walking into a standing player and a diagonal slide at
0 and 60 ms, gap never below contact minus 6 cm, no per tick step above 8 cm, and no extra
correction over the walk away baseline at 40 ms. Drill bots already block through the same path.

### Always-on arena (implemented, AV17)

Goal: one persistent room on the game server for up to 8 players running several independent
1v1 Duels at once on the same map, like a CS2 duel or arena plugin. Players only see, hear and hit
their current opponent. Private Duel rooms stay as they are.

Shape: an arena is a Rooms level container of pods. A pod is today's two seat `Room` with its own
`DuelRoom` simulation, hitbox history, event stream and snapshot history, so everything that is
per opponent (snapshots, Foley and shot events, hits, tracers, projectiles, rewind) is filtered by
construction and the wire format of a pod stays what the client already decodes. The container owns
the peer table (up to 8 sessions, one UDP session each) and moves a session between pods on the
server. A session in no pairing sits in a solo pod: a `DuelRoom` in free play mode with one seat,
so the player runs around the map and no opponent exists to see.

Rules:

- Pairing runs once per server tick, only when 2 or more sessions are unpaired and every one has
  been in its solo pod for at least 1 second. Pick a random pair from the unpaired set but avoid
  each session's last opponent when another choice exists. With exactly 3 unpaired players the
  oldest waiter is always included, so the three rotate.
- A new pod loads a scene through the existing `MapCache` and `maxLoadedMaps` rules. A pod
  that cannot get the map (`MapBusy`) leaves both players unpaired and retries next second.
- A pod ends when its session completes, a member leaves, or a member times out. The survivor goes
  back to the unpaired set with the leaver recorded as last opponent. A session that disconnects
  mid duel frees its seat in the container immediately; reconnect inside `peerTimeout` returns it
  to its pod.
- The arena never ends on its own: it has no `emptyRoomTimeout` and no `noHumanTimeout`.
- Moving a session to a pod bumps the snapshot `generation` and the client resets prediction, as
  on a new scene. The client finds its seat by session id, so it needs no seat in the welcome.

Wire and client: `Snapshot` gets `arenaWaiting` (true in a solo pod) and the version becomes AV17,
since an AV16 client would not decode it. The HUD shows "Waiting for opponent" while it is set.
Joining: the lobby lists the arena as an always-on room (a fixed entry in the lobby config, with
the player count) and issues a normal room token for it on join; the hosting menu shows it above
the private room controls. The arena is created from the server config at startup (map, weapon
tier, `arenaCapacity`), so a server restart keeps it without lobby help.

Implementation notes (`engine/net/src/rooms.cpp`, tests in `apps/tests/net_arena.cpp`):

- The arena room ID is the fixed tag `ARENA` (hex `4152454e410000000000000000000000`). A token for
  it routes to `connect_arena`, which seats the session in a solo free play pod (mode `pvp`).
  `arena.capacity` (2 to 8) bounds the sessions, and the arena does not count toward `maxRooms`.
- Every pairing is a new pod from the simulation factory with the arena's `mode`
  (`duels[-weapon][-scenes]`). Pod generation and event ids start above everything the two source
  pods used, so the client resets prediction and accepts the new event stream. The client takes its
  seat from the snapshot player ids (`Client::seat()` follows it), not from the welcome.
- Deviation from the design: there is no seat reservation. A peer that times out leaves the arena
  like `leave`, and a returning player gets a fresh session and a solo pod.
- Arena pods ignore the `changeMap` and `endSession` controls and the config has no scene limit
  (a completed pod would send `complete` and the client would end its session), so a pod only
  ends when someone leaves. If a pod does finish anyway, both players are re-queued.
- A new pod's duel starts its `loadId` at 1. `frame_loop` resets `attempted_online_load` while
  `arenaWaiting` so the next pairing stages its map.
- Lobby: the fixed code `ARENA2` is listed first by the party `list` op (`arena: true`, `count`,
  `capacity`) when the game server lists an arena, `/party join` returns `started` and `/join`
  returns the token for it. Without an arena (or an AV16 server) nothing is listed. Only the Node
  lobby does this, `services/lobby-rs` is not updated.
- Captures: `node tools/server/capture-arena.mjs build/release` runs a loopback server with the arena,
  the real lobby and the real client on monitor 2 with the Duel bot as opponent, and writes
  `waiting.png` and `paired.png` through `AIMVAL_TEST_ARENA_SHOT`.
- Tests cover pairing (2, 3 and 8 players, rotation, no immediate rematch, capacity), `MapBusy`
  retry, leave and rejoin mid duel, per pod visibility and event isolation, and the lobby listing.

## Loadouts

The host chooses a weapon from the Early, Mid or End tier. Both players use the selected weapon and the tier's armor. The room data is in `data/rulesets/duels.json`. The current catalog has Classic, Ghost and Sheriff in Early, Stinger, Spectre, Bulldog and Guardian in Mid, and Vandal, Phantom and Operator in End. Bandit and the KAY/O emissive variants need content support.

### Code worth mining

| Project | Use | License |
|---|---|---|
| [j4asper/AIO-1v1-Plugin-CS2](https://www.github.com/j4asper/AIO-1v1-Plugin-CS2) | Ready-up flow and map switching for a two-player room | Check |
| [rockCityMath/CS2-Multi-1v1](https://github-users.yhajoa.workers.dev/rockCityMath/CS2-Multi-1v1) (successor of splewis csgo-multi-1v1) | Round reset and arena spawn handling (Ryan chose private rooms, not its ladder) | MIT (per search result, check before copying) |
| [dollannn/cs2-retakes](https://github.com/dollannn/cs2-retakes) | Spawn editing commands and per-site spawn data | Check |

These are CounterStrikeSharp (C#) plugins. Port ideas and data shapes, not code, unless the license allows it.

## Ruleset

Duels use the pinned upstream movement rules (`data/rulesets/valorant.json` over `upstream.json`), the same for both players in a room. `engine/net` compiles the rules into `network_movement_rules()`, so matching server and client builds share the same numbers. The game UDP version (`gameUdpVersion` in `engine/net/include/av/net/transport.hpp`) rejects clients and servers with earlier transport layouts. The client setting and `--movement-ruleset` select movement in drills and Creator play. The server status reply names the compiled ruleset (`movementRuleset`).

### Player model slot (AV18)

The skin identity list (join hello, moves batch, skins event, welcome) has a fourth entry, the player model id. Only `tung` is a valid id, and the server clears it for any player it has not marked allowed (`Peer.modelAllowed`, set by the devtools branch from the dev hello). Clients without `content/agents/tung.pack` show the default agent. AV17 clients and servers reject each other, so the client (Dev publish), game server and Node lobby move together. Build the pack with `node tools/agents/build-tung-sahur.cjs <zip>`; the release publish ships it to Dev and Live.

### Scene smokes (AV19)

A scene may carry up to 6 smokes, `{agent, x, y, z, delay}` (agents in `smokeAgents`, `engine/net/include/av/net/smokes.hpp`, timings in `data/rulesets/smokes.json`). The duel snapshot state (`DuelState::smokes`, the Rust codec `DuelSmoke`) lists each with its centre in millimeters and the absolute tick it finishes forming: 17 bytes each, one count byte when a scene has none. The server arms them at the start of each round (`delay` 0 is already formed, so form = round start minus the expand), shifts them with a pause, and treats a smoke that is holding (formed until its duration ends) as an occluder for `duel_can_see` (reaction timing, the Duel bot, the client minimap sight). The client draws the same smokes from the snapshot. AV18 clients and servers reject each other: client (Dev publish), game server and lobby move together.
