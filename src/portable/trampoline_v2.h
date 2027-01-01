#pragma once

// ac7-portable-core: Strict two-phase W^X +-2 GB near-allocated trampoline pool &
// FF 25 00 00 00 00 <abs64> chain-aware x64 detour supporting both:
//   - PrepareVerified() : Nov 2022 fast-path (exact expected prologue check)
//   - PrepareDynamic()  : Portable fallback (HDE64 length decode + RIP relocation)
// Pure C++14 (MSVC 14.0 /MT /W4 /WX), KERNEL32.dll-only.

#include "hde64_reloc.h"
#include "pe_sections.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ac7p {

static constexpr std::size_t kAbsJumpSize    = 14u; // FF 25 00 00 00 00 <abs64>
static constexpr std::size_t kMaxStolenBytes = 32u;
static constexpr std::size_t kSlotSize       = 96u;

enum class HookMode : std::uint8_t {
    None    = 0,
    Fresh   = 1,
    Chained = 2,
};

inline void WriteAbsJump(std::uint8_t* dst, const void* target) {
    dst[0] = 0xFFu;
    dst[1] = 0x25u;
    dst[2] = 0x00u;
    dst[3] = 0x00u;
    dst[4] = 0x00u;
    dst[5] = 0x00u;
    const std::uint64_t addr = reinterpret_cast<std::uint64_t>(target);
    std::memcpy(dst + 6, &addr, sizeof(addr));
}

inline bool TryReadAbsJump(const std::uint8_t* src, std::uint64_t* outTarget) {
    if (!src || !IsCommittedReadable(src, kAbsJumpSize)) {
        return false;
    }
    if (src[0] != 0xFFu || src[1] != 0x25u || src[2] != 0x00u ||
        src[3] != 0x00u || src[4] != 0x00u || src[5] != 0x00u)
    {
        return false;
    }
    std::uint64_t addr = 0u;
    std::memcpy(&addr, src + 6, sizeof(addr));
    if (addr == 0u) {
        return false;
    }
    if (outTarget) {
        *outTarget = addr;
    }
    return true;
}

