#pragma once

// RuntimeAudioLoader portable Post-Top Gun symbol resolver (Hybrid Fast-Path + Fail-Closed Fallback).
// Vendored headers only (100% standalone repo). Pure C++14 (MSVC 14.0 /MT /W4 /WX), KERNEL32.dll-only.

#include "game_rva.h"
#include "portable/ac7_common_symbols.h"
#include "portable/aob_scan.h"
#include "portable/pdata_unwind.h"
#include "portable/pe_sections.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rwrgame {

struct ResolvedSymbols {
    std::uint32_t alertPost               = 0u;
    std::uint32_t hudWidgetInit           = 0u;
    std::uint32_t gameFree                = 0u;
    std::uint32_t mediaLookup             = 0u;
    std::uint32_t mediaGetter             = 0u;
    std::uint32_t mediaIndex              = 0u;
    std::uint32_t mediaLockObject         = 0u;
    std::uint32_t mediaLockFn             = 0u;
    std::uint32_t mediaUnlockFn           = 0u;
    std::uint32_t planeIdToPlaneStringId  = 0u;
    std::uint32_t playerPlaneStaticClass  = 0u;
    std::uint32_t fstringResize           = 0u;
    std::uint32_t releaseFStringData      = 0u;
    std::uint32_t gameDataManager         = 0u;
    std::uint32_t widgetPlayerPlaneOff    = 0u;
    std::uint32_t mediaIndexLockOff       = 0u;
    std::uint32_t mediaBucketsOff         = 0u;
    std::uint32_t mediaBucketCountOff     = 0u;
    bool          isFastPath              = false;
    bool          valid                   = false;
    const char*   failReason              = nullptr;
};

inline ResolvedSymbols MakeNov2022Symbols() {
    ResolvedSymbols s;
    s.alertPost              = kAlertPost;
    s.hudWidgetInit          = kHudWidgetInit;
    s.gameFree               = kGameFree;
    s.mediaLookup            = 0x0226BF20u;
    s.mediaGetter            = kMediaGetter;
    s.mediaIndex             = kMediaIndex;
    s.mediaLockObject        = kMediaLockObject;
    s.mediaLockFn            = kMediaLockFn;
    s.mediaUnlockFn          = kMediaUnlockFn;
    s.planeIdToPlaneStringId = kPlaneIdToPlaneStringId;
    s.playerPlaneStaticClass = kPlayerPlaneStaticClass;
    s.fstringResize          = kFStringResizeUninitialized;
    s.releaseFStringData     = kReleaseFStringData;
    s.gameDataManager        = kGameDataManager;
    s.widgetPlayerPlaneOff   = kWidgetPlayerPlane;
    s.mediaIndexLockOff      = kMediaIndexLock;
    s.mediaBucketsOff        = kMediaBuckets;
    s.mediaBucketCountOff    = kMediaBucketCount;
    s.isFastPath             = true;
    s.valid                  = true;
    return s;
}

