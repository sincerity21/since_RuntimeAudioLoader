#pragma once

// Prepared pack bytes and the slot publish/restore decisions.
// Preload is the only path that reads a file. Publish copies a pointer and a size
// from bytes that were already wrapped. No function here opens a file.
//
 // Slots are keyed by mediaId. Publish skips an id only when the hash entry is missing
 // (pending). A null live pointer is still publishable. MergePackStack: later pack in the
 // ordered list wins a shared mediaId. The quit free hook consults an open-addressed
 // published-pointer set — PlanGameFree / IsPublishedBlock take that table.

#include "cues.h"
#include "wav_bank.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ral {

struct LoadedFile {
    bool found = false;
    std::vector<std::uint8_t> bytes;
    std::string error;
};

struct PreparedCue {
    std::string fileName;
    std::uint32_t mediaId = 0;
    bool present = false;
    bool accepted = false;
    BankKind kind = BankKind::Rejected;
    BankCodec codec = BankCodec::Unknown;
    bool hasSmpl = false;
    std::string reason;
    std::vector<std::uint8_t> bytes;
    int sampleRate = 0;
    int channelCount = 0;
};

// Same wrap the alert path used to build. A missing or rejected file is not accepted,
 // so that cue is left alone. An accepted cue's bytes are what gets published.
inline PreparedCue PrepareCueFromFile(const CueFile& cue, const LoadedFile& file) {
    PreparedCue out;
    out.fileName = cue.fileName;
    out.mediaId = cue.mediaId;
    if (!file.found) {
        out.reason = file.error.empty() ? std::string("missing") : file.error;
        return out;
    }
    out.present = true;
    if (!file.error.empty() || file.bytes.empty()) {
        out.reason = file.error.empty() ? std::string("empty file") : file.error;
        return out;
    }
    const BankMedia media = PrepareBankMedia(file.bytes.data(), file.bytes.size());
    out.kind = media.kind;
    out.codec = media.codec;
    out.hasSmpl = media.hasSmpl;
    out.sampleRate = media.sampleRate;
    out.channelCount = media.channelCount;
    if (media.kind == BankKind::Rejected) {
        out.reason = media.reason;
        return out;
    }
    out.accepted = true;
    out.bytes = media.bytes;
    return out;
}

// readFn(cues[i]) supplies one cue's file bytes. It is the only callback that may touch the disk.
template <typename ReadFn>
std::vector<PreparedCue> PreloadPackCues(const std::vector<CueFile>& cues, ReadFn readFn) {
    std::vector<PreparedCue> out;
    out.reserve(cues.size());
    for (std::size_t i = 0; i < cues.size(); ++i) {
        out.push_back(PrepareCueFromFile(cues[i], readFn(cues[i])));
    }
    return out;
}

struct LiveSlot {
    void* ptr = nullptr;
    std::uint32_t size = 0;
    std::uint32_t high = 0;
};

struct SavedSlot {
    bool saved = false;
    void* originalPtr = nullptr;
    std::uint32_t originalSize = 0;
    std::uint32_t originalHigh = 0;
};

enum class SlotAction {
    Leave = 0,
    Publish = 1,
    Restore = 2,
    RefuseShort = 3
};

struct SlotDecision {
    SlotAction action = SlotAction::Leave;
    void* ptr = nullptr;
    std::uint32_t size = 0;
    std::uint32_t high = 0;
};

// Refuse when the published size is larger than the bytes actually allocated.
 // On success, remember the live pointer the first time this slot is touched.
inline SlotDecision PlanPublish(
    SavedSlot& saved,
    const LiveSlot& live,
    void* bytes,
    std::uint32_t size,
    std::uint32_t capacity)
{
    SlotDecision out;
    if (!bytes || size == 0 || capacity < size) {
        out.action = SlotAction::RefuseShort;
        return out;
    }
    if (!saved.saved) {
        saved.originalPtr = live.ptr;
        saved.originalSize = live.size;
        saved.originalHigh = live.high;
        saved.saved = true;
    }
    out.action = SlotAction::Publish;
    out.ptr = bytes;
    out.size = size;
    out.high = live.high;
    return out;
}

inline SlotDecision PlanRestore(const SavedSlot& saved) {
    SlotDecision out;
    if (!saved.saved) {
        out.action = SlotAction::Leave;
        return out;
    }
    out.action = SlotAction::Restore;
    out.ptr = saved.originalPtr;
    out.size = saved.originalSize;
    out.high = saved.originalHigh;
    return out;
}

