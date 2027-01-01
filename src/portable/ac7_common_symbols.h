#pragma once

// ac7-portable-core v0.3.0: Shared fail-closed portable resolvers for common UE 4.18 & Nimbus
// symbols reused across multiple since_* Ace Combat 7 mods.
// All hookable targets use body-anchored AoBs (>= +0x11..+0x28 past entry) snapped via .pdata so
// pre-existing FF 25 cross-mod detours at entry +0x00 NEVER interfere in any load order.
// Pure C++14 (MSVC 14.0 /MT /W4 /WX), KERNEL32.dll-only.

#include "aob_scan.h"
#include "pdata_unwind.h"
#include "pe_sections.h"

#include <cstddef>
#include <cstdint>

namespace ac7p {

// Resolves FMemory::Free (0x0099AF20 in Nov 2022) and optionally GMalloc global (0x03AC5570).
inline bool ResolveFMemoryFree(
    const PeImageInfo& img,
    std::uint32_t& outFnRva,
    std::uint32_t* outGMallocRva = nullptr)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "48 85 C9 74 1D 4C 8B 05 ?? ?? ?? ?? 4D 85 C0 0F 84 ?? ?? ?? ?? "
        "49 8B 00 48 8B D1 49 8B C8 48 FF 60 20");
    if (!hit.IsUnique()) {
        return false;
    }
    outFnRva = hit.firstRva;
    if (outGMallocRva) {
        if (!DecodeRipRel32(img, hit.firstRva + 5u, 3u, 7u, *outGMallocRva)) {
            return false;
        }
    }
    return true;
}

// Resolves FMemory::Malloc (0x009A3540 in Nov 2022).
inline bool ResolveFMemoryMalloc(const PeImageInfo& img, std::uint32_t& outFnRva) {
    const ScanResult hit = ScanTextUnique(
        img,
        "4C 8B C9 48 8B 0D ?? ?? ?? ?? 48 85 C9 75 08 49 8B C9 E9 ?? ?? ?? ?? "
        "48 8B 01 44 8B C2 49 8B D1 48 FF 60 10");
    if (!hit.IsUnique()) {
        return false;
    }
    outFnRva = hit.firstRva;
    return true;
}

// Resolves FMemory::Realloc (0x009A5210 in Nov 2022) and optionally GMalloc (0x03AC5570).
inline bool ResolveFMemoryRealloc(
    const PeImageInfo& img,
    std::uint32_t& outFnRva,
    std::uint32_t* outGMallocRva = nullptr)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "4C 8B D1 48 8B 0D ?? ?? ?? ?? 48 85 C9 75 08 49 8B CA E9 ?? ?? ?? ?? "
        "48 8B 01 45 8B C8 4C 8B C2 49 8B D2 48 FF 60 18");
    if (!hit.IsUnique()) {
        return false;
    }
    outFnRva = hit.firstRva;
    if (outGMallocRva) {
        if (!DecodeRipRel32(img, hit.firstRva + 3u, 3u, 7u, *outGMallocRva)) {
            return false;
        }
    }
    return true;
}

// Resolves FMemory::QuantizeSize (0x009A4B90 in Nov 2022) and optionally GMalloc (0x03AC5570).
inline bool ResolveFMemoryQuantizeSize(
    const PeImageInfo& img,
    std::uint32_t& outFnRva,
    std::uint32_t* outGMallocRva = nullptr)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "4C 8B 0D ?? ?? ?? ?? 4D 85 C9 75 04 48 8B C1 C3 "
        "49 8B 01 44 8B C2 48 8B D1 49 8B C9 48 FF 60 28");
    if (!hit.IsUnique()) {
        return false;
    }
    outFnRva = hit.firstRva;
    if (outGMallocRva) {
        if (!DecodeRipRel32(img, hit.firstRva, 3u, 7u, *outGMallocRva)) {
            return false;
        }
    }
    return true;
}

// Resolves FText::FromString (0x009D2630 in Nov 2022).
inline bool ResolveFTextFromString(const PeImageInfo& img, std::uint32_t& outFnRva) {
    const ScanResult hit = ScanTextUnique(
        img,
        "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 83 4B 10 12 48 8B C3 48 83 C4 20 5B C3");
    if (!hit.IsUnique()) {
        return false;
    }
    outFnRva = hit.firstRva;
    return true;
}

