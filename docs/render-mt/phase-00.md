# Phase 00 — Bootstrap

Status: implemented (source and test registration); native verification pending.
Base SHA: 499e5a4701badafd328c35d5468c4203f8889f2d.
Implementation code head: eb13006822b5d2f1f604982fa0aa8040492fbd22 (before docs).
Branch: render-mt/00-bootstrap; target: proper-multithreaded-rendering.
PR: #75 — https://github.com/xBambooz/aimval/pull/75.
Reviewed initial PR head: 8349eb98ec1f95e62e1ac74ad6cdc339ce42ab48.
Final note commit changes only this reference; exact final head in PR metadata.

Touched: engine/render/include/av/render/render_mt/{contracts,config,telemetry}.hpp;
apps/client/{client.hpp,main.cpp}; apps/tests/{CMakeLists.txt,render_mt_contract_tests.cpp,
render_mt/CMakeLists.txt}; docs/render-mt/{README.md,phase-00.md}.

Tests: standalone CMake/CTest commands in README; fixture tests cover mode/mask
round trips, strict parsing, unavailable and serial fallback, snapshot value
copy, generation/cancellation, packet keys and missing vs measured-zero
telemetry. GitHub connector cannot run shell or CI; local git DNS unavailable,
so neither portable tests nor Windows build executed at time of initial commit.
No FPS, latency or visual parity claimed. Review source and run portable test
before coordinator merge; Windows compile/smoke and native parity gates later.
No new GPU work, threads, render passes, shader/asset changes, or UI changes.

Integration: new opt-in session CLI request logs requested/effective config;
available mask remains zero; downstream phases implement actual stages and
generation handoff. No environment/saved override added. Rollback: omit flag or
--render-mt legacy:0; original --pipeline behavior remains. Existing upload
synchronization is documented, not changed. No self-merge.
