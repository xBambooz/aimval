# AimVal release

Run from a clean checkout in PowerShell. The Release preset builds and tests the
artifacts. GitHub `dev` is the Dev channel and GitHub `main` is the Live channel.
Agents push to `dev`. Run `publish-live.bat` (`tools/release/release-live.ps1`) to release:
it raises the `vcpkg.json` version by one (0.1.9 becomes 0.2.0), pushes that commit to `dev`
and `main`, tags `v<version>`, creates the GitHub release on `xBambooz/aimval` with
`AimValSetup.exe` as its only asset, and starts the sync task, which publishes `main` to Live.
The release notes are the `PATCH_NOTES.md` section for that version. The stable link
`https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe` always downloads
the newest setup, which downloads the game from bambooz.dev.
Add `-DryRun` to print the next version without changing anything.
A Dev version is the vcpkg version plus the commit ID. A Live version is the plain vcpkg
version, and Live refuses to publish the same version twice. Live needs no access code.
`publish-dev.bat` publishes Dev by hand from the committed tip of local `dev`.

## Automatic Dev builds

Dev's **Check for updates on Play** checkbox starts enabled. Play checks the signed
feed, applies an available update, and opens the game. Turn it off to play the
installed build. Opening the launcher or changing channels still checks for updates.

Publish the checkbox launcher once with `publish.ps1 -Channel dev -KeepSetup`.
Existing installations get that launcher from the normal Dev update. The public
setup remains usable for new installations.