inline ResolvedSymbols ResolveSymbolsDynamic(const ac7p::PeImageInfo& pe) {
    ResolvedSymbols out;
    if (!ac7p::LooksLikeAce7Image(pe)) {
        out.failReason = "host does not resemble Ace7Game.exe shipping image";
        return out;
    }

    // 1. SoundPost (kAlertPost) — body-anchored at +0x25 (immune to entry FF 25 detours).
    {
        const ac7p::ScanResult hit = ac7p::ScanTextUnique(
            pe,
            "4C 8B 0D ?? ?? ?? ?? 41 0F B6 F0 48 8B EA 4C 8B F1 4D 85 C9 74 20 "
            "40 0F B6 C7 41 80 7C C1 2C 00");
        if (!hit.IsUnique() || !ac7p::ResolveFunctionRootRva(pe, hit.firstRva, out.alertPost)) {
            out.failReason = "failed to uniquely locate AlertPost";
            return out;
        }
    }

    // 2. HUD widget init (kHudWidgetInit) — body-anchored at +0x31 (E8 APlayerPlane::StaticClass
    //    followed by IsA BaseChain check and `mov [rbx + 0x210], rsi`).
    {
        const ac7p::ScanResult hit = ac7p::ScanTextUnique(
            pe,
            "E8 ?? ?? ?? ?? 48 8B 56 10 4C 8D 80 88 00 00 00 49 63 40 08 "
            "3B 82 90 00 00 00 7F 10 48 8B C8 48 8B 82 88 00 00 00 4C 39 04 C8 "
            "74 03 48 8B F7 48 89 B3 ?? ?? ?? ?? 48 85 F6 0F 84 ?? ?? ?? ?? "
            "E8 ?? ?? ?? ?? 48 8B 8B ?? ?? ?? ??");
        if (!hit.IsUnique() || !ac7p::ResolveFunctionRootRva(pe, hit.firstRva, out.hudWidgetInit)) {
            out.failReason = "failed to uniquely locate HudWidgetInit";
            return out;
        }
        if (!ac7p::DecodeRipRel32(pe, hit.firstRva, 1u, 5u, out.playerPlaneStaticClass)) {
            out.failReason = "failed to decode APlayerPlane::StaticClass from HudWidgetInit";
            return out;
        }
        if (!ac7p::ReadU32At(pe, hit.firstRva + 50u, out.widgetPlayerPlaneOff) ||
            out.widgetPlayerPlaneOff < 0x100u || out.widgetPlayerPlaneOff > 0x1000u)
        {
            out.failReason = "failed to extract WidgetPlayerPlane offset";
            return out;
        }
    }

    // 3. AK::MemoryMgr::Free (kGameFree) — body-anchored at +0x20 (immune to entry FF 25).
    std::uint32_t freeLockFn = 0u;
    std::uint32_t freeUnlockFn = 0u;
    {
        const ac7p::ScanResult hit = ac7p::ScanTextUnique(
            pe,
            "48 03 3D ?? ?? ?? ?? 48 8D 4F 30 FF 15 ?? ?? ?? ?? 48 8B CE "
            "E8 ?? ?? ?? ?? 48 8B 4F 58 83 C0 08 29 47 64 48 8B D6 "
            "E8 ?? ?? ?? ?? 48 8D 4F 30 FF 15 ?? ?? ?? ??");
        if (!hit.IsUnique() || !ac7p::ResolveFunctionRootRva(pe, hit.firstRva, out.gameFree)) {
            out.failReason = "failed to uniquely locate AK::MemoryMgr::Free";
            return out;
        }
        if (!ac7p::DecodeRipRel32(pe, hit.firstRva + 11u, 2u, 6u, freeLockFn) ||
            !ac7p::DecodeRipRel32(pe, hit.firstRva + 47u, 2u, 6u, freeUnlockFn))
        {
            out.failReason = "failed to decode Enter/LeaveCriticalSection IAT from GameFree";
            return out;
        }
    }

    // 4. Resident Wwise MediaLookup (0x0226BF20) — extracts kMediaLockObject, kMediaLockFn,
    //    kMediaUnlockFn, kMediaGetter, and bucket/lock field offsets.
    {
        const ac7p::ScanResult hit = ac7p::ScanTextUnique(
            pe,
            "48 8D 4D ?? FF 15 ?? ?? ?? ?? 8B 8D ?? ?? ?? ?? 85 C9 74 36 "
            "33 D2 8B C7 F7 F1 48 8B 45 ?? 48 8B 04 D0 48 85 C0");
        if (!hit.IsUnique() || !ac7p::ResolveFunctionRootRva(pe, hit.firstRva, out.mediaLookup)) {
            out.failReason = "failed to uniquely locate Wwise MediaLookup";
            return out;
        }
        out.mediaIndexLockOff = pe.base[hit.firstRva + 3u];
        if (!ac7p::ReadU32At(pe, hit.firstRva + 12u, out.mediaBucketCountOff)) {
            out.failReason = "failed to extract MediaBucketCount offset";
            return out;
        }
        out.mediaBucketsOff = pe.base[hit.firstRva + 29u];
        if (!ac7p::DecodeRipRel32(pe, hit.firstRva + 4u, 2u, 6u, out.mediaLockFn) ||
            out.mediaLockFn != freeLockFn)
        {
            out.failReason = "MediaLockFn IAT cross-check mismatch";
            return out;
        }

        // Extract kMediaLockObject (`48 8D 0D <disp32>`) + kMediaGetter (`E8 <disp32>`) +
        // kMediaUnlockFn (`FF 15 <disp32>`) inside MediaLookup's .pdata span.
        const ac7p::FunctionBounds fb = ac7p::ResolveFunctionBounds(pe, out.mediaLookup);
        if (!fb.valid) {
            out.failReason = "failed to resolve MediaLookup bounds";
            return out;
        }
        const ac7p::Pattern lockObjPat = ac7p::ParsePattern("48 8D 0D ?? ?? ?? ?? 48 89 02 89 42 08");
        const ac7p::ScanResult loHit = ac7p::ScanRange(pe, fb.rootBeginRva, fb.spanEndRva - fb.rootBeginRva, lockObjPat, 2u);
        if (!loHit.IsUnique() || !ac7p::DecodeRipRel32(pe, loHit.firstRva, 3u, 7u, out.mediaLockObject)) {
            out.failReason = "failed to extract MediaLockObject global";
            return out;
        }

        ac7p::DirectCallSite calls[8];
        const std::size_t nCalls = ac7p::FindDirectCallsInFunction(pe, out.mediaLookup, 0u, calls, 8u);
        if (nCalls != 1u) {
            out.failReason = "failed to uniquely identify MediaGetter callee inside MediaLookup";
            return out;
        }
        out.mediaGetter = calls[0].targetRva;

        // Verify unlock IAT after the getter call.
        const ac7p::Pattern unlockPat = ac7p::ParsePattern("48 8D 4D ?? FF 15 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ??");
        const ac7p::ScanResult ulHit = ac7p::ScanRange(pe, fb.rootBeginRva, fb.spanEndRva - fb.rootBeginRva, unlockPat, 2u);
        if (!ulHit.IsUnique() ||
            !ac7p::DecodeRipRel32(pe, ulHit.firstRva + 4u, 2u, 6u, out.mediaUnlockFn) ||
            out.mediaUnlockFn != freeUnlockFn)
        {
            out.failReason = "MediaUnlockFn IAT cross-check mismatch";
            return out;
        }
    }

    // 5. Locate kMediaIndex global via consensus across callers of MediaLookup (`48 8B 0D <disp32> ... E8 <MediaLookup>`).
    {
        const std::uint32_t textStart = pe.secText.rva;
        const std::uint32_t textEnd   = pe.secText.rva + pe.secText.size;
        std::uint32_t consensusRva = 0u;
        std::uint32_t agreedCount  = 0u;
        for (std::uint32_t pos = textStart + 28u; pos + 5u <= textEnd; ++pos) {
            if (pe.base[pos] != 0xE8u) {
                continue;
            }
            std::uint32_t tgt = 0u;
            if (!ac7p::DecodeRipRel32(pe, pos, 1u, 5u, tgt) || tgt != out.mediaLookup) {
                continue;
            }
            // Scan backwards 7..28 bytes for `48 8B 0D <disp32>` (mov rcx, [rip + kMediaIndex]).
            for (std::uint32_t back = 7u; back <= 28u; ++back) {
                const std::uint32_t p = pos - back;
                if (pe.base[p] == 0x48u && pe.base[p + 1u] == 0x8Bu && pe.base[p + 2u] == 0x0Du) {
                    std::uint32_t cand = 0u;
                    if (ac7p::DecodeRipRel32(pe, p, 3u, 7u, cand)) {
                        if (consensusRva == 0u) {
                            consensusRva = cand;
                            agreedCount = 1u;
                        } else if (consensusRva == cand) {
                            ++agreedCount;
                        } else {
                            out.failReason = "conflicting kMediaIndex globals across MediaLookup callers";
                            return out;
                        }
                    }
                    break;
                }
            }
        }
        if (consensusRva == 0u || agreedCount < 2u) {
            out.failReason = "failed to resolve kMediaIndex global from MediaLookup callers";
            return out;
        }
        out.mediaIndex = consensusRva;
    }

    // 6. Common AC7/UE4 helpers: PlaneIDToPlaneStringID + g_GameDataManager + FStringResizeUninitialized + FMemory::Free.
    if (!ac7p::ResolvePlaneIdToPlaneStringId(pe, out.planeIdToPlaneStringId, &out.gameDataManager, &out.fstringResize)) {
        out.failReason = "failed to resolve PlaneIdToPlaneStringId / g_GameDataManager / FStringResize";
        return out;
    }
    if (!ac7p::ResolveFMemoryFree(pe, out.releaseFStringData)) {
        out.failReason = "failed to resolve FMemory::Free";
        return out;
    }

    out.isFastPath = false;
    out.valid      = true;
    return out;
}

inline ResolvedSymbols ResolveSymbolsHybrid(const std::uint8_t* gameBase, std::size_t maxBytes = 0u, bool forcePortable = false) {
    ResolvedSymbols out;
    ac7p::PeImageInfo pe;
    if (!ac7p::ParsePeImage(gameBase, maxBytes, pe)) {
        out.failReason = "invalid 64-bit PE image";
        return out;
    }
    if (!forcePortable && ac7p::IsNov2022Build(pe, false)) {
        return MakeNov2022Symbols();
    }
    return ResolveSymbolsDynamic(pe);
}

} // namespace rwrgame