// If a bank reload replaced the live slot with a non-RAL pointer, drop the stale saved
// original so PlanPublish captures the fresh bank pointer instead.
inline void RefreshSavedOnBankReload(SavedSlot& saved, bool liveIsOurs) {
    if (saved.saved && !liveIsOurs) {
        saved.saved = false;
        saved.originalPtr = nullptr;
        saved.originalSize = 0;
        saved.originalHigh = 0;
    }
}

// Only restore a slot that still points to a buffer this DLL published. If the bank
// already reloaded or the slot was already restored, leave the live pointer alone and
// clear saved state.
inline SlotDecision PlanRestoreLive(SavedSlot& saved, bool liveIsOurs) {
    if (!saved.saved) {
        return SlotDecision();
    }
    if (!liveIsOurs) {
        saved.saved = false;
        saved.originalPtr = nullptr;
        saved.originalSize = 0;
        saved.originalHigh = 0;
        return SlotDecision();
    }
    return PlanRestore(saved);
}

inline void ApplyDecision(LiveSlot& live, const SlotDecision& decision) {
    if (decision.action == SlotAction::Publish) {
        live.ptr = decision.ptr;
        live.size = decision.size;
        return;
    }
    if (decision.action == SlotAction::Restore) {
        live.ptr = decision.ptr;
        live.size = decision.size;
        live.high = decision.high;
    }
}

// Publish when the hash entry exists. A null live pointer is normal before first bank
// load; the slots getter uses the qword when we set it (same as RWRAlertLoader).
enum class PublishReady {
    Ready = 0,
    PendingMissingEntry = 1,
    PendingNullPointer = 2 // unused; kept for ABI/tests
};

inline PublishReady DecidePublishReady(bool entryFound, void* /*livePtr*/) {
    if (!entryFound) {
        return PublishReady::PendingMissingEntry;
    }
    return PublishReady::Ready;
}

inline bool IsPublishPending(PublishReady ready) {
    return ready != PublishReady::Ready;
}

// Merge stacked packs: later pack wins a shared media id; earlier packs fill remaining ids.
struct MergedCue {
    std::string fileName;
    std::uint32_t mediaId = 0;
    void* block = nullptr;
    std::uint32_t size = 0;
    std::uint32_t capacity = 0;
    std::string packName;
};

struct PackCueView {
    std::string packName;
    std::string fileName;
    std::uint32_t mediaId = 0;
    bool accepted = false;
    void* block = nullptr;
    std::uint32_t size = 0;
    std::uint32_t capacity = 0;
};

inline std::vector<MergedCue> MergePackStack(const std::vector<PackCueView>& ordered) {
    std::unordered_set<std::uint32_t> taken;
    std::vector<MergedCue> out;
    out.reserve(ordered.size());
    for (std::size_t i = ordered.size(); i > 0; --i) {
        const PackCueView& cue = ordered[i - 1];
        if (!cue.accepted || cue.block == nullptr || cue.size == 0 || cue.capacity < cue.size) {
            continue;
        }
        if (!taken.insert(cue.mediaId).second) {
            continue;
        }
        MergedCue row;
        row.fileName = cue.fileName;
        row.mediaId = cue.mediaId;
        row.block = cue.block;
        row.size = cue.size;
        row.capacity = cue.capacity;
        row.packName = cue.packName;
        out.push_back(row);
    }
    std::reverse(out.begin(), out.end());
    return out;
}

struct BlockFreePlan {
    void* data = nullptr;
    bool freeIt = false;
};

inline std::vector<BlockFreePlan> PlanBlockFrees(
    void* const* blocks,
    std::size_t blockCount,
    const LiveSlot* live,
    std::size_t liveCount,
    bool liveSetComplete)
{
    std::vector<BlockFreePlan> out;
    out.reserve(blockCount);
    for (std::size_t i = 0; i < blockCount; ++i) {
        BlockFreePlan row;
        row.data = blocks ? blocks[i] : nullptr;
        if (!liveSetComplete || !row.data) {
            out.push_back(row);
            continue;
        }
        bool installed = false;
        for (std::size_t s = 0; s < liveCount; ++s) {
            if (live && live[s].ptr == row.data) {
                installed = true;
                break;
            }
        }
        row.freeIt = !installed;
        out.push_back(row);
    }
    return out;
}

enum class GameFreeAction {
    Call = 0,
    Skip = 1
};

// Open-addressed published-pointer set. capacity is a power of two. Empty slots are null.
 // The free hook only loads the table pointer and searches — no media lock.
