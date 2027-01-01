#pragma once

// ac7-portable-core: .pdata (IMAGE_DIRECTORY_ENTRY_EXCEPTION) binary search,
// MSVC UNW_FLAG_CHAININFO root function resolution, and multi-chunk E8 call-site scanner.
// Pure C++14 (MSVC 14.0 /MT /W4 /WX), KERNEL32.dll-only.

#include "pe_sections.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ac7p {

struct RuntimeFunctionEntry {
    std::uint32_t beginRva;
    std::uint32_t endRva;
    std::uint32_t unwindInfoRva;
};
static_assert(sizeof(RuntimeFunctionEntry) == 12, "RUNTIME_FUNCTION size");

struct FunctionBounds {
    std::uint32_t rootBeginRva;
    std::uint32_t rootEndRva;
    std::uint32_t spanEndRva; // Max endRva across all chained chunks
    std::uint32_t chunkCount;
    bool          valid;
};

namespace detail {

inline bool ReadRuntimeFunctionAt(
    const PeImageInfo& img,
    std::uint32_t index,
    RuntimeFunctionEntry& out)
{
    const std::uint32_t count = img.dirException.size / 12u;
    if (!img.dirException.valid || index >= count) {
        return false;
    }
    const std::size_t off = static_cast<std::size_t>(img.dirException.rva) +
        static_cast<std::size_t>(index) * 12u;
    if (off + 12u > img.mappedSize) {
        return false;
    }
    std::memcpy(&out, img.base + off, sizeof(out));
    return true;
}

inline bool FollowChainToRoot(const PeImageInfo& img, RuntimeFunctionEntry entry, RuntimeFunctionEntry& outRoot) {
    static constexpr std::uint8_t kUnwFlagChainInfo = 0x04u;
    for (int hop = 0; hop < 16; ++hop) {
        if (entry.unwindInfoRva == 0u ||
            static_cast<std::size_t>(entry.unwindInfoRva) + 4u > img.mappedSize)
        {
            break;
        }
        const std::uint8_t* ui = img.base + entry.unwindInfoRva;
        const std::uint8_t flags = static_cast<std::uint8_t>(ui[0] >> 3);
        if ((flags & kUnwFlagChainInfo) == 0u) {
            outRoot = entry;
            return true;
        }
        const std::uint32_t countOfCodes = ui[2];
        const std::uint32_t alignedCodes = (countOfCodes + 1u) & ~1u;
        const std::size_t chainOff = static_cast<std::size_t>(entry.unwindInfoRva) + 4u + alignedCodes * 2u;
        if (chainOff + 12u > img.mappedSize) {
            return false;
        }
        RuntimeFunctionEntry parent;
        std::memcpy(&parent, img.base + chainOff, sizeof(parent));
        if (parent.beginRva == entry.beginRva && parent.unwindInfoRva == entry.unwindInfoRva) {
            break;
        }
        entry = parent;
    }
    outRoot = entry;
    return true;
}

inline bool FindRuntimeFunctionIndex(
    const PeImageInfo& img,
    std::uint32_t rva,
    std::uint32_t& outIndex)
{
    if (!img.valid || !img.dirException.valid) {
        return false;
    }
    const std::uint32_t count = img.dirException.size / 12u;
    if (count == 0u) {
        return false;
    }
    std::uint32_t lo = 0u;
    std::uint32_t hi = count;
    while (lo < hi) {
        const std::uint32_t mid = lo + ((hi - lo) >> 1);
        RuntimeFunctionEntry rf;
        if (!ReadRuntimeFunctionAt(img, mid, rf)) {
            return false;
        }
        if (rf.beginRva <= rva) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo == 0u) {
        return false;
    }
    const std::uint32_t candIdx = lo - 1u;
    RuntimeFunctionEntry cand;
    if (!ReadRuntimeFunctionAt(img, candIdx, cand)) {
        return false;
    }
    if (rva < cand.beginRva || rva >= cand.endRva) {
        return false;
    }
    outIndex = candIdx;
    return true;
}

} // namespace detail

// Resolves any RVA inside a non-leaf function (including inside MSVC chained chunks)
// back to the true root function entry RVA.
inline bool ResolveFunctionRootRva(
    const PeImageInfo& img,
    std::uint32_t anyRvaInsideFn,
    std::uint32_t& outRootBeginRva)
{
    std::uint32_t idx = 0u;
    if (!detail::FindRuntimeFunctionIndex(img, anyRvaInsideFn, idx)) {
        return false;
    }
    RuntimeFunctionEntry rf;
    if (!detail::ReadRuntimeFunctionAt(img, idx, rf)) {
        return false;
    }
    RuntimeFunctionEntry root;
    if (!detail::FollowChainToRoot(img, rf, root)) {
        return false;
    }
    outRootBeginRva = root.beginRva;
    return true;
}

// Invokes `callback(std::uint32_t chunkBeginRva, std::uint32_t chunkEndRva)` for every
// .pdata chunk whose UNW_FLAG_CHAININFO root equals `rootBeginRva`.
template <typename Fn>
inline std::uint32_t ForEachFunctionChunk(
    const PeImageInfo& img,
    std::uint32_t rootBeginRva,
    Fn callback)
{
    std::uint32_t startIdx = 0u;
    if (!detail::FindRuntimeFunctionIndex(img, rootBeginRva, startIdx)) {
        return 0u;
    }
    const std::uint32_t total = img.dirException.size / 12u;
    std::uint32_t chunks = 0u;
    // MSVC chained chunks follow the root entry closely in .pdata; scan up to 128 adjacent entries / 128 KB.
    const std::uint32_t scanEnd = (startIdx + 128u < total) ? (startIdx + 128u) : total;
    for (std::uint32_t i = startIdx; i < scanEnd; ++i) {
        RuntimeFunctionEntry rf;
        if (!detail::ReadRuntimeFunctionAt(img, i, rf)) {
            break;
        }
        if (rf.beginRva > rootBeginRva + 0x20000u) {
            break;
        }
        RuntimeFunctionEntry root;
        if (detail::FollowChainToRoot(img, rf, root) && root.beginRva == rootBeginRva) {
            callback(rf.beginRva, rf.endRva);
            ++chunks;
        }
    }
    return chunks;
}

