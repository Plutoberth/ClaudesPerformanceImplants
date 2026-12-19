# Changelog

## 1.0.1

- The `UpdateBehindLoadingScreenDuration = 0.25` setting is now applied by the plugin, as a seventh switchable tweak
  ("Shorter update behind the loading screen", `shortLoadingUpdate`), instead of a separate engine .ini file. The mod
  is now a single folder under `red4ext/plugins`, so Vortex installs it as a RED4ext mod without its fallback prompt.
  When updating by hand, delete `engine/config/platform/pc/claudes_performance_implants.ini`.

## 1.0.0

First release, for Cyberpunk 2077 2.51 (tested on the Steam build).

- Five load-time tweaks, each switchable in Settings > Mods (with Mod Settings) or in config.ini: shared texture heaps
  while loading, reuse resources between quickloads, reuse quest data between quickloads, skip the 0.3 s quickload
  delay, don't wait for lighting to settle.
- Loader reserve setting (`FloodMinNonLoadingThreads`), off by default.
- Engine setting `UpdateBehindLoadingScreenDuration = 0.25`.