inline std::size_t PublishedSetIndex(void* block, std::size_t capacity) {
    // Mix the pointer bits; capacity is power-of-two.
    std::uintptr_t x = reinterpret_cast<std::uintptr_t>(block);
    x ^= x >> 12;
    x *= static_cast<std::uintptr_t>(0x9E3779B97F4A7C15ull);
    x ^= x >> 32;
    return static_cast<std::size_t>(x & (capacity - 1));
}

inline bool IsPublishedBlock(void* block, void* const* table, std::size_t capacity) {
    if (block == nullptr || table == nullptr || capacity == 0) {
        return false;
    }
    const std::size_t start = PublishedSetIndex(block, capacity);
    for (std::size_t n = 0; n < capacity; ++n) {
        void* slot = table[(start + n) & (capacity - 1)];
        if (slot == nullptr) {
            return false;
        }
        if (slot == block) {
            return true;
        }
    }
    return false;
}

inline GameFreeAction PlanGameFree(void* block, void* const* table, std::size_t capacity) {
    if (IsPublishedBlock(block, table, capacity)) {
        return GameFreeAction::Skip;
    }
    return GameFreeAction::Call;
}

// Snapshot helper for tests that still want a flat list of published pointers.
inline bool IsPublishedBlockList(void* block, void* const* published, std::size_t count) {
    if (block == nullptr || published == nullptr) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (published[i] == block) {
            return true;
        }
    }
    return false;
}

inline GameFreeAction PlanGameFreeList(void* block, void* const* published, std::size_t count) {
    if (IsPublishedBlockList(block, published, count)) {
        return GameFreeAction::Skip;
    }
    return GameFreeAction::Call;
}

template <typename ReleaseFn>
inline bool SkipOrRelease(void* block, void* const* table, std::size_t capacity, ReleaseFn release) {
    if (PlanGameFree(block, table, capacity) == GameFreeAction::Skip) {
        return true;
    }
    release(block);
    return false;
}

template <typename ReleaseFn>
inline bool SkipOrReleaseList(void* block, void* const* published, std::size_t count, ReleaseFn release) {
    if (PlanGameFreeList(block, published, count) == GameFreeAction::Skip) {
        return true;
    }
    release(block);
    return false;
}

inline std::size_t NextPow2AtLeast(std::size_t n) {
    std::size_t cap = 1;
    while (cap < n) {
        if (cap > (static_cast<std::size_t>(-1) / 2)) {
            return static_cast<std::size_t>(-1);
        }
        cap *= 2;
    }
    return cap;
}

// Allocate an open-addressed set with power-of-two capacity at least 2x expected.
inline void** AllocatePublishedSet(std::size_t expectedBlocks, std::size_t* outCapacity) {
    if (!outCapacity) {
        return nullptr;
    }
    std::size_t need = expectedBlocks * 2;
    if (need < 16) {
        need = 16;
    }
    const std::size_t capacity = NextPow2AtLeast(need);
    if (capacity == 0 || capacity == static_cast<std::size_t>(-1)) {
        *outCapacity = 0;
        return nullptr;
    }
    void** table = new (std::nothrow) void*[capacity];
    if (!table) {
        *outCapacity = 0;
        return nullptr;
    }
    for (std::size_t i = 0; i < capacity; ++i) {
        table[i] = nullptr;
    }
    *outCapacity = capacity;
    return table;
}

inline void FreePublishedSet(void** table) {
    delete[] table;
}

inline bool PublishedSetInsert(void** table, std::size_t capacity, void* block) {
    if (!table || capacity == 0 || block == nullptr) {
        return false;
    }
    const std::size_t start = PublishedSetIndex(block, capacity);
    for (std::size_t n = 0; n < capacity; ++n) {
        const std::size_t i = (start + n) & (capacity - 1);
        if (table[i] == block) {
            return true;
        }
        if (table[i] == nullptr) {
            table[i] = block;
            return true;
        }
    }
    return false;
}

inline void PublishedSetRemove(void** table, std::size_t capacity, void* block) {
    if (!table || capacity == 0 || block == nullptr) {
        return;
    }
    const std::size_t start = PublishedSetIndex(block, capacity);
    for (std::size_t n = 0; n < capacity; ++n) {
        const std::size_t i = (start + n) & (capacity - 1);
        if (table[i] == nullptr) {
            return;
        }
        if (table[i] == block) {
            table[i] = nullptr;
            // Rehash the rest of the cluster so open addressing stays correct.
            std::size_t hole = i;
            for (std::size_t m = 1; m < capacity; ++m) {
                const std::size_t j = (hole + m) & (capacity - 1);
                void* entry = table[j];
                if (entry == nullptr) {
                    break;
                }
                table[j] = nullptr;
                PublishedSetInsert(table, capacity, entry);
            }
            return;
        }
    }
}

