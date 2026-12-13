<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://bambooz.dev/aimval/images/aimval-logo.svg">
    <img src="https://bambooz.dev/aimval/images/aimval-logo-dark.svg" width="112" alt="">
  </picture>
</p>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://bambooz.dev/aimval/images/aimval-text-logo-white.svg">
    <img src="https://bambooz.dev/aimval/images/aimval-text-logo-dark.svg" width="360" alt="AimVal">
  </picture>
</p>

<p align="center">A free aim trainer for VALORANT players. Warm up on real maps or duel a friend in realistic in-game scenarios.</p>

<p align="center">
  <a href="https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe"><img src="https://img.shields.io/badge/Download_for_Windows-ff5361?style=for-the-badge&logo=windows&logoColor=white" alt="Download for Windows"></a>
  <a href="https://bambooz.dev/aimval/"><img src="https://img.shields.io/badge/Website-bambooz.dev%2Faimval-1b252d?style=for-the-badge" alt="Website"></a>
</p>

<p align="center">
  <img src="https://img.shields.io/github/downloads/xBambooz/aimval/total?label=Downloads&color=ff5361" alt="Downloads">
  <img src="https://img.shields.io/github/v/release/xBambooz/aimval?label=Release&color=ff5361" alt="Release">
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-1b252d" alt="Windows 10 or 11">
</p>

<p align="center">
  <img src="https://bambooz.dev/aimval/images/readme-haven-long-18.webp" alt="Gameplay on Haven" width="100%">
</p>

## Warm up playing Drills on real maps

Pick any map and practice the fights you keep running into.

- Clear a site: Learn where to put your crosshair before you turn the corner.
- Win the retake: Take the site back from bots that peek, hold angles and trade.
- Make your own drill: Set up the exact fight you want another shot at.

## Run it back with a friend

Send a friend a room code, jump into an angle you both know and see who gets the first shot off. Swap sides and go again.

- Private 1v1: Pick a map and settle it with a friend.
- Arena: Jump in and play whoever shows up next.
- Solo Duels: Warm up against a bot that shoots back, ranked from Iron to Radiant.

## Import your sensitivity directly from VALORANT

Use your VALORANT sensitivity, scoped sensitivity, crosshair and binds. The import button copies them from the game, so the flick you practice here feels familiar when you queue up.

## Host your own server

Run a Duels server for your friends, or make it public so anyone can find it in the server browser.

1. Download [AimVal-Server-Windows-x64.zip](https://github.com/xBambooz/aimval/releases/latest/download/AimVal-Server-Windows-x64.zip) and extract the whole folder.
2. Run start.bat, accept the terms in your browser, pick a map and settings, then press Start.
3. Servers start private. To list yours publicly, choose Public and forward UDP port 7000.

Linux ARM64, Pelican, and Pterodactyl panel files can be found on the [releases page](https://github.com/xBambooz/aimval/releases/latest).

## Get AimVal

1. Download [AimValSetup.exe](https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe) and run it. No admin password needed.
2. The first install downloads about 2.5 GB and takes a few minutes.
3. Pick a map and get some reps in. The launcher keeps AimVal up to date.

You need Windows 10/11 (64-bit) and any gpu that supports DirectX 11.

## Common questions

**Is it free?** Yes, everything is and always will be free.

**Do I need VALORANT installed?** No. AimVal is its own program and downloads the required files that it needs.

**Can I get banned?** AIMVAL never opens VALORANT, the Riot Client or Vanguard, and will never touch your game files.

More FAQ answers can be found [here](https://bambooz.dev/aimval/#faq).

## Credits

Built on [openVaim](https://github.com/unkwsr/open-aim), which provides the drills, maps, agents and skins AimVal imports. openVaim is MIT licensed. Its maps, models and sounds belong to Riot Games, and AimVal never redistributes them. AimVal is not affiliated with or endorsed by Riot Games.

## Experimental Frame Warp build

Configure with `-DAIMVAL_NGX_SDK=<path to Streamline v2.12.0 external/ngx-sdk>` to include the Frame Warp toggle. The SDK checkout needs Git LFS for the NGX library. Before launching AimVal, set `AIMVAL_FRAME_WARP_RUNTIME` to the absolute folder containing `nvngx_latewarp.dll` in your THE FINALS install. Use an NVIDIA RTX GPU.

Choose the lowest latency pipeline, disable Smooth aim, and select Off or FXAA for anti-aliasing. Enable **NVIDIA Reflex Frame Warp** in Video settings. The prototype warps unzoomed first-person frames on maps, then draws the weapon and HUD. The setting defaults to Off.

For a repeatable 42-degree Ascent camera sweep, run the experimental client with `--free-camera ascent --latency-report --pipeline lowest --no-capture --fps-cap 0 --frames 300 --out report.json`. Set `AIMVAL_FRAME_WARP_BENCH` to `off`, `boost`, or `warp` and pass `--reflex off` for the first run and `--reflex boost` for the other two. The benchmark reports camera-sample age at the Present call and at GPU render completion, using the NVIDIA driver reports for the GPU endpoint. These timings end before display scanout. Set `AIMVAL_FRAME_DUMP` separately to capture frames. Capture mode skips the benchmark timing samples so readback stays out of timing runs. Use benchmark mode `source` to capture the pre-warp camera path.
