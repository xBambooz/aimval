<p align="center">
  <img src="https://bambooz.dev/aimval/images/aimval-logo.svg" height="64" alt="">
  <picture>
    <source media="(prefers-color-scheme: light)" srcset="https://bambooz.dev/aimval/images/aimval-text-logo-dark.svg">
    <img src="https://bambooz.dev/aimval/images/aimval-text-logo-white.svg" height="64" alt="AimVal">
  </picture>
</p>

**AIMVAL** is a free aim trainer for VALORANT on Windows. Practice mechanics in a deathmatch that has no score limit. Practice proper angle clearing on actual maps, warm up against bots, other players, or even challenge a friend to a 1v1 duel.

<p align="center">
  <a href="https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe"><img src="https://img.shields.io/badge/Download_for_Windows-ff5361?style=for-the-badge&logo=windows&logoColor=white" alt="Download for Windows"></a>
  <a href="https://bambooz.dev/aimval/"><img src="https://img.shields.io/badge/Website-bambooz.dev%2Faimval-1b252d?style=for-the-badge" alt="Website"></a>
  <a href="https://ko-fi.com/bambooz"><img src="https://ko-fi.com/img/githubbutton_sm.svg" height="28" alt="Support me on Ko-fi"></a>
</p>

<p align="center">
  <img src="https://img.shields.io/endpoint?url=https%3A%2F%2Fbambooz.dev%2Faimval%2Fapi%2Fdownloads.json&amp;cacheSeconds=300" alt="Estimated downloads" title="Includes an estimate for earlier downloads">
  <img src="https://img.shields.io/github/v/release/xBambooz/aimval?label=Release&color=ff5361" alt="Release">
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-1b252d" alt="Windows 10 or 11">
</p>

<p align="center">
  <a href="https://bambooz.dev/aimval/clips/6e0a1960a93b7c1f5cbdb12fc987b491d9546df253c0b1d82ed9c52e82ce89f3-web.mp4"><img src="https://bambooz.dev/aimval/images/readme-haven-tower.webp" alt="Watch the full AimVal duel on Haven from A Tower" width="100%"></a>
</p>

## Getting started

You'll need a 64-bit version of Windows 10 or 11 and a graphics card that supports DirectX 11.

1. Download and run [AimValSetup.exe](https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe).
2. Open AIMVAL and let the launcher finish downloading the game files. It handles future updates automatically.
3. Import your VALORANT settings to use your usual sensitivity, crosshair, and key bindings. You can do this without opening VALORANT.

## Native Linux practice client

The Linux client plays **Arena targets** and **Surge tracking** offline using AimVal’s drill simulation and an OpenGL renderer. The full menus, map packs, audio, Workshop, and online modes are currently Windows client features.

To build on x86-64 Linux, install a C++20 compiler, CMake 3.25+, Ninja, Rust with Cargo, vcpkg, and the SDL3, OpenGL and GLU development packages. With `VCPKG_ROOT` pointing to your vcpkg checkout, run these commands from the source directory.

```sh
cmake --preset linux-client
cmake --build --preset linux-client
./build/linux-client/apps/client/linux/aimval
```

Use the mouse to aim and left-click to fire. WASD moves where the drill permits it. F1 opens Arena targets, F2 opens Surge tracking, Enter restarts the round, and Esc quits. Run `ctest --test-dir build/linux-client --output-on-failure` for both offscreen round tests with Mesa software rendering.

## Ways to practice

- Line up your crosshair before you peek a corner or practice retaking a site in **map drills**.
- Warm up offline in **Solo Duels** against bots ranging from Iron to Radiant.
- Share a room code with a friend for a **1v1** or join the **Arena** to face other players.
- Browse community drills in the **Workshop** or build your own in the **Creator**.

If you already use openVaim, you can bring your compatible playlists into AimVal.

<details>
<summary>Host your own Duels server</summary>

You only need these steps if you want to run a dedicated server on Windows.

1. Download [the Windows server](https://github.com/xBambooz/aimval/releases/latest/download/AimVal-Server-Windows-x64.zip) and unzip it.
2. Run `start.bat` and accept the terms in your browser.
3. Choose a map and rules, then select **Start**.

Servers are private by default. To list yours in the server browser, set visibility to **Public** and forward UDP port `7000` on your router.

The [latest release](https://github.com/xBambooz/aimval/releases/latest) also includes Linux builds for x64 and ARM64 and packages for Pelican and Pterodactyl.

</details>

<details>
<summary>Build AIMVAL from source</summary>

To build the Windows client, install CMake 3.25 or later, Ninja, MSVC with C++20 support, vcpkg, and Rust with Cargo. Set `VCPKG_ROOT` to your vcpkg installation and use the `x64-windows` triplet.

```powershell
cmake --preset dev
cmake --build --preset dev
ctest --preset dev-fast
```

For a release build, run `cmake --build --preset release`. See [CMakePresets.json](CMakePresets.json) for server and replay builds.

</details>

## Credits

[openVaim](https://github.com/unkwsr/open-aim) now uses the AIMVAL engine. Thanks to **unkwsr** and the openVaim contributors for the drill format, drill practice scenarios, and workshop/leaderboard support.

## License

Under the [AIMVAL Source-Available License v1.0](LICENSE), you can study the code, build and modify it for personal, noncommercial use, and submit improvements through GitHub forks and pull requests. Read the contribution terms before submitting changes.

For code covered by this license, get written permission from xBambooz before porting code into another project, sharing builds, redistributing source outside the contribution process or using it commercially. Keep all copyright and license notices intact.

The new terms apply to original AIMVAL material offered under them from this update onward. The code in [the previous revision](https://github.com/xBambooz/aimval/tree/17962d5daf9f9625f92e235c96f4b15a22da29bb) remains available under [GPLv3](LICENSE-GPL-3.0). Earlier MIT grants and [third-party licenses](THIRD_PARTY_NOTICES.md) still apply to the material they cover.

VALORANT and its maps, models, and audio belong to Riot Games. AIMVAL is an independent project. Riot Games does not sponsor or endorse it.
