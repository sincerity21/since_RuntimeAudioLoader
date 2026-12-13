// RuntimeAudioLoader v1.0.0 by sincerity2103 — Win64 pack map and alert-post detour.
//
// A pack is a folder of loose .wav files under configs\<Pack>\ named {prefix}_{id}.wav.
// Init starts a background thread that reads and wraps every configured pack. The alert
 // post publishes a pointer and size that thread already built for every id in the merged
 // pack stack. LoadBank does not replace a live media id, so this DLL does not call bank
 // open 0x020e4700. Quit passes that published pointer to the game heap free at 0x022d9e80.
 // The detour on that free returns without releasing a pointer this DLL allocated.
 //
 // Plane mappings are configs\*.ini ([All]/[*] plus per-plane). Pack lines append across
 // drop-ins; FileNameLess order (~ after z) matches ACE7 ~mods. Later pack wins a shared
 // media id. The detour is the alert post only. Static CRT (/MT), imports ONLY KERNEL32.dll,
 // ABI-neutral luaopen_RuntimeAudioLoader.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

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
#include "wav_bank.h"

namespace {

constexpr const char* kVersion = "1.0.0";
constexpr const char* kAuthor  = "sincerity2103";
constexpr std::uint64_t kMaxWavBytes = 64ull * 1024ull * 1024ull;
constexpr std::uint64_t kLargePackBytes = 100ull * 1024ull * 1024ull;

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
    hook::TrampolinePool pool;
    hook::Detour     detAlertPost;
    int              hooksCount = 0;

    bool             packInstalled = false;
    bool             planeFinished = false;
    int              installedPlaneId = -1;
    std::vector<std::string> installedPacks;
    std::unordered_set<std::uint32_t> pendingIds;
    bool             loggedIndexMiss = false;
    std::unordered_map<std::uint32_t, MediaSlot> slots;
};

State g_State;

struct PublishedSet {
    std::size_t capacity = 0;
    std::size_t count = 0;
    void** slots = nullptr;
};

PublishedSet* g_Published = nullptr;
CRITICAL_SECTION g_PubCs;
bool g_PubCsReady = false;

struct GameFreeDetour {
    std::uint8_t* target = nullptr;
    std::uint8_t* trampoline = nullptr;
    std::uint8_t original[hook::kAbsJumpSize] = {};
    bool prepared = false;
    bool installed = false;
};

GameFreeDetour g_Free;

void LogInfo(const char* fmt, ...);

PublishedSet* LoadPublishedSet() {
    return static_cast<PublishedSet*>(
        ::InterlockedCompareExchangePointer(
            reinterpret_cast<PVOID*>(&g_Published), nullptr, nullptr));
}

PublishedSet* MakePublishedSet(std::size_t expectedBlocks) {
    std::size_t capacity = 0;
    void** slots = ral::AllocatePublishedSet(expectedBlocks, &capacity);
    if (!slots || capacity == 0) {
        return nullptr;
    }
    auto* set = new (std::nothrow) PublishedSet();
    if (!set) {
        ral::FreePublishedSet(slots);
        return nullptr;
    }
    set->capacity = capacity;
    set->count = 0;
    set->slots = slots;
    return set;
}

bool TrackPublished(void* block) {
    if (block == nullptr) {
        return false;
    }
    if (!g_PubCsReady) {
        return false;
    }
    ::EnterCriticalSection(&g_PubCs);
    PublishedSet* cur = LoadPublishedSet();
    if (!cur) {
        cur = MakePublishedSet(64);
        if (!cur) {
            ::LeaveCriticalSection(&g_PubCs);
            return false;
        }
        ::InterlockedExchangePointer(reinterpret_cast<PVOID*>(&g_Published), cur);
    }
    if (ral::IsPublishedBlock(block, cur->slots, cur->capacity)) {
        ::LeaveCriticalSection(&g_PubCs);
        return true;
    }
    if (cur->count * 2 >= cur->capacity) {
        PublishedSet* grown = MakePublishedSet(cur->capacity);
        if (!grown) {
            ::LeaveCriticalSection(&g_PubCs);
            LogInfo("WARN: published-block set could not grow. A later quit can free a buffer this DLL allocated.");
            return false;
        }
        for (std::size_t i = 0; i < cur->capacity; ++i) {
            if (cur->slots[i]) {
                ral::PublishedSetInsert(grown->slots, grown->capacity, cur->slots[i]);
                ++grown->count;
            }
        }
        // Leak the old table until process exit; publish the new one with a release store.
        ::InterlockedExchangePointer(reinterpret_cast<PVOID*>(&g_Published), grown);
        cur = grown;
    }
    if (!ral::PublishedSetInsert(cur->slots, cur->capacity, block)) {
        ::LeaveCriticalSection(&g_PubCs);
        LogInfo("WARN: published-block set insert failed.");
        return false;
    }
    ++cur->count;
    ::LeaveCriticalSection(&g_PubCs);
    return true;
}

