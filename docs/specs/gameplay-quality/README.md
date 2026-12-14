# Gameplay quality and local hosting — implementation specs
These are **unimplemented** engineering work packages, not fixes or claims of runtime parity. Start P0 reload audio and 3P reload independently after agreeing on shared reload event semantics. HRTF can prototype independently but land after reload audio stability. Map parity and z-fighting share importer/render ownership: agree on captures and avoid concurrent edits to the same material/geometry code. VFX can inventory in parallel. Quick Host is an independent transport/security project; do not ship before gates pass. Each task requires a separate code PR with tests and evidence. Keep user-derived proprietary assets outside Git.

- [01-reload-audio-safety](01-reload-audio-safety.md)
- [02-hrtf-remote-audio](02-hrtf-remote-audio.md)
- [03-third-person-reload](03-third-person-reload.md)
- [04-quick-host-secure-p2p](04-quick-host-secure-p2p.md)
- [05-map-low-settings-parity](05-map-low-settings-parity.md)
- [06-map-z-fighting](06-map-z-fighting.md)
- [07-map-vfx-verification](07-map-vfx-verification.md)

