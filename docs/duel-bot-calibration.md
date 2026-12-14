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