inline FunctionBounds ResolveFunctionBounds(const PeImageInfo& img, std::uint32_t anyRvaInsideFn) {
    FunctionBounds b;
    std::memset(&b, 0, sizeof(b));
    std::uint32_t rootRva = 0u;
    if (!ResolveFunctionRootRva(img, anyRvaInsideFn, rootRva)) {
        return b;
    }
    b.rootBeginRva = rootRva;
    b.chunkCount = ForEachFunctionChunk(img, rootRva, [&](std::uint32_t cb, std::uint32_t ce) {
        if (cb == rootRva) {
            b.rootEndRva = ce;
        }
        if (ce > b.spanEndRva) {
            b.spanEndRva = ce;
        }
    });
    b.valid = (b.chunkCount > 0u && b.spanEndRva > b.rootBeginRva);
    return b;
}

struct DirectCallSite {
    std::uint32_t callInstrRva;
    std::uint32_t returnAddrRva;
    std::uint32_t targetRva;
};

// Scans all .pdata chunks of `rootBeginRva` for direct `E8 rel32` calls into .text.
// If `filterTargetRva != 0`, records only calls targeting `filterTargetRva`.
inline std::size_t FindDirectCallsInFunction(
    const PeImageInfo& img,
    std::uint32_t rootBeginRva,
    std::uint32_t filterTargetRva,
    DirectCallSite* outSites,
    std::size_t maxSites)
{
    if (!img.valid || !img.secText.valid || !outSites || maxSites == 0u) {
        return 0u;
    }
    const std::uint32_t textStart = img.secText.rva;
    const std::uint32_t textEnd   = img.secText.rva + img.secText.size;
    std::size_t count = 0u;

    ForEachFunctionChunk(img, rootBeginRva, [&](std::uint32_t cb, std::uint32_t ce) {
        if (ce <= cb + 5u || ce > img.mappedSize) {
            return;
        }
        for (std::uint32_t pos = cb; pos + 5u <= ce && count < maxSites; ++pos) {
            if (img.base[pos] != 0xE8u) {
                continue;
            }
            std::int32_t rel = 0;
            std::memcpy(&rel, img.base + pos + 1u, sizeof(rel));
            const std::int64_t nextRip = static_cast<std::int64_t>(pos) + 5;
            const std::int64_t target  = nextRip + static_cast<std::int64_t>(rel);
            if (target < static_cast<std::int64_t>(textStart) ||
                target >= static_cast<std::int64_t>(textEnd))
            {
                continue;
            }
            const std::uint32_t tRva = static_cast<std::uint32_t>(target);
            if (filterTargetRva != 0u && tRva != filterTargetRva) {
                continue;
            }
            // Validate target actually starts a known .pdata function (or matches explicit filter).
            if (filterTargetRva == 0u) {
                std::uint32_t tIdx = 0u;
                RuntimeFunctionEntry tRf;
                if (!detail::FindRuntimeFunctionIndex(img, tRva, tIdx) ||
                    !detail::ReadRuntimeFunctionAt(img, tIdx, tRf) ||
                    tRf.beginRva != tRva)
                {
                    continue;
                }
            }
            outSites[count].callInstrRva  = pos;
            outSites[count].returnAddrRva = pos + 5u;
            outSites[count].targetRva     = tRva;
            ++count;
        }
    });
    return count;
}

// Convenience wrapper returning the overall [beginRva, endRva) span across all .pdata chunks
// of the function containing `anyRvaInsideFn` (useful for caller-range checks).
inline bool GetFunctionSpan(
    const PeImageInfo& img,
    std::uint32_t anyRvaInsideFn,
    std::uint32_t& outBeginRva,
    std::uint32_t& outEndRva)
{
    const FunctionBounds b = ResolveFunctionBounds(img, anyRvaInsideFn);
    if (!b.valid) {
        return false;
    }
    outBeginRva = b.rootBeginRva;
    outEndRva   = b.spanEndRva;
    return true;
}

// Resolves the exact return-address RVA (`callInstrRva + 5`) of the `occurrenceIdx`-th
// direct `E8 rel32` call to `calleeRva` across all .pdata chunks of `fnRootRva`.
// If `expectedTotal != 0`, also requires the total number of calls to `calleeRva` inside
// `fnRootRva` to equal `expectedTotal` (fail-closed guard against structural shifts).
inline bool FindCallReturnRvaInFunction(
    const PeImageInfo& img,
    std::uint32_t fnRootRva,
    std::uint32_t calleeRva,
    std::size_t occurrenceIdx,
    std::uint32_t& outReturnRva,
    std::size_t expectedTotal = 0u)
{
    DirectCallSite sites[64];
    const std::size_t n = FindDirectCallsInFunction(img, fnRootRva, calleeRva, sites, 64u);
    if (n == 0u || occurrenceIdx >= n) {
        return false;
    }
    if (expectedTotal != 0u && n != expectedTotal) {
        return false;
    }
    outReturnRva = sites[occurrenceIdx].returnAddrRva;
    return true;
}

} // namespace ac7p
