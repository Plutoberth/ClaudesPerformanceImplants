# The tweaks

Every tweak can be switched off on its own (Mod Settings menu or `config.ini`). The plugin never edits save files or
game files: it changes the running game in memory, and each place it changes is found by a byte signature and
checked first. The "why it's safe" notes explain the reasoning behind each tweak, but the plugin is experimental and
may cause instability or save corruption; back up your saves.

## 1. Reuse resources between quickloads (`keepResources`)

When you quickload, the game unloads every model, texture and sound around you and then loads the same ones again.
The plugin holds one extra reference on the resources the quickload exit would destroy, so the next load finds them
ready instead of reading and decoding them again. A load's references are released at the end of the following load.

**Why it's safe:** the game decides what to load exactly as before; the plugin only stops it from throwing away copies
it is about to ask for again. The game's own reference counting still manages them, and at most two loads' worth are
held, so memory doesn't keep growing. The cost is extra RAM.

## 2. Reuse quest data between quickloads (`keepQuestData`)

The same idea for quest phase resources: about 1,300 pieces of quest definition that would otherwise be destroyed and
rebuilt on every reload.

**Why it's safe:** quest progress lives in the save and is loaded from it exactly as before. Only the game's own quest
definitions, which never change while you play, stay in memory.

## 3. Skip the 0.3 s quickload delay (`skipLoadDelay`)

After F9, the quickload script waits a fixed 0.3 s (a delay event) before it starts unloading. The plugin sets that one
wait to zero. It learns which script site the wait comes from by watching the quickload exit itself.

**Why it's safe:** it's a fixed pause with nothing happening during it, and no other timer in the game is touched.

## 4. Don't wait for lighting to settle (`skipGiWait`)

Near the end of a load, the loading screen waits up to about a second for global illumination (bounce lighting) to
finish relighting. The plugin lets the load continue while relighting completes behind the rest of the loading screen
(a two-byte branch change at loading stage 10, restored right after).

**Why it's safe:** the lighting is still fully calculated; it just isn't waited for. Frame captures of the first
seconds after each load showed no lighting difference from the unmodded game. If lighting ever pops in, switch it off.

## 5. Shared texture heaps while loading (`textureCutoff`)

While a save is restored, the game gives every texture above 65,536 texels its own dedicated video memory allocation.
During the load only, the plugin raises that cutoff to 1,048,576 texels, so ordinary textures share larger heaps,
which is much quicker to set up. The stock cutoff returns at loading stage 14, or after 40 s at most.

**Why it's safe:** the textures and their quality are identical. Only how memory is handed out changes, and only
while a load is running.

## 6. Loader reserve (`loaderReserve`, off by default)

Sets the engine's `[ResourceLoaderThrottler] FloodMinNonLoadingThreads`, the number of scheduler threads kept free of
"flood" loading, and has the loader recompute its cached worker limits so a change applies without a restart. 0 leaves
the game's value alone.

**Why it's safe:** it's the game's own setting, the same one an .ini file can set (it's a known community tweak, not
something new). The engine clamps the result to at least one loading thread. The best value depends on the CPU, so it
is off unless you choose one.

## 7. Shorter update behind the loading screen (`shortLoadingUpdate`)

At the end of a load, the game keeps updating the world behind the loading screen for up to the time set in its own
option `[Session/Loading] UpdateBehindLoadingScreenDuration` (2 s stock). The plugin sets that option to 0.25 s, so the
loading screen lifts sooner. If another mod's .ini already sets a shorter value, that value is kept. (Version 1.0.0
shipped this as a separate engine .ini file; it is now done by the plugin, so the mod is a single folder.)

**Why it's safe:** it's the game's own option, the same one an .ini file can set; the plugin only writes the value.
Switching it off restores the game's value at once.