class NearTrampolinePool {
public:
    // Allocates `maxHooks * kSlotSize` (min 4096 B) as PAGE_READWRITE within +-1.5 GB of `nearAnchor`.
    bool InitNear(const void* nearAnchor, std::size_t maxHooks) {
        if (m_Base) {
            return true;
        }
        m_Capacity = maxHooks * kSlotSize;
        if (m_Capacity < 4096u) {
            m_Capacity = 4096u;
        }
        m_Used = 0u;

        if (nearAnchor) {
            m_Base = AllocWithinRange(reinterpret_cast<std::uintptr_t>(nearAnchor), m_Capacity);
        }
        if (!m_Base) {
            // Fallback for non-RIP-relative hooks if +-1.5 GB is completely exhausted.
            m_Base = static_cast<std::uint8_t*>(
                ::VirtualAlloc(nullptr, m_Capacity, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        }
        return m_Base != nullptr;
    }

    std::uint8_t* AllocSlot() {
        if (!m_Base || m_Used + kSlotSize > m_Capacity) {
            return nullptr;
        }
        std::uint8_t* slot = m_Base + m_Used;
        std::memset(slot, 0xCC, kSlotSize);
        m_Used += kSlotSize;
        return slot;
    }

    bool LockReadExec() {
        if (!m_Base) {
            return false;
        }
        DWORD oldProt = 0;
        if (!::VirtualProtect(m_Base, m_Capacity, PAGE_EXECUTE_READ, &oldProt)) {
            return false;
        }
        ::FlushInstructionCache(::GetCurrentProcess(), m_Base, m_Capacity);
        return true;
    }

    void Destroy() {
        if (m_Base) {
            ::VirtualFree(m_Base, 0, MEM_RELEASE);
            m_Base     = nullptr;
            m_Capacity = 0u;
            m_Used     = 0u;
        }
    }

    const std::uint8_t* Base() const { return m_Base; }

private:
    static std::uint8_t* AllocWithinRange(std::uintptr_t anchor, std::size_t size) {
        SYSTEM_INFO si;
        std::memset(&si, 0, sizeof(si));
        ::GetSystemInfo(&si);
        const std::uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000u;
        const std::uintptr_t minUser = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
        const std::uintptr_t maxUser = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);

        static constexpr std::uintptr_t kSearchSpan = 0x58000000u; // ~1.375 GB safe margin inside +-2 GB
        const std::uintptr_t loBound = (anchor > minUser + kSearchSpan) ? (anchor - kSearchSpan) : minUser;
        const std::uintptr_t hiBound = (anchor + kSearchSpan < maxUser) ? (anchor + kSearchSpan) : maxUser;

        auto tryAllocAt = [size](std::uintptr_t addr) -> std::uint8_t* {
            return static_cast<std::uint8_t*>(
                ::VirtualAlloc(reinterpret_cast<void*>(addr), size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        };

        // Scan upwards from anchor, then downwards from anchor.
        for (int dir = 0; dir < 2; ++dir) {
            std::uintptr_t cursor = (dir == 0)
                ? ((anchor + gran - 1u) & ~(gran - 1u))
                : (anchor & ~(gran - 1u));
            for (int iter = 0; iter < 4096; ++iter) {
                if (cursor < loBound || cursor >= hiBound) {
                    break;
                }
                MEMORY_BASIC_INFORMATION mbi;
                std::memset(&mbi, 0, sizeof(mbi));
                if (::VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi)) == 0) {
                    break;
                }
                if (mbi.State == MEM_FREE && mbi.RegionSize >= size) {
                    const std::uintptr_t regBase = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
                    const std::uintptr_t regEnd  = regBase + mbi.RegionSize;
                    std::uintptr_t cand = (dir == 0)
                        ? ((regBase + gran - 1u) & ~(gran - 1u))
                        : ((regEnd - size) & ~(gran - 1u));
                    if (cand >= regBase && cand + size <= regEnd && cand >= loBound && cand + size <= hiBound) {
                        if (std::uint8_t* p = tryAllocAt(cand)) {
                            return p;
                        }
                    }
                }
                if (dir == 0) {
                    const std::uintptr_t next = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                    if (next <= cursor) break;
                    cursor = next;
                } else {
                    const std::uintptr_t regBase = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
                    if (regBase <= gran || regBase <= loBound) break;
                    cursor = regBase - gran;
                }
            }
        }
        return nullptr;
    }

    std::uint8_t* m_Base     = nullptr;
    std::size_t   m_Capacity = 0u;
    std::size_t   m_Used     = 0u;
};

class PortableDetour {
public:
    // Fast path: verifies exact expected prologue bytes, then relocates via near-trampoline.
    bool PrepareVerified(
        NearTrampolinePool& pool,
        std::uint8_t* target,
        void* detourFn,
        const std::uint8_t* expectedPrologue,
        std::size_t stolenLen,
        bool allowChain = true)
    {
        if (m_Installed || m_Prepared || !target || !detourFn || !expectedPrologue ||
            stolenLen < kAbsJumpSize || stolenLen > kMaxStolenBytes)
        {
            return false;
        }
        if (!IsCommittedReadable(target, stolenLen)) {
            return false;
        }
        if (std::memcmp(target, expectedPrologue, stolenLen) == 0) {
            return PrepareFreshInternal(pool, target, detourFn, stolenLen);
        }
        if (allowChain) {
            return PrepareChainedInternal(target, detourFn, stolenLen);
        }
        return false;
    }

    // Portable fallback: uses HDE64 to find an exact instruction boundary >= 14 bytes and
    // auto-relocates RIP-relative loads/branches into the +-2 GB near trampoline.
    bool PrepareDynamic(
        NearTrampolinePool& pool,
        std::uint8_t* target,
        void* detourFn,
        bool allowChain = true,
        bool allowTailPadding = false)
    {
        if (m_Installed || m_Prepared || !target || !detourFn) {
            return false;
        }
        if (!IsCommittedReadable(target, kMaxStolenBytes)) {
            return false;
        }
        // Check FF 25 chaining first (another mod may already have hooked this entry).
        if (allowChain) {
            std::uint64_t existingTarget = 0u;
            if (TryReadAbsJump(target, &existingTarget)) {
                return PrepareChainedInternal(target, detourFn, kAbsJumpSize);
            }
        }
        std::size_t stealLen = 0u;
        if (!ComputeSafeStealLen(target, kMaxStolenBytes, kAbsJumpSize, kMaxStolenBytes, stealLen, allowTailPadding)) {
            return false;
        }
        return PrepareFreshInternal(pool, target, detourFn, stealLen);
    }

