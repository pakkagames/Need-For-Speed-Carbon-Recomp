// Kernel imports: thread-local storage and process info.
//
// TLS is per host thread, and every guest thread runs on its own host thread (threads.cpp).
#include "guest.h"
#include "../import_stats.h"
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
    NFSC_IMPORT_CALL(KeGetCurrentProcessType);
    ctx.r3.u64 = 1;
}

// BOOL XexCheckExecutablePrivilege(ULONG Privilege): the title has no special privileges here.
PPC_FUNC(__imp__XexCheckExecutablePrivilege)
{
    NFSC_IMPORT_CALL(XexCheckExecutablePrivilege);
    ctx.r3.u64 = 0;
}

// DWORD KeTlsAlloc()
PPC_FUNC(__imp__KeTlsAlloc)
{
    NFSC_IMPORT_CALL(KeTlsAlloc);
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
    NFSC_IMPORT_CALL(KeTlsFree);
    ctx.r3.u64 = 1;
}

// BOOL KeTlsSetValue(DWORD Index, void* Value)
PPC_FUNC(__imp__KeTlsSetValue)
{
    NFSC_IMPORT_CALL(KeTlsSetValue);
    uint32_t slot = ctx.r3.u32;
    if (slot >= kTlsSlots) { ctx.r3.u64 = 0; return; }
    tTls[slot] = ctx.r4.u32;
    ctx.r3.u64 = 1;
}

// void* KeTlsGetValue(DWORD Index)
PPC_FUNC(__imp__KeTlsGetValue)
{
    NFSC_IMPORT_CALL(KeTlsGetValue);
    uint32_t slot = ctx.r3.u32;
    ctx.r3.u64 = slot < kTlsSlots ? tTls[slot] : 0;
}

// Critical sections and spin locks are in sync_imports.cpp.
