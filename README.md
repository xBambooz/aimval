<h1 align="center">AimVal</h1>

<p align="center">A native aim trainer and duel client for Windows.</p>

<p align="center">
  <img src="https://img.shields.io/github/downloads/xBambooz/aimval/total?style=flat&label=Downloads&color=00e550" alt="Downloads">
  <img src="https://img.shields.io/github/v/release/xBambooz/aimval?label=Release&color=00e550" alt="Release">
  <img src="https://img.shields.io/badge/Platform-Windows-0078D6" alt="Platform">
</p>

<p align="center">
  <a href="https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe"><b>Download for Windows</b></a>
  &nbsp;&middot;&nbsp;
  <a href="#duels">Duels</a>
  &nbsp;&middot;&nbsp;
  <a href="#drills">Drills</a>
  &nbsp;&middot;&nbsp;
  <a href="BUILDING.md">Build from source</a>
</p>

## Built for the mouse

AimVal uses C++ and Direct3D 11. The Windows client reads raw mouse input and tracks fractional movement across frames.

- Raw mouse input bypasses Windows pointer acceleration. Mouse smoothing is optional.
- Yaw is 0.07 degrees per count at sensitivity 1, with the fractional remainder kept, so no counts are lost at low sensitivity or high DPI.
- The simulation runs at a fixed 128 Hz.
- NVIDIA Reflex through NVAPI, a flip-model swap chain at one frame of latency, and support for presenting with VSync off.

Measured on 2026-12-02 on a 240 Hz display with Reflex on and VSync off, 600 frames at a 240 FPS cap:

| Pipeline | Frame time p50 | p99 | PC latency |
|---|---:|---:|---:|
| Game thread plus render thread (default) | 4.166 ms | 4.470 ms | 4.410 ms |
| Everything on one thread | 4.167 ms | 4.539 ms | 0.231 ms |

See the [client frame loop](apps/client/frame_loop.cpp) and [mouse retimer](engine/input/include/av/input/mouse_retimer.hpp) for the implementation.

## Duels

Play a real player online, join the always-on Arena, or play Solo Duels against a bot with a rank from Iron to Radiant. The bot joins as a real client, sees only what a player would see and shoots back.

- A 128 Hz authoritative server rewinds hitboxes to what the shooter saw, so hits land where you aimed.
- Private rooms with a join code and an `aimval://join/<code>` link.
- Score, damage, reaction time and a results history after the match.

## Drills

Practice pre-aim routes, site retakes, tracking and grid shooting across more than 90 drills. Bots peek, hold angles and trade.

Use Playlists to repeat a drill, set a round length, or play one entry on its own. Creator builds custom drills and imports drill JSON files.

## Settings

Bring your VALORANT sensitivity, ADS multiplier, crosshair and keybinds over in Settings, or type your own. The Collection holds weapon skins.

## Download

1. Run [AimValSetup.exe](https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe) and pick a folder. It installs per user, with no admin prompt.
2. Setup downloads the game and builds the map packs. A first install takes a few minutes.
3. The launcher keeps Live and Dev channels up to date and starts the game.

Requires Windows 10 or 11, 64-bit, and a Direct3D 11 graphics card. Setup downloads about 2.5 GB.

## Credits

Built on [openVaim](https://github.com/unkwsr/open-aim): its drills, maps, agents and skins, and the content formats we import. openVaim is MIT licensed. Its maps, models and sounds belong to Riot Games, and AimVal never redistributes them. Not affiliated with or endorsed by Riot Games.
