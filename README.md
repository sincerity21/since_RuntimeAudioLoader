# RuntimeAudioLoader (`since_RuntimeAudioLoader`) — Runtime Wwise Media Packs

Self-contained Win64 C++ runtime mod (with a thin UE4SS v3 Lua shim) for *Ace Combat 7: Skies Unknown*.

**RuntimeAudioLoader** v1.0.0 (log author `sincerity2103`) is a `KERNEL32.dll`-only hook DLL, static CRT (`/MT`), that publishes loose `{prefix}_{mediaId}.wav` files into the resident media table when the player plane changes. A pack is a folder of those wavs, `configs\<Pack>\` next to the mod. `configs\*.ini` assigns packs via `[All]` / `[*]` (every plane) and/or per-`PlaneStringID` / `PlaneID` sections. Drop-in inis **append** (ACE7 `~mods` feel: case-insensitive filename order, `~` sorts after `z`, later pack wins a shared media id). Init starts a background thread that reads and wraps every configured pack. The alert hook swaps pointers and sizes that thread already built. A pack `.bnk` stays closed. LoadBank leaves a live media id in place, and bank open `0x020E4700` stays uncalled.

---

## Features

### 1. Alert publish (alert post `0x003E5EF0`)
- **Name filter:** The event name is read first. A name that starts with `HUD_` or `DLC_HUD_`, contains `ALERT`, and does not contain `SEEKER` or `LOCKON` is an alert name. The comparison is case-sensitive. `SEEKER` and `LOCKON` names stay on the original post. The seeker dispatcher is not detoured.
- **Player plane:** The object has to be a child of `APlayerPlane`, checked the same way the threat widget checks. `PlaneID` is the i32 at `+0xB48`. `PlaneStringID` comes from `PlaneIDToPlaneStringID` (`0x004F9860`) and is matched in lowercase.
- **Stacked packs:** Resolved order is `[All]` packs, then that plane’s packs. **Later pack wins** a shared media id (plane overrides All; a later drop-in overrides an earlier one). Every id in the merged stack is published when the media hash entry exists (a null live pointer is fine). Missing entries stay pending and are retried on the next alert. If the ordered pack list changed, the whole stack is reapplied. A plane with neither All nor per-plane packs restores every saved original pointer/size and clears pending.
- **Early alert:** If an alert fires before a pack's preload has finished, that alert keeps the bytes already in the slot. A later alert publishes once the preload is ready.
- **Per id:** A missing or rejected file leaves that one media id on the original sound. Slots are keyed by media id, not a fixed cue index.
- **Resident slot:** The getter at `0x0226BE30` returns the entry pointer and the size at `+0x08` when that pointer is set. The published buffer stays allocated for the rest of the process.
- **Quit:** The game free at `0x022D9E80` is detoured so quit releases the game's own blocks and leaves a buffer this DLL allocated until the process exits. Published pointers are tracked in an open-addressed set (not a flat 1024 cap).

Both detours install when their prologues match. The log line for that case is `=== RuntimeAudioLoader v1.0.0 active (alert post 0x003E5EF0, game free 0x022D9E80) ===`.

### 2. Background preload
- After init, one background thread reads every distinct `Pack` folder and wraps its wavs. The wav read runs after init returns.
- Each folder is queued once. `runtimeaudioloader_reload` records a new map and queues a pack folder that is not already in that list.
- Reload leaves the resident slots unchanged. The next alert uses the map reload recorded.
- A pack whose total prepared bytes exceed 100 MB is logged once.

### 3. Filename rule
- A file counts when its basename matches `{prefix}_{digits}.wav` (case-insensitive). Digits after the **last** underscore before `.wav` are the media id (strict base-10, fits `uint32`). The prefix is ignored: `43_43281343.wav` → `43281343`.
- Any other name is logged and skipped.
- Two files in one folder with the same decimal: sort names case-insensitively, keep the later one, log it.

### 4. Banks covered
Any Wwise bank whose DIDX media ids appear as `{prefix}_{id}.wav` can be swapped — cockpit SE, weapons, voice, BGM, update banks, and so on. Day-one coverage is whatever ids you drop into a pack folder; there is no fixed twelve-name table.

---

## Installation (UE4SS v3)

Requires the [UE4SS custom build for Ace Combat 7 (Nexus Mods #2474)](https://www.nexusmods.com/acecombat7skiesunknown/mods/2474).

1. Build from source (or extract a release archive) and copy `RuntimeAudioLoader\` into your game's UE4SS `Mods` folder:
   ```text
   <SteamLibrary>\steamapps\common\ACE COMBAT 7\ue4ss\Mods\RuntimeAudioLoader\
     enabled.txt
     RuntimeAudioLoader.dll
     RuntimeAudioLoader.ini
     RuntimeAudioLoader.txt
     Scripts\
       main.lua
     configs\
       planes.ini
       f18_cockpit\
         43_43281343.wav
         ...
       f18_weapons\
         ...
   ```
   *(Keep your existing `dwmapi.dll` untouched.)*
2. Launch the game and inspect `ue4ss\Mods\RuntimeAudioLoader\RuntimeAudioLoader.log` (opened with `_SH_DENYWR` shared read access so you can tail it while AC7 runs):
   - Expect `=== RuntimeAudioLoader v1.0.0 active (alert post 0x003E5EF0, game free 0x022D9E80) ===`.

The Lua shim loads the DLL and registers the console commands. The game hooks live in the DLL.

---

## Configuration (`RuntimeAudioLoader.ini`)

`RuntimeAudioLoader.ini` is `VerboseLogging` only. `VerboseLogging` and `VerboseLog` are the same key. Put plane assignments in `configs\*.ini`.

### Drop-in packs (ACE7 `~mods` style)

Each pack can ship its own `configs\<name>.ini` and only name itself. `Pack=` **appends** across files (nothing wipes another author’s stack). Sort is case-insensitive filename order; **`~` sorts after `z`**, so more leading tildes load later and win shared media ids — same habit as renaming a pak under `Game\Content\Paks\~mods`.

```ini
; configs/00_shared.ini
[All]
Pack = shared_alerts