inline std::size_t PublishedSetCount(void* const* table, std::size_t capacity) {
    std::size_t n = 0;
    if (!table) {
        return 0;
    }
    for (std::size_t i = 0; i < capacity; ++i) {
        if (table[i] != nullptr) {
            ++n;
        }
    }
    return n;
}

// safeToTouchSlots is false on PROCESS_DETACH.
inline std::vector<BlockFreePlan> PlanDetachFrees(
    const SavedSlot* saved,
    LiveSlot* live,
    std::size_t slotCount,
    void* const* blocks,
    std::size_t blockCount,
    const bool* entryFound,
    bool safeToTouchSlots)
{
    if (!safeToTouchSlots) {
        return PlanBlockFrees(blocks, blockCount, live, slotCount, false);
    }
    bool complete = true;
    for (std::size_t i = 0; i < slotCount; ++i) {
        const bool found = !entryFound || entryFound[i];
        if (!found) {
            if (saved && saved[i].saved) {
                complete = false;
            }
            continue;
        }
        if (!saved || !live) {
            continue;
        }
        const SlotDecision decision = PlanRestore(saved[i]);
        ApplyDecision(live[i], decision);
    }
    return PlanBlockFrees(blocks, blockCount, live, slotCount, complete);
}

// Contiguous slab allocator helpers for race-free Hook_GameFree ownership checks.
inline std::size_t AlignUp16(std::size_t n) {
    return (n + 15u) & ~static_cast<std::size_t>(15u);
}

struct SlabRange {
    std::uintptr_t base = 0;
    std::size_t size = 0;
};

inline bool IsInSlabs(const void* block, const SlabRange* slabs, std::size_t count) {
    if (!block || !slabs || count == 0) {
        return false;
    }
    const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(block);
    for (std::size_t i = 0; i < count; ++i) {
        if (addr >= slabs[i].base && (addr - slabs[i].base) < slabs[i].size) {
            return true;
        }
    }
    return false;
}

inline GameFreeAction PlanGameFreeSlab(const void* block, const SlabRange* slabs, std::size_t count) {
    return IsInSlabs(block, slabs, count) ? GameFreeAction::Skip : GameFreeAction::Call;
}

// Active-voice refcount safety check for Shutdown slab freeing.
struct SlotShutdownState {
    bool entryFound = false;
    bool saved = false;
    void* livePtr = nullptr;
    std::uint32_t numSources = 0;
    std::uint32_t refCount = 0;
};

inline bool CanFreeSlabsOnShutdown(
    const SlabRange* slabs,
    std::size_t slabCount,
    const SlotShutdownState* slots,
    std::size_t slotCount,
    bool mediaIndexReadable)
{
    if (!mediaIndexReadable || !slabs || slabCount == 0) {
        return false;
    }
    for (std::size_t i = 0; i < slotCount; ++i) {
        const SlotShutdownState& s = slots[i];
        if (!s.entryFound) {
            if (s.saved) {
                return false;
            }
            continue;
        }
        if (IsInSlabs(s.livePtr, slabs, slabCount)) {
            return false;
        }
        // Any active playing voice holds a refcount above the bank source count.
        if (s.refCount > s.numSources) {
            return false;
        }
    }
    return true;
}

// Per-file metadata stamp for Option C dirty-pack reload checks.
struct PackFileStamp {
    std::string fileName;
    std::uint64_t fileSize = 0;
    std::uint32_t writeTimeLow = 0;
    std::uint32_t writeTimeHigh = 0;
};

inline bool PackStampLess(const PackFileStamp& a, const PackFileStamp& b) {
    return FileNameLess(a.fileName, b.fileName);
}

inline bool PackStampsEqual(
    const std::vector<PackFileStamp>& a,
    const std::vector<PackFileStamp>& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].fileName != b[i].fileName
            || a[i].fileSize != b[i].fileSize
            || a[i].writeTimeLow != b[i].writeTimeLow
            || a[i].writeTimeHigh != b[i].writeTimeHigh)
        {
            return false;
        }
    }
    return true;
}

} // namespace ral
