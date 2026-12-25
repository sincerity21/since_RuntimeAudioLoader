# RuntimeAudioLoader (`since_RuntimeAudioLoader`) — Runtime Wwise Media Packs

Self-contained Win64 C++ runtime mod (with a thin UE4SS v3 Lua shim) for *Ace Combat 7: Skies Unknown*.

**RuntimeAudioLoader** v1.1.0 (log author `sincerity2103`) is a `KERNEL32.dll`-only hook DLL, static CRT (`/MT`), that publishes loose `{prefix}_{mediaId}.wav` and `{prefix}_{mediaId}.wem` files into the resident Wwise media table when you sortie or change player plane. A pack is a folder of audio files, `configs\<Pack>\` next to the mod. `configs\*.ini` assigns packs via `[All]` / `[*]` (every plane) and/or per-`PlaneStringID` / `PlaneID` sections. Drop-in inis **append** (ACE7 `~mods` feel: case-insensitive filename order, `~` sorts after `z`, later pack wins a shared media id — including when mixing `[PlaneStringID]` and `[PlaneID]` for the same aircraft). Init starts a background thread that reads and prepares every configured pack into contiguous 16-byte-aligned memory slabs. The HUD init and sound-post hooks swap pointers and sizes that thread already built. Pack `.bnk` files stay closed, LoadBank leaves a live media id in place, and bank open `0x020E4700` stays uncalled.

---

## Features

### 1. Sortie-start & sound-post publish (`HUD init 0x004B0980`, `sound post 0x003E5EF0`)
- **Sortie-start publish (`0x004B0980`):** Detours `UNimbusUserWidget::NativeConstruct` so the local player plane's pack stack is published as soon as the HUD constructs (Campaign, Free Flight, VR, and MP match start) — before any cockpit alerts, `MachineV_*` Betty voices, seeker tones, or weapon cues fire.
- **Sound-post fallback & live sync (`0x003E5EF0`):** Handles `HUD_*ALERT*`, `DLC_HUD_*ALERT*`, `MachineV_*` voices (including `MachineV_0006_Play` one-shot cautions), and local `APlayerPlane` sound posts. `SEEKER` and `LOCKON` names do not trigger alert-name filtering, and the seeker dispatcher is not detoured. Steady-state posts for an already-synced plane take a zero-syscall fast path.
- **Local player plane check:** Uses the cached `APlayerPlane::StaticClass()` inheritance chain plus `AGameObject_IsLocalPlayer` (vtable `+0x6A0`) so remote MP aircraft cannot overwrite the local player's audio slots. `PlaneID` is read at `+0xB48`, and `PlaneStringID` is resolved via `PlaneIDToPlaneStringID` (`0x004F9860`) and cached per `PlaneID`.
- **Stacked packs:** Resolved order is `[All]` packs, then that plane's packs in sequence order (even when mixing `[PlaneStringID]` and `[PlaneID]` across drop-in INIs). **Later pack wins** a shared media id (plane overrides All; a later drop-in overrides an earlier one). Every id in the merged stack is published when the media hash entry exists. Missing entries stay pending and are retried on later cues. If the ordered pack list or config generation changes, the stack is reapplied. A plane with neither All nor per-plane packs restores every saved original pointer/size (skipping slots Wwise already replaced during a bank reload) and clears pending.
- **Early cue:** If a cue fires before a pack's preload has finished, that cue keeps the bytes already in the slot. A later cue publishes once the preload is ready.
- **Per id:** A missing or rejected file leaves that one media id on the original sound. Slots are keyed by media id, not a fixed cue index.
- **Resident slot & bank-unload safety:** The getter at `0x0226BE30` returns the entry pointer and the size at `+0x08` when that pointer is set. `AK::MemoryMgr::Free` (`0x022D9E80`) is detoured with a lock-free immutable slab-range table so bank unloads and shutdown free the game's own blocks while skipping buffers owned by this DLL. On explicit shutdown, slabs are freed only if all saved slots are restored and no active Wwise voice holds a reference (`m_uRefCount == numSources`).

All three detours install when the target `Ace7Game.exe` PE header (`TimeDateStamp = 0x6362748E`, `SizeOfImage = 0x0441A000`) and function prologues match. The log line for that case is `=== RuntimeAudioLoader v1.1.0 active (sound post 0x003E5EF0, HUD init 0x004B0980, game free 0x022D9E80) ===`.

### 2. Background preload, slabs & live file reload
- After init, one background thread reads every distinct `Pack` folder in a single directory pass and packs its prepared cues into 4 MB contiguous `VirtualAlloc` slabs (tracked by an immutable copy-on-write slab table). Init returns without waiting on disk I/O.
- `runtimeaudioloader_reload` re-reads `RuntimeAudioLoader.ini` and `configs\*.ini` and compares each pack folder's file metadata (`{ fileName, fileSize, lastWriteTime }`). Unchanged folders stay cached; only changed, added, or removed pack folders rebuild into fresh slabs.
- Reload leaves live resident slots unchanged mid-flight. The next sortie start or sound post applies the updated stack once preloading finishes.
- A pack whose total prepared bytes exceed 100 MB is logged once.

### 3. Filename & format rules
- A file counts when its basename matches `{prefix}_{digits}.wav` or `{prefix}_{digits}.wem` (case-insensitive). Digits after the **last** underscore before the extension are the media id (strict base-10, fits `uint32`). The prefix is ignored: `43_43281343.wav` and `pull_up_43281343.wem` both map to `43281343`.
- Any other name is logged and skipped.
- Two files in one folder with the same decimal media id: sort names case-insensitively, keep the later one (so `.wem` wins over `.wav` on the same base name), and log it.
- **Supported codecs:**
  - Standard 16-bit PCM `.wav` (format tag `1`) and 40-byte Windows 16-bit `WAVE_FORMAT_EXTENSIBLE` PCM (tag `0xFFFE`, PCM GUID) are automatically converted into Wwise's 24-byte `0xFFFE` bank layout, keeping sample rate and channel count without resampling and preserving valid `smpl` loop chunks.
  - Pre-encoded Wwise `.wav`/`.wem` files pass through unchanged: 24-byte Wwise PCM (`0xFFFE`, `cbSize = 6`), Wwise Vorbis (`0xFFFF`, `fmt >= 24` B), and Wwise ADPCM (`0x0002`, `fmt >= 24` B). Pass-through codec must match what the target Wwise event's HIRC sound source expects.
  - Truncated (`< 24`-byte) `0xFFFE`/`0xFFFF`/`0x0002` headers, non-16-bit PCM/float WAVs, and files over 64 MB are rejected cleanly (leaving that id on original bytes).

### 4. Banks covered
Any resident Wwise bank whose DIDX media ids appear as `{prefix}_{id}.wav` or `{prefix}_{id}.wem` can be swapped — cockpit alerts, `MachineV` voices, weapons, BGM, update banks, and so on (subject to matching codec for compressed `.wem` sources). Day-one coverage is whatever ids you drop into a pack folder; there is no fixed cue table.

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
   - Expect `=== RuntimeAudioLoader v1.1.0 active (sound post 0x003E5EF0, HUD init 0x004B0980, game free 0x022D9E80) ===`.

The Lua shim loads the DLL and registers the console commands. The game hooks live in the DLL.

---

## Configuration (`RuntimeAudioLoader.ini`)

`RuntimeAudioLoader.ini` holds `[General] VerboseLog = 1` (upgrading from v1.0.0? Replace `RuntimeAudioLoader.ini` — legacy `VerboseLogging` now logs an outdated-INI warning). Put plane assignments in `configs\*.ini`.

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
- `runtimeaudioloader_reload` — reload `RuntimeAudioLoader.ini`, rescan `configs\*.ini`, and rebuild only pack folders whose files changed on disk (does not rewrite a media slot mid-flight).
- `runtimeaudioloader_status` — write the recorded pack map (`All` + per-plane stacks) to `RuntimeAudioLoader.log`.

### First-cue timing
The HUD init hook (`0x004B0980`) publishes the local player plane's stack as soon as the sortie HUD constructs. If a cue still fires before initial background preload finishes, that cue keeps the current bytes and a later cue publishes once the pack is ready. Pending ids (missing hash entry) are retried on subsequent cues for the same plane.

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
