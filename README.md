# RuntimeAudioLoader (`since_RuntimeAudioLoader`) — Runtime Wwise Media Pack Loader for Ace Combat 7

Self-contained Win64 C++ runtime mod (with thin UE4SS v3 Lua shim) for *Ace Combat 7: Skies Unknown* supporting **any Post-Top Gun build** (May 2022 `TimeDateStamp = 0x625D5729` onward, with instant fast-path on the November 2022 Steam build: `TimeDateStamp = 0x6362748E`, `SizeOfImage = 0x0441A000`, PDB GUID `BFEE1AE9FC774087834E9CCE6D7D07CA-1`).

**RuntimeAudioLoader v1.2.0** publishes loose `{prefix}_{mediaId}.wav` and `{prefix}_{mediaId}.wem` packs into AC7's resident Wwise media table when you sortie or switch player aircraft — with **zero `.bnk` rebuilds** and **ACE7 `~mods`-style drop-in `configs\*.ini` stacking** (`~` sorts after `z`, later pack wins shared media IDs).

- **3 hooks total** (`0x003E5EF0`, `0x004B0980`, `0x022D9E80`), strict two-phase W^X trampoline pool, static CRT (`/MT`), imports **only `KERNEL32.dll`**, and uses 4 MB contiguous `VirtualAlloc` slabs with a lock-free `AK::MemoryMgr::Free` guard.
- **Zero overlap** with `TrueOrdnance`, `UniversalPSM`, `UnifiedTargetMnK`, `SkipIntro`, or `VrHmcs`.
- **Multiplayer-safe local filtering:** Checks `APlayerPlane::StaticClass()` plus `AGameObject_IsLocalPlayer` (vtable `+0x6A0`) so remote MP jets never overwrite local audio slots.

---

## Features

### 1. Sortie-Start & Sound-Post Publish
- **Sortie-start publish (`0x004B0980`):** Detours `UNimbusUserWidget::NativeConstruct` so the local player plane's pack stack publishes as soon as the HUD constructs (Campaign, Free Flight, VR, and MP match start) — before cockpit alerts, `MachineV_*` Betty voices, seeker tones, or weapon cues fire.
- **Sound-post fallback & live sync (`0x003E5EF0`):** Handles `HUD_*ALERT*`, `DLC_HUD_*ALERT*`, `MachineV_*` voices (including `MachineV_0006_Play` one-shot cautions), and local `APlayerPlane` sound posts. Steady-state posts for an already-synced plane take a zero-syscall fast path.
- **Stacked drop-in packs:** Resolved order is `[All]` / `[*]` packs, then per-plane packs in load order (including when mixing `[PlaneStringID]` and `[PlaneID]` across drop-in INIs). **Later pack wins** a shared media ID. Switching to a plane with no configured packs automatically restores saved stock pointers (skipping slots Wwise replaced during a bank reload).
- **Per-ID resilience:** Missing or invalid audio files leave only that single media ID on its stock sound. Pending entries (unloaded banks) retry automatically on subsequent cues.

### 2. Background Preload, Slabs & Live File Reload
- A single background worker reads configured `configs\<Pack>\` folders and packs prepared cues into 4 MB contiguous 16-byte-aligned `VirtualAlloc` slabs (init never blocks on disk I/O).
- `runtimeaudioloader_reload` compares each pack folder's file metadata (`{ fileName, fileSize, lastWriteTime }`) and rebuilds only changed, added, or removed pack folders into fresh slabs while leaving live resident slots untouched mid-flight.

### 3. Filename & Audio Format Rules
- Files match `{prefix}_{digits}.wav` or `{prefix}_{digits}.wem` (case-insensitive); digits after the **last** underscore before the extension are the base-10 `uint32` Wwise media ID (`43_43281343.wav` and `pull_up_43281343.wem` both map to `43281343`). On duplicate IDs within one folder, the later filename case-insensitively wins (so `.wem` overrides `.wav` on the same basename).
- **Automatic PCM conversion:** Standard 16-bit PCM `.wav` (tag `1`) and 40-byte Windows 16-bit `WAVE_FORMAT_EXTENSIBLE` PCM (`0xFFFE`, PCM GUID) are wrapped into Wwise's 24-byte `0xFFFE` bank layout without resampling while preserving valid `smpl` loop chunks.
- **Direct Wwise pass-through:** Pre-encoded 24-byte Wwise PCM (`0xFFFE`, `cbSize = 6`), Wwise Vorbis (`0xFFFF`, `fmt >= 24` B), and Wwise ADPCM (`0x0002`, `fmt >= 24` B) `.wav`/`.wem` files pass through unchanged when matching the target cue's expected codec.
- Truncated headers, non-16-bit PCM/float WAVs, and files over 64 MB are rejected cleanly.

---

## Requirements

- *Ace Combat 7: Skies Unknown* (any Post-Top Gun build from May 2022 `TimeDateStamp = 0x625D5729` onward, including the latest November 2022 build `0x6362748E` / `SizeOfImage = 0x0441A000`; verified via 64-bit PE header + hook-prologue / dynamic resolver checks, with zero DRM/Steam checks).
- [Unreal Engine 4 Scripting System (UE4SS)](https://www.nexusmods.com/acecombat7skiesunknown/mods/2474) by **kosnag, glgen & Rythus** (uploaded by **kosnagspb**)

---

## Installation (UE4SS v3)

> **Upgrading from v1.0.0:** Replace **`RuntimeAudioLoader.ini`** along with `RuntimeAudioLoader.dll`, `RuntimeAudioLoader.txt`, and `Scripts\main.lua` (`VerboseLogging` was renamed to `VerboseLog` in v1.1.0; older INIs log a reminder warning).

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
   ```
   *(Keep your existing `dwmapi.dll` untouched.)*
