# P0 — Reload audio clipping and duplicate playback
Observed: apps/client/drill_audio.cpp:542 triggers reload on reloadEndTick changes; bot reloads use a rising edge. Online Foley is routed in apps/client/online_session.cpp:1228. engine/audio/src/bank.cpp:1087–1160 stops an action group and schedules multiple layers, including a Prime Guardian clip gain of 1.5. These are suspects, not confirmed causes.
## Implementation
- Capture audio PCM peak/RMS/true peak and per-actor event traces for stock and supported skins, local/bot/online. Reproduce before editing.
- Identify reload by stable actor and action sequence; deduplicate prediction/reconciliation and duplicate/reordered packets; cancel pending delayed sounds on interruption, death, or equip; separate remote actors' action voices.
- Audit layer delays and levels against authorized local Wwise metadata; preserve intentional layers, choose one variant per layer, correct excessive gain at source. Add a conservative output safety limiter only if warranted, with clipping telemetry.
- Preserve local firing and unrelated audio. Do not hide the problem with master volume changes.
## Gates
Automated event/PCM tests for each weapon class, repeat input, interrupted reload, simultaneous actors and loss/reconnect. Two-client listening and before/after recordings. No clipped normal reload, duplicate event or delayed orphan audio; intentional layers intact.
