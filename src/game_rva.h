#pragma once

// Game RVAs read from the pinned Nimbus image (file offset == RVA) before they were written here.
// Offsets inside other mod DLLs are not a source for these numbers.

#include <cstdint>

namespace rwrgame {

// Supported Ace7Game.exe build (2022-11-02 Steam release). Verified via PE header before
// installing detours so incompatible builds are refused cleanly.
constexpr std::uint32_t kExpectedTimeDateStamp = 0x6362748Eu;
constexpr std::uint32_t kExpectedSizeOfImage   = 0x0441A000u;

// Sound post. 334 bytes. rcx is null, rdx is the component, r8 is a byte, r9 is the shared
// FString, and the bus byte is the 5th argument. The first 20 bytes are four RIP-independent
// stores, which is the stolen prologue. The post frees the FString data before it returns.
constexpr std::uint32_t kAlertPost = 0x003e5ef0;

constexpr std::uint8_t kAlertPostPrologue[] = {
    0x48, 0x89, 0x5C, 0x24, 0x08,
    0x48, 0x89, 0x6C, 0x24, 0x10,
    0x48, 0x89, 0x74, 0x24, 0x18,
    0x48, 0x89, 0x7C, 0x24, 0x20,
};

// Shared flight HUD widget init (UNimbusUserWidget::NativeConstruct, 1490 bytes).
// Signature: void __fastcall (void* widget). Calls GetOwningPlayerPawn, verifies
// APlayerPlane::StaticClass, and stores the local APlayerPlane* at [widget + 0x210].
// Runs at sortie start before alerts, MachineV, seeker, or weapon cues fire.
// First 15 bytes are three RIP-independent stores.
constexpr std::uint32_t kHudWidgetInit = 0x004b0980;
constexpr std::uint8_t kHudWidgetInitPrologue[] = {
    0x48, 0x89, 0x5C, 0x24, 0x10,
    0x48, 0x89, 0x74, 0x24, 0x18,
    0x48, 0x89, 0x7C, 0x24, 0x20,
};
constexpr std::uint32_t kWidgetPlayerPlane = 0x210;

// APlayerPlane vtable +0x6A0 -> 0x007F81B0 (checks MP proxy +0x2C == 1 or APawn::IsLocallyControlled).
constexpr std::uint32_t kIsLocalPlayerVtblOff = 0x6A0;

// Bank open. The DLL does not call this. LoadBank does not replace a live media id.
// The address stays recorded so a later edit does not wire the alert path back to it.
constexpr std::uint32_t kBankOpen = 0x020e4700;

// Resident media table, read from the ac7-decomp image before these numbers were written.
// Lookup 0x0226bf20 is the only caller of getter kMediaGetter. It loads the table from
// kMediaIndex, locks kMediaLockObject and the object at +kMediaIndexLock, then walks
// buckets. The getter returns the entry qword and the size at +0x08 when that qword is
// set, and does not walk the source list. This DLL does not call either function. It
// finds the entry the same way the lookup does, then writes that qword and that size.
constexpr std::uint32_t kMediaGetter = 0x0226be30;
constexpr std::uint32_t kMediaIndex = 0x03d08bf8;
constexpr std::uint32_t kMediaLockObject = 0x03d09408;
constexpr std::uint32_t kMediaLockFn = 0x02510730;
constexpr std::uint32_t kMediaUnlockFn = 0x02510728;
constexpr std::uint32_t kMediaIndexLock = 0x48;
constexpr std::uint32_t kMediaBuckets = 0x78;
constexpr std::uint32_t kMediaBucketCount = 0x80;
constexpr std::uint32_t kMediaNodeNext = 0x00;
constexpr std::uint32_t kMediaNodeId = 0x08;
constexpr std::uint32_t kMediaNodeEntry = 0x10;
constexpr std::uint32_t kMediaEntrySize = 0x08;
constexpr std::uint32_t kMediaEntryHigh = 0x0C;
constexpr std::uint32_t kMediaEntryNumSources = 0x18;
constexpr std::uint32_t kMediaEntryRefCount = 0x20;

// Game heap free, read from the pinned image. ecx is a heap index and rdx is the
// user pointer. Null returns 1. Otherwise the body locks that heap
// (EnterCriticalSection on the object at table[index] + 0x30; the quit stack
// returns from that call at +0x30) and then frees rdx as a block of that heap.
// The header is the 16 bytes in front of the user pointer. The media-node release
// passes the slot pointer here when the refcount at node+0x30 reaches zero. It
// does not test an owned flag or the size. The original slot pointer is freed by
// this same function, so a hook must not write that pointer back and then let
// this free run.
constexpr std::uint32_t kGameFree = 0x022d9e80;
constexpr std::uint32_t kGameFreeNullEpilogue = 0x5E;
constexpr std::uint8_t kGameFreePrologue[] = {
    0x40, 0x56,
    0x48, 0x83, 0xEC, 0x20,
    0x48, 0x8B, 0xF2,
    0x48, 0x85, 0xD2,
    0x74, 0x50,
};
constexpr std::uint8_t kGameFreeNullBytes[] = {
    0xB8, 0x01, 0x00, 0x00, 0x00,
    0x48, 0x83, 0xC4, 0x20,
    0x5E,
    0xC3,
};

// FString*(FString* out, i32 planeId). Copies the wchar data at the plane row +0x10 into a
// new buffer (resize, then memcpy). The caller owns that buffer.
constexpr std::uint32_t kPlaneIdToPlaneStringId = 0x004f9860;

// UStruct* (). The threat-widget init calls this, then compares class chains.
constexpr std::uint32_t kPlayerPlaneStaticClass = 0x00938fb0;

// void(FString* str, i32 newNum, i32 prevMax). The alert poster calls it as (string, count, 0)
// at 0x0049c42d. newNum includes the trailing NUL. PlaneIDToPlaneStringID calls it the same way.
constexpr std::uint32_t kFStringResizeUninitialized = 0x003f62b0;

// void(void* ptr). The alert post calls this on the wchar buffer inside the FString it was
// given. Used here only to release the PlaneStringID copy from kPlaneIdToPlaneStringId.
// This is not a platform-memory entry.
constexpr std::uint32_t kReleaseFStringData = 0x0099af20;

// Qword slot loaded by PlaneIDToPlaneStringID at 0x004f986f and 0x004f9893.
// The call is skipped when this slot is null.
constexpr std::uint32_t kGameDataManager = 0x03a59b20;

// APlayerPlane::PlaneID. mov [r14+0xB48], edx inside 0x00544c10.
constexpr std::uint32_t kPlaneId = 0xB48;

// Child-of check at widget init 0x004b09b1: ClassPrivate, then the class BaseChain.
constexpr std::uint32_t kObjectClass = 0x10;
constexpr std::uint32_t kStructBaseChain = 0x88;
constexpr std::uint32_t kStructChainNum = 0x90;

// 0x004bf200 (218 bytes) loads [this+0x28] and calls through a vtable. It does not call
// kPlayerPlaneStaticClass. That object is not treated as a plane, and this DLL does not detour it.

} // namespace rwrgame
