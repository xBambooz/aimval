# Checkpoint 0 — Wave 1 handoff
Integration branch: feature/keyboard-calibration-lab. Original dev pin: 499e5a4701badafd328c35d5468c4203f8889f2d.
Use the SHA of the commit containing this file as checkpoint 0 (coordinator publishes exact SHA). Contracts implementation parent: f7ca5af57e6e431ac3d68bf418fa621a553ac44e.
Read DESIGN-CONTRACT.md and README.md here, your original assignment, and RESEARCH.md supplied in the pack. No changes to shared contracts, existing normal gameplay or build registration without coordinator review.

## Worker ownership and branches
- 01: calibration/01-mechanics-research — docs/keyboard-calibration/research/, data/calibration/pro-presets.json and source manifests, apps/tests/calibration_mechanics_tests.cpp. No physics source edits.
- 02: calibration/02-input-telemetry — engine/input/src/calibration_telemetry.cpp and new engine/input/include/av/input/calibration_*.hpp, apps/tests/calibration_telemetry_tests.cpp and apps/tests/fixtures/calibration/telemetry/. Existing raw input and simulation call-site hooks: send patch proposal to coordinator.
- 03: calibration/03-device-safety — engine/calibration/device/ and apps/tests/calibration_device_tests.cpp, apps/tests/fixtures/calibration/device/. Own base device adapter, manual adapter and mock; no actual Wooting writes.
- 04: calibration/04-scenarios — data/calibration/scenarios/, engine/sim/src/calibration_scenarios.cpp and new engine/sim/include/av/sim/calibration_scenarios.hpp, apps/tests/calibration_scenario_tests.cpp, apps/tests/fixtures/calibration/scenarios/. No global physics changes. Pinned upstream tree and AimVal tracked tree did not reveal deadzone-named file. Original workshop export unverified; if unavailable use original MIT scenario via existing scene doc v2 system, document no claim of upstream identity.
- Shared changes only by 00: CMakeLists.txt, apps/tests/CMakeLists.txt, contracts header, shared menu/settings/routes/input/simulation hook sites. Use unique worktrees/build dirs. Existing branch name? inspect and use suffix rather than overwrite.

## Evidence
Standalone C++20 smoke PASS (GCC 14.2.0): strict warnings enabled, exit 0. Git blob SHA matches local source: header f216dda6052dd05207882211f0c7fe255658be1d, smoke d185de1762f725312007a4851a2cb1e40fc2f978. Design file content identical except final newline. No full repo checkout due DNS; CMake/CTest registration unexecuted, CI/protection unverified, Windows/HID untested. Readback.matches is effective group equality only; adapter must separately verify all supported active fields and capabilities, complete snapshot, conflict clearance, consent and integrity. Never use canonicalized values for exact restoration.

## Return to coordinator
Commit/push only your branch. Return branch, base SHA, final commit SHA, owned files, tests and commands (separate synthetic from native evidence), shared-file patch notes and blockers. No worker PR or integration/dev merge. If already working off earlier provisional commit, preserve your work and rebase/cherry-pick onto checkpoint 0 in your isolated branch without force-pushing another agent's work; report actual ancestry. Coordinator reviews all four branches before checkpoint 1. Do not start 05–08 until that barrier.