; configs/hornet.ini
[f18f]
Pack = hornet
[f18e]
Pack = hornet

; configs/~~pack_b.ini   (more ~ → later → wins over hornet on shared ids)
[f18f]
Pack = pack_b
```

`[All]` / `[*]` applies to every plane (including unlisted ones). Per-plane packs come after All in the merge list, so they override All on a shared media id. Duplicate `Pack =` of the same folder in one stack is ignored.

### Console Commands (UE4SS Console)
- `runtimeaudioloader_reload` — reload `RuntimeAudioLoader.ini` and rescan `configs\*.ini` (does not rewrite a media slot).
- `runtimeaudioloader_status` — write the recorded pack map (`All` + per-plane stacks) to `RuntimeAudioLoader.log`.

### First-alert timing
If the first alert fires before preload finishes, that alert keeps the current bytes. A later alert publishes once the pack is ready. Pending ids (missing hash entry) are retried on subsequent alerts for the same plane.

---

## Building from Source

Requires MSVC x64 `cl.exe` (VS 2015 / `v140` layout expected by default in `build.bat`) and Windows 10 SDK. Compiles with `/O2 /MT /W4 /WX` (static CRT, imports **only `KERNEL32.dll`**) and runs `tests\test_core.cpp`.

```bat
build.bat
```

Output is staged to `dist\RuntimeAudioLoader\` (gitignored).

## Exports (`src/RuntimeAudioLoader.def`)
- `luaopen_RuntimeAudioLoader(void*)` — ABI-neutral Lua entry point (calls `RuntimeAudioLoader_Init()`, returns `0` without touching `lua_State*`).
- `lua_RuntimeAudioLoader_Reload(void*)` / `lua_RuntimeAudioLoader_Status(void*)`.
- `RuntimeAudioLoader_Init()` / `RuntimeAudioLoader_Shutdown()` / `RuntimeAudioLoader_Reload()` / `RuntimeAudioLoader_GetStatus()`.
- `RuntimeAudioLoader_QueryPack(...)` — primary/first pack (ABI parity).
- `RuntimeAudioLoader_QueryPackStack(...)` — comma-joined ordered stack.

---

## AI Usage & Collaboration

This project was developed with AI assistance:
- **RuntimeAudioLoader (`v1.0.0`):** Developed in collaboration with **Grok 4.7 (SpaceXAI)** — assisted with the media-id pack model, stacked-pack merge, open-addressed quit guard, native C++ / trampoline implementation (`src/`), thin Lua shim (`Scripts/main.lua`), offline tests (`tests/test_core.cpp`), and documentation. Because the AI assistant does not have a GitHub user account and cannot be added as a repository collaborator, collaboration is attributed here and via `Co-Authored-By:` trailers in commit history.
- Project direction, design decisions, config authoring, and live in-game verification were directed and performed by **sincerity21**.

## Credits & Acknowledgments
- **sincerity21 (Fawwaz Shahrom)** / **sincerity2103** — Author / Maintainer.
- **Grok 4.7 (SpaceXAI)** — AI collaborator (RuntimeAudioLoader v1.0.0 conversion and implementation).
- **kosnag**, **glgen**, and **Rythus** — Creators/maintainers of the [Ace Combat 7 UE4SS custom build (Nexus Mods #2474)](https://www.nexusmods.com/acecombat7skiesunknown/mods/2474).
- **RE-UE4SS Contributors** — Upstream [RE-UE4SS](https://github.com/UE4SS-RE/RE-UE4SS) scripting framework.

## Disclaimer & License

This is an unofficial, fan-made community mod containing **no game assets, executables, memory dumps, or decryption keys**. *Ace Combat 7: Skies Unknown* is a trademark of Bandai Namco Entertainment Inc. / Project Aces.

Licensed under the [MIT License](LICENSE).
