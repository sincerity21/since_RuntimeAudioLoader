// RuntimeAudioLoader v1.2.0 by sincerity2103 — Win64 pack map, HUD init, and sound-post detours.
//
// A pack is a folder of loose .wav/.wem files under configs\<Pack>\ named {prefix}_{id}.wav
// or {prefix}_{id}.wem. Init starts a background thread that reads and prepares every
// configured pack into contiguous 16-byte-aligned VirtualAlloc slabs tracked by an immutable
// copy-on-write SlabTable. The HUD widget init hook (0x004b0980) publishes the local player
// plane's merged pack stack at sortie start before alerts, MachineV voices, seeker tones, or
// weapon cues fire. The sound post hook (0x003e5ef0) catches MachineV_ / HUD alert / local
// player-plane cues, pending-id retries, and post-reload swaps with a zero-syscall steady-state
// fast path. LoadBank does not replace a live media id, so this DLL does not call bank open
// 0x020e4700. Wwise bank unload/quit passes published pointers to AK::MemoryMgr::Free at
// 0x022d9e80; the lock-free slab-range detour skips pointers inside our slabs.
//
// Plane mappings are configs\*.ini ([All]/[*] plus per-plane). Pack lines append across
// drop-ins (including mixed [PlaneStringID] and [PlaneID]); FileNameLess order (~ after z)
// matches ACE7 ~mods. Later pack wins a shared media id. Static CRT (/MT), imports ONLY
// KERNEL32.dll, ABI-neutral luaopen_RuntimeAudioLoader.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <intrin.h>
#include <share.h>
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "config.h"
#include "cues.h"
#include "game_rva.h"
#include "pack_cache.h"
#include "trampoline.h"
#ifdef AC7_ENABLE_PORTABLE
#include "ral_resolver.h"
#include "portable/trampoline_v2.h"
#endif
#include "wav_bank.h"

namespace {

constexpr const char* kVersion = "1.2.0";
constexpr const char* kAuthor  = "sincerity2103";
constexpr std::uint64_t kMaxWavBytes = 64ull * 1024ull * 1024ull;
constexpr std::uint64_t kLargePackBytes = 100ull * 1024ull * 1024ull;
constexpr std::size_t   kDefaultSlabBytes = 4u * 1024u * 1024u;

struct MediaSlot {
    bool saved = false;
    bool loggedMiss = false;
    bool loggedPending = false;
    void* originalPtr = nullptr;
    std::uint32_t originalSize = 0;
    std::uint32_t originalHigh = 0;
};

struct SlotEdit {
    std::uint32_t mediaId = 0;
    bool publish = false;
    std::uint8_t* bytes = nullptr;
    std::uint32_t size = 0;
    std::uint32_t capacity = 0;
};

struct State {
    CRITICAL_SECTION cs;
    bool             csReady    = false;
    HMODULE          selfModule = nullptr;
    std::wstring     modDir;
    std::wstring     iniPath;
    std::wstring     logPath;
    FILE*            logFile    = nullptr;

    bool             initialized = false;
    bool             active      = false;
    ral::Config      cfg;

    std::uint8_t*    gameBase = nullptr;
#ifdef AC7_ENABLE_PORTABLE
    rwrgame::ResolvedSymbols syms = rwrgame::MakeNov2022Symbols();
    ac7p::NearTrampolinePool pool;
    ac7p::PortableDetour     detAlertPost;
    ac7p::PortableDetour     detHudWidgetInit;
    ac7p::PortableDetour     detGameFree;
#else
    hook::TrampolinePool pool;
    hook::Detour     detAlertPost;
    hook::Detour     detHudWidgetInit;
#endif
    int              hooksCount = 0;

    bool             packInstalled = false;
    bool             planeFinished = false;
    int              installedPlaneId = -1;
    void*            installedPlaneActor = nullptr;
    LONG             installedGeneration = 0;
    std::vector<std::string> installedPacks;
    std::unordered_set<std::uint32_t> pendingIds;
    void*            syncedPlaneActor = nullptr;
    int              syncedPlaneId = -1;
    LONG             syncedGeneration = 0;
    bool             loggedIndexMiss = false;
    std::unordered_map<std::uint32_t, MediaSlot> slots;
    std::unordered_map<int, std::string> planeStringCache;
};

State g_State;

#ifdef AC7_ENABLE_PORTABLE
inline std::uint32_t RvaAlertPost()              { return g_State.syms.alertPost; }
inline std::uint32_t RvaHudWidgetInit()          { return g_State.syms.hudWidgetInit; }
inline std::uint32_t RvaGameFree()               { return g_State.syms.gameFree; }
inline std::uint32_t RvaMediaIndex()             { return g_State.syms.mediaIndex; }
inline std::uint32_t RvaMediaLockObject()        { return g_State.syms.mediaLockObject; }
inline std::uint32_t RvaMediaLockFn()            { return g_State.syms.mediaLockFn; }
inline std::uint32_t RvaMediaUnlockFn()          { return g_State.syms.mediaUnlockFn; }
inline std::uint32_t RvaPlaneIdToPlaneStringId() { return g_State.syms.planeIdToPlaneStringId; }
inline std::uint32_t RvaPlayerPlaneStaticClass() { return g_State.syms.playerPlaneStaticClass; }
inline std::uint32_t RvaReleaseFStringData()     { return g_State.syms.releaseFStringData; }
inline std::uint32_t RvaGameDataManager()        { return g_State.syms.gameDataManager; }
inline std::uint32_t OffWidgetPlayerPlane()      { return g_State.syms.widgetPlayerPlaneOff; }
inline std::uint32_t OffMediaIndexLock()         { return g_State.syms.mediaIndexLockOff; }
inline std::uint32_t OffMediaBuckets()           { return g_State.syms.mediaBucketsOff; }
inline std::uint32_t OffMediaBucketCount()       { return g_State.syms.mediaBucketCountOff; }
#else
inline std::uint32_t RvaAlertPost()              { return rwrgame::kAlertPost; }
inline std::uint32_t RvaHudWidgetInit()          { return rwrgame::kHudWidgetInit; }
inline std::uint32_t RvaGameFree()               { return rwrgame::kGameFree; }
inline std::uint32_t RvaMediaIndex()             { return rwrgame::kMediaIndex; }
inline std::uint32_t RvaMediaLockObject()        { return rwrgame::kMediaLockObject; }
inline std::uint32_t RvaMediaLockFn()            { return rwrgame::kMediaLockFn; }
inline std::uint32_t RvaMediaUnlockFn()          { return rwrgame::kMediaUnlockFn; }
inline std::uint32_t RvaPlaneIdToPlaneStringId() { return rwrgame::kPlaneIdToPlaneStringId; }
inline std::uint32_t RvaPlayerPlaneStaticClass() { return rwrgame::kPlayerPlaneStaticClass; }
inline std::uint32_t RvaReleaseFStringData()     { return rwrgame::kReleaseFStringData; }
inline std::uint32_t RvaGameDataManager()        { return rwrgame::kGameDataManager; }
inline std::uint32_t OffWidgetPlayerPlane()      { return rwrgame::kWidgetPlayerPlane; }
inline std::uint32_t OffMediaIndexLock()         { return rwrgame::kMediaIndexLock; }
inline std::uint32_t OffMediaBuckets()           { return rwrgame::kMediaBuckets; }
inline std::uint32_t OffMediaBucketCount()       { return rwrgame::kMediaBucketCount; }
#endif

// Lock-free fast-path mirror for Hook_AlertPost steady-state gameplay.
void* volatile g_FastActor = nullptr;
void* volatile g_FastActorClass = nullptr;
volatile LONG  g_FastPlaneId = -1;
volatile LONG  g_FastSyncedGen = 0;
volatile LONG  g_FastFinished = 0;
volatile LONG  g_ConfigGen = 1;

// Cached APlayerPlane::StaticClass() chain metadata (singleton for process lifetime).
void*         g_CachedPlaneClass = nullptr;
void*         g_CachedParentChain = nullptr;
int           g_CachedParentNum = -1;
volatile LONG g_PlaneClassReady = 0;

// Immutable copy-on-write slab table read lock-free by Hook_GameFree.
struct SlabTable {
    std::size_t count = 0;
    ral::SlabRange* ranges = nullptr;
};

struct ActiveSlab {
    std::uint8_t* base = nullptr;
    std::size_t size = 0;
    std::size_t used = 0;
};

SlabTable* volatile g_SlabTable = nullptr;
ActiveSlab          g_CurrentSlab;
std::vector<SlabTable*> g_RetiredSlabTables;
CRITICAL_SECTION    g_SlabCs;
bool                g_SlabCsReady = false;

#ifndef AC7_ENABLE_PORTABLE
struct GameFreeDetour {
    std::uint8_t* target = nullptr;
    std::uint8_t* trampoline = nullptr;
    std::uint8_t original[hook::kAbsJumpSize] = {};
    bool prepared = false;
    bool installed = false;
};

GameFreeDetour g_Free;
#endif

void LogInfo(const char* fmt, ...);

LONG LoadConfigGenAcquire() {
    const LONG v = g_ConfigGen;
    _ReadBarrier();
    return v;
}

void PublishFastSync(void* actor, void* actorClass, int planeId, LONG gen, bool finished) {
    ::InterlockedExchange(&g_FastFinished, 0);
    g_FastActor = actor;
    g_FastActorClass = actorClass;
    g_FastPlaneId = static_cast<LONG>(planeId);
    g_FastSyncedGen = gen;
    _WriteBarrier();
    if (finished) {
        ::InterlockedExchange(&g_FastFinished, 1);
    }
}

void ClearFastSync() {
    ::InterlockedExchange(&g_FastFinished, 0);
    g_FastActor = nullptr;
    g_FastActorClass = nullptr;
    g_FastPlaneId = -1;
    g_FastSyncedGen = 0;
}

SlabTable* LoadSlabTableAcquire() {
    SlabTable* table = g_SlabTable;
    _ReadBarrier();
    return table;
}

bool RegisterSlabLocked(void* base, std::size_t size) {
    SlabTable* prev = g_SlabTable;
    const std::size_t oldCount = prev ? prev->count : 0;
    const std::size_t newCount = oldCount + 1;
    auto* nextRanges = new (std::nothrow) ral::SlabRange[newCount];
    if (!nextRanges) {
        return false;
    }
    auto* nextTable = new (std::nothrow) SlabTable();
    if (!nextTable) {
        delete[] nextRanges;
        return false;
    }
    for (std::size_t i = 0; i < oldCount; ++i) {
        nextRanges[i] = prev->ranges[i];
    }
    nextRanges[oldCount].base = reinterpret_cast<std::uintptr_t>(base);
    nextRanges[oldCount].size = size;
    nextTable->count = newCount;
    nextTable->ranges = nextRanges;

    // Publish with full fence; retire old metadata table without mutating it in place.
    ::InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&g_SlabTable), nextTable);
    if (prev) {
        g_RetiredSlabTables.push_back(prev);
    }
    return true;
}

