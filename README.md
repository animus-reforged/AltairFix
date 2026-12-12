# AltairFix

**Enhancements & Fixes for _Assassin's Creed: Director's Cut Edition_**
_(Compatible with Steam, GOG & Ubisoft/Epic releases)_

## Overview

**AltairFix** is an ASI mod for the PC release of **Assassin's Creed: Director's Cut Edition**. It applies targeted compatibility fixes and provides an in-game debug overlay.

## Supported Executables

GOG/Steam and Ubisoft/Epic releases ship different executables. AltairFix detects the renderer from the import table and matches these builds:

| Edition      | Executable                | MD5                                | SHA-1                                      |
| ------------ | ------------------------- | ---------------------------------- | ------------------------------------------ |
| GOG/Steam    | `AssassinsCreed_Dx9.exe`  | `8E72C3333743780E43BC2C34BBF625F9` | `A9EA476E70F076709CCA59A802E26EC894432120` |
| GOG/Steam    | `AssassinsCreed_Dx10.exe` | `CA87753255E2D14B1F18BB737C643792` | `601475FD5EFA02BBAE80D1C06DFA25A0A1E7FD2F` |
| Ubisoft/Epic | `AssassinsCreed_Dx9.exe`  | `C85473CC4F2A5D1391A6D77BCEAF276E` | `B3FFF1737CF77BC3EF5BB0EDE6905B40C8F4E476` |
| Ubisoft/Epic | `AssassinsCreed_Dx10.exe` | `86924B021DDEFDECD96EBEA48AA79701` | `D56A31195D34D9BAAA79B1A3EB445422A7031760` |

Ubisoft/Epic launches through `AssassinsCreed_Game.exe`, a selector that picks DX10 whenever a D3D10 adapter is available. AltairFix builds a tiny `d3d10.dll` shim that makes that probe fail, so the selector starts `AssassinsCreed_Dx9.exe` instead. No game executable is patched. Install it with `python tools/setup_dx9_shim.py` (use `--remove` to uninstall), or extract the separate `AltairFix-DX9Shim.zip` release asset and place `d3d10.dll` next to `AssassinsCreed_Game.exe`.

## Features

