# War Wind II: Reborn

An unofficial, open-source modernization mod for **War Wind II: Human Onslaught** (*Die Invasion*, v1.2, Steam / GOG).

The mod ships as a drop-in `dsound.dll` wrapper that patches the game in memory at startup. Your original `WARWIND2.EXE` stays untouched on disk, and uninstalling is as simple as deleting the files.

> **Note:** This project was developed with the help of **Neon-KI**.

## What's Improved

### Display & Performance
- **16:9 Widescreen:** Expands the game view from 4:3 to 16:9 so you see noticeably more of the battlefield at once. The right sidebar, minimap, selection box, Fog of War, and status bar are adjusted to match, while menus and briefings stay cleanly centered.
- **Smooth 60 FPS:** Runs rendering at 60 FPS with smooth unit movement while keeping the original game speed intact.
- **Smooth Camera Scrolling:** Continuous, pixel-smooth scrolling in all directions (including diagonals) without the original key-repeat delay. Scroll speed can be tuned in `ww2reborn.ini`.
- **Multi-Monitor Mouse Lock:** Keeps the cursor inside the game window while playing so it doesn't drift onto a second screen, and releases it automatically when you Alt+Tab.
- **Health Bars:** Shows health bars for damaged units even outside of active combat and while moving, without leaving empty bars behind on dead units.
- **Optional Hardware Cursor:** Experimental native Windows cursor using the original game art (disabled by default in `ww2reborn.ini`).

### Controls & Quality of Life
- **Tactical Pause:** Press `Space` (configurable) to pause the action while still being able to scroll the map, select units (with live selection highlights), and queue up move, attack, build, spell, or item orders. Sound effects pause cleanly while the music keeps playing.
- **WASD Camera & Custom Hotkeys:** Scroll the map with `W/A/S/D` (arrow keys still work) and remap Pause, Idle Worker, and scroll keys in `ww2reborn.ini`.
- **Idle Worker, Select Army & Cycle Buildings:** Press `F` to cycle idle workers, `F2` to select all combat units (visible first), and `B` to cycle through your own buildings (all configurable in `[Hotkeys]`).
- **Double-Click Unit Selection:** Double-click one of your units to select all visible units of the same type on screen (up to 16).
- **Modern Control Groups:** Save groups with `Ctrl+0..9`, append selected units with `Shift+0..9`, recall them with `0..9` (properly replacing the previous selection and skipping dead units), and double-tap a number to center the camera.
- **Hero Priority:** When selecting mixed groups, your Hero/Leader is automatically placed first so their portrait and abilities are immediately accessible.
- **Modern Right-Click Controls & Minimap Orders:** Set `ModernRightClick=1` in `ww2reborn.ini` for modern RTS controls — left-click to select, drag-box, or deselect; right-click on the battlefield or directly on the **minimap** to move, attack, gather, repair, or board transports.
- **Middle-Mouse Camera Panning & Game Speed Hotkeys:** Hold the middle mouse button (`MiddleMousePan=1`) to drag/pan the camera smoothly, and use `+` / `-` (`GameSpeedHotkeys=1`, singleplayer only) to switch between `0.5x`, `1.0x`, `1.5x`, `2.0x`, and `3.0x` game speed with a compact HUD speed badge.
- **Skip Intro & Optional Auto-Cheats:** Skip the startup intro video (`SkipIntro=1`) and optionally enable the built-in fast-build or reveal-map cheats automatically.

### Stability & Windows 10/11 Fixes
- **100% Portable Mode (`PortableMode=1`):** Stores all game settings and campaign progress in `ww2_settings.ini` inside the game folder instead of the Windows Registry (with automatic one-time read-only migration of existing Registry settings on first launch), redirects hardcoded `C:\` screenshot/debug paths into the game folder, and anchors the working directory to the game folder. No Administrator rights required.
- **Random Crash Fix:** Fixes a crash on modern Windows caused by the game's legacy background cursor redraw.
- **Minimap, Status Bar & Widescreen Fixes:** Fixes minimap click-to-jump and the camera frame, prevents long status-bar help texts from getting cut off or disappearing too quickly, and fixes `Backspace` (select all visible) across the full widescreen area.
- **Lower CPU Usage & Better Timing:** Stops the game from pinning a CPU core at 100% while idle and locks the process to a single core to avoid legacy 1997 timing hiccups.
- **Clean Alt+Tab & Background Audio:** Resets stuck mouse or scroll states when switching windows and optionally keeps game audio playing in the background.
- **Works With Graphics Wrappers:** Designed to run alongside wrappers such as dgVoodoo2.
- **Safe Startup Checks:** Every runtime patch checks that the expected v1.2 game code is present before applying anything.

## Installation

1. Make sure you have a legal copy of **War Wind II: Human Onslaught** (v1.2, Steam or GOG).
2. Copy `dsound.dll` and `ww2reborn.ini` into your War Wind II installation folder (right next to `WARWIND2.EXE`).
3. Open `ww2reborn.ini` in any text editor to enable/disable features or change your `[Hotkeys]`.
4. Launch the game normally. If something goes wrong, check `ww2reborn.log` in the game folder.

To uninstall, simply remove `dsound.dll`, `ww2reborn.ini`, and `ww2reborn.log` from the game folder.

> **Tip (dgVoodoo2):** If you use dgVoodoo2 for modern displays, adding `848x480` to `ExtraEnumeratedResolutions` in `dgVoodoo.conf` lets the 16:9 mode scale cleanly on 16:9 / 4K monitors.

## Building From Source

Requires a 32-bit x86 MinGW-w64 toolchain (`i686-w64-mingw32-g++` or `i686-w64-mingw32-clang++`):

```bash
make
```

To verify exports, dependencies, and (optionally) patch signatures against your own `WARWIND2.EXE` v1.2:

```bash
python3 tests/verify_mod.py --dll build/dsound.dll --src src --exe /path/to/WARWIND2.EXE
```

## Legal, Copyright & Disclaimer

- **License:** The source code in this repository is licensed under the **MIT License** — see [LICENSE](LICENSE).
- **No Game Assets Included:** This repository contains original code and documentation only. No game binaries, artwork, audio, text, or other copyrighted assets from *War Wind II* are included or distributed here. A legitimate copy of the game is required to use this mod.
- **Trademarks & Affiliation:** *War Wind* and *War Wind II: Human Onslaught* (*Die Invasion*) are trademarks and copyrighted works of their respective owners (originally developed by DreamForge Intertainment and published by Strategic Simulations, Inc., re-released by SNEG Ltd.). This is an independent, non-commercial fan project and is not affiliated with, endorsed by, or supported by any of the rights holders, GOG, or Steam.
- **Warranty:** This software is provided "as is", without warranty of any kind. Use at your own risk.