void FreeAllSlabsAfterUnhook() {
    if (!g_SlabCsReady) {
        return;
    }
    ::EnterCriticalSection(&g_SlabCs);
    SlabTable* cur = static_cast<SlabTable*>(
        ::InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&g_SlabTable), nullptr));
    if (cur) {
        for (std::size_t i = 0; i < cur->count; ++i) {
            if (cur->ranges[i].base != 0) {
                ::VirtualFree(reinterpret_cast<void*>(cur->ranges[i].base), 0, MEM_RELEASE);
            }
        }
        delete[] cur->ranges;
        delete cur;
    }
    for (SlabTable* old : g_RetiredSlabTables) {
        if (old) {
            delete[] old->ranges;
            delete old;
        }
    }
    g_RetiredSlabTables.clear();
    g_CurrentSlab = ActiveSlab();
    ::LeaveCriticalSection(&g_SlabCs);
}

enum class PackPhase {
    Queued = 0,
    Loading = 1,
    Ready = 2
};

struct CachedCue {
    std::string fileName;
    std::uint32_t mediaId = 0;
    bool accepted = false;
    std::string reason;
    void* block = nullptr;
    std::uint32_t size = 0;
    std::uint32_t capacity = 0;
    int sampleRate = 0;
    int channelCount = 0;
    ral::BankKind kind = ral::BankKind::Rejected;
    ral::BankCodec codec = ral::BankCodec::Unknown;
    bool hasSmpl = false;
};

struct CachedPack {
    std::string name;
    PackPhase phase = PackPhase::Queued;
    bool dirExists = false;
    bool loggedWait = false;
    bool loggedLarge = false;
    std::vector<ral::PackFileStamp> stamps;
    std::vector<CachedCue> cues;
};

CRITICAL_SECTION g_CacheCs;
bool g_CacheCsReady = false;
CRITICAL_SECTION g_LogCs;
bool g_LogCsReady = false;
std::vector<CachedPack> g_Cache;
std::vector<std::string> g_LoggedUnknownPacks;
std::wstring g_ModDirSnapshot;
HANDLE g_PreloadWake = nullptr;
HANDLE g_PreloadThread = nullptr;
LONG g_PreloadStop = 0;

struct CsLock {
    explicit CsLock(CRITICAL_SECTION& c) : cs(c) { ::EnterCriticalSection(&cs); }
    ~CsLock() { ::LeaveCriticalSection(&cs); }
    CsLock(const CsLock&) = delete;
    CsLock& operator=(const CsLock&) = delete;
    CRITICAL_SECTION& cs;
};

struct CacheLock {
    CacheLock() { ::EnterCriticalSection(&g_CacheCs); }
    ~CacheLock() { ::LeaveCriticalSection(&g_CacheCs); }
    CacheLock(const CacheLock&) = delete;
    CacheLock& operator=(const CacheLock&) = delete;
};

void InitPaths(HMODULE mod) {
    wchar_t buf[MAX_PATH * 4] = {};
    const DWORD len = ::GetModuleFileNameW(mod, buf, static_cast<DWORD>(_countof(buf)));
    const std::wstring full(buf, len);
    const std::size_t slash = full.find_last_of(L"\\/");
    g_State.modDir  = (slash != std::wstring::npos) ? full.substr(0, slash) : L".";
    g_State.iniPath = g_State.modDir + L"\\RuntimeAudioLoader.ini";
    g_State.logPath = g_State.modDir + L"\\RuntimeAudioLoader.log";
}

void OpenLog() {
    if (g_LogCsReady) {
        ::EnterCriticalSection(&g_LogCs);
    }
    if (g_State.logFile) {
        std::fclose(g_State.logFile);
        g_State.logFile = nullptr;
    }
    g_State.logFile = ::_wfsopen(g_State.logPath.c_str(), L"w", _SH_DENYWR);
    if (g_LogCsReady) {
        ::LeaveCriticalSection(&g_LogCs);
    }
}

void CloseLog() {
    if (g_LogCsReady) {
        ::EnterCriticalSection(&g_LogCs);
    }
    if (g_State.logFile) {
        std::fflush(g_State.logFile);
        std::fclose(g_State.logFile);
        g_State.logFile = nullptr;
    }
    if (g_LogCsReady) {
        ::LeaveCriticalSection(&g_LogCs);
    }
}

