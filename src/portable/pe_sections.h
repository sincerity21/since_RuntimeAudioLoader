#pragma once

// ac7-portable-core: Bounded 64-bit PE header, RSDS PDB GUID, and section table parser.
// Pure C++14 (MSVC 14.0 /MT /W4 /WX), KERNEL32.dll-only, zero DRM/Steam checks.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ac7p {

static constexpr std::uint16_t kPeMachineX64          = 0x8664u;
static constexpr std::uint32_t kNov2022TimeDateStamp  = 0x6362748Eu;
static constexpr std::uint32_t kNov2022SizeOfImage    = 0x0441A000u;
static constexpr std::uint32_t kNov2022PdbAge         = 1u;
static constexpr std::uint8_t  kNov2022PdbGuid[16]    = {
    0xE9, 0x1A, 0xEE, 0xBF, 0x77, 0xFC, 0x87, 0x40,
    0x83, 0x4E, 0x9C, 0xCE, 0x6D, 0x7D, 0x07, 0xCA
};

// Earliest verified post-Top Gun build (May 2022 Top Gun: Maverick launch).
static constexpr std::uint32_t kMay2022TimeDateStamp  = 0x625D5729u;
static constexpr std::uint32_t kMay2022SizeOfImage    = 0x04421000u;

struct SectionRange {
    std::uint32_t rva;
    std::uint32_t size;
    bool          valid;
};

struct PeImageInfo {
    const std::uint8_t* base;
    std::uint64_t       imageBase;
    std::size_t         mappedSize;
    std::uint16_t       machine;
    std::uint32_t       timeDateStamp;
    std::uint32_t       sizeOfImage;
    bool                hasRsds;
    std::uint8_t        pdbGuid[16];
    std::uint32_t       pdbAge;
    char                pdbName[128];
    SectionRange        secText;
    SectionRange        secRdata;
    SectionRange        secData;
    SectionRange        dirException; // IMAGE_DIRECTORY_ENTRY_EXCEPTION (.pdata)
    bool                valid;
};

inline bool IsCommittedReadable(const void* address, std::size_t length) {
    if (!address || length == 0) {
        return false;
    }
    const auto* cursor = static_cast<const std::uint8_t*>(address);
    const auto* end    = cursor + length;
    if (end < cursor) {
        return false;
    }
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION mbi;
        std::memset(&mbi, 0, sizeof(mbi));
        if (::VirtualQuery(cursor, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) {
            return false;
        }
        if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            return false;
        }
        const DWORD baseProt = mbi.Protect & 0xFFu;
        const bool readable =
            baseProt == PAGE_READONLY ||
            baseProt == PAGE_READWRITE ||
            baseProt == PAGE_WRITECOPY ||
            baseProt == PAGE_EXECUTE_READ ||
            baseProt == PAGE_EXECUTE_READWRITE ||
            baseProt == PAGE_EXECUTE_WRITECOPY;
        if (!readable) {
            return false;
        }
        const auto* regionEnd =
            static_cast<const std::uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cursor) {
            return false;
        }
        cursor = regionEnd;
    }
    return true;
}

inline bool SectionNameEquals(const BYTE rawName[8], const char* expected) {
    for (std::size_t i = 0; i < 8; ++i) {
        const char a = static_cast<char>(rawName[i]);
        const char b = expected[i];
        if (a != b) {
            return false;
        }
        if (b == '\0') {
            return true;
        }
    }
    return expected[8] == '\0';
}

