# In-client update notification

Players who already have AimVal open must learn that a newer build is out on their channel, and get
one click that updates and restarts the game. Today only the launcher checks for updates (on start,
on channel change and on Play), so a player who keeps the client open never hears about a new Dev
build.

## How openVaim does it (upstream reference)

Source: `.upstream/open-aim/app/release-updates.js`, `release-updates-ui.js`, `lobby-bar.js`.

- The main process checks GitHub `releases/latest` at app start and when the player presses Check
  for updates. A release counts only when its tag is a newer semver and its installer asset carries
  a sha256 digest.
- State machine: `idle`, `checking`, `available`, `latest`, `error`, then `downloading`,
  `checking-files`, `installing`. The renderer receives every state change.
- `pendingVersion` is saved in `release-updates.json` so the Updates button in the lobby bar keeps a
  red "!" across restarts until that version is installed or a check finds nothing newer.
- A toast appears in the lobby only: never while the pointer is locked (in a scenario), never over
  another dialog or loading screen. Text: "openVaim X is available." with buttons "Update now" and
  "Cancel". Cancel hides it until the next launch; the "!" stays. There is no snooze or skip.
- Update now opens the updates panel (version, release notes, progress) and starts the install:
  download, verify size and sha256, then launch the installer or patch helper and quit. The helper
  swaps files after the app exits and restarts it.

## What AimVal reuses

AimVal already has the update machinery in the launcher (`docs/DISTRIBUTION.md`, Update flow):

- `AimValLauncher.exe --play` checks the signed channel feed, installs a newer build if there is
  one, then starts the game (`apps/installer_common/window.cpp` around line 570, `play` in
  `distribution.cpp`). The launcher already waits for a running AimVal to close before it writes.
- `read_channels` and `read_manifest` (`apps/installer_common/installer.hpp`) verify the Ed25519
  signed `channels.json` and manifests. `download` fetches with the access key header.
- `launcher.json` in the install root holds the chosen channel; `load_dev_access_code(root)` reads
  the Dev access code.
- `game/services/updates.cpp`: `running_build_version(executable_folder)` returns the running build's
  version only for an installed build (`<root>/versions/<slot>/aimval.exe`), empty for dev checkouts.
  `open_updates_notes` already asks the launcher to show notes through `aimval://updates/<version>`.

So the client only has to notice the new version and hand off to the launcher. It must not download
or install anything itself, and must not duplicate signature checks: link or call the existing
`installer_common` code.

## Behavior

1. Background check. In an installed build only (non-empty `running_build_version`), a worker thread
   reads the channel from `launcher.json`, fetches and verifies `channels.json` with the existing
   helpers, and compares the channel's version with the running version. It runs 30 s after start,
   then every 10 minutes. Network or signature failures are silent and retried on the next tick.
   Never block the render thread.
2. Version compare. Use the same rule the launcher uses to decide an update is needed (find it in
   `distribution.cpp`, do not write a second semver parser if one exists). Dev versions look like
   `0.4.0-dev.17` and running builds can carry `+<sha>`. Any different signed channel version
   counts as an update, including a change only in the hash suffix.
3. Pending state. When newer: store `pendingVersion` in memory and in a small file under
   `%APPDATA%\AimVal\` (like openVaim's `release-updates.json`), so the Updates button shows a red dot
   right after a restart. Clear it when the running version is equal or newer.
4. Toast. Show on menu screens only (main menu, drill list, Duel lobby). Never during a drill run, a
   Duel round, the buy phase, a loading screen or while another modal is open. If an update arrives
   mid-match, show the toast when the player is back in a menu. Text: "AimVal X is available."
   Buttons: "Update and restart" (primary) and "Later". Later hides the toast until a newer version
   than X appears or the game restarts; the red dot stays.
5. Updates button. With a pending version it shows the red dot and its tooltip reads
   "AimVal X is available". Clicking it keeps today's behavior (launcher notes) and also offers the
   same Update and restart action.
6. Update and restart. Save settings and player data the way Quit does, start
   `<install root>/AimValLauncher.exe --play` (no shell, exact path, same as other launcher hand-offs),
   then quit the client. If the launcher cannot be started, keep the game running and show
   "Could not open the AimVal launcher." In a Duel lobby, leave the party cleanly first.
7. UI follows the active menu stack: RmlUi (`game/screens/player_screens.cpp`, `use_rml_`) and the
   ImGui fallback in `apps/client/menus.cpp`. Style the toast like the existing menu dialogs. No new
   colors or fonts. Sentence case copy, no dashes.

## Dev aid

`AIMVAL_TEST_UPDATE_AVAILABLE=<version>` skips the network and acts as if the channel reported that
version, so the toast can be captured without publishing.

## Tests

- Version compare cases: equal, newer patch, newer dev number, changed `+sha` suffix, dev checkout
  (empty running version) never notifies.
- Toast visibility rules: menu shown, drill or round hidden, modal open hidden, Later hides until a
  newer version.
- Pending file round trip and clearing once the running version catches up.
- The hand-off command line is exactly the launcher path plus `--play`.

## Verify

1. `cmake --build --preset dev`, focused tests, then
   `powershell -NoProfile -ExecutionPolicy Bypass -File tools/check.ps1 -Fast`.
2. Release build. Capture the main menu with `AIMVAL_TEST_UPDATE_AVAILABLE=9.9.9` on the secondary
   monitor (`--monitor secondary`, settings volume 0, never Ryan's mouse or focus, `node
   tools/game-guard.mjs` first). Save to `build/validation/update-notify/menu-toast.png` and look at
   it: toast visible, red dot on Updates.
3. End to end in the install sandbox (`tools/release/test-install.ps1` or
   `install-test-server.mjs`): install version A, start the client from the sandbox, publish B to the
   sandbox feed, confirm the toast appears within one check, click Update and restart through UI
   Automation or a test hook, and confirm the sandbox ends on B with the client relaunched. Stop
   every process you started by PID.
4. Update `docs/DISTRIBUTION.md` (Update flow) and `docs/HANDOFF.md`, merge to `main`, push.