void LogInfo(const char* fmt, ...) {
    SYSTEMTIME st = {};
    ::GetLocalTime(&st);
    char msg[1280] = {};
    std::va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    if (g_LogCsReady) {
        ::EnterCriticalSection(&g_LogCs);
    }
    if (g_State.logFile) {
        std::fprintf(g_State.logFile, "[%02u:%02u:%02u.%03u] %s\n",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
        std::fflush(g_State.logFile);
    }
    if (g_LogCsReady) {
        ::LeaveCriticalSection(&g_LogCs);
    }
}

std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) {
        return {};
    }
    const int n = ::WideCharToMultiByte(
        CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(
        CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring WidenAscii(const std::string& text) {
    std::wstring out;
    out.reserve(text.size());
    for (char c : text) {
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    }
    return out;
}

bool ReadWholeFile(const std::wstring& path, std::string& out) {
    std::ifstream ifs(path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

std::vector<ral::NamedIni> ReadConfigDir(const std::wstring& dir) {
    std::vector<ral::NamedIni> files;
    WIN32_FIND_DATAW fd = {};
    const std::wstring pattern = dir + L"\\*";
    const HANDLE h = ::FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return files;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        const std::wstring wname(fd.cFileName);
        const std::string name = WideToUtf8(wname);
        if (name.empty()) {
            LogInfo("WARN: skipped a configs file whose name could not be read.");
            continue;
        }
        const std::string lower = ral::ToLowerAscii(name);
        if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".ini") != 0) {
            continue;
        }
        ral::NamedIni item;
        item.fileName = name;
        if (!ReadWholeFile(dir + L"\\" + wname, item.text)) {
            LogInfo("WARN: could not read configs\\%s", name.c_str());
            continue;
        }
        files.push_back(item);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    return files;
}

void LoadConfigFromDiskLocked() {
    std::string mainText;
    if (ReadWholeFile(g_State.iniPath, mainText)) {
        LogInfo("Loaded RuntimeAudioLoader.ini.");
    } else {
        LogInfo("RuntimeAudioLoader.ini not found; VerboseLog stays at the default.");
    }

    const std::wstring configsDir = g_State.modDir + L"\\configs";
    const DWORD attr = ::GetFileAttributesW(configsDir.c_str());
    std::vector<ral::NamedIni> dropins;
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        LogInfo("configs directory not found.");
    } else {
        dropins = ReadConfigDir(configsDir);
    }

    std::sort(dropins.begin(), dropins.end(), [](const ral::NamedIni& a, const ral::NamedIni& b) {
        return ral::FileNameLess(a.fileName, b.fileName);
    });
    LogInfo("configs: %u *.ini file(s). Case-insensitive filename order (~ sorts after z); Pack lines append; later pack wins a shared media id.",
        static_cast<unsigned>(dropins.size()));
    for (const ral::NamedIni& file : dropins) {
        LogInfo("  configs\\%s", file.fileName.c_str());
    }

    g_State.cfg = ral::LoadPackMap(mainText, dropins);
}

void LogMapLocked(const char* prefix, bool listRows) {
    const unsigned assignments = static_cast<unsigned>(ral::AssignmentCount(g_State.cfg));
    const unsigned warnings = static_cast<unsigned>(g_State.cfg.warnings.size());
    LogInfo("%s: %u pack assignment(s), %u warning(s), VerboseLog=%d, hooks=%d.",
        prefix,
        assignments,
        warnings,
        g_State.cfg.verboseLogging ? 1 : 0,
        g_State.hooksCount);
    for (const std::string& warning : g_State.cfg.warnings) {
        LogInfo("WARN: %s", warning.c_str());
    }
    if (!listRows) {
        return;
    }
    const std::vector<ral::ListedPack> rows = ral::ListAssignments(g_State.cfg);
    for (const ral::ListedPack& row : rows) {
        const std::string line = ral::FormatAssignmentLine(row);
        LogInfo("  %s", line.c_str());
    }
}

struct FString {
    wchar_t* Data;
    std::int32_t ArrayNum;
    std::int32_t ArrayMax;
};

static_assert(sizeof(FString) == 0x10, "FString");
static_assert(sizeof(rwrgame::kAlertPostPrologue) >= hook::kAbsJumpSize, "stolen prologue");
static_assert(sizeof(rwrgame::kAlertPostPrologue) <= hook::kMaxStolenBytes, "stolen prologue");
static_assert(sizeof(rwrgame::kHudWidgetInitPrologue) >= hook::kAbsJumpSize, "hud init prologue");
static_assert(sizeof(rwrgame::kHudWidgetInitPrologue) <= hook::kMaxStolenBytes, "hud init prologue");
static_assert(sizeof(rwrgame::kGameFreePrologue) == hook::kAbsJumpSize, "game free prologue");
static_assert(sizeof(rwrgame::kGameFreeNullBytes) == 11, "game free epilogue");

using AlertPostFn = int(__fastcall*)(void* context, void* component, unsigned char flag, void* sharedName, unsigned char bus);
using HudWidgetInitFn = void(__fastcall*)(void* widget);
using IsLocalPlayerFn = unsigned char(__fastcall*)(void* plane);
using StaticClassFn = void*(__fastcall*)();
using PlaneStringFn = FString*(__fastcall*)(FString* out, int planeId);
using ReleaseFn = void(__fastcall*)(void* ptr);

int CopyEventChars(void* stringObject, wchar_t* dst, int dstCap) {
    if (!stringObject || !dst || dstCap < 2) {
        return -1;
    }
    if (!hook::IsCommittedReadable(stringObject, sizeof(FString))) {
        return -1;
    }
    const auto* text = static_cast<const FString*>(stringObject);
    if (!text->Data || text->ArrayNum <= 1) {
        return 0;
    }
    int chars = text->ArrayNum;
    if (chars > dstCap - 1) {
        chars = dstCap - 1;
    }
    if (!hook::IsCommittedReadable(text->Data, static_cast<std::size_t>(chars) * sizeof(wchar_t))) {
        return -1;
    }
    int n = 0;
    for (; n < chars; ++n) {
        if (text->Data[n] == 0) {
            break;
        }
        dst[n] = text->Data[n];
    }
    dst[n] = 0;
    return n;
}

std::string NarrowAscii(const wchar_t* text, int count) {
    std::string out;
    if (!text || count <= 0) {
        return out;
    }
    if (count > 96) {
        count = 96;
    }
    out.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const wchar_t c = text[i];
        if (c == 0) {
            break;
        }
        if (c > 127) {
            return std::string();
        }
        out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string NarrowPlaneToken(const wchar_t* data, int arrayNum) {
    if (!data || arrayNum <= 1) {
        return {};
    }
    int n = arrayNum;
    if (n > 64) {
        n = 64;
    }
    if (!hook::IsCommittedReadable(data, static_cast<std::size_t>(n) * sizeof(wchar_t))) {
        return {};
    }
    std::string out;
    out.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const wchar_t c = data[i];
        if (c == 0) {
            break;
        }
        if (c > 127) {
            return {};
        }
        out.push_back(static_cast<char>(c));
    }
    return ral::ToLowerAscii(out);
}

bool EnsurePlaneClassCached(void*& outParentChain, int& outParentNum) {
    if (g_PlaneClassReady != 0) {
        _ReadBarrier();
        outParentChain = g_CachedParentChain;
        outParentNum = g_CachedParentNum;
        return outParentChain != nullptr && outParentNum >= 0 && outParentNum <= 64;
    }
    std::uint8_t* base = g_State.gameBase;
    if (!base) {
        return false;
    }
    auto* staticClass = reinterpret_cast<StaticClassFn>(base + RvaPlayerPlaneStaticClass());
    void* planeClass = staticClass();
    if (!planeClass || !hook::IsCommittedReadable(planeClass, rwrgame::kStructChainNum + sizeof(std::int32_t))) {
        return false;
    }
    auto* parentChain = static_cast<unsigned char*>(planeClass) + rwrgame::kStructBaseChain;
    const int parentNum = *reinterpret_cast<int*>(parentChain + 8);
    if (parentNum < 0 || parentNum > 64) {
        return false;
    }
    g_CachedPlaneClass = planeClass;
    g_CachedParentChain = parentChain;
    g_CachedParentNum = parentNum;
    _WriteBarrier();
    ::InterlockedExchange(&g_PlaneClassReady, 1);
    outParentChain = parentChain;
    outParentNum = parentNum;
    return true;
}

bool IsChildOfPlayerPlane(void* object, void** outObjClass = nullptr) {
    if (!object || !g_State.gameBase) {
        return false;
    }
    void* parentChain = nullptr;
    int parentNum = -1;
    if (!EnsurePlaneClassCached(parentChain, parentNum)) {
        return false;
    }
    if (!hook::IsCommittedReadable(object, rwrgame::kObjectClass + sizeof(void*))) {
        return false;
    }
    void* objClass = *reinterpret_cast<void**>(static_cast<unsigned char*>(object) + rwrgame::kObjectClass);
    if (!objClass || !hook::IsCommittedReadable(objClass, rwrgame::kStructChainNum + sizeof(std::int32_t))) {
        return false;
    }
    const int objNum = *reinterpret_cast<int*>(static_cast<unsigned char*>(objClass) + rwrgame::kStructChainNum);
    if (parentNum > objNum) {
        return false;
    }
    void** chain = *reinterpret_cast<void***>(static_cast<unsigned char*>(objClass) + rwrgame::kStructBaseChain);
    const std::size_t bytes = (static_cast<std::size_t>(parentNum) + 1) * sizeof(void*);
    if (!chain || !hook::IsCommittedReadable(chain, bytes)) {
        return false;
    }
    if (chain[parentNum] != parentChain) {
        return false;
    }
    if (outObjClass) {
        *outObjClass = objClass;
    }
    return true;
}

bool ReadPlaneId(void* object, int* outId) {
    if (!object || !outId) {
        return false;
    }
    if (!hook::IsCommittedReadable(object, static_cast<std::size_t>(rwrgame::kPlaneId) + sizeof(std::int32_t))) {
        return false;
    }
    *outId = *reinterpret_cast<int*>(static_cast<unsigned char*>(object) + rwrgame::kPlaneId);
    return true;
}

std::string ResolvePlaneString(int planeId) {
    std::uint8_t* base = g_State.gameBase;
    if (!base || !hook::IsCommittedReadable(base + RvaGameDataManager(), sizeof(void*))) {
        return {};
    }
    void* manager = *reinterpret_cast<void**>(base + RvaGameDataManager());
    if (!manager) {
        return {};
    }

    FString out = {};
    auto* toString = reinterpret_cast<PlaneStringFn>(base + RvaPlaneIdToPlaneStringId());
    toString(&out, planeId);
    const std::string key = NarrowPlaneToken(out.Data, out.ArrayNum);
    if (out.Data) {
        auto* release = reinterpret_cast<ReleaseFn>(base + RvaReleaseFStringData());
        release(out.Data);
        out.Data = nullptr;
    }
    return key;
}

bool IsExecutableAddress(const void* address) {
    if (!address) {
        return false;
    }
    MEMORY_BASIC_INFORMATION info{};
    if (::VirtualQuery(address, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = info.Protect & 0xFFu;
    return prot == PAGE_EXECUTE
        || prot == PAGE_EXECUTE_READ
        || prot == PAGE_EXECUTE_READWRITE
        || prot == PAGE_EXECUTE_WRITECOPY;
}

void* ReadCodePointer(std::uint32_t rva) {
    if (!g_State.gameBase) {
        return nullptr;
    }
    auto* slot = g_State.gameBase + rva;
    if (!hook::IsCommittedReadable(slot, sizeof(void*))) {
        return nullptr;
    }
    void* fn = *reinterpret_cast<void**>(slot);
    if (!IsExecutableAddress(fn)) {
        return nullptr;
    }
    return fn;
}

bool IsLocalPlayerPlane(void* plane) {
    if (!plane || !hook::IsCommittedReadable(plane, sizeof(void*))) {
        return false;
    }
    void** vtbl = *reinterpret_cast<void***>(plane);
    if (!vtbl || !hook::IsCommittedReadable(vtbl, static_cast<std::size_t>(rwrgame::kIsLocalPlayerVtblOff) + sizeof(void*))) {
        return false;
    }
    void* fn = vtbl[rwrgame::kIsLocalPlayerVtblOff / sizeof(void*)];
    if (!IsExecutableAddress(fn)) {
        return false;
    }
    return reinterpret_cast<IsLocalPlayerFn>(fn)(plane) != 0;
}

bool IsPublishedPointer(void* ptr) {
    if (!ptr) {
        return false;
    }
    SlabTable* table = LoadSlabTableAcquire();
    return table && ral::IsInSlabs(ptr, table->ranges, table->count);
}

void* ReadMediaIndex() {
    if (!g_State.gameBase) {
        return nullptr;
    }
    auto* slot = g_State.gameBase + RvaMediaIndex();
    if (!hook::IsCommittedReadable(slot, sizeof(void*))) {
        return nullptr;
    }
    return *reinterpret_cast<void**>(slot);
}

bool IndexUsable(void* index) {
    if (!index || !hook::IsCommittedReadable(index, 0x88)) {
        return false;
    }
    auto* base = static_cast<std::uint8_t*>(index);
    const std::uint32_t count = *reinterpret_cast<std::uint32_t*>(base + OffMediaBucketCount());
    void* buckets = *reinterpret_cast<void**>(base + OffMediaBuckets());
    if (count == 0 || count > 1000000u || !buckets) {
        return false;
    }
    return hook::IsCommittedReadable(buckets, static_cast<std::size_t>(count) * sizeof(void*));
}

struct IndexLock {
    using Fn = void(__fastcall*)(void*);
    Fn lockFn = nullptr;
    Fn unlockFn = nullptr;
    void* globalLock = nullptr;
    void* indexLock = nullptr;
    bool heldGlobal = false;
    bool heldIndex = false;

    bool Acquire(void* index) {
        if (!g_State.gameBase || !index) {
            return false;
        }
        lockFn = reinterpret_cast<Fn>(ReadCodePointer(RvaMediaLockFn()));
        unlockFn = reinterpret_cast<Fn>(ReadCodePointer(RvaMediaUnlockFn()));
        if (!lockFn || !unlockFn) {
            return false;
        }
        globalLock = g_State.gameBase + RvaMediaLockObject();
        indexLock = static_cast<std::uint8_t*>(index) + OffMediaIndexLock();
        if (!hook::IsCommittedReadable(globalLock, 8) || !hook::IsCommittedReadable(indexLock, 8)) {
            return false;
        }
        lockFn(globalLock);
        heldGlobal = true;
        lockFn(indexLock);
        heldIndex = true;
        return true;
    }

    void Release() {
        if (heldIndex && unlockFn && indexLock) {
            unlockFn(indexLock);
            heldIndex = false;
        }
        if (heldGlobal && unlockFn && globalLock) {
            unlockFn(globalLock);
            heldGlobal = false;
        }
    }

    ~IndexLock() { Release(); }
    IndexLock() = default;
    IndexLock(const IndexLock&) = delete;
    IndexLock& operator=(const IndexLock&) = delete;
};

void* FindMediaEntry(void* index, std::uint32_t mediaId) {
    if (!IndexUsable(index)) {
        return nullptr;
    }
    auto* base = static_cast<std::uint8_t*>(index);
    const std::uint32_t count = *reinterpret_cast<std::uint32_t*>(base + OffMediaBucketCount());
    void* buckets = *reinterpret_cast<void**>(base + OffMediaBuckets());
    const std::uint32_t bucket = mediaId % count;
    void* node = reinterpret_cast<void**>(buckets)[bucket];
    for (int steps = 0; node != nullptr && steps < 4096; ++steps) {
        if (!hook::IsCommittedReadable(node, 0x20)) {
            return nullptr;
        }
        auto* raw = static_cast<std::uint8_t*>(node);
        const std::uint32_t id = *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaNodeId);
        if (id == mediaId) {
            return raw + rwrgame::kMediaNodeEntry;
        }
        node = *reinterpret_cast<void**>(raw + rwrgame::kMediaNodeNext);
    }
    return nullptr;
}

bool ApplySlotEdits(const std::vector<SlotEdit>& edits, std::unordered_set<std::uint32_t>& stillPending) {
    void* index = ReadMediaIndex();
    if (!IndexUsable(index)) {
        return false;
    }
    IndexLock guard;
    if (!guard.Acquire(index)) {
        return false;
    }
    bool restoreMissed = false;
    for (const SlotEdit& edit : edits) {
        MediaSlot& slot = g_State.slots[edit.mediaId];
        void* entry = FindMediaEntry(index, edit.mediaId);
        if (!entry) {
            if (edit.publish) {
                stillPending.insert(edit.mediaId);
                if (!slot.loggedMiss) {
                    LogInfo("Media 0x%08X has no hash entry. That id stays pending.", edit.mediaId);
                    slot.loggedMiss = true;
                }
            } else if (slot.saved) {
                restoreMissed = true;
            }
            continue;
        }
        slot.loggedMiss = false;
        auto* raw = static_cast<std::uint8_t*>(entry);
        ral::LiveSlot live;
        live.ptr = *reinterpret_cast<void**>(raw);
        live.size = *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntrySize);
        live.high = *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntryHigh);

        if (edit.publish) {
            const ral::PublishReady ready = ral::DecidePublishReady(true, live.ptr);
            if (ral::IsPublishPending(ready)) {
                stillPending.insert(edit.mediaId);
                if (!slot.loggedPending) {
                    LogInfo("Media 0x%08X is not ready to publish. That id stays pending.", edit.mediaId);
                    slot.loggedPending = true;
                }
                continue;
            }
        }

        ral::SavedSlot saved;
        saved.saved = slot.saved;
        saved.originalPtr = slot.originalPtr;
        saved.originalSize = slot.originalSize;
        saved.originalHigh = slot.originalHigh;

        const bool liveIsOurs = IsPublishedPointer(live.ptr);
        if (edit.publish) {
            ral::RefreshSavedOnBankReload(saved, liveIsOurs);
            if (saved.saved && live.ptr == edit.bytes && live.size == edit.size) {
                slot.saved = saved.saved;
                slot.originalPtr = saved.originalPtr;
                slot.originalSize = saved.originalSize;
                slot.originalHigh = saved.originalHigh;
                stillPending.erase(edit.mediaId);
                slot.loggedPending = false;
                continue;
            }
        }

        const ral::SlotDecision decision = edit.publish
            ? ral::PlanPublish(saved, live, edit.bytes, edit.size, edit.capacity)
            : ral::PlanRestoreLive(saved, liveIsOurs);
        if (decision.action == ral::SlotAction::RefuseShort) {
            LogInfo("Media 0x%08X was not written. The prepared size is larger than the allocated bytes.",
                edit.mediaId);
            if (edit.publish) {
                stillPending.insert(edit.mediaId);
            }
            continue;
        }
        ral::ApplyDecision(live, decision);
        if (decision.action == ral::SlotAction::Leave) {
            slot.saved = saved.saved;
            slot.originalPtr = saved.originalPtr;
            slot.originalSize = saved.originalSize;
            slot.originalHigh = saved.originalHigh;
            continue;
        }
        *reinterpret_cast<void**>(raw) = live.ptr;
        *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntrySize) = live.size;
        if (decision.action == ral::SlotAction::Restore) {
            *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntryHigh) = live.high;
            slot.saved = false;
            slot.originalPtr = nullptr;
            slot.originalSize = 0;
            slot.originalHigh = 0;
        } else {
            slot.saved = saved.saved;
            slot.originalPtr = saved.originalPtr;
            slot.originalSize = saved.originalSize;
            slot.originalHigh = saved.originalHigh;
        }
        if (edit.publish) {
            stillPending.erase(edit.mediaId);
            slot.loggedPending = false;
        }
    }
    return !restoreMissed;
}

