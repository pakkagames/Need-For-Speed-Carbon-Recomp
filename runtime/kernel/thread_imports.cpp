// Kernel thread imports: thread-local storage, critical sections, process info.
//
// Single-threaded for now: the game only has its main thread until ExCreateThread is implemented,
// so critical sections don't need to block yet. TLS is per host thread, which already matches
// what the game expects once real threads exist.
#include "guest.h"
#include "../log.h"

#include <atomic>
#include <cstring>

namespace
{
    constexpr uint32_t kTlsSlots = 64;
    std::atomic<uint32_t> gNextTlsSlot{0};
    thread_local uint32_t tTls[kTlsSlots];
}

// ULONG KeGetCurrentProcessType(): 1 = title process.
PPC_FUNC(__imp__KeGetCurrentProcessType)
{
    ctx.r3.u64 = 1;
}

// BOOL XexCheckExecutablePrivilege(ULONG Privilege): the title has no special privileges here.
PPC_FUNC(__imp__XexCheckExecutablePrivilege)
{
    ctx.r3.u64 = 0;
}

// DWORD KeTlsAlloc()
PPC_FUNC(__imp__KeTlsAlloc)
{
    uint32_t slot = gNextTlsSlot.fetch_add(1);
    if (slot >= kTlsSlots)
    {
        nfsc::log("KeTlsAlloc: out of TLS slots");
        ctx.r3.u64 = 0xFFFFFFFF;  // TLS_OUT_OF_INDEXES
        return;
    }
    ctx.r3.u64 = slot;
}

PPC_FUNC(__imp__KeTlsFree)
{
    ctx.r3.u64 = 1;
}

// BOOL KeTlsSetValue(DWORD Index, void* Value)
PPC_FUNC(__imp__KeTlsSetValue)
{
    uint32_t slot = ctx.r3.u32;
    if (slot >= kTlsSlots) { ctx.r3.u64 = 0; return; }
    tTls[slot] = ctx.r4.u32;
    ctx.r3.u64 = 1;
}

// void* KeTlsGetValue(DWORD Index)
PPC_FUNC(__imp__KeTlsGetValue)
{
    uint32_t slot = ctx.r3.u32;
    ctx.r3.u64 = slot < kTlsSlots ? tTls[slot] : 0;
}

// Critical sections live in guest memory (RTL_CRITICAL_SECTION, 0x1C bytes). With one thread
// they only need to exist; blocking comes with real threads.
PPC_FUNC(__imp__RtlInitializeCriticalSection)
{
    std::memset(base + ctx.r3.u32, 0, 0x1C);
}

PPC_FUNC(__imp__RtlInitializeCriticalSectionAndSpinCount)
{
    std::memset(base + ctx.r3.u32, 0, 0x1C);
    ctx.r3.u64 = 0;  // STATUS_SUCCESS
}

PPC_FUNC(__imp__RtlEnterCriticalSection)
{
}

PPC_FUNC(__imp__RtlLeaveCriticalSection)
{
}

// BOOL RtlTryEnterCriticalSection(RTL_CRITICAL_SECTION*)
PPC_FUNC(__imp__RtlTryEnterCriticalSection)
{
    ctx.r3.u64 = 1;
}