2. Launch the game and inspect `ue4ss\Mods\RuntimeAudioLoader\RuntimeAudioLoader.log` (opened with `_SH_DENYWR` shared read access):
   - Expect `=== RuntimeAudioLoader v1.2.0 active (sound post 0x003E5EF0, HUD init 0x004B0980, game free 0x022D9E80) ===`.

---

## Configuration (`RuntimeAudioLoader.ini` & `configs\*.ini`)

`RuntimeAudioLoader.ini` holds global logging settings (`[General] VerboseLog = 1`). Put plane-to-pack mappings in drop-in `configs\*.ini` files (`~` sorts after `z`, `Pack =` appends across files, later pack wins shared IDs):

```ini
; configs/00_shared.ini
[All]
Pack = shared_alerts

; configs/hornet.ini
[f18f]
Pack = hornet
[f18e]
Pack = hornet

; configs/~~pack_b.ini   (more ~ -> loads later -> overrides hornet on shared IDs)
[f18f]
Pack = pack_b
```

### Console Commands (UE4SS Console)

| Command | Description |
| --- | --- |
| `runtimeaudioloader_reload` | Reload `RuntimeAudioLoader.ini`, rescan `configs\*.ini`, and rebuild only pack folders whose files changed on disk (applied on the next sortie or cue). |
| `runtimeaudioloader_status` | Write the recorded `All` and per-plane pack stacks to `RuntimeAudioLoader.log`. |

---

## How It Works

| Target | RVA | Prologue | Role |
| --- | --- | --- | --- |
| Sound post (`AkAudio` event post) | `0x003E5EF0` | `20` B (RIP-independent) | Filters `HUD_*ALERT*`, `DLC_HUD_*ALERT*`, `MachineV_*`, and local `APlayerPlane` posts to sync/retry pending media IDs into the resident Wwise media hash table (`0x03D08BF8`). |
| `UNimbusUserWidget::NativeConstruct` | `0x004B0980` | `15` B (RIP-independent) | Publishes the local player plane's pack stack at sortie start as soon as the HUD initializes, before the first cockpit cue fires. |
| `AK::MemoryMgr::Free` | `0x022D9E80` | `14` B | Lock-free immutable slab-range guard so Wwise bank unloads and shutdown free only game-owned buffers and skip slabs owned by this DLL. |

- Pack `.bnk` files are never opened (`0x020E4700` stays uncalled). On explicit shutdown, slabs are freed only if all saved slots are restored and no active Wwise voice holds a reference (`m_uRefCount == numSources`).

---

## Building from Source

Requires MSVC 14.0 (VS 2015) x64 `cl.exe` and Windows 10 SDK (`10.0.22621.0`). Compiles the Post-Top Gun version-safe DLL (`/DAC7_ENABLE_PORTABLE /O2 /MT /W4 /WX`, zero warnings, static CRT, imports **only `KERNEL32.dll`**), stages `dist\RuntimeAudioLoader\`, and runs the offline test suite (`tests\test_core.cpp`):

```bat
build.bat
```

Developers can optionally pass a path to their own locally dumped November 2022 `Ace7Game.exe` memory image (`build.bat <path>`) to run offline hook-prologue and forced portable-parity checks.

### Exports (`src/RuntimeAudioLoader.def`)
- `luaopen_RuntimeAudioLoader(void*)` / `lua_RuntimeAudioLoader_Reload(void*)` / `lua_RuntimeAudioLoader_Status(void*)` — ABI-neutral Lua entry points.
- `RuntimeAudioLoader_Init()` / `RuntimeAudioLoader_Shutdown()` / `RuntimeAudioLoader_Reload()` / `RuntimeAudioLoader_GetStatus()` — native C lifecycle & status exports.
- `RuntimeAudioLoader_QueryPack(...)` / `RuntimeAudioLoader_QueryPackStack(...)` — pack-map query exports.

---

## AI Usage & Collaboration

Developed collaboratively by **Fawwaz Shahrom (`sincerity21` / `sincerity2103`)** with **Grok 4.7 (SpaceXAI)** (v1.0.0 media-ID pack model, stacked-pack merge, initial native C++ / Lua implementation, and tests) and **Antigravity (Google DeepMind)** (v1.1.0 HUD init sortie-start hook, `MachineV_*`/local-player sync, `.wem` pass-through, 4 MB slab cache, metadata-dirty live reload, INI standardization, and expanded tests). Grok does not have a GitHub user account, so that work is attributed here and via `Co-Authored-By:` trailers in git history.

## Credits & Acknowledgments
- **sincerity21 / sincerity2103 (Fawwaz Shahrom)** — Author / Maintainer.
- **M4rkoz** — Wwise event guidance and troubleshooting.
- **Grok 4.7 (SpaceXAI)** — AI collaborator (v1.0.0).
- **Antigravity (Google DeepMind)** — AI collaborator (v1.1.0–v1.2.0).
- **kosnag, glgen & Rythus** (uploaded by **kosnagspb**) — [Unreal Engine 4 Scripting System (UE4SS)](https://www.nexusmods.com/acecombat7skiesunknown/mods/2474) for Ace Combat 7.
- **RE-UE4SS Contributors** — Upstream [RE-UE4SS](https://github.com/UE4SS-RE/RE-UE4SS) scripting framework.

## Disclaimer & License

This is an unofficial, fan-made community mod containing **no game assets, executables, memory dumps, or decryption keys**. *Ace Combat 7: Skies Unknown* is a trademark of Bandai Namco Entertainment Inc. / Project Aces.

Licensed under the [MIT + No Capture License (MITNC-1.1)](LICENSE) (`LicenseRef-MITNC-1.1`, [the-shop/mitnc](https://github.com/the-shop/mitnc)).