struct AllocatedBlock {
    void* data = nullptr;
    std::uint32_t size = 0;
    std::uint32_t capacity = 0;
};

AllocatedBlock AllocateWrapped(const std::vector<std::uint8_t>& bytes) {
    AllocatedBlock out;
    if (bytes.empty() || bytes.size() > 0xFFFFFFFFu || !g_SlabCsReady) {
        return out;
    }
    const std::size_t need = ral::AlignUp16(bytes.size());
    if (need < bytes.size()) {
        return out;
    }

    ::EnterCriticalSection(&g_SlabCs);
    if (!g_CurrentSlab.base || (g_CurrentSlab.size - g_CurrentSlab.used) < need) {
        const std::size_t slabBytes = (need > kDefaultSlabBytes)
            ? ((need + 4095u) & ~static_cast<std::size_t>(4095u))
            : kDefaultSlabBytes;
        void* mem = ::VirtualAlloc(nullptr, slabBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!mem) {
            ::LeaveCriticalSection(&g_SlabCs);
            return out;
        }
        if (!RegisterSlabLocked(mem, slabBytes)) {
            ::VirtualFree(mem, 0, MEM_RELEASE);
            ::LeaveCriticalSection(&g_SlabCs);
            return out;
        }
        g_CurrentSlab.base = static_cast<std::uint8_t*>(mem);
        g_CurrentSlab.size = slabBytes;
        g_CurrentSlab.used = 0;
    }

    std::uint8_t* ptr = g_CurrentSlab.base + g_CurrentSlab.used;
    g_CurrentSlab.used += need;
    ::LeaveCriticalSection(&g_SlabCs);

    std::memcpy(ptr, bytes.data(), bytes.size());
    out.data = ptr;
    out.size = static_cast<std::uint32_t>(bytes.size());
    out.capacity = static_cast<std::uint32_t>(bytes.size());
    return out;
}

bool ReadCueFile(const std::wstring& path, std::vector<std::uint8_t>& out, std::string& error) {
    const DWORD attr = ::GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        error = "unreadable";
        return false;
    }
    const HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "unreadable";
        return false;
    }
    LARGE_INTEGER size{};
    if (!::GetFileSizeEx(file, &size) || size.QuadPart < 0) {
        ::CloseHandle(file);
        error = "unreadable";
        return false;
    }
    if (size.QuadPart == 0) {
        ::CloseHandle(file);
        error = "empty file";
        return false;
    }
    if (static_cast<std::uint64_t>(size.QuadPart) > kMaxWavBytes) {
        ::CloseHandle(file);
        error = "larger than 64 MB";
        return false;
    }
    out.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD got = 0;
    const BOOL ok = ::ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
    ::CloseHandle(file);
    if (!ok || static_cast<std::size_t>(got) != out.size()) {
        out.clear();
        error = "short read";
        return false;
    }
    return true;
}

// Single-pass directory scan collecting audio filenames, wide paths, and metadata stamps.
void ScanPackDirectory(
    const std::wstring& dir,
    std::vector<ral::CueFile>* outCues,
    std::unordered_map<std::uint32_t, std::wstring>* outPathsById,
    std::vector<ral::PackFileStamp>* outStamps,
    bool* outDirExists,
    bool logNotes)
{
    if (outCues) {
        outCues->clear();
    }
    if (outPathsById) {
        outPathsById->clear();
    }
    if (outStamps) {
        outStamps->clear();
    }
    const DWORD attr = ::GetFileAttributesW(dir.c_str());
    const bool dirOk = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (outDirExists) {
        *outDirExists = dirOk;
    }
    if (!dirOk) {
        return;
    }

    std::vector<std::string> names;
    std::unordered_map<std::string, std::wstring> widePathsByBase;
    WIN32_FIND_DATAW fd = {};
    const HANDLE h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        const std::string name = WideToUtf8(fd.cFileName);
        if (name.empty()) {
            continue;
        }
        const std::string base = ral::CueFileBase(name);
        if (outPathsById) {
            widePathsByBase[base] = dir + L"\\" + fd.cFileName;
        }
        if (outCues) {
            names.push_back(name);
        }
        if (outStamps) {
            std::uint32_t parsedId = 0;
            if (ral::ParseMediaFileName(base, parsedId)) {
                ral::PackFileStamp stamp;
                stamp.fileName = base;
                stamp.fileSize = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32)
                    | static_cast<std::uint64_t>(fd.nFileSizeLow);
                stamp.writeTimeLow = fd.ftLastWriteTime.dwLowDateTime;
                stamp.writeTimeHigh = fd.ftLastWriteTime.dwHighDateTime;
                outStamps->push_back(stamp);
            }
        }
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);

    if (outStamps) {
        std::sort(outStamps->begin(), outStamps->end(), ral::PackStampLess);
    }
    if (!outCues) {
        return;
    }

    std::vector<std::string> skipped;
    std::vector<std::string> dups;
    *outCues = ral::DiscoverPackFiles(names, &skipped, &dups);
    if (logNotes) {
        for (const std::string& bad : skipped) {
            LogInfo("  skipped non-id filename '%s'.", bad.c_str());
        }
        for (const std::string& note : dups) {
            LogInfo("  %s", note.c_str());
        }
    }
    if (outPathsById) {
        for (const ral::CueFile& cue : *outCues) {
            const auto it = widePathsByBase.find(cue.fileName);
            if (it != widePathsByBase.end()) {
                (*outPathsById)[cue.mediaId] = it->second;
            }
        }
    }
}

void QueueRestore(std::vector<SlotEdit>& edits, std::uint32_t mediaId) {
    const auto it = g_State.slots.find(mediaId);
    if (it == g_State.slots.end() || !it->second.saved) {
        return;
    }
    SlotEdit edit;
    edit.mediaId = mediaId;
    edit.publish = false;
    edits.push_back(edit);
}

const char* CodecLabel(const CachedCue& row) {
    switch (row.codec) {
    case ral::BankCodec::BankPcm:    return "Wwise bank PCM (tag 0xFFFE)";
    case ral::BankCodec::BankVorbis: return "Wwise Vorbis (tag 0xFFFF)";
    case ral::BankCodec::BankAdpcm:  return "Wwise ADPCM (tag 0x0002)";
    case ral::BankCodec::PcmWrapped: return row.hasSmpl ? "wrapped bank PCM (smpl loop preserved)" : "wrapped bank PCM";
    default:                         return "prepared";
    }
}

void LogPreparedCue(const CachedCue& row) {
    if (!row.accepted) {
        if (row.reason == "missing") {
            LogInfo("  %s is missing. Media 0x%08X stays on the original bytes.",
                row.fileName.c_str(), row.mediaId);
            return;
        }
        const char* why = row.reason.empty() ? "unreadable" : row.reason.c_str();
        LogInfo("  %s rejected (%s). Media 0x%08X stays on the original bytes.",
            row.fileName.c_str(), why, row.mediaId);
        return;
    }
    const char* how = CodecLabel(row);
    if (row.kind == ral::BankKind::Wrapped && (row.sampleRate != 44100 || row.channelCount != 2)) {
        LogInfo("  %s -> media 0x%08X, %u bytes, %s, %d Hz, %d ch. Samples were not resampled.",
            row.fileName.c_str(), row.mediaId, row.size, how, row.sampleRate, row.channelCount);
        return;
    }
    LogInfo("  %s -> media 0x%08X, %u bytes, %s, %d Hz, %d ch.",
        row.fileName.c_str(), row.mediaId, row.size, how, row.sampleRate, row.channelCount);
}

struct PreloadJob {
    std::string name;
    std::wstring dir;
};

bool PreloadStopRequested() {
    return ::InterlockedCompareExchange(&g_PreloadStop, 0, 0) != 0;
}

bool PopPreloadJob(PreloadJob& job) {
    CacheLock cache;
    for (CachedPack& row : g_Cache) {
        if (row.phase != PackPhase::Queued) {
            continue;
        }
        row.phase = PackPhase::Loading;
        job.name = row.name;
        job.dir = g_ModDirSnapshot + L"\\configs\\" + WidenAscii(row.name);
        return true;
    }
    return false;
}

std::vector<CachedCue> BuildPack(
    const PreloadJob& job,
    std::string& folderNote,
    std::uint64_t& totalBytes,
    bool& outDirExists,
    std::vector<ral::PackFileStamp>& outStamps)
{
    folderNote.clear();
    totalBytes = 0;
    outDirExists = false;
    outStamps.clear();

    std::vector<ral::CueFile> discovered;
    std::unordered_map<std::uint32_t, std::wstring> paths;
    ScanPackDirectory(job.dir, &discovered, &paths, &outStamps, &outDirExists, true);
    if (!outDirExists) {
        folderNote = "missing";
    } else if (discovered.empty()) {
        folderNote = "empty";
    }
    const bool dirOk = outDirExists;
    const std::vector<ral::PreparedCue> prepared = ral::PreloadPackCues(discovered, [&](const ral::CueFile& cue) {
        ral::LoadedFile file;
        const auto it = paths.find(cue.mediaId);
        if (!dirOk || it == paths.end() || it->second.empty()) {
            file.found = false;
            return file;
        }
        std::string error;
        if (!ReadCueFile(it->second, file.bytes, error)) {
            file.found = true;
            file.error = error.empty() ? std::string("unreadable") : error;
            return file;
        }
        file.found = true;
        return file;
    });

    std::vector<CachedCue> cues(prepared.size());
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        CachedCue& dst = cues[i];
        dst.fileName = prepared[i].fileName;
        dst.mediaId = prepared[i].mediaId;
        dst.reason = prepared[i].reason;
        dst.sampleRate = prepared[i].sampleRate;
        dst.channelCount = prepared[i].channelCount;
        dst.kind = prepared[i].kind;
        dst.codec = prepared[i].codec;
        dst.hasSmpl = prepared[i].hasSmpl;
        if (!prepared[i].accepted) {
            continue;
        }
        const AllocatedBlock block = AllocateWrapped(prepared[i].bytes);
        if (!block.data || block.capacity < block.size || block.size != prepared[i].bytes.size()) {
            dst.accepted = false;
            dst.kind = ral::BankKind::Rejected;
            dst.codec = ral::BankCodec::Unknown;
            dst.reason = "out of memory";
            continue;
        }
        dst.accepted = true;
        dst.block = block.data;
        dst.size = block.size;
        dst.capacity = block.capacity;
        dst.reason.clear();
        totalBytes += block.size;
    }
    return cues;
}

