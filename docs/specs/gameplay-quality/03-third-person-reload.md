# P0 — Replicated third-person reload animation
Observed: engine/net/include/av/net/snapshots.hpp contains weapon.reload, apps/client/frame_loop.cpp:3422 sets agent.reloading, and engine/render/agents/agent_renderer.hpp exposes reloading. The inspected agent_renderer.cpp has no reload handling.
## Implementation
- Trace authoritative reload start/end and duration through snapshot interpolation and 3P clip selection. Use simulation time; add sequence or phase only if existing data cannot disambiguate, with protocol compatibility.
- Select compatible 3P clips from authorized local assets, retarget skeleton and weapon/magazine sockets, blend upper-body reload with locomotion. Cover weapon classes and per-shell/tactical variants where supported.
- Handle interruption, weapon switch, death, late join and repeated snapshots; do not restart clips every packet. Preserve first-person animation and authoritative ammo/timing.
## Gates
Automated pose/replication tests and two-client captures at varying latency/loss; correct reload and magazine attachment, no T-pose or snap, cancellation consistent. Cover drills, solo duels and online.