- **Renderer Detection** — Identifies DX9 or DX10 from the executable's import table.
- **Renderer Reset Crash Guard** — Hooks two renderer cleanup checks and skips invalid resource pointers.
- **High Core Count Fix** - Spoofs `GetSystemInfo` and `GetProcessAffinityMask` to report at most 31 cores.
- **DX9 Launch Fix** - Installs a D3D10 detection shim so the Ubisoft selector starts DX9.
- **Display Modes** — Switches between Fullscreen, Borderless Fullscreen, Borderless Windowed and Windowed from the overlay. Borderless Fullscreen renders at the monitor's native resolution; the other modes use the resolution configured in `Assassin.ini`.
- **Background Behavior** — Can keep rendering and mute game audio while the window is unfocused.
- **Telemetry Block** — Off, DNS (fail `gconnect.ubi.com` lookups only) or Flag (set the game's `/notracking` switch, also disabling analytics).
- **Skip Intro** — Skips the startup `.bik` movies and goes straight to the main menu.
- **Achievement Toasts** — Shows a toast with the game's own text when an achievement completes, using the engine's built-in accomplishment tracking, and tracks progress in the **Achievements** tab (e.g. Leap of Faith count, flags found, time in open conflict). Also fixes the three Defender of the People achievements (Acre, Jerusalem, Damascus), which never complete in the PC game. Defender research adapted from [AC1Ach](https://github.com/TpRedNinja/Assassins-Creed-1-Achievement-mod) by TpRedNinja (MIT).
- **Physics Fix** — Off, a 60 FPS frame pacer, or real-time Havok timesteps (`leap` during a Leap of Faith, `variable` everywhere) to prevent high-FPS Leap of Faith deaths without capping the frame rate.
- **Controller Fixes** — Runtime XInput pads, controller hotplug detection and PS3-style trigger/bumper controls.
- **Graphics Tweaks** — Sliders for distance LOD, NPC count, shadow distance, cull distances and shadow resolution, plus an MSAA-unlock toggle.
- **Mods** — uMod/TPF texture replacement, `.forge` archive replacements and unpacked forge folders. Packages placed in `scripts\mods` are shown in separate **Texture Mods** and **Forge Mods** sections and can be enabled or disabled from the **Mods** tab, including a Refresh button for files added while the game is running.

## Configuration

Settings live in `AltairFix.toml` next to the ASI:

```text
<game folder>\scripts\AltairFix.toml
```

The file is created with defaults when missing. Missing keys are added back on load, preserving comments and unknown settings.

```toml
[metadata]
version = "1.0.0"

[debug]
enable_logging = true
log_level = 2

[fixes]
renderer_crash_guard = true
cpu_core_limit = true
render_unfocused = false
mute_audio_background = false
telemetry_mode = "off"  # off, dns or flag
skip_intro = false
physics_mode = "off"    # off, pacer, leap or variable
xinput_controllers = false
controller_hotplug = false
ps3_controls = false
achievement_toasts = false
achievement_defender_fix = false  # Applied at startup

[graphics]
distance_lod = 5
max_npcs = 105
shadow_distance = 4
cull_small = 1.0
cull_medium = 1.0
shadow_size = 1024
msaa_all_resolutions = false

[mods]
# Pipe-separated file names of mods enabled in the Mods tab.
# Mods are disabled by default.
enabled = ""

[display]
# fullscreen, borderless-fullscreen, borderless-windowed, windowed
mode = "fullscreen"
```

### Texture Mods

> [!WARNING]
> Enabling or disabling mods while in game can cause temporary graphical glitches — such as untextured objects or mixed old/new textures — until all replacement textures have finished loading. This usually settles within a few seconds; wait for the scene to fully load before judging the result.

Put uMod/TPF texture packages (`.tpf`), ZIP packages with a `texmod.def` manifest, or standalone images named `..._<hex hash>.dds` (also `.png`, `.jpg`, `.jpeg`, `.bmp`, `.ppm`) in `scripts\mods` next to the ASI. The folder is created automatically on first launch. Mods are **disabled by default**; the **Mods** tab lists each package with its texture count and an enable checkbox, and **Refresh** rescans the folder so files added while playing are picked up immediately. Enabled-state changes are written to `[mods] enabled` in `AltairFix.toml`. Texture payloads are decoded by a bounded background worker so large packages do not inflate into memory at startup. When two enabled mods replace the same hash, the alphabetically last mod wins.

### Forge Mods

Forge mods replace entries inside the game's `DataPC*.forge` archives, such as textures, meshes, UI layouts or map data. Put the modded `.forge` file in `scripts\mods` (or a subfolder) and give it the **same file name as the archive it replaces**, for example `DataPC.forge` or `DataPC_Common.forge`.

Complete archive replacements are opened directly from the game's first access to that archive. Partial `.forge` packages and unpacked resource mods are merged into a temporary patched archive, which the game opens instead of the original. The original `.forge` files are never modified, so full repacks and small patch forges both work without touching the game's files.

**Unpacked mods** are also supported. Instead of shipping a multi-hundred-megabyte `.forge` file, place a mod folder inside `scripts\mods` that contains a folder named after the target archive:

```text
scripts\mods\My Unpacked Mod\
  DataPC_Acre.forge\
    1_-_Acre.data\
      2549_-_Acre_Ambiance.WorldAmbiance
```

The loader accepts the AnvilToolkit extraction layout (`<index>_-_<name>.data\<resourceIndex>_-_<name>.<extension>`) and the `Extracted\<index>_-_<name>.data` variant. Only the resource files that differ from the original archive need to be present. A complete `.data` file can also be placed directly as `<index>_-_<name>.data`.

At the first access to a patched archive, AltairFix builds a temporary patched copy in `%TEMP%\AltairFix\ForgeCache` and redirects the game to it. The game's original `.forge` files are never modified. Building the first copy can take a few seconds for large archives. The temporary copies are removed when the process exits or on the next launch.

Forge mods are disabled by default and use the same enable checkboxes, folder toggles and Refresh button as texture mods. Forge mods are loaded when the game starts: after enabling or disabling one, restart the game to apply the change. Archives the game has already opened, and assets already loaded into memory, keep their current contents until the game restarts. Texture mods continue to apply to textures bound after the toggle.

Packages are applied alphabetically. A later complete `.forge` replacement supersedes earlier packages for that archive. Partial `.forge` entries replace their top-level `.data` containers. Unpacked resource patches in the same `.data` container are merged by resource index, and only overlapping resources from a later package win. Temporary archives can occupy several gigabytes while the game is running, so keep enough free space on the `%TEMP%` drive.

`log_level` uses 0 = Trace through 6 = Off. The overlay's **Fixes** tab toggles the fix settings and writes them back to this file. The **Display** tab switches window modes immediately and saves `display.mode`. The game is forced to create a windowed DX9 device at startup, so the windowed modes switch instantly without a device reset. Switching to or from Borderless Fullscreen performs one DX9 reset to change the backbuffer between native monitor resolution and the game's configured resolution. Resolution changes in the game's Options menu apply immediately, and the cursor is confined to the game window rather than the backbuffer size.

## Development

### Requirements

- Windows
- _Assassin's Creed: Director's Cut Edition_ (Steam, GOG, Ubisoft, or Epic)
- CMake 4.4+ and Ninja
- 32-bit MinGW-w64 with C++23 support, such as `i686-w64-mingw32-g++` from llvm-mingw
- Git, for the submodules in `external/`
- Python 3.10+ for the scripts in `tools/`

### Building

1. Fetch the third-party submodules (spdlog, toml++, safetyhook, Zydis, and Dear ImGui):

    ```powershell
    git submodule update --init --recursive
    ```

2. Copy `.env.example` to `.env` and set the game executable:

    ```ini
    GAME_EXE=D:\Games\Assassin's Creed\GOG\AssassinsCreed_Dx9.exe
    ```

3. Set up the CLion/MinGW environment and install Ultimate ASI Loader:

    ```powershell
    python tools/setup_clion.py
    python tools/setup_asi_loader.py
    ```

4. Build the mod:

    ```powershell
    cmake --preset mingw32
    cmake --build --preset mingw32
    ```

In CLion, enable the **MinGW 32-bit Debug** CMake profile. The ASI is deployed to `<game folder>\scripts\AltairFix.asi`; Ultimate ASI Loader installs as `dinput8.dll` in the game folder. `git clone --recurse-submodules <url>` performs step 1 automatically.

### Tooling

```powershell
python tools/format.py          # Format source/
python tools/format.py --check  # Verify formatting without changing files
python tools/setup_dx9_shim.py  # Install the DX9 launch shim (--remove to uninstall)
python tools/generate_changelog.py <since-sha> --output release_notes.md
```

CMake targets `format`, `format-check`, and `lint` are also available. The changelog generator groups `feat:` and `fix:` commits and skips docs/CI/build-only changes.

### Releasing

Pushing to a branch builds and uploads a nightly artifact. To publish, run the **Build release** workflow and choose `Nightly`, `Stable`, or `Both`. Nightly releases can only be created from `main` or `dev`; stable releases can only be created from `main`. Stable releases require a tag such as `v0.1.0` and are created as drafts.

The build produces three packages: a flat `AltairFix.zip` GitHub release containing only the mod, `AltairFix-DX9Shim.zip` containing only `d3d10.dll` for Ubisoft/Epic installs (shared by the GitHub and NexusMods uploads; the GitHub files each have a SHA-256 checksum), and `AltairFix-NexusMods.zip` with `AltairFix.asi` in `scripts\`. Release notes are generated during release creation.

## Credits

- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) - mod loading backbone
- [spdlog](https://github.com/gabime/spdlog) - fast C++ logging library
- [toml++](https://github.com/marzer/tomlplusplus) - TOML parser
- [safetyhook](https://github.com/cursey/safetyhook) - inline and vtable hooking
- [Zydis](https://github.com/zyantific/zydis) - x86 disassembler used by safetyhook
- [ImGui](https://github.com/ocornut/imgui) - in-game debug/settings UI

## License

AltairFix is licensed under the **GNU General Public License v3.0 or later**. See [LICENSE](LICENSE).