void CommitPreloadedPack(
    const PreloadJob& job,
    std::vector<CachedCue>& cues,
    const std::string& folderNote,
    std::uint64_t totalBytes,
    bool dirExists,
    std::vector<ral::PackFileStamp>& stamps)
{
    if (PreloadStopRequested()) {
        return;
    }
    std::vector<CachedCue> toLog;
    bool logLarge = false;
    {
        CacheLock cache;
        if (PreloadStopRequested()) {
            return;
        }
        CachedPack* pack = nullptr;
        for (CachedPack& row : g_Cache) {
            if (row.name == job.name) {
                pack = &row;
                break;
            }
        }
        if (!pack || pack->phase != PackPhase::Loading) {
            return;
        }
        // Old slab buffers remain mapped in SlabTable until shutdown/exit so active voices never UAF.
        pack->cues.swap(cues);
        pack->stamps.swap(stamps);
        pack->dirExists = dirExists;
        pack->phase = PackPhase::Ready;
        pack->loggedWait = false;
        if (totalBytes > kLargePackBytes && !pack->loggedLarge) {
            pack->loggedLarge = true;
            logLarge = true;
        }
        toLog = pack->cues;
    }

    // Wake steady-state sync so newly preloaded/reloaded buffers publish on the next trigger.
    ::InterlockedIncrement(&g_ConfigGen);

    if (folderNote == "missing") {
        LogInfo("configs\\%s is not a folder. Every cue stays on the original bytes.", job.name.c_str());
    } else if (folderNote == "empty") {
        LogInfo("configs\\%s has no {prefix}_{id}.wav/.wem files. Every cue stays on the original bytes.", job.name.c_str());
    }
    LogInfo("Preloaded pack '%s'. The audio path does not read these files again.", job.name.c_str());
    if (logLarge) {
        LogInfo("WARN: pack '%s' prepared %llu bytes (>100 MB).",
            job.name.c_str(), static_cast<unsigned long long>(totalBytes));
    }
    for (const CachedCue& row : toLog) {
        if (folderNote == "missing" && !row.accepted) {
            continue;
        }
        LogPreparedCue(row);
    }
}

DWORD WINAPI PreloadThreadProc(LPVOID) {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        if (PreloadStopRequested()) {
            break;
        }
        PreloadJob job;
        if (!PopPreloadJob(job)) {
            if (PreloadStopRequested()) {
                break;
            }
            if (!g_PreloadWake) {
                break;
            }
            ::WaitForSingleObject(g_PreloadWake, INFINITE);
            continue;
        }
        if (PreloadStopRequested()) {
            break;
        }
        std::string folderNote;
        std::uint64_t totalBytes = 0;
        bool dirExists = false;
        std::vector<ral::PackFileStamp> stamps;
        std::vector<CachedCue> cues = BuildPack(job, folderNote, totalBytes, dirExists, stamps);
        if (PreloadStopRequested()) {
            break;
        }
        CommitPreloadedPack(job, cues, folderNote, totalBytes, dirExists, stamps);
    }
    return 0;
}

void EnsurePreloadThreadLocked() {
    g_ModDirSnapshot = g_State.modDir;
    if (!g_PreloadWake) {
        g_PreloadWake = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    if (!g_PreloadThread && g_PreloadWake) {
        g_PreloadThread = ::CreateThread(nullptr, 0, &PreloadThreadProc, nullptr, 0, nullptr);
        if (!g_PreloadThread) {
            LogInfo("ERROR: preload thread was not started. Packs will not be swapped.");
        }
    }
}

void QueueConfiguredPacksLocked(bool checkDirty) {
    std::vector<std::string> names;
    for (const std::string& pack : g_State.cfg.all.packs) {
        names.push_back(pack);
    }
    for (const auto& kv : g_State.cfg.byString) {
        for (const std::string& pack : kv.second.packs) {
            names.push_back(pack);
        }
    }
    for (const auto& kv : g_State.cfg.byId) {
        for (const std::string& pack : kv.second.packs) {
            names.push_back(pack);
        }
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());

    // Option C reload: stat existing ready folders outside g_CacheCs to detect edited/added/removed files.
    struct DirtyProbe {
        std::string name;
        bool dirExists = false;
        std::vector<ral::PackFileStamp> stamps;
    };
    std::vector<DirtyProbe> probes;
    if (checkDirty) {
        std::vector<std::string> readyNames;
        {
            CacheLock cache;
            for (const std::string& name : names) {
                for (const CachedPack& row : g_Cache) {
                    if (row.name == name && row.phase == PackPhase::Ready) {
                        readyNames.push_back(name);
                        break;
                    }
                }
            }
        }
        probes.reserve(readyNames.size());
        for (const std::string& name : readyNames) {
            DirtyProbe probe;
            probe.name = name;
            const std::wstring dir = g_State.modDir + L"\\configs\\" + WidenAscii(name);
            ScanPackDirectory(dir, nullptr, nullptr, &probe.stamps, &probe.dirExists, false);
            probes.push_back(probe);
        }
    }

    unsigned queuedNew = 0;
    std::vector<std::string> reloadedNames;
    {
        CacheLock cache;
        for (const std::string& name : names) {
            CachedPack* existing = nullptr;
            for (CachedPack& row : g_Cache) {
                if (row.name == name) {
                    existing = &row;
                    break;
                }
            }
            if (!existing) {
                CachedPack row;
                row.name = name;
                row.phase = PackPhase::Queued;
                g_Cache.push_back(row);
                ++queuedNew;
                continue;
            }
            if (!checkDirty || existing->phase != PackPhase::Ready) {
                continue;
            }
            for (const DirtyProbe& probe : probes) {
                if (probe.name != name) {
                    continue;
                }
                if (probe.dirExists != existing->dirExists
                    || !ral::PackStampsEqual(probe.stamps, existing->stamps))
                {
                    existing->phase = PackPhase::Queued;
                    existing->loggedWait = false;
                    reloadedNames.push_back(name);
                }
                break;
            }
        }
    }
    EnsurePreloadThreadLocked();
    for (const std::string& name : reloadedNames) {
        LogInfo("Pack '%s' files changed on disk; reloading into fresh slab memory in background.", name.c_str());
    }
    const unsigned totalQueued = queuedNew + static_cast<unsigned>(reloadedNames.size());
    if (totalQueued > 0 && g_PreloadWake) {
        ::SetEvent(g_PreloadWake);
        if (queuedNew > 0) {
            LogInfo("Preloading %u pack folder(s) on a background thread. This call is not waiting for the disk read.",
                queuedNew);
        }
    }
}

void StopPreloadThread() {
    ::InterlockedExchange(&g_PreloadStop, 1);
    if (g_PreloadWake) {
        ::SetEvent(g_PreloadWake);
    }
    if (g_PreloadThread) {
        ::WaitForSingleObject(g_PreloadThread, 30000);
        ::CloseHandle(g_PreloadThread);
        g_PreloadThread = nullptr;
    }
}

bool AppendReadyPackViews(const std::string& pack, std::vector<ral::PackCueView>& ordered, bool& logWait) {
    CacheLock cache;
    logWait = false;
    for (CachedPack& row : g_Cache) {
        if (row.name != pack) {
            continue;
        }
        if (row.phase != PackPhase::Ready) {
            if (!row.loggedWait) {
                row.loggedWait = true;
                logWait = true;
            }
            return false;
        }
        for (const CachedCue& cue : row.cues) {
            if (!cue.accepted || !cue.block || cue.size == 0 || cue.capacity < cue.size) {
                continue;
            }
            ral::PackCueView view;
            view.packName = pack;
            view.fileName = cue.fileName;
            view.mediaId = cue.mediaId;
            view.accepted = true;
            view.block = cue.block;
            view.size = cue.size;
            view.capacity = cue.capacity;
            ordered.push_back(view);
        }
        return true;
    }
    for (const std::string& name : g_LoggedUnknownPacks) {
        if (name == pack) {
            return false;
        }
    }
    g_LoggedUnknownPacks.push_back(pack);
    logWait = true;
    return false;
}

bool InstallPackStackLocked(
    const std::vector<std::string>& packs,
    int planeId,
    void* planeActor,
    LONG gen,
    const std::string& planeKey,
    const std::string& triggerName,
    bool forceReapply)
{
    void* index = ReadMediaIndex();
    IndexLock probe;
    if (!IndexUsable(index) || !probe.Acquire(index)) {
        probe.Release();
        if (!g_State.loggedIndexMiss) {
            LogInfo("Media index is not ready. Pack stack was not installed.");
            g_State.loggedIndexMiss = true;
        }
        return false;
    }
    probe.Release();
    g_State.loggedIndexMiss = false;

    std::vector<ral::PackCueView> ordered;
    for (const std::string& pack : packs) {
        bool logWait = false;
        if (!AppendReadyPackViews(pack, ordered, logWait)) {
            if (logWait) {
                LogInfo("Pack '%s' is still preloading. This trigger was not fully swapped.", pack.c_str());
            }
            // Keep previous install state; retry on next trigger.
            return false;
        }
    }

    const std::vector<ral::MergedCue> merged = ral::MergePackStack(ordered);
    const std::string stackLabel = ral::FormatPackStack(packs);
    if (forceReapply || !g_State.packInstalled || g_State.installedPlaneId != planeId
        || g_State.installedPlaneActor != planeActor
        || !ral::PackStacksEqual(g_State.installedPacks, packs))
    {
        LogInfo("Plane %d (%s) via %s: publishing merged stack [%s] (%u id(s)).",
            planeId,
            planeKey.empty() ? "-" : planeKey.c_str(),
            triggerName.empty() ? "-" : triggerName.c_str(),
            stackLabel.c_str(),
            static_cast<unsigned>(merged.size()));
    }

    // Restore any previously saved ids that are no longer in the merged stack.
    std::unordered_set<std::uint32_t> keep;
    for (const ral::MergedCue& cue : merged) {
        keep.insert(cue.mediaId);
    }
    std::vector<SlotEdit> edits;
    edits.reserve(merged.size() + g_State.slots.size());
    for (const auto& kv : g_State.slots) {
        if (keep.find(kv.first) == keep.end() && kv.second.saved) {
            QueueRestore(edits, kv.first);
        }
    }
    for (const ral::MergedCue& cue : merged) {
        SlotEdit edit;
        edit.mediaId = cue.mediaId;
        edit.publish = true;
        edit.bytes = static_cast<std::uint8_t*>(cue.block);
        edit.size = cue.size;
        edit.capacity = cue.capacity;
        edits.push_back(edit);
    }

    std::unordered_set<std::uint32_t> stillPending;
    if (!edits.empty() && !ApplySlotEdits(edits, stillPending)) {
        if (!g_State.loggedIndexMiss) {
            LogInfo("Media slots were not written. Pack stack stays unfinished.");
            g_State.loggedIndexMiss = true;
        }
        return false;
    }

    g_State.packInstalled = true;
    g_State.installedPlaneId = planeId;
    g_State.installedPlaneActor = planeActor;
    g_State.installedGeneration = gen;
    g_State.installedPacks = packs;
    g_State.pendingIds = stillPending;
    g_State.planeFinished = stillPending.empty();
    if (!stillPending.empty()) {
        LogInfo("Plane %d stack still has %u pending id(s). Will retry on the next sound post.",
            planeId, static_cast<unsigned>(stillPending.size()));
    }
    return g_State.planeFinished;
}

bool CanSafelyFreeSlabsLocked() {
    SlabTable* table = LoadSlabTableAcquire();
    if (!table || table->count == 0) {
        return true;
    }
    if (g_State.slots.empty()) {
        return true;
    }
    void* index = ReadMediaIndex();
    IndexLock guard;
    if (!IndexUsable(index) || !guard.Acquire(index)) {
        LogInfo("Published slab buffers were left allocated. The media locks were not taken.");
        return false;
    }
    std::vector<ral::SlotShutdownState> states;
    states.reserve(g_State.slots.size());
    for (const auto& kv : g_State.slots) {
        ral::SlotShutdownState st;
        st.saved = kv.second.saved;
        void* entry = FindMediaEntry(index, kv.first);
        if (entry) {
            auto* raw = static_cast<std::uint8_t*>(entry);
            st.entryFound = true;
            st.livePtr = *reinterpret_cast<void**>(raw);
            st.numSources = *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntryNumSources);
            st.refCount = *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntryRefCount);
        }
        states.push_back(st);
    }
    guard.Release();

    const bool safe = ral::CanFreeSlabsOnShutdown(
        table->ranges,
        table->count,
        states.empty() ? nullptr : states.data(),
        states.size(),
        true);
    if (!safe) {
        LogInfo("Published slab buffers were left allocated. A media slot or active playing voice still references them.");
    }
    return safe;
}

