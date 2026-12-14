# Duel bot calibration

## Evidence (accessed 2026-12-14)
- Tracker Network, [headshot rates by rank](https://tracker.gg/valorant/articles/is-your-headshot-rate-actually-good-for-your-rank/): competitive PC, Oct 28–Nov 11 2026, 4.5M players. Headshot rate is head hits / all landed hits, not bullets fired. The config uses division 2 as each tier's representative (Radiant is a single tier).
- [Offangle replay benchmarks](https://offangle.pro/stats): 2,311 submitted matches, observational and self-selected; the Radiant sample is especially small (566 Vandal bullets, 326 time-to-damage observations). Vandal tap/burst/spray categories refer to 1 / 2–4 / 5+ consecutive bullets. Use these as approximate bullet shares, not group probabilities. Time to first damage runs from ~805 ms Iron 2 to 480 ms Radiant, including aim, firing and misses, not raw human reaction time.
- Riot [11.08](https://playvalorant.com/en-us/news/game-updates/valorant-patch-notes-11-08/), [3.0](https://playvalorant.com/en-us/news/game-updates/valorant-patch-notes-3-0/), [9.10](https://playvalorant.com/en-gb/news/game-updates/valorant-patch-notes-9-10/): movement accuracy, rifle recovery and situational tapping/bursting/spraying. Use AIMVAL's actual movement and weapon simulation rather than force hit results.

## Rank behavior
The source data is descriptive, not an exact model of rifle-only isolated duels. Aim selection, crouch, tracking error, moving-shot willingness and deadzone frequency are authored hypotheses; they are not measurements of rank-specific crouch/deadzone usage. Actual landed HS% is not equal to head-aim intent.

| Rank | Ranked median HS | Initial duel target HS (not measured) |
|---|---:|---:|
| Iron | 11.4% | 11–15% |
| Bronze | 13.7% | 14–17% |
| Silver | 17.1% | 17–21% |
| Gold | 20.3% | 21–24% |
| Platinum | 23.2% | 24–27% |
| Diamond | 25.6% | 27–30% |
| Ascendant | 27.8% | 30–34% |
| Immortal | 30.5% | 33–37% |
| Radiant | 31.9% | 35–39% |

The target bands intentionally increase the uplift gradually for stronger rifle-only practice opponents. Do not claim the bands are achieved until measured. The same seeded profile produces variable group lengths, aim-height intent and movement. Lower tiers favor prolonged crouching and inaccurate moving shots; high tiers use shorter groups and recovery strafes, with occasional reversal shots and short crouches. At long range, tap weight rises and spray weight falls. The server still resolves all shots, spread, cover, damage and collision.

## Navigation and safety
A missing, reached or non-progressing peek transitions to a bounded local search after an intentional defender hold. A valid peek remains the primary goal. Search probes cardinal directions around the last local anchor, never teleports, and never fires without visibility. This is not a general navmesh planner: multi-corner routes, elevation changes, ledges and authored spawn faults need native map review. Smoke/occlusion remain authoritative.

## Verification and release gate
- Run the existing network duel suite, especially the 30-round seeded replay with simulated packet loss, valid wide peek, and fully occluded no-peek regression. Profile tests verify ordering and range-dependent group mix.
- Collect server-resolved head/body/leg hits, total fired bullets, misses, first contact to first damage, actual movement speed at shots, crouch duration, firing group length, and time without progress. Use actual hit events rather than inferred intent. Stratify by rank, weapon, distance, map and seed; target at least 1,000 landed rifle hits per rank and report confidence intervals.
- Compare rifle-only landed HS share to target bands; adjust aim intent and angular error independently of fire cadence. Validate monotonic aggregate difficulty and realistic time-to-damage, not perfect per-round outcomes.
- Exercise every shipped duel scene on both sides including missing/reached peeks, corner blockage, ramps, smoke, visibility loss/reacquisition, and round/map transitions. Verify no blind shots, indefinite stationary stalls or off-map probes.
- Review close spray, mid burst, long tap and reversal/crouch animation clips in-game at native tick rate. Test pistol/SMG/sniper loadouts separately: Vandal-derived groups are not weapon-specific calibration. No native build, live map sweep or statistical calibration was performed in the connector-only editing environment. Do not merge as validated until these checks pass.

## Player movement counterplay
The previous controller used the live remote pose every tick once the first flick completed. That made sustained tracking unnaturally perfect even with random shot error. The new controller keeps one second of visible observations, samples a rank-dependent delayed pose (165 ms Iron down to 55 ms Radiant, additional to network interpolation), predicts only a limited fraction of that delay from the old velocity, and limits total yaw/pitch correction per tick (125–420 degrees/s). All numbers are authored tuning hypotheses, not measured human tracking latency.

- A wide swing produces angular tracking error, especially close to the bot.
- A strafe reversal/deadzone can catch the bot still tracking the old direction; a brief prediction can overshoot.
- Micro-peeks and full cover breaks clear visual history, and re-exposure requires another reaction/flick. No unseen pose is recorded and firing remains gated by current visibility.
- Crouches and vertical changes affect the delayed eye position; stationary opponents remain easier to track.
- No direct damage or hit probability multiplier is based on the player's inputs; actual movement, aim and the existing shot simulation decide outcomes.

New deterministic tests exercise the observation delay, reversal, clear/reacquisition, rank ordering and bounded angular correction. Native verification still needs paired seeded scenarios (stationary, wide swing, short micro-peek, repeated A/D reversal, crouch transition), reporting hit rate, first damage time and survival by rank, distance and latency. Compare identical weapon/cover/seeds; do not promise movement always wins. Validate that higher ranks still punish predictable repetitions and that timing is not excessively exploitable. Rank labels now survive the lobby connection and local preview; all nine strings and both killfeed participant sides have formatting tests.

## Pro-inspired profiles and duel scoreboard (2026-12-14)
NRG's current roster is confirmed by https://www.vlr.gg/team/1034/nrg/ and https://valorantesports.com/en-US/teams/nrg. Use the same unfiltered [VCT 2026 Americas Stage 1 event](https://www.vlr.gg/event/stats/2860?agent=all&exclude=&min_rounds=200&sort=kd) for all five to avoid mixing event filters. Earlier affiliations are historical. This supersedes the preliminary mixed-event sample.

| Player | Rounds | HS% | ACS | ADR | KAST | K:D | FK | FD |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Ethan | 489 | 24 | 186 | 123.8 | 74% | .93 | 39 | 33 |
| mada | 489 | 22 | 201 | 126.4 | 70% | 1.03 | 81 | 90 |
| skuba | 489 | 23 | 173 | 113.9 | 72% | .92 | 40 | 42 |
| eeiu | 360 | 27 | 182 | 120.1 | 65% | .93 | 29 | 16 |
| zekken | 323 | 20 | 226 | 139.0 | 68% | 1.05 | 54 | 50 |

Opening involvement (FK+FD)/round is ~15%, 35%, 17%, 13%, 32% respectively; team role, utility and map context confound these statistics. All-weapon HS percentages are not rifle-only or practice target metrics. The aim intent and mechanical parameters are separately authored, not fit to these event percentages.

### Peer-reviewed research and implementation
- [Assessment of human expertise and movement kinematics in first-person shooter games](https://doi.org/10.3389/fnhum.2022.979293), Frontiers in Human Neuroscience (2022): 32 pro/semi-pro players, four VALORANT players; anonymous, speed/precision and movement trajectory vary with task demands. Supports distance-sensitive correction, not individual player identification.
- [Exploring the mechanisms of target acquisition performance in esports](https://www.sciencedirect.com/science/article/pii/S0747563222003740), Computers in Human Behavior (2023): separates recognition, movement and verification phases; supports a short configurable correction/verification phase before a firing group.
- [Modeling visually-guided aim-and-shoot behavior in first-person shooters](https://doi.org/10.1016/j.ijhcs.2025.103503), International Journal of Human-Computer Studies (2025): models perception, motor execution and shooting decisions using 20 players including 10 pros; supports delayed visual state, bounded prediction, and variable motor error. Simplified experimental task, not full VALORANT matches.
- New verification policy tolerates larger angular error at close range, smaller at distance; a finite timeout preserves imperfect firing and prevents stalls. Distinct per-profile verification timing, tolerance, reaction, flick and prediction are explicitly **hypotheses**, not fitted individual measurements.

### Ranked and qualitative evidence
Tracker's public NA leaderboard snippets (https://tracker.gg/valorant/leaderboards/ranked/competitive, 2026-12-14) show handles ethan#404 (V26 Act VI, 508 RR, 114 wins), eeiu#1da (V26 Act VI, 515 RR, 180 wins). Historical V25 Act VI leaderboard shows zekken#nicol (769 RR, 103 wins). Identity is not independently confirmed; leaderboard snapshots vary, no individual ranked HS or weapon breakdown verified. No comparable verified ranked data for mada/skuba. Do not fill missing values or use leaderboard RR as a mechanical parameter.
- [mada's NRG Esports Academy/ZOWIE session](https://www.youtube.com/watch?v=eLI0Csg58wE), Sep 27 2026, contains his aim/movement routine and ranked/VCT VOD breakdown. [Zekken coaching analysis](https://www.youtube.com/watch?v=pmkYrCQLuAo) offers qualitative ranked context. These are leads for POV annotation, not peer-reviewed or frame-counted here.
- Annotate at least 100 eligible rifle engagements per player initially (target 300+), from full POVs not highlight reels. Record range, stance, first visible frame, movement reversal, first shot, first hit if observable, burst size, inter-shot gaps, crouch onset/duration, angle approach and context. Mark missing/uncertain observations, exclude spectator views from mouse kinematics, split by map/weapon/side and reserve held-out matches. Use independent second annotator on 20% with agreement reporting. Compare distribution and uncertainty, not just means. Only replace authored parameters with reproducibly measured values; never claim a faithful replica before held-out native validation.
- Five NRG-inspired selections are labeled as such; official logo integration remains pending asset verification.

Private/solo duel TAB scoreboard shares the existing arena HUD and shows completed server-confirmed kills, deaths, HS share, streak and own RTT. It excludes skipped/abandoned rounds, counts elimination trades for both seats and avoids duplicate results. The scoreboard shows authoritative match score independently of kills; opponent RTT is not transmitted and is shown as unavailable. Arena watch controls remain arena-only. Native validation: check human/solo/local duels on all maps, timeout/trade/skip, reconnect, map transitions, TAB/escape and buy menu, existing arena watch functionality, and both Rml and ImGui bot selectors.