// Resolves FUntypedBulkData::Lock (0x00ACCD80), Realloc (0x00ACE820), and Unlock (0x00B77620).
inline bool ResolveFUntypedBulkData(
    const PeImageInfo& img,
    std::uint32_t* outLockRva,
    std::uint32_t* outReallocRva,
    std::uint32_t* outUnlockRva)
{
    if (outLockRva) {
        const ScanResult hit = ScanTextUnique(
            img,
            "8C 00 00 00 40 F6 C7 02 74 16 C7 43 40 02 00 00 00 48 8B 43 20 "
            "48 8B 5C 24 40 48 83 C4 30 5F C3 40 F6 C7 01 74 16 C7 43 40 01 00 00 00");
        if (!hit.IsUnique() || !ResolveFunctionRootRva(img, hit.firstRva, *outLockRva)) {
            return false;
        }
    }
    if (outReallocRva) {
        const ScanResult hit = ScanTextUnique(
            img,
            "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 8B DA 48 8B F9 89 51 0C FF 50 08 "
            "48 8B 4F 20 0F AF C3 85 C0 74 1F 44 8B 47 1C 48 63 D0 E8 ?? ?? ?? ?? "
            "48 89 47 20 C6 47 28 01");
        if (!hit.IsUnique() || !ResolveFunctionRootRva(img, hit.firstRva, *outReallocRva)) {
            return false;
        }
    }
    if (outUnlockRva) {
        const ScanResult hit = ScanTextUnique(
            img,
            "40 53 48 83 EC 20 F6 41 08 08 48 8B D9 C7 41 40 00 00 00 00 74 15 "
            "48 8B 49 20 E8 ?? ?? ?? ?? 48 C7 43 20 00 00 00 00 C6 43 28 00 48 83 C4 20 5B C3");
        if (!hit.IsUnique() || !ResolveFunctionRootRva(img, hit.firstRva, *outUnlockRva)) {
            return false;
        }
    }
    return true;
}

// Resolves UTexture2D::CreateTransient (0x01AABDF0) and optionally GetTransientPackage (0x00BB05C0).
inline bool ResolveTexture2DCreateTransient(
    const PeImageInfo& img,
    std::uint32_t& outCreateTransientRva,
    std::uint32_t* outGetTransientPackageRva = nullptr)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "4F 8D 0C BF 8B C1 4D 89 6B 18 4A 8D 2C CD 00 00 00 00 99 4C 8D 2D ?? ?? ?? ?? "
        "41 F7 7C 2D 08 85 D2 0F 85 ?? ?? ?? ?? 8B C7 99 41 F7 7C 2D 0C");
    if (!hit.IsUnique() || !ResolveFunctionRootRva(img, hit.firstRva, outCreateTransientRva)) {
        return false;
    }
    if (outGetTransientPackageRva) {
        const FunctionBounds fb = ResolveFunctionBounds(img, outCreateTransientRva);
        if (!fb.valid) {
            return false;
        }
        const Pattern callPat = ParsePattern("49 89 5B C8 E8 ?? ?? ?? ?? 48 8B 54 24 30 44 8D 43 40");
        const ScanResult cHit = ScanRange(img, fb.rootBeginRva, fb.spanEndRva - fb.rootBeginRva, callPat, 2u);
        if (!cHit.IsUnique()) {
            return false;
        }
        std::uint32_t pkgFn = 0u;
        if (!DecodeRipRel32(img, cHit.firstRva + 4u, 1u, 5u, pkgFn)) {
            return false;
        }
        if (static_cast<std::size_t>(pkgFn) + 8u > img.mappedSize ||
            img.base[pkgFn] != 0x48u || img.base[pkgFn + 1u] != 0x8Bu ||
            img.base[pkgFn + 2u] != 0x05u || img.base[pkgFn + 7u] != 0xC3u)
        {
            return false;
        }
        *outGetTransientPackageRva = pkgFn;
    }
    return true;
}

// Resolves UTextBlock::CopyStyle (0x0137AE80 in Nov 2022).
inline bool ResolveTextBlockCopyStyle(const PeImageInfo& img, std::uint32_t& outFnRva) {
    const ScanResult hit = ScanTextUnique(
        img,
        "48 8B 01 48 8B DA 0F B6 92 B7 00 00 00 48 8B F9 FF 90 40 02 00 00 "
        "0F B6 83 58 01 00 00 0F 10 83 48 01 00 00");
    if (!hit.IsUnique()) {
        return false;
    }
    return ResolveFunctionRootRva(img, hit.firstRva, outFnRva);
}