bool RestoreUnlistedLocked(int planeId, const std::string& planeKey, const std::string& triggerName) {
    std::vector<SlotEdit> edits;
    for (const auto& kv : g_State.slots) {
        QueueRestore(edits, kv.first);
    }
    std::unordered_set<std::uint32_t> unusedPending;
    if (!edits.empty() && !ApplySlotEdits(edits, unusedPending)) {
        if (!g_State.loggedIndexMiss) {
            LogInfo("Original media pointers were not restored. Plane %d stays on the installed stack.", planeId);
            g_State.loggedIndexMiss = true;
        }
        return false;
    }
    g_State.loggedIndexMiss = false;
    g_State.packInstalled = false;
    g_State.planeFinished = false;
    g_State.installedPlaneId = -1;
    g_State.installedPlaneActor = nullptr;
    g_State.installedGeneration = 0;
    g_State.installedPacks.clear();
    g_State.pendingIds.clear();
    LogInfo("Plane %d (%s) via %s is unlisted. Restored the original media pointer and size.",
        planeId,
        planeKey.empty() ? "-" : planeKey.c_str(),
        triggerName.empty() ? "-" : triggerName.c_str());
    return true;
}

bool RestoreSavedSlots() {
    std::vector<SlotEdit> edits;
    for (const auto& kv : g_State.slots) {
        QueueRestore(edits, kv.first);
    }
    if (edits.empty()) {
        return true;
    }
    std::unordered_set<std::uint32_t> unusedPending;
    return ApplySlotEdits(edits, unusedPending);
}

void SyncPlaneAudio(void* planeActor, void* actorClass, int planeId, const std::string& triggerName) {
    if (!planeActor || planeId < 0) {
        return;
    }
    std::string planeKey;
    bool haveCachedKey = false;
    {
        CsLock lock(g_State.cs);
        const LONG gen = LoadConfigGenAcquire();
        if (g_State.syncedPlaneActor == planeActor
            && g_State.syncedPlaneId == planeId
            && g_State.syncedGeneration == gen
            && g_State.planeFinished)
        {
            PublishFastSync(planeActor, actorClass, planeId, gen, true);
            return;
        }
        const auto it = g_State.planeStringCache.find(planeId);
        if (it != g_State.planeStringCache.end()) {
            planeKey = it->second;
            haveCachedKey = true;
        }
    }

    if (!haveCachedKey) {
        planeKey = ResolvePlaneString(planeId);
    }

    CsLock lock(g_State.cs);
    if (!haveCachedKey && !planeKey.empty()) {
        g_State.planeStringCache[planeId] = planeKey;
    }
    const LONG gen = LoadConfigGenAcquire();
    if (g_State.syncedPlaneActor == planeActor
        && g_State.syncedPlaneId == planeId
        && g_State.syncedGeneration == gen
        && g_State.planeFinished)
    {
        PublishFastSync(planeActor, actorClass, planeId, gen, true);
        return;
    }

    std::vector<std::string> packs;
    const bool found = ral::QueryPackStack(
        g_State.cfg,
        planeKey.empty() ? nullptr : planeKey.c_str(),
        planeId,
        packs);
    if (!found) {
        if (g_State.packInstalled) {
            if (!RestoreUnlistedLocked(planeId, planeKey, triggerName)) {
                ClearFastSync();
                return;
            }
        }
        g_State.planeFinished = true;
        g_State.syncedPlaneActor = planeActor;
        g_State.syncedPlaneId = planeId;
        g_State.syncedGeneration = gen;
        PublishFastSync(planeActor, actorClass, planeId, gen, true);
        return;
    }

    const bool samePlane = g_State.packInstalled && g_State.installedPlaneId == planeId;
    const bool sameActor = samePlane && g_State.installedPlaneActor == planeActor;
    const bool sameStack = samePlane && ral::PackStacksEqual(g_State.installedPacks, packs);
    const bool sameGen = samePlane && g_State.installedGeneration == gen;
    const bool needApply = !sameActor || !sameStack || !sameGen || !g_State.planeFinished;
    if (needApply) {
        const bool finished = InstallPackStackLocked(
            packs, planeId, planeActor, gen, planeKey, triggerName, !sameStack || !sameActor);
        if (!finished) {
            ClearFastSync();
            return;
        }
    }
    g_State.syncedPlaneActor = planeActor;
    g_State.syncedPlaneId = planeId;
    g_State.syncedGeneration = gen;
    PublishFastSync(planeActor, actorClass, planeId, gen, true);
}

void __fastcall Hook_HudWidgetInit(void* widget) {
    auto* original = g_State.detHudWidgetInit.Original<HudWidgetInitFn>();
    original(widget);
    if (!widget || !hook::IsCommittedReadable(widget, static_cast<std::size_t>(OffWidgetPlayerPlane()) + sizeof(void*))) {
        return;
    }
    void* plane = *reinterpret_cast<void**>(
        static_cast<std::uint8_t*>(widget) + OffWidgetPlayerPlane());
    void* objClass = nullptr;
    if (!plane || !IsChildOfPlayerPlane(plane, &objClass)) {
        return;
    }
    int planeId = -1;
    if (ReadPlaneId(plane, &planeId) && planeId >= 0) {
        SyncPlaneAudio(plane, objClass, planeId, "HUD_Init");
    }
}

int __fastcall Hook_AlertPost(
    void* context,
    void* component,
    unsigned char flag,
    void* sharedName,
    unsigned char bus)
{
    auto* original = g_State.detAlertPost.Original<AlertPostFn>();
    if (!component) {
        return original(context, component, flag, sharedName, bus);
    }

    // Zero-syscall steady-state fast path when this exact local APlayerPlane* is already synced.
    if (g_FastFinished != 0) {
        _ReadBarrier();
        if (component == g_FastActor && g_FastSyncedGen == g_ConfigGen) {
            void* objClass = *reinterpret_cast<void**>(
                static_cast<unsigned char*>(component) + rwrgame::kObjectClass);
            if (objClass == g_FastActorClass) {
                const int livePlaneId = *reinterpret_cast<const int*>(
                    static_cast<const unsigned char*>(component) + rwrgame::kPlaneId);
                if (livePlaneId == static_cast<int>(g_FastPlaneId)) {
                    return original(context, component, flag, sharedName, bus);
                }
            }
        }
    }

    void* objClass = nullptr;
    if (IsChildOfPlayerPlane(component, &objClass)) {
        wchar_t eventName[128] = {};
        const int nameChars = CopyEventChars(sharedName, eventName, 128);
        const bool knownAlert = nameChars > 0 && ral::IsAlertEventName(eventName, nameChars);
        if (knownAlert || IsLocalPlayerPlane(component)) {
            int planeId = -1;
            if (ReadPlaneId(component, &planeId) && planeId >= 0) {
                const std::string event = (nameChars > 0) ? NarrowAscii(eventName, nameChars) : std::string();
                SyncPlaneAudio(component, objClass, planeId, event.empty() ? std::string("SoundPost") : event);
            }
        }
    }
    return original(context, component, flag, sharedName, bus);
}

using GameFreeFn = int(__fastcall*)(int heapId, void* block);

int __fastcall Hook_GameFree(int heapId, void* block) {
    if (block == nullptr) {
        return 1;
    }
    // Lock-free acquire read of immutable SlabTable; zero LOCK prefix and zero media lock.
    SlabTable* table = LoadSlabTableAcquire();
    if (table && ral::PlanGameFreeSlab(block, table->ranges, table->count) == ral::GameFreeAction::Skip) {
        return 1;
    }
#ifdef AC7_ENABLE_PORTABLE
    return g_State.detGameFree.Original<GameFreeFn>()(heapId, block);
#else
    return reinterpret_cast<GameFreeFn>(g_Free.trampoline)(heapId, block);
#endif
}

#ifndef AC7_ENABLE_PORTABLE
constexpr std::size_t kFreePrefix = 12;
constexpr std::size_t kFreeContinueJump = 14;
constexpr std::size_t kFreeEpilogueJump = 28;
static_assert(kFreePrefix + 2 == kFreeContinueJump, "free je");
static_assert(kFreeEpilogueJump - kFreeContinueJump <= 127, "free je disp");
static_assert(kFreeEpilogueJump + hook::kAbsJumpSize <= hook::kSlotSize, "free trampoline");

void DiscardGameFreePrepared() {
    if (g_Free.installed) {
        return;
    }
    g_Free.prepared = false;
    g_Free.target = nullptr;
    g_Free.trampoline = nullptr;
}

bool PrepareGameFree() {
    if (g_Free.installed || g_Free.prepared || g_State.gameBase == nullptr) {
        return g_Free.installed;
    }
    auto* target = g_State.gameBase + rwrgame::kGameFree;
    const std::size_t need = static_cast<std::size_t>(rwrgame::kGameFreeNullEpilogue) + sizeof(rwrgame::kGameFreeNullBytes);
    if (!hook::IsCommittedReadable(target, need)) {
        return false;
    }
    if (std::memcmp(target, rwrgame::kGameFreePrologue, sizeof(rwrgame::kGameFreePrologue)) != 0) {
        return false;
    }
    if (std::memcmp(target + rwrgame::kGameFreeNullEpilogue, rwrgame::kGameFreeNullBytes, sizeof(rwrgame::kGameFreeNullBytes)) != 0) {
        return false;
    }
    std::uint8_t* slot = g_State.pool.AllocSlot();
    if (slot == nullptr) {
        return false;
    }
    std::memcpy(slot, rwrgame::kGameFreePrologue, kFreePrefix);
    slot[kFreePrefix] = 0x74;
    slot[kFreePrefix + 1] = static_cast<std::uint8_t>(kFreeEpilogueJump - kFreeContinueJump);
    hook::WriteAbsJump(slot + kFreeContinueJump, target + hook::kAbsJumpSize);
    hook::WriteAbsJump(slot + kFreeEpilogueJump, target + rwrgame::kGameFreeNullEpilogue);
    std::memcpy(g_Free.original, target, hook::kAbsJumpSize);
    g_Free.target = target;
    g_Free.trampoline = slot;
    g_Free.prepared = true;
    return true;
}

