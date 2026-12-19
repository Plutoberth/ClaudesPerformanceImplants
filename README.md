# Claude's Performance Implants

Engine upgrades for Cyberpunk 2077. Implant #1: quickloads in half the time.

A RED4ext plugin plus one engine setting that shortens save loads, especially repeated quickloads (F9). On the test PC
an F9 quickload went from 19.05 s to 8.86 s (median of repeated loads, game 2.51). What each tweak does, and why it
should be safe, is in [TWEAKS.md](TWEAKS.md).

> **Warning: experimental.** This plugin changes how the game engine loads saves. It **may cause instability**
> (crashes, freezes, visual glitches) **or save corruption**. Back up your saves before installing it, keep a few
> manual saves while you use it, and if anything looks wrong, switch the tweaks off or remove the mod, and please
> report it.

## Requirements

- Cyberpunk 2077 2.51. Tested on the Steam build.
- RED4ext (https://www.nexusmods.com/cyberpunk2077/mods/2380).
- Optional, for the in-game menu: Mod Settings (https://www.nexusmods.com/cyberpunk2077/mods/4885) and its
  requirements, redscript (https://www.nexusmods.com/cyberpunk2077/mods/1511) and ArchiveXL
  (https://www.nexusmods.com/cyberpunk2077/mods/4198). Without it, the mod reads config.ini.

## Install

Extract the archive into the game folder (the one with `bin`, `engine` and `red4ext`), or install with Vortex or MO2.
That adds:

    red4ext/plugins/ClaudesPerformanceImplants/ClaudesPerformanceImplants.dll
    red4ext/plugins/ClaudesPerformanceImplants/config.ini
    engine/config/platform/pc/claudes_performance_implants.ini

To uninstall, delete those files. Nothing else is changed on disk: the plugin changes the game only in memory and
never edits save files (but see the warning above: a game running with it could still write a broken save).

## Settings

With Mod Settings: Settings > Mods > Claude's Performance Implants. Changes apply from the next load.
Without it: edit `red4ext/plugins/ClaudesPerformanceImplants/config.ini` and restart the game.

| Setting | Default | What it does |
|---|---|---|
| Shared texture heaps while loading | on | While a save is restored, ordinary textures may share memory heaps instead of each getting a dedicated allocation. Quality is unchanged. Normal behaviour returns when the load finishes. |
| Reuse resources between quickloads | on | Resources the quickload would unload are kept alive, so the next load reuses them instead of reading and decoding them again. They are freed at the end of the following load. The biggest gain; uses extra RAM. |
| Reuse quest data between quickloads | on | The same for quest phase data. |
| Skip the 0.3 s quickload delay | on | The quickload script waits 0.3 s before it unloads the world. This removes that wait and only that one. |
| Don't wait for lighting to settle | on | The loading screen no longer waits for global illumination to finish relighting. It finishes during the fade-in. |
| Loader reserve | 0 (off) | How many CPU threads the game keeps free of background loading while a save loads (the engine's `FloodMinNonLoadingThreads`). 0 leaves the game's value alone. CPU-dependent and experimental: on the 4-core / 8-thread test CPU, 6 measured 8.42 s in one run but 8.89 s and 9.10 s in two repeats, against 8.86 s without it, so no reliable gain there. |

`claudes_performance_implants.ini` sets a stock engine option, `[Session/Loading] UpdateBehindLoadingScreenDuration =
0.25`: a shorter interval of world updates behind the loading screen.

If another mod already sets `FloodMinNonLoadingThreads` (for example Loading Thread Tuner), leave Loader reserve at 0,
or the plugin's value replaces that mod's.

## Memory

"Reuse resources" holds roughly one extra load's worth of assets after a quickload, released at the end of the next
load. On 16 GB systems, turn it off if you see stutter or paging after loads.

## Safety and compatibility

- Each place the plugin changes is found by a byte signature and checked before use. On a game version where a site
  does not match, only the tweaks that need it are disabled; the log says which.
- Log: `red4ext/logs/`, file name starting with `claudesperformanceimplants`.
- The plugin never edits save files, and saves made with it loaded fine without it in testing. It is experimental,
  though: it may cause instability or save corruption, so keep backups. Removing the mod returns the game to normal.
- Other mods that change loading itself may conflict. Please report what you use with it.

## Building

Visual Studio 2022 with the C++ workload, and the header-only RED4ext.SDK 1.1.0:

    git clone --branch 1.1.0 https://github.com/wopss/RED4ext.SDK deps\RED4ext.SDK
    build.cmd

The DLL is written to `build\`. `package\` holds the config.ini and engine .ini that ship with it.

## Credits

Made by Cakeofdestiny, built with Claude (Anthropic's AI assistant); not affiliated with or endorsed by Anthropic.
RED4ext and RED4ext.SDK by WopsS and contributors; Mod Settings by Jack Humbert. MIT license, see [LICENSE](LICENSE).