// Resolves TMap<FName, uint8*>::Emplace (UDataTable::RowMap_Emplace, 0x004508F0 in Nov 2022).
// Distinguishes the FName-keyed specialization from other 8-byte key instantiations by
// verifying the GetTypeHash(FName) sequence (`ComparisonIndex + Number`: 48 8B C8 48 C1 E9 20 03 C8).
inline bool ResolveRowMapEmplace(const PeImageInfo& img, std::uint32_t& outFnRva) {
    const Pattern pat = ParsePattern(
        "F2 4D 8B F9 48 8D 54 24 20 49 8B D8 48 8B F9 E8 ?? ?? ?? ?? "
        "4C 8B 53 08 40 32 ED 4C 8B 74 24 28 45 33 E4 8B 44 24 20 89 06 "
        "48 8B 03 4C 8B 00 4D 89 06 49 8B 02 49 89 46 08 41 C7 46 10 FF FF FF FF");
    const Pattern hashPat = ParsePattern("48 8B C8 48 C1 E9 20 03 C8 48 63 D1 8B 4F 48");
    if (!img.valid || !img.secText.valid || !pat.valid || !hashPat.valid) {
        return false;
    }
    std::uint32_t matchedRoot = 0u;
    std::size_t   matches     = 0u;
    std::uint32_t cur         = img.secText.rva;
    const std::uint32_t end   = img.secText.rva + img.secText.size;
    while (cur < end && matches < 2u) {
        const ScanResult r = ScanRange(img, cur, end - cur, pat, 1u);
        if (r.matchCount == 0u) {
            break;
        }
        const ScanResult h = ScanRange(img, r.firstRva, 0xA0u, hashPat, 1u);
        if (h.matchCount > 0u) {
            std::uint32_t root = 0u;
            if (ResolveFunctionRootRva(img, r.firstRva, root)) {
                matchedRoot = root;
                ++matches;
            }
        }
        cur = r.firstRva + 1u;
    }
    if (matches != 1u) {
        return false;
    }
    outFnRva = matchedRoot;
    return true;
}

// Resolves both FName::FName(const char*, EFindName) (0x00A4AD60) and
// FName::FName(const wchar_t*, EFindName) (0x00A4ADE0), distinguishing them by inspecting
// whether the inner Init<T> callee reads 16-bit wchar_t via `0F B7 02` (movzx eax, word ptr [rdx]).
inline bool ResolveFNameCtors(
    const PeImageInfo& img,
    std::uint32_t* outAnsiCtorRva,
    std::uint32_t* outWideCtorRva)
{
    const Pattern pat = ParsePattern(
        "40 53 48 83 EC 30 48 8B D9 48 85 D2 74 21 45 8B C8 "
        "C7 44 24 28 FF FF FF FF 45 33 C0 C6 44 24 20 01 E8 ?? ?? ?? ??");
    if (!img.valid || !img.secText.valid || !pat.valid) {
        return false;
    }
    std::uint32_t found[4] = {};
    std::size_t count = 0u;
    std::uint32_t cur = img.secText.rva;
    const std::uint32_t end = img.secText.rva + img.secText.size;
    while (cur < end && count < 4u) {
        const ScanResult r = ScanRange(img, cur, end - cur, pat, 1u);
        if (r.matchCount == 0u) {
            break;
        }
        found[count++] = r.firstRva;
        cur = r.firstRva + 1u;
    }
    if (count != 2u) {
        return false;
    }

    std::uint32_t wideRva = 0u;
    std::uint32_t ansiRva = 0u;
    for (std::size_t i = 0; i < 2u; ++i) {
        std::uint32_t inner = 0u;
        if (!DecodeRipRel32(img, found[i] + 0x21u, 1u, 5u, inner)) {
            return false;
        }
        bool hasMovzxWord = false;
        if (static_cast<std::size_t>(inner) + 0x40u <= img.mappedSize) {
            for (std::uint32_t o = 0u; o + 3u <= 0x40u; ++o) {
                if (img.base[inner + o] == 0x0Fu &&
                    img.base[inner + o + 1u] == 0xB7u &&
                    img.base[inner + o + 2u] == 0x02u)
                {
                    hasMovzxWord = true;
                    break;
                }
            }
        }
        if (hasMovzxWord) {
            wideRva = found[i];
        } else {
            ansiRva = found[i];
        }
    }
    if (wideRva == 0u || ansiRva == 0u) {
        return false;
    }
    if (outAnsiCtorRva) *outAnsiCtorRva = ansiRva;
    if (outWideCtorRva) *outWideCtorRva = wideRva;
    return true;
}

// Resolves FName::ToString (0x00A61310) and optionally FName::GetNames (0x00A523A0)
// using a body-anchored signature (immune to hooks at +0x00).
inline bool ResolveFNameToString(
    const PeImageInfo& img,
    std::uint32_t& outToStringRva,
    std::uint32_t* outGetNamesRva = nullptr)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "E8 ?? ?? ?? ?? 4C 8B C8 8B 07 99 81 E2 FF 3F 00 00 03 C2 "
        "8B C8 25 FF 3F 00 00 C1 F9 0E 2B C2 48 63 D1 4C 63 C0");
    if (!hit.IsUnique()) {
        return false;
    }
    if (!ResolveFunctionRootRva(img, hit.firstRva, outToStringRva)) {
        return false;
    }
    if (outGetNamesRva) {
        if (!DecodeRipRel32(img, hit.firstRva, 1u, 5u, *outGetNamesRva)) {
            return false;
        }
    }
    return true;
}

