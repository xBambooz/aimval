# Checkpoint 2 candidate — Wave 2 source integrated, validation OPEN
Integration branch: feature/keyboard-calibration-lab; original dev pin 499e5a4701badafd328c35d5468c4203f8889f2d; CP1 2173f597dbe91ea63f515b72122f7c4772492ecd. Use the commit containing this document as the immutable source candidate; coordinator supplies exact SHA.
Status: source snapshot only, NOT a validated Checkpoint 2 or a release. The previous actual C++ build/test barrier has not cleared. At user direction to integrate 05–08, coordinator prepares the combined source and registration for validation; this does not waive the prior gate. Agents 09 and 10 HOLD until coordinator explicitly authorizes Wave 3 after reviewing actual results. No native activation, device writes, upload, PR or dev modification.

## Integrated source
| Agent | Worker tip | Integration merge |
|---|---|---|
| 05 | 79e0b7543588444517d7e395a5c88acfe31ea0d7 | 37fb012e72b84ecf71618152edc8165bb7d8bccb |
| 06 | 9f8b82f5361044c26bde7338d1a0bcd9ac3ea55a | 1ee30e20ba2892ca117239a55692a4e00c081959 |
| 07 | cb1dccafc5f72f7345b23533eac4e699eae6411a | f887a3f76bd520b75ddb0dadc6b948ff738c0c34 |
| 08 | 416e697acb9e7edc02f6ddb24a19ba16c3b5a9cc | 379b26a4c93156e63de43da6de0028a00c583323 |
All four forked from CP1; 14 distinct additive worker paths; no shared worker edits. Coordinator adds four portable test targets using existing helper before headless return (nine calibration targets total); no live engine linkage. Source and registration review only; not a compiler or native test pass. No changes to frozen ABI.

## Open validation ledger
- CP1 actual standalone C++ tests and full Windows/Linux configure/build/CTest open. No push workflow runs or combined status at CP1; sandbox git ls-remote failed DNS. All four Wave 2 handoffs explicitly report tests not executed. Run all nine calibration executables plus existing regression tests on isolated accessible checkout. No synthetic test implies physical validation.
- 05: engine/calibration/wooting/README.md. Empty verified firmware/configuration allowlist, no SDK integration, no native read/write/capture. Require exact board/firmware/transport, documented or reviewed protocol, readback and unrelated-field preservation, durable journal and restore/crash/unplug/replug evidence. GatedAdapter stays denied; manual fallback.
- 06: game/services/calibration/AGENT-06-HANDOFF.md. Manual confirmation remains self-report; restore required before result disclosure. Local history/consent implementation needs native filesystem permissions, locking, durability, recovery and UI verification. Aggregate preview only, send always denied; endpoint/privacy/TLS/server logs and binning approval open. No upload or reminders.
- 07: engine/calibration/replay/AGENT-07-HANDOFF.md. Synthetic replay model only, neutral prior; require exact firmware semantics, physical depth calibration, provenance/capture integrity, clock uncertainty and real edge agreement policy before native ranking. No live input injection. 
- 08: engine/calibration/optimizer/HANDOFF.md. Policy version 0, preregistered false; quotas 12/6/4 and weights 25/20/15/15/15/10 proposals only. Freeze validity, retry diagonal scheduling, missingness, reliability/tails, practical delta, independent paired-block counts, transfer and uncertainty before human testing. Three finalist blocks may not supply enough independent pairs; use bounded extension or inconclusive, not relaxed evidence. Actual telemetry-to-cue join, classifier, sim predicate, restore and physical provenance unverified; no recommendation.
- CP1 native capture, exact consumed-edge association, authoritative sim accuracy predicate, real map/bot determinism, parser validation, exact upstream scenario/license and crash recovery remain open. No changes to these gates. No verified pro settings or measured performance claims.

## Commands on isolated checkout
Windows: cmake --preset dev; cmake --build --preset dev; ctest --preset dev-fast; ctest --test-dir build/dev -L calibration --output-on-failure.
Linux: cmake --preset linux-server; cmake --build --preset linux-server-check; ctest --test-dir build/linux-server -L calibration --output-on-failure.
Record exact SHA, compiler/configure/build/CTest logs and failures; repair via coordinator. The above commands are not claimed executed.

## Wave 3 ownership (NOT AUTHORIZED YET)
After gate review, 09 owns adaptive optimizer/session implementation, 10 owns UI against frozen SessionController and mocks; separate branches/worktrees/build directories from coordinator-authorized exact SHA. 00 owns shared CMake, ABI, route/header registration. 09 must not infer rich observation provenance from inadequate v1 ABI; propose versioned seam and scheduling reconciliation to 00. 10 must hide candidate and score during trials, expose evidence and restore status, locked Sensitivity Finder, local history errors, consent preview only; no native writes or actual navigation activation while gated. Read DESIGN-CONTRACT, prior handoffs and the four Wave 2 handoffs. No worker PR/merge/dev push; 11 alone handles one PR after required PC validation per decision 33.