    bool Commit() {
        if (!m_Prepared || m_Installed || !m_Target || !m_DetourFn) {
            return false;
        }
        DWORD oldProt = 0;
        if (!::VirtualProtect(m_Target, m_StolenLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
            return false;
        }
        WriteAbsJump(m_Target, m_DetourFn);
        for (std::size_t i = kAbsJumpSize; i < m_StolenLen; ++i) {
            m_Target[i] = 0x90u;
        }
        DWORD dummy = 0;
        ::VirtualProtect(m_Target, m_StolenLen, oldProt, &dummy);
        ::FlushInstructionCache(::GetCurrentProcess(), m_Target, m_StolenLen);
        m_Installed = true;
        return true;
    }

    void DiscardPrepared() {
        if (m_Installed) {
            return;
        }
        m_Target     = nullptr;
        m_DetourFn   = nullptr;
        m_OriginalFn = nullptr;
        m_StolenLen  = 0u;
        m_Mode       = HookMode::None;
        m_Prepared   = false;
    }

    bool Uninstall() {
        if (!m_Installed || !m_Target) {
            return true;
        }
        // Chain-safe uninstall: only restore if our jump is still at the head of the target.
        std::uint64_t currentDest = 0u;
        const bool stillHead = TryReadAbsJump(m_Target, &currentDest) &&
            currentDest == reinterpret_cast<std::uint64_t>(m_DetourFn);
        if (stillHead) {
            DWORD oldProt = 0;
            if (!::VirtualProtect(m_Target, m_StolenLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
                return false;
            }
            std::memcpy(m_Target, m_SavedBytes, m_StolenLen);
            DWORD dummy = 0;
            ::VirtualProtect(m_Target, m_StolenLen, oldProt, &dummy);
            ::FlushInstructionCache(::GetCurrentProcess(), m_Target, m_StolenLen);
        }
        m_Installed = false;
        m_Prepared  = false;
        m_Mode      = HookMode::None;
        return true;
    }

    template <typename Fn>
    Fn Original() const {
        return reinterpret_cast<Fn>(m_OriginalFn);
    }

    bool IsInstalled() const { return m_Installed; }
    bool IsPrepared()  const { return m_Prepared; }
    HookMode Mode()    const { return m_Mode; }
    std::size_t StolenLen() const { return m_StolenLen; }
    const char* ModeString() const {
        if (m_Mode == HookMode::Fresh) return "fresh";
        if (m_Mode == HookMode::Chained) return "chained";
        return "none";
    }

private:
    bool PrepareFreshInternal(
        NearTrampolinePool& pool,
        std::uint8_t* target,
        void* detourFn,
        std::size_t stolenLen)
    {
        std::uint8_t* slot = pool.AllocSlot();
        if (!slot) {
            return false;
        }
        std::size_t relocLen = 0u;
        if (!RelocatePrologueNear(
                target,
                stolenLen,
                reinterpret_cast<std::uint64_t>(target),
                slot,
                reinterpret_cast<std::uint64_t>(slot),
                kSlotSize - kAbsJumpSize,
                relocLen))
        {
            return false;
        }
        WriteAbsJump(slot + relocLen, target + stolenLen);
        std::memcpy(m_SavedBytes, target, stolenLen);
        m_Target     = target;
        m_DetourFn   = detourFn;
        m_OriginalFn = slot;
        m_StolenLen  = stolenLen;
        m_Mode       = HookMode::Fresh;
        m_Prepared   = true;
        return true;
    }

    bool PrepareChainedInternal(
        std::uint8_t* target,
        void* detourFn,
        std::size_t stolenLen)
    {
        std::uint64_t priorDest = 0u;
        if (!TryReadAbsJump(target, &priorDest)) {
            return false;
        }
        std::memcpy(m_SavedBytes, target, kAbsJumpSize);
        m_Target     = target;
        m_DetourFn   = detourFn;
        m_OriginalFn = reinterpret_cast<void*>(static_cast<std::uintptr_t>(priorDest));
        m_StolenLen  = kAbsJumpSize;
        (void)stolenLen;
        m_Mode       = HookMode::Chained;
        m_Prepared   = true;
        return true;
    }

    std::uint8_t* m_Target     = nullptr;
    void*         m_DetourFn   = nullptr;
    void*         m_OriginalFn = nullptr;
    std::uint8_t  m_SavedBytes[kMaxStolenBytes] = {};
    std::size_t   m_StolenLen  = 0u;
    HookMode      m_Mode       = HookMode::None;
    bool          m_Prepared   = false;
    bool          m_Installed  = false;
};

} // namespace ac7p
