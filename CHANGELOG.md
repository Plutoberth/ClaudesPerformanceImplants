# Changelog

## 1.0.0

First release, for Cyberpunk 2077 2.51 (tested on the Steam build).

- Five load-time tweaks, each switchable in Settings > Mods (with Mod Settings) or in config.ini: shared texture heaps
  while loading, reuse resources between quickloads, reuse quest data between quickloads, skip the 0.3 s quickload
  delay, don't wait for lighting to settle.
- Loader reserve setting (`FloodMinNonLoadingThreads`), off by default.
- Engine setting `UpdateBehindLoadingScreenDuration = 0.25`.
