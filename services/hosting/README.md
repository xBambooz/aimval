# AimVal Duels server

## Server terms

I agree to run approved scenes only, protect player data and host credentials, and allow AimVal to check connectivity and process public match results.

## Windows

Install the Microsoft Visual C++ v14 x64 Redistributable matching the build or later. Keep the bundled DLLs beside the server.

Hosts can run AimValServerSetup.exe from bambooz.dev/aimval/setup instead. It asks for the Live or Dev channel (Dev also asks for the Dev access code), installs the server with its runtime and keeps it on the newest build of that channel, installing updates when no players are connected. Run AimValServer.exe --channel live or --channel dev to switch an install.

Extract the entire folder. Run start.bat and accept the terms in your browser. Choose a map and settings, apply them, then start. Keep the console open. On subsequent launches use Start. Save a named preset to reuse settings. Load it, edit values and save under the same name to replace it. Apply settings to activate changes.

## Linux

Install curl and ca-certificates on the host or in the panel runtime image.

Use the archive for your CPU, a compatible glibc system and Node 24. Run `sh start.sh --accept-terms` only if you agree. Later use `sh start.sh`. Console commands are start, stop, restart, status and quit. Stop keeps the manager online. Quit exits. Edit settings.json while the manager is closed. Use the settings object, including visibility, map and capacity. Default capacity is 8. Up to 64 players need 1 vCPU, 1 GB memory and 1 GB disk. Check performance before raising capacity. On each start, start.sh installs the newest Live release first, keeping the old one in release.previous.

## Networking

The dedicated server accepts AV21 and AV20 clients in the same room. Mixed-version rooms keep interactive map doors closed so both clients agree on collision. If doors are already open, they must close before an AV20 client can join.

Private is the default and has no public listing. Select public to publish. Forward the configured UDP port (default 7000) to this machine. Check outbound HTTPS and public IPv4 connectivity. Only the game port needs forwarding. The first map download can take time. Missing approved scenes require an updated package. Abilities start off. Select at least one allowed agent before enabling them.

Enable remote management in the manager or use --management on Linux. Enter the contents of host.key only in the official AimVal host dashboard. Keep this key private. It can control the server and sign sessions. To disable remote control set management to false while stopped, or clear the checkbox. A public listing alone does not enable polling.

## Storage and updates

Windows uses %LOCALAPPDATA%\AimVal\Server. Linux uses aimval-state beside the release folder. AIMVAL_STATE selects a dedicated private directory. Keep settings.json and host.key together outside the installation. Use a separate directory for each server. Stop the manager before replacing the release folder. Never share a configured state directory or include it in a build.

## Containers

From the extracted Linux release run `docker build -t aimval-host .`. If you agree to the terms run `docker run --init -it -v aimval-state:/state -p 7000:7000/udp -e ACCEPT_TERMS=yes aimval-host`. Add `-e REMOTE_MANAGEMENT=yes` to enable the dashboard. The health check monitors the manager, which stays available after a game stop.

## Panels

Import the matching egg, supply an HTTPS tar.gz URL and SHA256 for your architecture, and allocate the game UDP port. The archive must contain start.sh at its root. Set ACCEPT_TERMS to yes if you agree. SERVER_PORT initializes the port on first run. Preserve state on reinstall. Change the saved port if the allocation changes.