bool CommitGameFree() {
    if (!g_Free.prepared || g_Free.installed || g_Free.target == nullptr) {
        return false;
    }
    g_Free.prepared = false;
    DWORD oldProt = 0;
    if (!::VirtualProtect(g_Free.target, hook::kAbsJumpSize, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    hook::WriteAbsJump(g_Free.target, reinterpret_cast<void*>(&Hook_GameFree));
    DWORD dummy = 0;
    ::VirtualProtect(g_Free.target, hook::kAbsJumpSize, oldProt, &dummy);
    ::FlushInstructionCache(::GetCurrentProcess(), g_Free.target, hook::kAbsJumpSize);
    g_Free.installed = true;
    return true;
}

void UninstallGameFree() {
    if (!g_Free.installed || g_Free.target == nullptr) {
        DiscardGameFreePrepared();
        return;
    }
    DWORD oldProt = 0;
    if (::VirtualProtect(g_Free.target, hook::kAbsJumpSize, PAGE_EXECUTE_READWRITE, &oldProt)) {
        std::memcpy(g_Free.target, g_Free.original, hook::kAbsJumpSize);
        DWORD dummy = 0;
        ::VirtualProtect(g_Free.target, hook::kAbsJumpSize, oldProt, &dummy);
        ::FlushInstructionCache(::GetCurrentProcess(), g_Free.target, hook::kAbsJumpSize);
    }
    g_Free.installed = false;
    g_Free.prepared = false;
    g_Free.target = nullptr;
    g_Free.trampoline = nullptr;
}
#endif

bool IsGameFreeInstalled() {
#ifdef AC7_ENABLE_PORTABLE
    return g_State.detGameFree.IsInstalled();
#else
    return g_Free.installed;
#endif
}

int CountInstalledHooks() {
    int count = 0;
    if (g_State.detAlertPost.IsInstalled()) {
        ++count;
    }
    if (g_State.detHudWidgetInit.IsInstalled()) {
        ++count;
    }
    if (IsGameFreeInstalled()) {
        ++count;
    }
    return count;
}

#ifndef AC7_ENABLE_PORTABLE
bool VerifyTargetPeHeader(const std::uint8_t* base) {
    if (!base || !hook::IsCommittedReadable(base, sizeof(IMAGE_DOS_HEADER))) {
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE
        || dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER))
        || dos->e_lfanew > 0x1000)
    {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (!hook::IsCommittedReadable(nt, sizeof(IMAGE_NT_HEADERS64))) {
        return false;
    }
    if (nt->Signature != IMAGE_NT_SIGNATURE
        || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64
        || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        return false;
    }
    return nt->FileHeader.TimeDateStamp == rwrgame::kExpectedTimeDateStamp
        && nt->OptionalHeader.SizeOfImage == rwrgame::kExpectedSizeOfImage;
}
#endif

void DestroyPoolIfFreeHookIsGone() {
    g_State.hooksCount = CountInstalledHooks();
    if (g_State.hooksCount > 0) {
        return;
    }
    g_State.pool.Destroy();
}

bool InstallAlertDetour() {
    HMODULE exe = ::GetModuleHandleW(nullptr);
    if (!exe) {
        LogInfo("ERROR: GetModuleHandleW(nullptr) returned null. Detours were not installed.");
        return false;
    }
    auto* base = reinterpret_cast<std::uint8_t*>(exe);
#ifdef AC7_ENABLE_PORTABLE
    ac7p::PeImageInfo pe;
    if (!ac7p::ParsePeImage(base, 0u, pe)) {
        LogInfo("ERROR: Invalid 64-bit PE host image. Detours were not installed.");
        return false;
    }
    const rwrgame::ResolvedSymbols resolved = rwrgame::ResolveSymbolsHybrid(base, 0u, false);
    if (!resolved.valid) {
        LogInfo("ERROR: Portable resolver refused host build (TDS=0x%08X Size=0x%08X, reason=%s). Detours were not installed.",
            pe.timeDateStamp, pe.sizeOfImage, resolved.failReason ? resolved.failReason : "unknown");
        return false;
    }
    g_State.syms = resolved;
    g_State.gameBase = base;
    if (resolved.isFastPath) {
        LogInfo("Verified Nov 2022 fast path (TDS=0x%08X Size=0x%08X).", pe.timeDateStamp, pe.sizeOfImage);
    } else {
        LogInfo("Portable resolver matched Ace7Game.exe (TDS=0x%08X Size=0x%08X): Alert=0x%08X HudInit=0x%08X Free=0x%08X MediaIdx=0x%08X.",
            pe.timeDateStamp, pe.sizeOfImage,
            resolved.alertPost, resolved.hudWidgetInit, resolved.gameFree, resolved.mediaIndex);
    }
    if (!g_State.pool.InitNear(base, 6)) {
        LogInfo("ERROR: NearTrampolinePool InitNear failed. Detours were not installed.");
        return false;
    }
    const bool alertPrepared = resolved.isFastPath
        ? g_State.detAlertPost.PrepareVerified(
            g_State.pool, base + resolved.alertPost, reinterpret_cast<void*>(&Hook_AlertPost),
            rwrgame::kAlertPostPrologue, sizeof(rwrgame::kAlertPostPrologue))
        : g_State.detAlertPost.PrepareDynamic(
            g_State.pool, base + resolved.alertPost, reinterpret_cast<void*>(&Hook_AlertPost));
    if (!alertPrepared) {
        LogInfo("ERROR: Failed preparing sound post hook 0x%08X. Detours were not installed.", resolved.alertPost);
        g_State.detAlertPost.DiscardPrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    const bool hudPrepared = resolved.isFastPath
        ? g_State.detHudWidgetInit.PrepareVerified(
            g_State.pool, base + resolved.hudWidgetInit, reinterpret_cast<void*>(&Hook_HudWidgetInit),
            rwrgame::kHudWidgetInitPrologue, sizeof(rwrgame::kHudWidgetInitPrologue))
        : g_State.detHudWidgetInit.PrepareDynamic(
            g_State.pool, base + resolved.hudWidgetInit, reinterpret_cast<void*>(&Hook_HudWidgetInit));
    if (!hudPrepared) {
        LogInfo("WARN: Failed preparing HUD init hook 0x%08X; falling back to sound-post hook.", resolved.hudWidgetInit);
        g_State.detHudWidgetInit.DiscardPrepared();
    }
    const bool freeWasInstalled = g_State.detGameFree.IsInstalled();
    const bool freePrepared = !freeWasInstalled && (resolved.isFastPath
        ? g_State.detGameFree.PrepareVerified(
            g_State.pool, base + resolved.gameFree, reinterpret_cast<void*>(&Hook_GameFree),
            rwrgame::kGameFreePrologue, sizeof(rwrgame::kGameFreePrologue))
        : g_State.detGameFree.PrepareDynamic(
            g_State.pool, base + resolved.gameFree, reinterpret_cast<void*>(&Hook_GameFree)));
    if (!freeWasInstalled && !freePrepared) {
        LogInfo("ERROR: Failed preparing game free hook 0x%08X. A published buffer can still be freed on quit.",
            resolved.gameFree);
        g_State.detGameFree.DiscardPrepared();
    }
    if (!g_State.pool.LockReadExec()) {
        LogInfo("ERROR: VirtualProtect(PAGE_EXECUTE_READ) failed on trampoline pool. Detours were not installed.");
        g_State.detAlertPost.DiscardPrepared();
        g_State.detHudWidgetInit.DiscardPrepared();
        g_State.detGameFree.DiscardPrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    if (!g_State.detAlertPost.Commit()) {
        LogInfo("ERROR: Failed patching sound post 0x%08X.", resolved.alertPost);
        g_State.detAlertPost.DiscardPrepared();
        g_State.detHudWidgetInit.DiscardPrepared();
        g_State.detGameFree.DiscardPrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    LogInfo("Detoured sound post 0x%08X (mode=%s).", resolved.alertPost, resolved.isFastPath ? "fast" : "portable");
    if (hudPrepared) {
        if (!g_State.detHudWidgetInit.Commit()) {
            LogInfo("WARN: Failed patching HUD init 0x%08X.", resolved.hudWidgetInit);
            g_State.detHudWidgetInit.DiscardPrepared();
        } else {
            LogInfo("Detoured HUD init 0x%08X (publishes player plane stack on sortie start before cues fire).",
                resolved.hudWidgetInit);
        }
    }
    LogInfo("A listed plane publishes configs\\<pack>\\{prefix}_{id}.wav/.wem into the slots getter 0x%08X reads.",
        resolved.mediaGetter);
    if (!freeWasInstalled && freePrepared && !g_State.detGameFree.Commit()) {
        LogInfo("ERROR: Failed patching game free 0x%08X.", resolved.gameFree);
    }
    if (g_State.detGameFree.IsInstalled() && !freeWasInstalled) {
        LogInfo("Detoured game free 0x%08X (stolen=%u B). A published buffer is not passed to it.",
            resolved.gameFree, static_cast<unsigned>(g_State.detGameFree.StolenLen()));
    }
    g_State.hooksCount = CountInstalledHooks();
    return true;
#else
    if (!VerifyTargetPeHeader(base)) {
        LogInfo("ERROR: Target executable does not match supported Ace7Game.exe build (TimeDateStamp=0x%08X, SizeOfImage=0x%08X). Detours were not installed.",
            rwrgame::kExpectedTimeDateStamp, rwrgame::kExpectedSizeOfImage);
        return false;
    }
    g_State.gameBase = base;
    if (!g_State.pool.Init(6)) {
        LogInfo("ERROR: VirtualAlloc failed for trampoline pool. Detours were not installed.");
        return false;
    }
    if (!g_State.pool.BeginWrite()) {
        LogInfo("ERROR: VirtualProtect(PAGE_READWRITE) failed on trampoline pool. Detours were not installed.");
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    if (!g_State.detAlertPost.Prepare(
            g_State.pool,
            base + rwrgame::kAlertPost,
            reinterpret_cast<void*>(&Hook_AlertPost),
            rwrgame::kAlertPostPrologue,
            sizeof(rwrgame::kAlertPostPrologue)))
    {
        LogInfo("ERROR: Prologue mismatch at sound post 0x%08X. Detours were not installed.",
            rwrgame::kAlertPost);
        g_State.detAlertPost.DiscardPrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    const bool hudPrepared = g_State.detHudWidgetInit.Prepare(
        g_State.pool,
        base + rwrgame::kHudWidgetInit,
        reinterpret_cast<void*>(&Hook_HudWidgetInit),
        rwrgame::kHudWidgetInitPrologue,
        sizeof(rwrgame::kHudWidgetInitPrologue));
    if (!hudPrepared) {
        LogInfo("WARN: Prologue mismatch at HUD init 0x%08X. Sortie-start publish skipped; falling back to sound-post hook.",
            rwrgame::kHudWidgetInit);
        g_State.detHudWidgetInit.DiscardPrepared();
    }
    const bool freeWasInstalled = g_Free.installed;
    if (!freeWasInstalled && !PrepareGameFree()) {
        LogInfo("ERROR: Prologue mismatch at game free 0x%08X. A published buffer can still be freed on quit.",
            rwrgame::kGameFree);
    }
    if (!g_State.pool.LockReadExec()) {
        LogInfo("ERROR: VirtualProtect(PAGE_EXECUTE_READ) failed on trampoline pool. Detours were not installed.");
        g_State.detAlertPost.DiscardPrepared();
        g_State.detHudWidgetInit.DiscardPrepared();
        DiscardGameFreePrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    if (!g_State.detAlertPost.Commit()) {
        LogInfo("ERROR: Failed patching sound post 0x%08X.", rwrgame::kAlertPost);
        g_State.detAlertPost.DiscardPrepared();
        g_State.detHudWidgetInit.DiscardPrepared();
        DiscardGameFreePrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    LogInfo("Detoured sound post 0x%08X (HUD alerts, MachineV voices, and local player-plane cues).", rwrgame::kAlertPost);
    if (hudPrepared) {
        if (!g_State.detHudWidgetInit.Commit()) {
            LogInfo("WARN: Failed patching HUD init 0x%08X.", rwrgame::kHudWidgetInit);
            g_State.detHudWidgetInit.DiscardPrepared();
        } else {
            LogInfo("Detoured HUD init 0x%08X (publishes player plane stack on sortie start before cues fire).",
                rwrgame::kHudWidgetInit);
        }
    }
    LogInfo("A listed plane publishes configs\\<pack>\\{prefix}_{id}.wav/.wem into the slots getter 0x%08X reads. Bank open 0x%08X is not called.",
        rwrgame::kMediaGetter, rwrgame::kBankOpen);
    if (!freeWasInstalled && g_Free.prepared && !CommitGameFree()) {
        LogInfo("ERROR: Failed patching game free 0x%08X.", rwrgame::kGameFree);
    }
    if (g_Free.installed && !freeWasInstalled) {
        LogInfo("Detoured game free 0x%08X. A published buffer is not passed to it.", rwrgame::kGameFree);
    }
    g_State.hooksCount = CountInstalledHooks();
    return true;
#endif
}

void RemoveAlertDetour(bool keepGameFree) {
    if (g_State.detAlertPost.IsInstalled()) {
        g_State.detAlertPost.Uninstall();
    } else {
        g_State.detAlertPost.DiscardPrepared();
    }
    if (g_State.detHudWidgetInit.IsInstalled()) {
        g_State.detHudWidgetInit.Uninstall();
    } else {
        g_State.detHudWidgetInit.DiscardPrepared();
    }
    if (keepGameFree && IsGameFreeInstalled()) {
        g_State.hooksCount = CountInstalledHooks();
        return;
    }
#ifdef AC7_ENABLE_PORTABLE
    if (g_State.detGameFree.IsInstalled()) {
        g_State.detGameFree.Uninstall();
    } else {
        g_State.detGameFree.DiscardPrepared();
    }
#else
    UninstallGameFree();
#endif
    g_State.pool.Destroy();
    g_State.hooksCount = CountInstalledHooks();
}

void UnhookAlertLeavingPool() {
    if (g_State.detAlertPost.IsInstalled()) {
        g_State.detAlertPost.Uninstall();
    } else {
        g_State.detAlertPost.DiscardPrepared();
    }
    if (g_State.detHudWidgetInit.IsInstalled()) {
        g_State.detHudWidgetInit.Uninstall();
    } else {
        g_State.detHudWidgetInit.DiscardPrepared();
    }
#ifdef AC7_ENABLE_PORTABLE
    if (g_State.detGameFree.IsInstalled()) {
        g_State.detGameFree.Uninstall();
    } else {
        g_State.detGameFree.DiscardPrepared();
    }
#else
    UninstallGameFree();
#endif
    g_State.hooksCount = CountInstalledHooks();
}

} // namespace

extern "C" {

int __stdcall RuntimeAudioLoader_Init() {
    CsLock lock(g_State.cs);
    if (g_State.initialized) {
        return g_State.active ? 1 : 0;
    }
    g_State.initialized = true;

    InitPaths(g_State.selfModule);
    OpenLog();
#ifdef AC7_ENABLE_PORTABLE
    LogInfo("=== RuntimeAudioLoader v%s (Portable) by %s initializing ===", kVersion, kAuthor);
#else
    LogInfo("=== RuntimeAudioLoader v%s by %s initializing ===", kVersion, kAuthor);
#endif
    LogInfo("A pack is a folder of {prefix}_{id}.wav/.wem under configs\\<Pack>\\. This DLL does not open a pack .bnk.");

    LoadConfigFromDiskLocked();
    LogMapLocked("Config", g_State.cfg.verboseLogging);
    InstallAlertDetour();
    ::InterlockedExchange(&g_PreloadStop, 0);
    QueueConfiguredPacksLocked(false);

    g_State.active = true;
    if (g_State.detAlertPost.IsInstalled() && g_State.detHudWidgetInit.IsInstalled() && IsGameFreeInstalled()) {
        LogInfo("=== RuntimeAudioLoader v%s active (sound post 0x%08X, HUD init 0x%08X, game free 0x%08X) ===",
            kVersion, RvaAlertPost(), RvaHudWidgetInit(), RvaGameFree());
    } else if (g_State.detAlertPost.IsInstalled() && IsGameFreeInstalled()) {
        LogInfo("=== RuntimeAudioLoader v%s active (sound post 0x%08X, game free 0x%08X) ===",
            kVersion, RvaAlertPost(), RvaGameFree());
    } else if (g_State.detAlertPost.IsInstalled()) {
        LogInfo("=== RuntimeAudioLoader v%s active (sound post 0x%08X) ===", kVersion, RvaAlertPost());
    } else {
        LogInfo("=== RuntimeAudioLoader v%s active (pack map only; hooks were not installed) ===", kVersion);
    }
    return 1;
}

void __stdcall RuntimeAudioLoader_Shutdown() {
    if (!g_State.csReady) {
        return;
    }
    StopPreloadThread();
    CsLock lock(g_State.cs);
    ClearFastSync();
    ::InterlockedExchange(&g_PlaneClassReady, 0);
    g_CachedPlaneClass = nullptr;
    g_CachedParentChain = nullptr;
    g_CachedParentNum = -1;
    if (g_State.initialized) {
        LogInfo("Shutting down RuntimeAudioLoader (%d hook(s)).", g_State.hooksCount);
        const bool restored = RestoreSavedSlots();
        const bool canFreeSlabs = restored && CanSafelyFreeSlabsLocked();
        if (!restored || !canFreeSlabs) {
            if (!restored) {
                LogInfo("Original media pointers were not restored. Published slab buffers were left allocated.");
            }
            RemoveAlertDetour(true);
        } else {
            RemoveAlertDetour(false);
            FreeAllSlabsAfterUnhook();
        }
    }
    {
        CacheLock cache;
        for (CachedPack& pack : g_Cache) {
            for (CachedCue& cue : pack.cues) {
                cue.block = nullptr;
            }
        }
        g_Cache.clear();
        g_LoggedUnknownPacks.clear();
    }
    g_State.packInstalled = false;
    g_State.planeFinished = false;
    g_State.installedPlaneId = -1;
    g_State.installedPlaneActor = nullptr;
    g_State.installedGeneration = 0;
    g_State.installedPacks.clear();
    g_State.pendingIds.clear();
    g_State.syncedPlaneActor = nullptr;
    g_State.syncedPlaneId = -1;
    g_State.syncedGeneration = 0;
    ::InterlockedExchange(&g_ConfigGen, 1);
    g_State.loggedIndexMiss = false;
    g_State.slots.clear();
    g_State.planeStringCache.clear();
    g_State.cfg = ral::Config();
    g_State.active = false;
    g_State.initialized = false;
    CloseLog();
}

int __stdcall RuntimeAudioLoader_Reload() {
    if (!g_State.csReady) {
        return 0;
    }
    CsLock lock(g_State.cs);
    if (!g_State.initialized) {
        return 0;
    }
    LogInfo("Reloading RuntimeAudioLoader.ini, configs\\*.ini, and checking pack folders for changed files.");
    LoadConfigFromDiskLocked();
    g_State.planeStringCache.clear();
    ClearFastSync();
    ::InterlockedIncrement(&g_ConfigGen);
    LogMapLocked("Config", g_State.cfg.verboseLogging);
    QueueConfiguredPacksLocked(true);
    return g_State.active ? 1 : 0;
}

int __stdcall RuntimeAudioLoader_GetStatus() {
    if (!g_State.csReady) {
        return 0;
    }
    CsLock lock(g_State.cs);
    LogInfo("Status: active=%d hooks=%d soundPost=0x%08X hudInit=0x%08X.",
        g_State.active ? 1 : 0, g_State.hooksCount, RvaAlertPost(), RvaHudWidgetInit());
    if (g_State.packInstalled) {
        LogInfo("Installed PlaneID %d stack [%s] finished=%d pending=%u.",
            g_State.installedPlaneId,
            ral::FormatPackStack(g_State.installedPacks).c_str(),
            g_State.planeFinished ? 1 : 0,
            static_cast<unsigned>(g_State.pendingIds.size()));
    } else {
        LogInfo("No pack stack is installed. Media slots are on the original pointers.");
    }
    LogMapLocked("Status", true);
    return g_State.active ? 1 : 0;
}

int __stdcall RuntimeAudioLoader_QueryPack(const char* planeStringId, int planeId, char* outPack, int outCap) {
    if (!g_State.csReady) {
        return 0;
    }
    CsLock lock(g_State.cs);
    std::string pack;
    const bool found = ral::QueryPack(g_State.cfg, planeStringId, planeId, pack);
    return ral::WritePackResult(found, pack, outPack, outCap);
}

int __stdcall RuntimeAudioLoader_QueryPackStack(const char* planeStringId, int planeId, char* outPacks, int outCap) {
    if (!g_State.csReady) {
        return 0;
    }
    CsLock lock(g_State.cs);
    std::vector<std::string> packs;
    const bool found = ral::QueryPackStack(g_State.cfg, planeStringId, planeId, packs);
    if (!found) {
        return ral::WritePackResult(false, "", outPacks, outCap);
    }
    std::string joined;
    for (std::size_t i = 0; i < packs.size(); ++i) {
        if (i > 0) {
            joined += ",";
        }
        joined += packs[i];
    }
    return ral::WritePackResult(true, joined, outPacks, outCap);
}

int __cdecl luaopen_RuntimeAudioLoader(void* /*luaState*/) {
    RuntimeAudioLoader_Init();
    return 0;
}

int __cdecl lua_RuntimeAudioLoader_Reload(void* /*luaState*/) {
    RuntimeAudioLoader_Reload();
    return 0;
}

int __cdecl lua_RuntimeAudioLoader_Status(void* /*luaState*/) {
    RuntimeAudioLoader_GetStatus();
    return 0;
}

} // extern "C"

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        ::DisableThreadLibraryCalls(hinstDLL);
        g_State.selfModule = hinstDLL;
        ::InitializeCriticalSection(&g_State.cs);
        g_State.csReady = true;
        ::InitializeCriticalSection(&g_CacheCs);
        g_CacheCsReady = true;
        ::InitializeCriticalSection(&g_LogCs);
        g_LogCsReady = true;
        ::InitializeCriticalSection(&g_SlabCs);
        g_SlabCsReady = true;
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        // Do not write a slot. Do not VirtualFree a published buffer.
        if (lpvReserved == nullptr) {
            StopPreloadThread();
            UnhookAlertLeavingPool();
            CloseLog();
        }
    }
    return TRUE;
}
