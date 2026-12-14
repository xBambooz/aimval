# P1 — True HRTF and third-person audio clarity
Observed: engine/audio/src/mixer.cpp uses miniaudio panning with a channel gain floor; no demonstrated HRIR convolution. engine/audio/src/bank.cpp can drop enemy source position when enemy_fire_spatial is off, and uses separate fallback/gain. data/audio/spatial-reference.json marks enemy attenuation and occlusion unmeasured. Muffled sound root cause is unconfirmed.
## Implementation
- Audit 1P vs 3P source selection, mono conversion, Wwise event routing, distance, directional gain, occlusion and possible double attenuation. Compare direct and blocked shots at 2/10/20/40m across weapon types and bearings.
- Add persisted Audio > Enable HRTF toggle using genuine binaural HRIR convolution (evaluate maintained Steam Audio or another licensed implementation; pin and verify dependencies). Off = conventional stereo positional mix; centered 1P/UI/music bypass HRTF. Prevent double processing with OS spatial audio; document stereo/mono/device behavior.
- Calibrate remote footsteps, Foley, gunfire, impacts, directional and occlusion cues against measurements, not invented Riot curves. Keep local fire mix unchanged.
- Bound voice CPU and memory, avoid audio-thread allocations/locks, handle device reset and live toggling without pops.
## Gates
Deterministic impulse, bearing, elevation, attenuation and device-switch tests; A/B captured audio, CPU profiling and two-client headphone verification. Clear direct remote shots, directional localization, no double filtering and no local-audio regression.
References: https://playvalorant.com/en-us/news/game-updates/valorant-patch-notes-2-06/ and https://playvalorant.com/en-us/news/game-updates/valorant-patch-notes-8-0/ . Riot's proprietary HRTF is not assumed available.
