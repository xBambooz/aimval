# Agent 03 — device safety handoff

Status: partial implementation, synthetic/manual foundation only; test source committed, execution pending. Base checkpoint 0: 99942cade899c41c7e0da9a7d75e4ed8d70d65d9; original dev pin 499e5a4701badafd328c35d5468c4203f8889f2d. Worker branch calibration/03-device-safety. No PR or integration merge. The released WAVE-1-HANDOFF.md supersedes the earlier provisional checkpoint status. Reviewed authoritative design, bootstrap and research dossier.

## Owned implementation
- device_safety.hpp implements the frozen DeviceAdapter contract for synthetic mock and manual paths. Explicit per-field capabilities and quantized group candidate validation, no guessed protocol, readback of all four movement keys, exact original snapshot (including asymmetric and inactive values), explicit consent, integrity comparison, rollback, recovery lockout, synthetic persistence and slot policy. No hardware access or input injection.
- MemoryJournal and FileJournal preserve exact original snapshot with version, session/device IDs, model/firmware/transport, slot, token and integrity checksum. Journal staged before mock changes, published via atomic no-replace hard link in a private directory. Corruption, mismatch or failed cleanup blocks further writes. FNV checksum detects accidental corruption only, not hostile tampering. FileJournal is a synthetic staging implementation, not certified power-loss durable storage; exclusive controller ownership, Windows ACL/identity and flush verification are still required.
- ManualAdapter exposes explicit self-reported original/candidate/restoration confirmation separately from DeviceAdapter verified readback. Fixed-switch mode rejects tuning; no automatic write or persist method succeeds. UI should make manual steps and partial blinding explicit.
- Mock fault injection: delayed/failed/partial write, missing readback, unplug/replug, slot conflict, invalid capability, corrupt or unavailable journal, unrelated field integrity mismatch, restore failure. Mock slot persistence only after original restore and explicit user consent; no native flash command or API.
- apps/tests/calibration_device_tests.cpp: deterministic synthetic checks of these paths, exact backup restoration, consent and profile invariants; file journal reopening. No physical-device evidence.

## Coordinator registration request (00 owns shared files)
Add an independent standard library test executable following existing CMake test convention:
    add_executable(calibration_device_tests calibration_device_tests.cpp)
    target_include_directories(calibration_device_tests PRIVATE "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/engine/core/include")
    target_compile_features(calibration_device_tests PRIVATE cxx_std_20)
    add_test(NAME calibration_device_tests COMMAND calibration_device_tests)
Verify actual root path before adding. No shared file edited by worker 03.

Standalone from repository root:
    c++ -std=c++20 -Wall -Wextra -Werror -pedantic -I. -Iengine/core/include apps/tests/calibration_device_tests.cpp -o /tmp/calibration_device_tests
    /tmp/calibration_device_tests
Use isolated build/test directory. Neither this compile nor CMake/CTest executed here: direct Git checkout failed DNS, repository connector writes succeeded. No claim of test pass.

## Remaining release blockers / next-wave requirements
- 05: exact Wooting allowlist, independent positive capabilities, least-privilege HID discovery and identity (including transport ownership and stable local device discriminator across reconnect), read-only deadzone context, full backup of all affected native fields/slot and unrelated integrity, conflict/mapping verification, quantization lattice intersections when per-key capabilities differ, write/restore validation and bounded acknowledgement. No actual HID operations implemented by 03. Mock models one common lattice, not a proven hardware lattice.
- Native crash-safe journal: private storage ACL, interprocess exclusive device/session lease, atomic durable publish and flush (file and directory/platform equivalents), stable device identity beyond ephemeral session ID, actual complete native profile snapshot token, restore-on-reconnect and safe handling of stale staging/corruption. No native writes until these gates pass. FileJournal hard link support is required for current synthetic staging path; unsupported filesystem fails closed. No threat-resistance claim.
- Persistent new slot/overwrite are synthetic synchronous examples. Native adapter needs independent durable final-apply state (including cleanup of partially created slots and interrupted persistence), confirmation/readback of selected slot and all values, wear safeguards, no flash-only trial loop. Final native apply cannot use mock success as evidence.
- 06: guided manual manufacturer UI, self-report provenance, display all four original values, explicit backup and restore instructions, user-confirmed persistence/slot selection, warning and abort on conflicts and unknown capability. Manual readback stays unavailable; controller must use manual-specific confirmation state, not mark hardware verified.
- 09/11: invoke restore on cancellation, focus loss, close, exceptions and disconnection; recover pending journal before another session; never show results before appropriate verified or explicitly user-confirmed restore; keep activation hard-off pending tests. Mock has synchronous fault injection, not real delayed asynchronous completion. No runtime registration, device use, real latency measurements, or native test performed.
- Before checkpoint 1: compile/test standalone and via CMake, review code and shared contract integration; do not silently declare native readiness. No dependencies or copied vendor code.
