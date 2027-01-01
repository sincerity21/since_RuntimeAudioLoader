#pragma once

// ac7-portable-core v0.3.1: Bounded SSE2 dual-anchor masked AoB (Array-of-Bytes) scanner
// & instruction operand decoders.
// Pure C++14 (MSVC 14.0 /MT /W4 /WX), KERNEL32.dll-only.

#include "pe_sections.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <intrin.h>

namespace ac7p {

static constexpr std::size_t kMaxPatternBytes = 96;

struct Pattern {
    std::uint8_t bytes[kMaxPatternBytes];
    std::uint8_t mask[kMaxPatternBytes]; // 0xFF = exact match, 0x00 = wildcard
    std::uint8_t checkOff[kMaxPatternBytes];
    std::uint8_t checkByte[kMaxPatternBytes];
    std::size_t  length;
    std::size_t  anchorOffset;
    std::size_t  anchorOffset2;
    std::size_t  checkCount;
    bool         valid;
    bool         finalized;
};

struct ScanResult {
    std::uint32_t firstRva;
    std::uint32_t matchCount;

    bool IsUnique() const { return matchCount == 1u; }
};

inline int HexDigitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

inline int ByteRarityScore(std::uint8_t b) {
    // Penalize high-frequency x86_64 code bytes so the dual SSE2 anchor minimizes false positives.
    switch (b) {
    case 0x00u: case 0x48u: case 0xFFu: case 0xCCu:
        return 1;
    case 0x8Bu: case 0x89u: case 0x24u: case 0x4Cu: case 0x41u:
    case 0x0Fu: case 0x83u: case 0x8Du: case 0xE8u: case 0x01u:
    case 0x02u: case 0x04u: case 0x08u: case 0x10u: case 0x20u:
    case 0x30u: case 0x40u: case 0x74u: case 0x75u: case 0x85u:
    case 0xC0u: case 0xC3u: case 0x05u: case 0x90u:
        return 2;
    case 0x44u: case 0x45u: case 0x49u: case 0xC7u: case 0x33u:
    case 0xC8u: case 0xC9u: case 0xD8u: case 0xD9u: case 0xF8u:
    case 0xF9u: case 0x50u: case 0x58u: case 0x60u: case 0x80u:
    case 0xE9u: case 0xEBu: case 0x84u:
        return 3;
    default:
        return 4;
    }
}

// Computes optimal SSE2 dual anchors and compacted check tables from p.bytes/p.mask/p.length.
// Automatically called by ParsePattern() and lazily by ScanRange() for manually-built Patterns.
inline bool FinalizePattern(Pattern& p) {
    if (p.length == 0u || p.length > kMaxPatternBytes) {
        p.valid = false;
        p.finalized = false;
        return false;
    }

    // Choose the two rarest distinct literal bytes as SSE2 dual anchors.
    std::size_t best0 = p.length;
    std::size_t best1 = p.length;
    int score0 = -1;
    int score1 = -1;
    for (std::size_t i = 0; i < p.length; ++i) {
        if (p.mask[i] != 0xFFu) {
            continue;
        }
        const int sc = ByteRarityScore(p.bytes[i]);
        if (sc > score0) {
            score1 = score0;
            best1  = best0;
            score0 = sc;
            best0  = i;
        } else if (sc > score1 || (sc == score1 && best1 != p.length && p.bytes[i] != p.bytes[best0] && p.bytes[best1] == p.bytes[best0])) {
            score1 = sc;
            best1  = i;
        }
    }
    if (best0 == p.length) {
        p.valid = false;
        p.finalized = false;
        return false; // All-wildcard pattern is invalid.
    }
    if (best1 == p.length) {
        best1 = best0; // 1-byte literal pattern
    }
    p.anchorOffset  = best0;
    p.anchorOffset2 = best1;

    // Build compacted verification table excluding the two anchor offsets.
    std::size_t cc = 0u;
    for (std::size_t i = 0; i < p.length; ++i) {
        if (p.mask[i] == 0xFFu && i != best0 && i != best1) {
            p.checkOff[cc]  = static_cast<std::uint8_t>(i);
            p.checkByte[cc] = p.bytes[i];
            ++cc;
        }
    }
    p.checkCount = cc;
    p.valid      = true;
    p.finalized  = true;
    return true;
}

// Parses a space-delimited IDA-style pattern string like "48 8B 05 ?? ?? ?? ?? 48 85 C0".
inline Pattern ParsePattern(const char* text) {
    Pattern p;
    std::memset(&p, 0, sizeof(p));
    if (!text) {
        return p;
    }

    const char* cur = text;
    while (*cur != '\0') {
        while (*cur == ' ' || *cur == '\t' || *cur == '\r' || *cur == '\n') {
            ++cur;
        }
        if (*cur == '\0') {
            break;
        }
        if (p.length >= kMaxPatternBytes) {
            p.valid = false;
            return p;
        }
        if (*cur == '?') {
            ++cur;
            if (*cur == '?') {
                ++cur;
            }
            p.bytes[p.length] = 0u;
            p.mask[p.length]  = 0u;
            ++p.length;
        } else {
            const int hi = HexDigitValue(cur[0]);
            const int lo = (cur[0] != '\0') ? HexDigitValue(cur[1]) : -1;
            if (hi < 0 || lo < 0) {
                p.valid = false;
                return p;
            }
            p.bytes[p.length] = static_cast<std::uint8_t>((hi << 4) | lo);
            p.mask[p.length]  = 0xFFu;
            ++p.length;
            cur += 2;
        }
        if (*cur != '\0' && *cur != ' ' && *cur != '\t' && *cur != '\r' && *cur != '\n') {
            p.valid = false;
            return p;
        }
    }

    (void)FinalizePattern(p);
    return p;
}

// Scans [rangeRva, rangeRva + rangeSize) inside a mapped PE image using SSE2 dual-anchor filtering.
// Stops counting after maxMatches (pass 2 for uniqueness checks to avoid wasting work on broad patterns).
inline ScanResult ScanRange(
    const PeImageInfo& img,
    std::uint32_t rangeRva,
    std::uint32_t rangeSize,
    const Pattern& patIn,
    std::uint32_t maxMatches = 2u)
{
    ScanResult res = { 0u, 0u };
    if (!img.valid || !patIn.valid || patIn.length == 0u || rangeSize < patIn.length) {
        return res;
    }
    if (static_cast<std::size_t>(rangeRva) + rangeSize > img.mappedSize) {
        return res;
    }

    Pattern localPat;
    const Pattern* patPtr = &patIn;
    if (!patIn.finalized) {
        localPat = patIn;
        if (!FinalizePattern(localPat)) {
            return res;
        }
        patPtr = &localPat;
    }
    const Pattern& pat = *patPtr;

    const std::uint8_t* start      = img.base + rangeRva;
    const std::size_t   lastStart  = static_cast<std::size_t>(rangeSize) - pat.length;
    const std::size_t   a0         = pat.anchorOffset;
    const std::size_t   a1         = pat.anchorOffset2;
    const std::uint8_t  b0         = pat.bytes[a0];
    const std::uint8_t  b1         = pat.bytes[a1];
    const std::size_t   checkCount = pat.checkCount;
    const std::uint8_t* checkOff   = pat.checkOff;
    const std::uint8_t* checkByte  = pat.checkByte;

    auto verifyRest = [&](std::size_t pos) -> bool {
        const std::uint8_t* cand = start + pos;
        for (std::size_t k = 0; k < checkCount; ++k) {
            if (cand[checkOff[k]] != checkByte[k]) {
                return false;
            }
        }
        return true;
    };

    const __m128i v0 = _mm_set1_epi8(static_cast<char>(b0));
    const __m128i v1 = _mm_set1_epi8(static_cast<char>(b1));

    // Safe SIMD bound: at `pos`, max byte loaded is `pos + max(a0, a1) + 15 < pos + pat.length + 15 <= rangeSize`.
    std::size_t pos = 0u;
    const std::size_t simdLimit = (lastStart >= 15u) ? (lastStart - 15u) : 0u;
    if (lastStart >= 15u) {
        for (; pos <= simdLimit; pos += 16u) {
            const __m128i d0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(start + pos + a0));
            const __m128i eq0 = _mm_cmpeq_epi8(d0, v0);
            int m = _mm_movemask_epi8(eq0);
            if (m != 0) {
                if (a1 != a0) {
                    const __m128i d1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(start + pos + a1));
                    m &= _mm_movemask_epi8(_mm_cmpeq_epi8(d1, v1));
                }
                while (m != 0) {
                    unsigned long bit = 0;
                    _BitScanForward(&bit, static_cast<unsigned long>(m));
                    const std::size_t hitPos = pos + static_cast<std::size_t>(bit);
                    if (verifyRest(hitPos)) {
                        if (res.matchCount == 0u) {
                            res.firstRva = rangeRva + static_cast<std::uint32_t>(hitPos);
                        }
                        ++res.matchCount;
                        if (maxMatches > 0u && res.matchCount >= maxMatches) {
                            return res;
                        }
                    }
                    m &= (m - 1);
                }
            }
        }
    }

    // Scalar tail (at most 15 candidate start positions).
    for (; pos <= lastStart; ++pos) {
        if (start[pos + a0] == b0 && start[pos + a1] == b1 && verifyRest(pos)) {
            if (res.matchCount == 0u) {
                res.firstRva = rangeRva + static_cast<std::uint32_t>(pos);
            }
            ++res.matchCount;
            if (maxMatches > 0u && res.matchCount >= maxMatches) {
                return res;
            }
        }
    }
    return res;
}

