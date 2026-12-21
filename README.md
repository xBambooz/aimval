<p align="center">
  <img src="https://bambooz.dev/aimval/images/aimval-logo.svg" height="64" alt="">
  <picture>
    <source media="(prefers-color-scheme: light)" srcset="https://bambooz.dev/aimval/images/aimval-text-logo-dark.svg">
    <img src="https://bambooz.dev/aimval/images/aimval-text-logo-white.svg" height="64" alt="AimVal">
  </picture>
</p>

**aimval** is a native Windows C++20 and DirectX 11 VALORANT aim trainer and online 1v1 Duels client built on top of [openVaim](https://github.com/unkwsr/open-aim). Unlike the browser-based Electron and Three.js upstream, aimval reimplements the simulation, renderer, audio mixer, and netcode in native C++ and Rust with RmlUi menus, 128 Hz Valorant-calibrated movement and gunplay, buffered raw mouse input with NVIDIA Reflex, and dedicated server multiplayer Duels.

<p align="center">
  <a href="https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe"><img src="https://img.shields.io/badge/Download_for_Windows-ff5361?style=for-the-badge&logo=windows&logoColor=white" alt="Download for Windows"></a>
  <a href="https://bambooz.dev/aimval/"><img src="https://img.shields.io/badge/Website-bambooz.dev%2Faimval-1b252d?style=for-the-badge" alt="Website"></a>
</p>

<p align="center">
  <img src="https://img.shields.io/endpoint?url=https%3A%2F%2Fbambooz.dev%2Faimval%2Fapi%2Fdownloads.json&amp;cacheSeconds=300" alt="Estimated downloads" title="Includes an estimate for earlier downloads">
  <img src="https://img.shields.io/github/v/release/xBambooz/aimval?label=Release&color=ff5361" alt="Release">
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-1b252d" alt="Windows 10 or 11">
</p>

<p align="center">
  <img src="https://bambooz.dev/aimval/images/readme-haven-long-18.webp" alt="Gameplay on Haven in aimval" width="100%">
</p>

## Credits & Upstream Attribution

aimval is built on **[openVaim](https://github.com/unkwsr/open-aim)** by **unkwsr** and the openVaim contributors. Upstream openVaim provides the scenario format, drill catalog, map geometry, agent data, and skin definitions that aimval imports and runs natively. Both projects are MIT licensed. VALORANT maps, models, and audio belong to Riot Games, are never redistributed by aimval, and aimval is not affiliated with or endorsed by Riot Games.

## Key Differences & Features in aimval

- **Native C++20, DirectX 11, and Rust Engine**: Replaces the upstream Electron and Three.js stack with modular native libraries (`av_core`, `av_sim`, `av_render`, `av_latency`, `av_input`, `av_audio`, `av_net`, `av_ui` on RmlUi) and a Rust asset packer (`av_pack`), backed by a build-time versioned DXBC shader library and validated render pass registry.
- **Online 1v1, Arena, and Solo Duels**: Adds networked PvP Duels with private room codes, an always-on public Arena and server browser, self-hostable Windows and Linux servers, randomized spawn sides, TDM-tier loadouts, KAY/O emissive color variants, Valorant-style killfeed and combat report, and offline Solo Duel bots ranked from Iron to Radiant.
- **128 Hz Valorant-Calibrated Simulation & Input Pipeline**: Runs a fixed 128 Hz movement and combat step (`valorant` ruleset by default, with `upstream` selectable for drill parity), ordered buffered raw mouse input with click-time shot aim, NVIDIA Reflex integration, live video setting changes without restarting, and Alt+Tab responsiveness fixes.
- **Rendering, VFX, and Telemetry Upgrades**: Includes PVS object culling, calibrated map lighting, depth-aware enemy tracers with 100 ms self-tracer fade, a data-driven skin and agent VFX system (including flash, blade, and world effects), explicit DXGI device-loss reporting, and optional Tracy CPU profiling (`AIMVAL_TRACY`).
- **VALORANT Settings Import, Migration, and Launcher**: Copies sensitivity, scoped multipliers, crosshair, and keybinds directly from local VALORANT config without ever opening VALORANT, Riot Client, or Vanguard; migrates compatible openVaim playlists; and ships a lightweight Windows installer (`AimValSetup.exe`) and delta-updating launcher (`AimValLauncher`).

## Training, Duels, and Customization

- **Map Drills & Creator**: Practice pre-aim routes, site retakes, anti-flash duels, and custom scenarios on real maps, or build and export drills in the Creator.
- **Multiplayer & Solo Duels**: Host a private 1v1 by room code, join the Arena queue, or warm up offline against rank-scaled Duel bots.
- **Settings & Sensitivity Sync**: Import your VALORANT sensitivity, ADS/scope multipliers, crosshair, and binds in one click, or convert sensitivity from other FPS titles.

## Get AimVal (Windows)

1. Download [AimValSetup.exe](https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe) and run it (no administrator prompt required).
2. The first install downloads roughly 2.5 GB of runtime assets.
3. Launch AimVal to train or duel. The built-in launcher keeps the client updated automatically.

**Requirements**: Windows 10 or Windows 11 (64-bit) and a DirectX 11 compatible GPU. AimVal is free and never interacts with VALORANT, the Riot Client, or Vanguard.

## Host a Duels Server

1. Download [AimVal-Server-Windows-x64.zip](https://github.com/xBambooz/aimval/releases/latest/download/AimVal-Server-Windows-x64.zip) and extract the archive.
2. Run `start.bat`, accept the terms in your browser, choose a map and ruleset, and press **Start**.
3. Servers start private by default. Select **Public** and forward UDP port `7000` to appear in the server browser.

Linux ARM64, Pelican, and Pterodactyl panel packages are available on the [releases page](https://github.com/xBambooz/aimval/releases/latest).

## Build from Source

Building the full Windows client requires **CMake 3.25+**, **Ninja**, **MSVC (C++20)**, **vcpkg** (`VCPKG_ROOT` configured with `x64-windows`), and **Rust / Cargo** (for `rust/av_pack`).

```powershell
# Configure and build (Debug or Release)
cmake --preset dev
cmake --build --preset dev
cmake --build --preset release

# Run fast unit and simulation tests
ctest --preset dev-fast
```

Additional CMake presets and options:
- **Headless server and replay checks**: `windows-replay`, `linux-server`, `linux-replay`, and `linux-sanitize` in [CMakePresets.json](CMakePresets.json).
- **Tracy CPU profiling**: Pass `-DAIMVAL_TRACY=ON` to enable opt-in Tracy client zones.
- **Experimental NVIDIA Reflex Frame Warp**: Configure with `-DAIMVAL_NGX_SDK=<path to Streamline v2.12.0 external/ngx-sdk>` (requires Git LFS for the NGX library and an NVIDIA RTX GPU). Set `AIMVAL_FRAME_WARP_RUNTIME` to the folder containing `nvngx_latewarp.dll`, choose the lowest latency pipeline, disable Smooth aim, set anti-aliasing to Off or FXAA, and enable **NVIDIA Reflex Frame Warp** in Video settings. For repeatable camera sweeps, run the experimental client with `--free-camera ascent --latency-report --pipeline lowest --no-capture --fps-cap 0 --frames 300 --out report.json` (with `AIMVAL_FRAME_WARP_BENCH` set to `off`, `boost`, or `warp` and `--reflex off` or `--reflex boost`).