// Resolves StaticConstructObject_Internal (0x00BEEB80) using a body-anchored signature (+0x28)
// so UE4SS's live FF 25 ObjectSearcherPoolHook at +0x00 never interferes.
inline bool ResolveStaticConstructObjectInternal(
    const PeImageInfo& img,
    std::uint32_t& outFnRva)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "F7 81 B4 00 00 00 80 00 00 10 41 8B E9 44 8B A4 24 10 02 00 00 "
        "48 8B DA 48 8B BC 24 18 02 00 00");
    if (!hit.IsUnique()) {
        return false;
    }
    return ResolveFunctionRootRva(img, hit.firstRva, outFnRva);
}

// Resolves StaticLoadObject (0x00BF0C40) using a body-anchored signature (+0x2C).
inline bool ResolveStaticLoadObject(
    const PeImageInfo& img,
    std::uint32_t& outFnRva)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "0F B6 85 80 02 00 00 4D 8B F0 4C 8B 85 78 02 00 00 33 DB "
        "44 8B BD 70 02 00 00 4C 8B E9 88 44 24 30");
    if (!hit.IsUnique()) {
        return false;
    }
    return ResolveFunctionRootRva(img, hit.firstRva, outFnRva);
}

// Resolves PlaneIDToPlaneStringID (0x004F9860), and optionally g_GameDataManager (0x03A59B20)
// and FStringResizeUninitialized (0x003F62B0).
inline bool ResolvePlaneIdToPlaneStringId(
    const PeImageInfo& img,
    std::uint32_t& outFnRva,
    std::uint32_t* outGameDataMgrRva = nullptr,
    std::uint32_t* outFStringResizeRva = nullptr)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "48 8B 0D ?? ?? ?? ?? 8B D6 4C 8D 81 A0 01 00 00 E8 ?? ?? ?? ?? "
        "48 85 C0 48 8D 0D ?? ?? ?? ?? 48 0F 45 C8 33 C0 48 89 07 "
        "48 63 59 18 48 8B 71 10 89 5F 08");
    if (!hit.IsUnique()) {
        return false;
    }
    if (!ResolveFunctionRootRva(img, hit.firstRva, outFnRva)) {
        return false;
    }
    if (outGameDataMgrRva) {
        if (!DecodeRipRel32(img, hit.firstRva, 3u, 7u, *outGameDataMgrRva)) {
            return false;
        }
    }
    if (outFStringResizeRva) {
        const FunctionBounds fb = ResolveFunctionBounds(img, outFnRva);
        if (!fb.valid) {
            return false;
        }
        const Pattern resizeCallPat = ParsePattern("45 33 C0 8B D3 48 8B CF E8 ?? ?? ?? ??");
        const ScanResult rHit = ScanRange(img, fb.rootBeginRva, fb.spanEndRva - fb.rootBeginRva, resizeCallPat, 2u);
        if (!rHit.IsUnique()) {
            return false;
        }
        if (!DecodeRipRel32(img, rHit.firstRva + 8u, 1u, 5u, *outFStringResizeRva)) {
            return false;
        }
    }
    return true;
}

// Resolves UHUDMessageWidget::ShowMessage (0x00495880) using a body-anchored signature (+0x20)
// so WSO / TrueOrdnance / MultipleSPW can chain hooks at +0x00 in any load order.
inline bool ResolveHudMessageShow(
    const PeImageInfo& img,
    std::uint32_t& outFnRva)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "44 0F B6 E2 4D 8B E8 44 8B 05 ?? ?? ?? ?? 0F 57 D2 "
        "4E 8D 0C A5 83 00 00 00 4D 03 CC 46 0F B6 74 C9 02");
    if (!hit.IsUnique()) {
        return false;
    }
    return ResolveFunctionRootRva(img, hit.firstRva, outFnRva);
}

// Resolves FWeakObjectPtr::Get (0x00BE2EE0).
inline bool ResolveWeakObjectPtrGet(
    const PeImageInfo& img,
    std::uint32_t& outFnRva)
{
    const ScanResult hit = ScanTextUnique(
        img,
        "44 8B 41 04 45 85 C0 74 60 48 63 11 85 D2 78 59 "
        "44 8B 0D ?? ?? ?? ?? 41 3B D1 7D 4D 4C 8B 15 ?? ?? ?? ??");
    if (!hit.IsUnique()) {
        return false;
    }
    outFnRva = hit.firstRva;
    return true;
}

} // namespace ac7p
