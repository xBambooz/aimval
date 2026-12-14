# Human duel calibration and authored angle candidates

Aggregate only: 5 sessions, 1,938 rounds, 307 distinct (map, scene) pairs, 2,520 sparse diagnostics. 1,910 eliminations, 25 timeouts, 3 abandoned. Server runs at 128 Hz but diagnostics are not 128 Hz trajectories. Raw logs and individual identifiers are not included.

| Map ID | Rounds | Valid sight-to-shot n | Median ms | First shots hit/fired | Head hits/zone hits |
|---|---:|---:|---:|---:|---:|
|ascent|196|320|312.50|69/371|200/412|
|bonsai|414|532|257.81|302/710|245/835|
|duality|556|853|281.25|222/1034|567/1105|
|infinity|25|43|375.00|13/46|23/52|
|jam|214|322|289.06|82/397|227/456|
|plummet|108|158|343.75|36/180|93/174|
|rook|134|210|304.69|60/247|127/258|
|triad|291|482|320.31|120/545|287/556|
|All|1938|2920|296.88|904/3530|1769/3848|

Sight-to-first-shot 10/25/50/75/90%: 164.06, 234.38, 296.88, 367.19, 484.38 ms. First-shot hit 25.61%, head share of zone hits 45.97%; fight duration median 1863.28 ms. These are two-player pooled outcome benchmarks, not rank-specific observations. First-shot hit fraction is not the internal firstAccuracy knob, and reaction includes aiming and firing decisions. Do not directly overwrite reactionSeconds or rank benchmarks. No precise yaw/pitch sequences, burst lengths or movement timelines were recorded. Use matching denominators for future native comparisons and hold out whole sessions/scenes.

## Authored map knowledge
Initial candidate set: first pinned catalog scenario per map, finite humanoid spawner centres rounded to centimetres and deduplicated within 0.5 m. Area centres are candidates, not guaranteed locations. Source: unkwsr/open-aim @ e2f5531ba33e34bb390e385004837c1530881569.

- ascent: scenarios/ascent-a-main-attack-pre-aim-easy.json (14 centres)
- bonsai: scenarios/split-a-main-attack-pre-aim-easy.json (15 centres)
- duality: scenarios/bind-a-attack-through-a-short-easy.json (17 centres)
- infinity: scenarios/abyss-a-main-pre-aim-easy.json (20 centres)
- jam: scenarios/creator-lotus-c-hold-long-againt-op.json (0 centres)
- juliett: scenarios/creator-sunset-a-pre-aim.json (19 centres)
- pitt: scenarios/creator-pearl-drill-a.json (21 centres)
- plummet: scenarios/summit-a-main-attack-pre-aim-easy.json (20 centres)
- port: scenarios/creator-icebox-drill-a-pre-aim.json (33 centres)
- rook: scenarios/corrode-a-main-attack-pre-aim-easy.json (18 centres)
- triad: scenarios/creator-haven-a-long-hold.json (0 centres)

Native validation required: both sides, all maps/scenes and spawn extremes, hidden target invariance, elevation, no-route detection, server tick cost and native combat metric distributions. Local recovery is not global navigation. A wider drill corpus and consented per-tick telemetry are needed for more complete angle and movement modelling. No parity claim.

Supplementary source: jam: scenarios/lotus-a-main-attack-easy.json (20 centres).

Supplementary source: triad: scenarios/creator-haven-c-holding-immortal-op.json (1 centres).

At runtime the controller considers authored points in a rank-dependent view sector, rejects statically occluded points, preserves defender hold with a smaller sweep, and adjusts both pitch and yaw. Existing noisy spawn hint is retained as a sector anchor, not a live hidden target. No native accuracy claims.