// Parses a live-mapped HMODULE (pass maxBytes == 0 to use VirtualQuery + SizeOfImage)
// or an offline memory-mapped image buffer (pass maxBytes == buffer size).
inline bool ParsePeImage(const std::uint8_t* base, std::size_t maxBytes, PeImageInfo& out) {
    std::memset(&out, 0, sizeof(out));
    if (!base) {
        return false;
    }

    const bool liveQuery = (maxBytes == 0);
    auto canRead = [base, maxBytes, liveQuery](std::size_t offset, std::size_t len) -> bool {
        if (offset + len < offset) {
            return false;
        }
        if (!liveQuery) {
            return (offset + len) <= maxBytes;
        }
        return IsCommittedReadable(base + offset, len);
    };

    if (!canRead(0, sizeof(IMAGE_DOS_HEADER))) {
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0x40 || dos->e_lfanew > 0x1000) {
        return false;
    }

    const std::size_t ntOff = static_cast<std::size_t>(dos->e_lfanew);
    if (!canRead(ntOff, sizeof(IMAGE_NT_HEADERS64))) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + ntOff);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != kPeMachineX64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        return false;
    }

    const std::uint32_t imgSize = nt->OptionalHeader.SizeOfImage;
    if (imgSize < 0x1000u) {
        return false;
    }

    const std::size_t limit = liveQuery
        ? static_cast<std::size_t>(imgSize)
        : ((maxBytes < static_cast<std::size_t>(imgSize)) ? maxBytes : static_cast<std::size_t>(imgSize));

    out.base          = base;
    out.imageBase     = nt->OptionalHeader.ImageBase;
    out.mappedSize    = limit;
    out.machine       = nt->FileHeader.Machine;
    out.timeDateStamp = nt->FileHeader.TimeDateStamp;
    out.sizeOfImage   = imgSize;

    // Parse section table.
    const std::size_t secOff = ntOff + offsetof(IMAGE_NT_HEADERS64, OptionalHeader)
        + static_cast<std::size_t>(nt->FileHeader.SizeOfOptionalHeader);
    const std::size_t numSec = nt->FileHeader.NumberOfSections;
    if (numSec > 0 && numSec <= 128 && canRead(secOff, numSec * sizeof(IMAGE_SECTION_HEADER))) {
        const auto* secs = reinterpret_cast<const IMAGE_SECTION_HEADER*>(base + secOff);
        for (std::size_t i = 0; i < numSec; ++i) {
            const std::uint32_t va  = secs[i].VirtualAddress;
            const std::uint32_t vsz = secs[i].Misc.VirtualSize ? secs[i].Misc.VirtualSize : secs[i].SizeOfRawData;
            if (va == 0 || vsz == 0 || static_cast<std::size_t>(va) + vsz > limit) {
                continue;
            }
            if (SectionNameEquals(secs[i].Name, ".text")) {
                out.secText = { va, vsz, true };
            } else if (SectionNameEquals(secs[i].Name, ".rdata")) {
                out.secRdata = { va, vsz, true };
            } else if (SectionNameEquals(secs[i].Name, ".data")) {
                out.secData = { va, vsz, true };
            }
        }
    }

    // Parse Exception directory (.pdata).
    if (nt->OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_EXCEPTION) {
        const IMAGE_DATA_DIRECTORY& exc = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (exc.VirtualAddress != 0 && exc.Size >= 12u &&
            static_cast<std::size_t>(exc.VirtualAddress) + exc.Size <= limit &&
            canRead(exc.VirtualAddress, exc.Size))
        {
            out.dirException = { exc.VirtualAddress, exc.Size, true };
        }
    }

    // Parse RSDS CodeView PDB metadata (compatibility identity only).
    if (nt->OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_DEBUG) {
        const IMAGE_DATA_DIRECTORY& dbg = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        if (dbg.VirtualAddress != 0 && dbg.Size >= sizeof(IMAGE_DEBUG_DIRECTORY) &&
            static_cast<std::size_t>(dbg.VirtualAddress) + dbg.Size <= limit &&
            canRead(dbg.VirtualAddress, dbg.Size))
        {
            const std::size_t count = dbg.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
            const auto* entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + dbg.VirtualAddress);
            for (std::size_t i = 0; i < count; ++i) {
                if (entries[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW) {
                    continue;
                }
                const std::size_t cvRva = entries[i].AddressOfRawData;
                const std::size_t cvSz  = entries[i].SizeOfData;
                if (cvRva == 0 || cvSz < 24u || cvRva + cvSz > limit || !canRead(cvRva, cvSz)) {
                    continue;
                }
                const std::uint8_t* cv = base + cvRva;
                if (cv[0] == 'R' && cv[1] == 'S' && cv[2] == 'D' && cv[3] == 'S') {
                    out.hasRsds = true;
                    std::memcpy(out.pdbGuid, cv + 4, 16);
                    std::memcpy(&out.pdbAge, cv + 20, sizeof(out.pdbAge));
                    const std::size_t nameMax = (cvSz - 24u < sizeof(out.pdbName) - 1u)
                        ? (cvSz - 24u) : (sizeof(out.pdbName) - 1u);
                    for (std::size_t k = 0; k < nameMax && cv[24u + k] != 0; ++k) {
                        out.pdbName[k] = static_cast<char>(cv[24u + k]);
                    }
                    break;
                }
            }
        }
    }

    out.valid = true;
    return true;
}

inline bool IsNov2022Build(const PeImageInfo& info, bool requirePdbGuid = true) {
    if (!info.valid) {
        return false;
    }
    if (info.timeDateStamp != kNov2022TimeDateStamp || info.sizeOfImage != kNov2022SizeOfImage) {
        return false;
    }
    if (!requirePdbGuid) {
        return true;
    }
    return info.hasRsds &&
        info.pdbAge == kNov2022PdbAge &&
        std::memcmp(info.pdbGuid, kNov2022PdbGuid, sizeof(kNov2022PdbGuid)) == 0;
}

// Converts an absolute VA found inside a PE pointer table (.rdata/.data) back into an RVA.
// Works identically both live in-process (ASLR-relocated) and offline against a dumped image.
inline bool VaToRva(const PeImageInfo& img, std::uint64_t va, std::uint32_t& outRva) {
    if (!img.valid || va == 0u) {
        return false;
    }
    const std::uint64_t liveBase = reinterpret_cast<std::uint64_t>(img.base);
    if (va >= liveBase && va < liveBase + img.mappedSize) {
        outRva = static_cast<std::uint32_t>(va - liveBase);
        return true;
    }
    if (img.imageBase != 0u && va >= img.imageBase && va < img.imageBase + img.mappedSize) {
        outRva = static_cast<std::uint32_t>(va - img.imageBase);
        return true;
    }
    return false;
}

// Sanity check that the host image looks like a Nimbus / Ace7Game.exe shipping image
// (prevents spending time scanning unrelated tiny host processes like python.exe).
inline bool LooksLikeAce7Image(const PeImageInfo& info) {
    if (!info.valid || !info.secText.valid || !info.dirException.valid) {
        return false;
    }
    // Ace7Game.exe shipping images have >= 20 MB .text and >= 50,000 .pdata entries.
    return info.secText.size >= 0x01400000u && info.dirException.size >= (50000u * 12u);
}

} // namespace ac7p