void UntrackPublished(void* block) {
    if (block == nullptr || !g_PubCsReady) {
        return;
    }
    ::EnterCriticalSection(&g_PubCs);
    PublishedSet* cur = LoadPublishedSet();
    if (cur && ral::IsPublishedBlock(block, cur->slots, cur->capacity)) {
        ral::PublishedSetRemove(cur->slots, cur->capacity, block);
        if (cur->count > 0) {
            --cur->count;
        }
    }
    ::LeaveCriticalSection(&g_PubCs);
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
};

struct CachedPack {
    std::string name;
    PackPhase phase = PackPhase::Queued;
    bool loggedWait = false;
    bool loggedLarge = false;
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
        LogInfo("RuntimeAudioLoader.ini not found; VerboseLogging stays at the default.");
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
    LogInfo("%s: %u pack assignment(s), %u warning(s), VerboseLogging=%d, hooks=%d.",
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
static_assert(sizeof(rwrgame::kGameFreePrologue) == hook::kAbsJumpSize, "game free prologue");
static_assert(sizeof(rwrgame::kGameFreeNullBytes) == 11, "game free epilogue");

using AlertPostFn = int(__fastcall*)(void* context, void* component, unsigned char flag, void* sharedName, unsigned char bus);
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

bool IsChildOfPlayerPlane(void* object) {
    std::uint8_t* base = g_State.gameBase;
    if (!base || !object) {
        return false;
    }
    if (!hook::IsCommittedReadable(object, rwrgame::kObjectClass + sizeof(void*))) {
        return false;
    }
    auto* staticClass = reinterpret_cast<StaticClassFn>(base + rwrgame::kPlayerPlaneStaticClass);
    void* planeClass = staticClass();
    if (!planeClass || !hook::IsCommittedReadable(planeClass, rwrgame::kStructChainNum + sizeof(std::int32_t))) {
        return false;
    }
    void* objClass = *reinterpret_cast<void**>(static_cast<unsigned char*>(object) + rwrgame::kObjectClass);
    if (!objClass || !hook::IsCommittedReadable(objClass, rwrgame::kStructChainNum + sizeof(std::int32_t))) {
        return false;
    }

    auto* parentChain = static_cast<unsigned char*>(planeClass) + rwrgame::kStructBaseChain;
    const int parentNum = *reinterpret_cast<int*>(parentChain + 8);
    const int objNum = *reinterpret_cast<int*>(static_cast<unsigned char*>(objClass) + rwrgame::kStructChainNum);
    if (parentNum < 0 || parentNum > 64 || parentNum > objNum) {
        return false;
    }
    void** chain = *reinterpret_cast<void***>(static_cast<unsigned char*>(objClass) + rwrgame::kStructBaseChain);
    const std::size_t bytes = (static_cast<std::size_t>(parentNum) + 1) * sizeof(void*);
    if (!chain || !hook::IsCommittedReadable(chain, bytes)) {
        return false;
    }
    return chain[parentNum] == static_cast<void*>(parentChain);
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
    if (!base || !hook::IsCommittedReadable(base + rwrgame::kGameDataManager, sizeof(void*))) {
        return {};
    }
    void* manager = *reinterpret_cast<void**>(base + rwrgame::kGameDataManager);
    if (!manager) {
        return {};
    }

    FString out = {};
    auto* toString = reinterpret_cast<PlaneStringFn>(base + rwrgame::kPlaneIdToPlaneStringId);
    toString(&out, planeId);
    const std::string key = NarrowPlaneToken(out.Data, out.ArrayNum);
    if (out.Data) {
        auto* release = reinterpret_cast<ReleaseFn>(base + rwrgame::kReleaseFStringData);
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

void* ReadMediaIndex() {
    if (!g_State.gameBase) {
        return nullptr;
    }
    auto* slot = g_State.gameBase + rwrgame::kMediaIndex;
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
    const std::uint32_t count = *reinterpret_cast<std::uint32_t*>(base + rwrgame::kMediaBucketCount);
    void* buckets = *reinterpret_cast<void**>(base + rwrgame::kMediaBuckets);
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
        lockFn = reinterpret_cast<Fn>(ReadCodePointer(rwrgame::kMediaLockFn));
        unlockFn = reinterpret_cast<Fn>(ReadCodePointer(rwrgame::kMediaUnlockFn));
        if (!lockFn || !unlockFn) {
            return false;
        }
        globalLock = g_State.gameBase + rwrgame::kMediaLockObject;
        indexLock = static_cast<std::uint8_t*>(index) + rwrgame::kMediaIndexLock;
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
    const std::uint32_t count = *reinterpret_cast<std::uint32_t*>(base + rwrgame::kMediaBucketCount);
    void* buckets = *reinterpret_cast<void**>(base + rwrgame::kMediaBuckets);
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

        const ral::SlotDecision decision = edit.publish
            ? ral::PlanPublish(saved, live, edit.bytes, edit.size, edit.capacity)
            : ral::PlanRestore(saved);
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
            continue;
        }
        *reinterpret_cast<void**>(raw) = live.ptr;
        *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntrySize) = live.size;
        if (decision.action == ral::SlotAction::Restore) {
            *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntryHigh) = live.high;
        }
        slot.saved = saved.saved;
        slot.originalPtr = saved.originalPtr;
        slot.originalSize = saved.originalSize;
        slot.originalHigh = saved.originalHigh;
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
    if (bytes.empty() || bytes.size() > 0xFFFFFFFFu) {
        return out;
    }
    void* block = ::VirtualAlloc(nullptr, bytes.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!block) {
        return out;
    }
    std::memcpy(block, bytes.data(), bytes.size());
    MEMORY_BASIC_INFORMATION info{};
    if (::VirtualQuery(block, &info, sizeof(info)) == 0 || info.RegionSize < bytes.size()) {
        ::VirtualFree(block, 0, MEM_RELEASE);
        return out;
    }
    out.data = block;
    out.size = static_cast<std::uint32_t>(bytes.size());
    out.capacity = (info.RegionSize > 0xFFFFFFFFu)
        ? 0xFFFFFFFFu
        : static_cast<std::uint32_t>(info.RegionSize);
    if (out.capacity < out.size) {
        ::VirtualFree(block, 0, MEM_RELEASE);
        out = AllocatedBlock();
        return out;
    }
    TrackPublished(out.data);
    return out;
}

void ReleasePrivateBlock(void* block) {
    if (block == nullptr) {
        return;
    }
    UntrackPublished(block);
    ::VirtualFree(block, 0, MEM_RELEASE);
}

void DiscardCueBlocks(std::vector<CachedCue>& cues) {
    for (CachedCue& cue : cues) {
        if (cue.block) {
            ReleasePrivateBlock(cue.block);
            cue.block = nullptr;
        }
    }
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

void CollectPackFiles(
    const std::wstring& dir,
    std::vector<ral::CueFile>& cues,
    std::unordered_map<std::uint32_t, std::wstring>& pathsById)
{
    cues.clear();
    pathsById.clear();
    std::vector<std::string> names;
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
        names.push_back(name);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);

    std::vector<std::string> skipped;
    std::vector<std::string> dups;
    cues = ral::DiscoverPackFiles(names, &skipped, &dups);
    for (const std::string& bad : skipped) {
        LogInfo("  skipped non-id filename '%s'.", bad.c_str());
    }
    for (const std::string& note : dups) {
        LogInfo("  %s", note.c_str());
    }

    // Re-walk to bind wide paths to accepted basenames.
    const HANDLE h2 = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h2 == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        const std::string name = ral::CueFileBase(WideToUtf8(fd.cFileName));
        for (const ral::CueFile& cue : cues) {
            if (cue.fileName == name) {
                pathsById[cue.mediaId] = dir + L"\\" + fd.cFileName;
                break;
            }
        }
    } while (::FindNextFileW(h2, &fd));
    ::FindClose(h2);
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
    const char* how = (row.kind == ral::BankKind::Unchanged)
        ? "prepared unchanged (tag 0xFFFE)"
        : "wrapped bank PCM";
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

std::vector<CachedCue> BuildPack(const PreloadJob& job, std::string& folderNote, std::uint64_t& totalBytes) {
    folderNote.clear();
    totalBytes = 0;
    const DWORD attr = ::GetFileAttributesW(job.dir.c_str());
    const bool dirOk = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (!dirOk) {
        folderNote = "missing";
    }
    std::vector<ral::CueFile> discovered;
    std::unordered_map<std::uint32_t, std::wstring> paths;
    if (dirOk) {
        CollectPackFiles(job.dir, discovered, paths);
        if (discovered.empty()) {
            folderNote = "empty";
        }
    }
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
        if (!prepared[i].accepted) {
            continue;
        }
        const AllocatedBlock block = AllocateWrapped(prepared[i].bytes);
        if (!block.data || block.capacity < block.size || block.size != prepared[i].bytes.size()) {
            if (block.data) {
                ReleasePrivateBlock(block.data);
            }
            dst.accepted = false;
            dst.kind = ral::BankKind::Rejected;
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
    std::uint64_t totalBytes)
{
    if (PreloadStopRequested()) {
        DiscardCueBlocks(cues);
        return;
    }
    std::vector<CachedCue> toLog;
    bool logLarge = false;
    {
        CacheLock cache;
        if (PreloadStopRequested()) {
            DiscardCueBlocks(cues);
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
            DiscardCueBlocks(cues);
            return;
        }
        DiscardCueBlocks(pack->cues);
        pack->cues.swap(cues);
        pack->phase = PackPhase::Ready;
        pack->loggedWait = false;
        if (totalBytes > kLargePackBytes && !pack->loggedLarge) {
            pack->loggedLarge = true;
            logLarge = true;
        }
        toLog = pack->cues;
    }

    if (folderNote == "missing") {
        LogInfo("configs\\%s is not a folder. Every cue stays on the original bytes.", job.name.c_str());
    } else if (folderNote == "empty") {
        LogInfo("configs\\%s has no {prefix}_{id}.wav files. Every cue stays on the original bytes.", job.name.c_str());
    }
    LogInfo("Preloaded pack '%s'. The alert path does not read these files again.", job.name.c_str());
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
        std::vector<CachedCue> cues = BuildPack(job, folderNote, totalBytes);
        if (PreloadStopRequested()) {
            DiscardCueBlocks(cues);
            break;
        }
        CommitPreloadedPack(job, cues, folderNote, totalBytes);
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

void QueueConfiguredPacksLocked() {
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

    unsigned queued = 0;
    {
        CacheLock cache;
        for (const std::string& name : names) {
            bool seen = false;
            for (const CachedPack& row : g_Cache) {
                if (row.name == name) {
                    seen = true;
                    break;
                }
            }
            if (seen) {
                continue;
            }
            CachedPack row;
            row.name = name;
            row.phase = PackPhase::Queued;
            g_Cache.push_back(row);
            ++queued;
        }
    }
    EnsurePreloadThreadLocked();
    if (queued > 0 && g_PreloadWake) {
        ::SetEvent(g_PreloadWake);
        LogInfo("Preloading %u pack folder(s) on a background thread. This call is not waiting for the disk read.",
            queued);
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

bool CopyReadyPack(const std::string& pack, std::vector<CachedCue>& out, bool& logWait) {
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
        out = row.cues;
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

void InstallPackStackLocked(
    const std::vector<std::string>& packs,
    int planeId,
    const std::string& planeKey,
    const std::string& eventName,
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
        return;
    }
    probe.Release();

    std::vector<ral::PackCueView> ordered;
    for (const std::string& pack : packs) {
        std::vector<CachedCue> cues;
        bool logWait = false;
        if (!CopyReadyPack(pack, cues, logWait)) {
            if (logWait) {
                LogInfo("Pack '%s' is still preloading. This alert was not fully swapped.", pack.c_str());
            }
            // Keep previous install state; retry on next alert.
            return;
        }
        for (const CachedCue& cue : cues) {
            ral::PackCueView view;
            view.packName = pack;
            view.fileName = cue.fileName;
            view.mediaId = cue.mediaId;
            view.accepted = cue.accepted;
            view.block = cue.block;
            view.size = cue.size;
            view.capacity = cue.capacity;
            ordered.push_back(view);
        }
    }

    const std::vector<ral::MergedCue> merged = ral::MergePackStack(ordered);
    const std::string stackLabel = ral::FormatPackStack(packs);
    if (forceReapply || !g_State.packInstalled || g_State.installedPlaneId != planeId
        || !ral::PackStacksEqual(g_State.installedPacks, packs))
    {
        LogInfo("Plane %d (%s) alert %s: publishing merged stack [%s] (%u id(s)).",
            planeId,
            planeKey.empty() ? "-" : planeKey.c_str(),
            eventName.empty() ? "-" : eventName.c_str(),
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
        return;
    }

    g_State.packInstalled = true;
    g_State.installedPlaneId = planeId;
    g_State.installedPacks = packs;
    g_State.pendingIds = stillPending;
    g_State.planeFinished = stillPending.empty();
    if (!stillPending.empty()) {
        LogInfo("Plane %d stack still has %u pending id(s). Will retry on the next alert.",
            planeId, static_cast<unsigned>(stillPending.size()));
    }
}

void FreeUninstalledBlocks() {
    std::vector<void*> blocks;
    {
        CacheLock cache;
        for (const CachedPack& pack : g_Cache) {
            for (const CachedCue& cue : pack.cues) {
                if (cue.block) {
                    blocks.push_back(cue.block);
                }
            }
        }
    }
    if (blocks.empty()) {
        return;
    }

    std::vector<ral::LiveSlot> live;
    bool complete = true;
    void* index = ReadMediaIndex();
    IndexLock guard;
    if (!IndexUsable(index) || !guard.Acquire(index)) {
        LogInfo("Published buffers were left allocated. The media locks were not taken.");
        return;
    }
    for (const auto& kv : g_State.slots) {
        ral::LiveSlot slot;
        if (!kv.second.saved) {
            live.push_back(slot);
            continue;
        }
        void* entry = FindMediaEntry(index, kv.first);
        if (!entry) {
            complete = false;
            break;
        }
        auto* raw = static_cast<std::uint8_t*>(entry);
        slot.ptr = *reinterpret_cast<void**>(raw);
        slot.size = *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntrySize);
        slot.high = *reinterpret_cast<std::uint32_t*>(raw + rwrgame::kMediaEntryHigh);
        live.push_back(slot);
    }
    guard.Release();

    const std::vector<ral::BlockFreePlan> plans = ral::PlanBlockFrees(
        blocks.data(),
        blocks.size(),
        live.empty() ? nullptr : live.data(),
        live.size(),
        complete);
    unsigned kept = 0;
    for (const ral::BlockFreePlan& plan : plans) {
        if (!plan.data) {
            continue;
        }
        if (!plan.freeIt) {
            ++kept;
            continue;
        }
        ReleasePrivateBlock(plan.data);
        CacheLock cache;
        for (CachedPack& pack : g_Cache) {
            for (CachedCue& cue : pack.cues) {
                if (cue.block == plan.data) {
                    cue.block = nullptr;
                }
            }
        }
    }
    if (kept > 0) {
        LogInfo("Left %u published buffer(s) allocated. A media slot still points at them, or the slot could not be re-read.",
            kept);
    }
}

void RestoreUnlistedLocked(int planeId, const std::string& planeKey) {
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
        return;
    }
    g_State.packInstalled = false;
    g_State.planeFinished = false;
    g_State.installedPlaneId = -1;
    g_State.installedPacks.clear();
    g_State.pendingIds.clear();
    LogInfo("Plane %d (%s) is unlisted. Restored the original media pointer and size.",
        planeId, planeKey.empty() ? "-" : planeKey.c_str());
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

int __fastcall Hook_AlertPost(
    void* context,
    void* component,
    unsigned char flag,
    void* sharedName,
    unsigned char bus)
{
    auto* original = g_State.detAlertPost.Original<AlertPostFn>();
    wchar_t eventName[128] = {};
    const int nameChars = CopyEventChars(sharedName, eventName, 128);
    if (nameChars > 0 && ral::IsAlertEventName(eventName, nameChars) && IsChildOfPlayerPlane(component)) {
        int planeId = -1;
        if (ReadPlaneId(component, &planeId) && planeId >= 0) {
            const std::string planeKey = ResolvePlaneString(planeId);
            const std::string event = NarrowAscii(eventName, nameChars);
            CsLock lock(g_State.cs);
            std::vector<std::string> packs;
            const bool found = ral::QueryPackStack(
                g_State.cfg,
                planeKey.empty() ? nullptr : planeKey.c_str(),
                planeId,
                packs);
            if (!found) {
                if (g_State.packInstalled) {
                    RestoreUnlistedLocked(planeId, planeKey);
                }
            } else {
                const bool samePlane = g_State.packInstalled && g_State.installedPlaneId == planeId;
                const bool sameStack = samePlane && ral::PackStacksEqual(g_State.installedPacks, packs);
                const bool needApply = !samePlane || !sameStack || !g_State.planeFinished;
                if (needApply) {
                    InstallPackStackLocked(packs, planeId, planeKey, event, !sameStack);
                }
            }
        }
    }
    return original(context, component, flag, sharedName, bus);
}

constexpr std::size_t kFreePrefix = 12;
constexpr std::size_t kFreeContinueJump = 14;
constexpr std::size_t kFreeEpilogueJump = 28;
static_assert(kFreePrefix + 2 == kFreeContinueJump, "free je");
static_assert(kFreeEpilogueJump - kFreeContinueJump <= 127, "free je disp");
static_assert(kFreeEpilogueJump + hook::kAbsJumpSize <= hook::kSlotSize, "free trampoline");

using GameFreeFn = int(__fastcall*)(int heapId, void* block);

int __fastcall Hook_GameFree(int heapId, void* block) {
    // Free hook only loads the set pointer and searches — no media lock.
    PublishedSet* set = LoadPublishedSet();
    if (set && ral::PlanGameFree(block, set->slots, set->capacity) == ral::GameFreeAction::Skip) {
        return 1;
    }
    return reinterpret_cast<GameFreeFn>(g_Free.trampoline)(heapId, block);
}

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

void DestroyPoolIfFreeHookIsGone() {
    if (g_Free.installed) {
        g_State.hooksCount = 1;
        return;
    }
    g_State.pool.Destroy();
    g_State.hooksCount = 0;
}

bool InstallAlertDetour() {
    HMODULE exe = ::GetModuleHandleW(nullptr);
    if (!exe) {
        LogInfo("ERROR: GetModuleHandleW(nullptr) returned null. Alert post was not detoured.");
        return false;
    }
    auto* base = reinterpret_cast<std::uint8_t*>(exe);
    g_State.gameBase = base;
    if (!g_State.pool.Init(4)) {
        LogInfo("ERROR: VirtualAlloc failed for trampoline pool. Alert post was not detoured.");
        return false;
    }
    if (!g_State.pool.BeginWrite()) {
        LogInfo("ERROR: VirtualProtect(PAGE_READWRITE) failed on trampoline pool. Alert post was not detoured.");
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
        LogInfo("ERROR: Prologue mismatch at alert post 0x%08X. Alert post was not detoured.",
            rwrgame::kAlertPost);
        g_State.detAlertPost.DiscardPrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    const bool freeWasInstalled = g_Free.installed;
    if (!freeWasInstalled && !PrepareGameFree()) {
        LogInfo("ERROR: Prologue mismatch at game free 0x%08X. A published buffer can still be freed on quit.",
            rwrgame::kGameFree);
    }
    if (!g_State.pool.LockReadExec()) {
        LogInfo("ERROR: VirtualProtect(PAGE_EXECUTE_READ) failed on trampoline pool. Alert post was not detoured.");
        g_State.detAlertPost.DiscardPrepared();
        DiscardGameFreePrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    if (!g_State.detAlertPost.Commit()) {
        LogInfo("ERROR: Failed patching alert post 0x%08X.", rwrgame::kAlertPost);
        g_State.detAlertPost.DiscardPrepared();
        DiscardGameFreePrepared();
        DestroyPoolIfFreeHookIsGone();
        return false;
    }
    g_State.hooksCount = 1;
    LogInfo("Detoured alert post 0x%08X. The seeker dispatcher is not detoured.", rwrgame::kAlertPost);
    LogInfo("A listed plane publishes configs\\<pack>\\{prefix}_{id}.wav into the slots getter 0x%08X reads. Bank open 0x%08X is not called.",
        rwrgame::kMediaGetter, rwrgame::kBankOpen);
    if (!freeWasInstalled && g_Free.prepared && !CommitGameFree()) {
        LogInfo("ERROR: Failed patching game free 0x%08X.", rwrgame::kGameFree);
    }
    if (g_Free.installed) {
        g_State.hooksCount = 2;
        if (!freeWasInstalled) {
            LogInfo("Detoured game free 0x%08X. A published buffer is not passed to it.", rwrgame::kGameFree);
        }
    }
    return true;
}

void RemoveAlertDetour(bool keepGameFree) {
    if (g_State.detAlertPost.IsInstalled()) {
        g_State.detAlertPost.Uninstall();
    } else {
        g_State.detAlertPost.DiscardPrepared();
    }
    if (keepGameFree && g_Free.installed) {
        g_State.hooksCount = 1;
        return;
    }
    UninstallGameFree();
    g_State.pool.Destroy();
    g_State.hooksCount = 0;
}

void UnhookAlertLeavingPool() {
    if (g_State.detAlertPost.IsInstalled()) {
        g_State.detAlertPost.Uninstall();
    } else {
        g_State.detAlertPost.DiscardPrepared();
    }
    UninstallGameFree();
    g_State.hooksCount = 0;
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
    LogInfo("=== RuntimeAudioLoader v%s by %s initializing ===", kVersion, kAuthor);
    LogInfo("A pack is a folder of {prefix}_{id}.wav under configs\\<Pack>\\. This DLL does not open a pack .bnk.");

    LoadConfigFromDiskLocked();
    LogMapLocked("Config", g_State.cfg.verboseLogging);
    InstallAlertDetour();
    ::InterlockedExchange(&g_PreloadStop, 0);
    QueueConfiguredPacksLocked();

    g_State.active = true;
    if (g_State.detAlertPost.IsInstalled() && g_Free.installed) {
        LogInfo("=== RuntimeAudioLoader v%s active (alert post 0x%08X, game free 0x%08X) ===",
            kVersion, rwrgame::kAlertPost, rwrgame::kGameFree);
    } else if (g_State.detAlertPost.IsInstalled()) {
        LogInfo("=== RuntimeAudioLoader v%s active (alert post 0x%08X) ===", kVersion, rwrgame::kAlertPost);
    } else {
        LogInfo("=== RuntimeAudioLoader v%s active (pack map only; alert post was not detoured) ===", kVersion);
    }
    return 1;
}

void __stdcall RuntimeAudioLoader_Shutdown() {
    if (!g_State.csReady) {
        return;
    }
    StopPreloadThread();
    CsLock lock(g_State.cs);
    if (g_State.initialized) {
        LogInfo("Shutting down RuntimeAudioLoader (%d hook(s)).", g_State.hooksCount);
        if (!RestoreSavedSlots()) {
            LogInfo("Original media pointers were not restored. Published buffers were left allocated.");
            RemoveAlertDetour(true);
        } else {
            FreeUninstalledBlocks();
            RemoveAlertDetour(false);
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
    g_State.installedPacks.clear();
    g_State.pendingIds.clear();
    g_State.loggedIndexMiss = false;
    g_State.slots.clear();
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
    LogInfo("Reloading RuntimeAudioLoader.ini and configs\\*.ini. Reload does not rewrite a media slot.");
    LoadConfigFromDiskLocked();
    LogMapLocked("Config", g_State.cfg.verboseLogging);
    QueueConfiguredPacksLocked();
    return g_State.active ? 1 : 0;
}

int __stdcall RuntimeAudioLoader_GetStatus() {
    if (!g_State.csReady) {
        return 0;
    }
    CsLock lock(g_State.cs);
    LogInfo("Status: active=%d hooks=%d alertPost=0x%08X. Seeker path is not detoured.",
        g_State.active ? 1 : 0, g_State.hooksCount, rwrgame::kAlertPost);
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
        ::InitializeCriticalSection(&g_PubCs);
        g_PubCsReady = true;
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