On the Windows signing PC, run `sync-dev.ps1 -MinimumCommit <full-commit-sha>`
with Task Scheduler every minute while the owner is signed in. Each run publishes
GitHub `main` to Live (`build/github-live`) and then GitHub `dev` to Dev
(`build/github-dev`). Pushes that only change `docs/` or Markdown files (other than
`PATCH_NOTES.md`) are recorded without a build. Use the
commit of the published checkbox build as the minimum so the task waits for that
build to reach GitHub. Add `-CheckOnly` to check readiness without publishing.
The task builds and tests each branch in its own checkout, remembers the
last successful publish, and skips builds while a game is running. Its logs are
`build/github-live/sync.log` and `build/github-dev/sync.log`. Publishing waits for this PC to be available.
Automatic publishes reuse the existing setup and sign the current Dev launcher.
The signing checkout reads the generated Dev runtime assets from
`AIMVAL_RELEASE_ASSETS` (by default, the main checkout's `assets-local`).
The signed files include the Solo Duel HUD, KAY/O first-person arms, the local
KAY/O bot model and visor face, Prelude and Kuronami variants, and
each map's skybox and configured ambience clips. The publisher encodes
ambience to Ogg Vorbis using ffmpeg from `AIMVAL_FFMPEG`, PATH, or the
sibling Upscaler checkout. Publishes fail if any required input is missing,
or if a file under the assets folder is neither shipped nor listed in
`localOnly` in `publish.mjs`. A new local asset must go into one of the two.
The installer imports every pinned upstream viewmodel, including the Classic
and knife models that loadouts equip.

```powershell
.\tools\release\publish.ps1 -Channel dev -DryRun
.\tools\release\publish.ps1 -Channel dev -LocalRoot "$PWD/build/tmp/release-site"
.\tools\release\publish.ps1 -Promote <printed-dev-version> -LocalRoot "$PWD/build/tmp/release-site"
node tools/release/deploy.mjs verify build/tmp/release-site <printed-public-key>
```

Local publishing generates and reuses a test key in `build/tmp` and configures
the Release build to trust it. The local flow supports testing from a checkout
that only builds the client. Production requires the importer, setup and
launcher. Put their release targets under `apps/import`, `apps/tools`,
`apps/setup`, `apps/launcher` or `apps/installer`, or at the build root.

Generate the production key once with `node tools/release/keygen.mjs <path>`.
Use `%USERPROFILE%\.secrets\aimval-release-ed25519.key` or set
`AIMVAL_SIGNING_KEY` to a path outside the checkout. Paste the printed public constant into
`apps/installer_common/public_key.hpp`. The publisher checks that this matches
before building. It uses the `BAMBOOZ_DEPLOY_HOST`, `BAMBOOZ_DEPLOY_USER` and
`BAMBOOZ_DEPLOY_KEY` user environment variables for SSH. A dry run exits before
key handling, building or connecting.

The served `.json` files are signed envelopes. Each starts with 128 lowercase
hex characters and a line feed. The remainder is the exact signed UTF-8 JSON.
Clients may send `X-AimVal-Key` from older installs; the server ignores it. Fetch a fresh
manifest on each check, and retry reading both files if the channel index and
manifest versions differ during a publish. A verified channel manifest is
sufficient to specify all of that version's blobs. The previous manifest is
kept server-side for retention and promotion.

The setup and launcher link `av_installer_common` and include `installer.hpp`.
Set their `MSVC_RUNTIME_LIBRARY` to `MultiThreaded$<$<CONFIG:Debug>:Debug>`
to match the library. Use a fresh partial file for each manifest check.
Resume game and upstream files by keeping partials keyed by their expected hash.
Publish a completed version directory under a new name, then switch the active
version by atomically replacing `current.json`.

Setup and the launcher run the version's adjacent importer as
`aimval_import.exe --all`, with that version folder as its working directory.
`AIMVAL_UPSTREAM` points to the verified raw tree and `AIMVAL_PACK_ROOT` points
to the destination for imported packs. Packs from importers that write to the
version folder's `content/` are also collected into the shared destination.
Exit code 0 marks import complete. Import output goes to `logs/content-import.log`.
Both production and local releases include the importer, its runtime DLLs, and the
expected viewmodel catalog in `data/viewmodels.json`. The manifest also carries the pinned
agent bundle (`CnrSARj_.js`, `CnrSARj_.models.bin`) and the agent mesh and texture files, so
`aimval_import --all` writes `agents/rig.pack`, `agents/default.pack` and every agent and
third-person weapon pack beside the map and viewmodel packs.

Run `powershell -NoProfile -ExecutionPolicy Bypass -File tools/release/test-install.ps1`
to publish two signed local revisions and run the install and update on a loopback
server. The default run skips downloading and importing content. It writes
`build/validation/md-install.json` and six captures under `build/validation/md/`.
Add `-FullContent` and point `AIMVAL_UPSTREAM` to the pinned Git checkout to
exercise the real importer, verify the pack counts, and record install time and size
in `build/validation/md-install-full.json`. Both modes use a per-run folder under
`build/tmp/install-test` and skip shell registration.

## Server install

Create `/var/www/aimval` writable by the deploy user and readable by nginx.
The deploy user needs Node on the SSH path. Split the provided nginx snippet
at its context comments, placing the map at HTTP scope and the location in the
existing bambooz.dev HTTPS server. The download page at `/aimval/` is part of the
site checkout (`VPS Website Bambooz.dev`), not the publisher: it lives in
`/var/www/aimval/index.html` and `/var/www/aimval/images/`, reads the player count
from `/aimval/lobby/online` and the release totals through the cached
`/aimval/api/release.json` proxy. Publishing a channel never touches those files.

### Dev access code gate

The Dev channel manifest (`/aimval/dev/manifest.json`) requires the
`X-AimVal-Access` header matching the active code in
`/etc/nginx/aimval-dev-access.conf`. Live manifests, `channels.json`, blobs,
and `AimValSetup.exe` remain open without an access header.

Rollout order:
1. Ship the launcher with `X-AimVal-Access` support first and let existing Dev
   installations self-update, then enable the gate so old launchers are not cut
   off from their own self-update.
2. On the VPS, create `/etc/nginx/aimval-dev-access.conf` and `/opt/aimval`
   writable by the deploy user (and readable by nginx), and allow the deploy
   user passwordless `nginx -t` and `systemctl reload nginx`.
3. Run `node tools/release/dev-access.mjs rotate` to generate an 8-character
   code, write `/etc/nginx/aimval-dev-access.conf` and
   `/opt/aimval/dev-access.json`, and reload nginx to enable the gate.

Use `node tools/release/dev-access.mjs show` to print the current code or
`rotate` to issue a new code. Never commit a live code to Git.

Set a Cloudflare Cache Rule to bypass cache for paths starting with
`/aimval/` and purge any cached AimVal URLs before enabling access. Even
authorized blob requests send CDN no-store headers. Private clients may cache
the immutable blobs locally. Check that a request without a key returns 403
after fetching the same URL with a valid key.

If an interrupted publisher leaves `/var/www/aimval/.publish-lock`, confirm
that the publisher has exited before removing that directory and retrying.