inline ScanResult ScanSection(
    const PeImageInfo& img,
    const SectionRange& sec,
    const char* patternText,
    std::uint32_t maxMatches = 2u)
{
    if (!sec.valid) {
        return { 0u, 0u };
    }
    const Pattern pat = ParsePattern(patternText);
    return ScanRange(img, sec.rva, sec.size, pat, maxMatches);
}

inline ScanResult ScanTextUnique(const PeImageInfo& img, const char* patternText) {
    return ScanSection(img, img.secText, patternText, 2u);
}

inline bool ReadI32At(const PeImageInfo& img, std::uint32_t rva, std::int32_t& out) {
    if (!img.valid || static_cast<std::size_t>(rva) + 4u > img.mappedSize) {
        return false;
    }
    std::memcpy(&out, img.base + rva, sizeof(out));
    return true;
}

inline bool ReadU32At(const PeImageInfo& img, std::uint32_t rva, std::uint32_t& out) {
    if (!img.valid || static_cast<std::size_t>(rva) + 4u > img.mappedSize) {
        return false;
    }
    std::memcpy(&out, img.base + rva, sizeof(out));
    return true;
}

// Decodes a RIP-relative target RVA from an instruction at `instrRva` with a signed 32-bit
// displacement at `instrRva + dispOffset` and total instruction length `instrLen`.
inline bool DecodeRipRel32(
    const PeImageInfo& img,
    std::uint32_t instrRva,
    std::uint32_t dispOffset,
    std::uint32_t instrLen,
    std::uint32_t& outTargetRva)
{
    std::int32_t disp = 0;
    if (!ReadI32At(img, instrRva + dispOffset, disp)) {
        return false;
    }
    const std::int64_t nextRip = static_cast<std::int64_t>(instrRva) + static_cast<std::int64_t>(instrLen);
    const std::int64_t target  = nextRip + static_cast<std::int64_t>(disp);
    if (target <= 0 || static_cast<std::uint64_t>(target) >= img.mappedSize) {
        return false;
    }
    outTargetRva = static_cast<std::uint32_t>(target);
    return true;
}

} // namespace ac7p
