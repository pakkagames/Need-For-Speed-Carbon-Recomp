// Kernel synchronisation imports: events, semaphores, timers, waits, handles, critical sections
// and spin locks. Dispatcher state lives in guest memory; see objects.h.
#include "objects.h"
#include "../import_stats.h"
#include "threads.h"
#include "files.h"
#include "guest.h"
#include "../log.h"

#include <chrono>
#include <mutex>
#include <thread>
#include <unordered_map>

using namespace nfsc;
using namespace nfsc::kernel;

namespace
{
    constexpr uint32_t kHeaderSize = 0x20;

    // Resolves a handle to its object, or fails the call.
    bool resolve(PPCContext& ctx, uint32_t handle, uint32_t& object)
    {
        auto o = ResolveHandle(handle);
        if (!o)
        {
            log("invalid handle 0x%08X", handle);
            ctx.r3.u64 = STATUS_INVALID_HANDLE;
            return false;
        }
        object = *o;
        return true;
    }

    // Host mutexes behind RTL_CRITICAL_SECTIONs and spin locks, keyed by guest address.
    std::mutex gLockTableLock;
    std::unordered_map<uint32_t, std::recursive_mutex*> gLocks;

    std::recursive_mutex& lockFor(uint32_t address)
    {
        std::lock_guard lock(gLockTableLock);
        auto& m = gLocks[address];
        if (!m)
            m = new std::recursive_mutex();  // never freed: critical sections live as long as the game
        return *m;
    }
}

// ---- Events ----

// NTSTATUS NtCreateEvent(HANDLE* Handle, OBJECT_ATTRIBUTES* Attributes, EVENT_TYPE Type, BOOLEAN InitialState)
// EVENT_TYPE: 0 = notification (manual reset), 1 = synchronization (auto reset).
PPC_FUNC(__imp__NtCreateEvent)
{
    NFSC_IMPORT_CALL(NtCreateEvent);
    guest::setBase(base);
    uint32_t object = AllocateObject(kHeaderSize);
    InitialiseHeader(object, ctx.r5.u32 == 0 ? EventNotification : EventSynchronization, ctx.r6.u32 ? 1 : 0);
    guest::store32(ctx.r3.u32, CreateHandle(object));
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtSetEvent(HANDLE Event, LONG* PreviousState)
PPC_FUNC(__imp__NtSetEvent)
{
    NFSC_IMPORT_CALL(NtSetEvent);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    int32_t previous = Signal(object);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, uint32_t(previous));
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__NtClearEvent)
{
    NFSC_IMPORT_CALL(NtClearEvent);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    Reset(object);
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__NtPulseEvent)
{
    NFSC_IMPORT_CALL(NtPulseEvent);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    int32_t previous = Pulse(object);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, uint32_t(previous));
    ctx.r3.u64 = STATUS_SUCCESS;
}

// LONG KeSetEvent(KEVENT* Event, KPRIORITY Increment, BOOLEAN Wait)
PPC_FUNC(__imp__KeSetEvent)
{
    NFSC_IMPORT_CALL(KeSetEvent);
    guest::setBase(base);
    ctx.r3.u64 = uint32_t(Signal(ctx.r3.u32));
}

PPC_FUNC(__imp__KeResetEvent)
{
    NFSC_IMPORT_CALL(KeResetEvent);
    guest::setBase(base);
    ctx.r3.u64 = uint32_t(Reset(ctx.r3.u32));
}

PPC_FUNC(__imp__KePulseEvent)
{
    NFSC_IMPORT_CALL(KePulseEvent);
    guest::setBase(base);
    ctx.r3.u64 = uint32_t(Pulse(ctx.r3.u32));
}

// ---- Semaphores ----

// NTSTATUS NtCreateSemaphore(HANDLE* Handle, OBJECT_ATTRIBUTES* Attributes, LONG InitialCount, LONG MaximumCount)
PPC_FUNC(__imp__NtCreateSemaphore)
{
    NFSC_IMPORT_CALL(NtCreateSemaphore);
    guest::setBase(base);
    uint32_t object = AllocateObject(kHeaderSize);
    InitialiseHeader(object, Semaphore, ctx.r5.s32, ctx.r6.s32);
    guest::store32(ctx.r3.u32, CreateHandle(object));
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtReleaseSemaphore(HANDLE Semaphore, LONG ReleaseCount, LONG* PreviousCount)
PPC_FUNC(__imp__NtReleaseSemaphore)
{
    NFSC_IMPORT_CALL(NtReleaseSemaphore);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    int32_t previous = Signal(object, ctx.r4.s32);
    if (ctx.r5.u32) guest::store32(ctx.r5.u32, uint32_t(previous));
    ctx.r3.u64 = STATUS_SUCCESS;
}

// void KeInitializeSemaphore(KSEMAPHORE* Semaphore, LONG Count, LONG Limit)
PPC_FUNC(__imp__KeInitializeSemaphore)
{
    NFSC_IMPORT_CALL(KeInitializeSemaphore);
    guest::setBase(base);
    InitialiseHeader(ctx.r3.u32, Semaphore, ctx.r4.s32, ctx.r5.s32);
}

// LONG KeReleaseSemaphore(KSEMAPHORE* Semaphore, KPRIORITY Increment, LONG Adjustment, BOOLEAN Wait)
PPC_FUNC(__imp__KeReleaseSemaphore)
{
    NFSC_IMPORT_CALL(KeReleaseSemaphore);
    guest::setBase(base);
    ctx.r3.u64 = uint32_t(Signal(ctx.r3.u32, ctx.r5.s32));
}

// ---- Timers ----
// A timer is a dispatcher object that a host thread signals when it's due. Each NtSetTimerEx or
// NtCancelTimer bumps a generation number, so an older pending timer thread does nothing.

namespace
{
    std::mutex gTimerLock;
    std::unordered_map<uint32_t, uint64_t> gTimerGeneration;  // timer object -> generation

    uint64_t bumpGeneration(uint32_t timer)
    {
        std::lock_guard lock(gTimerLock);
        return ++gTimerGeneration[timer];
    }

    bool stillCurrent(uint32_t timer, uint64_t generation)
    {
        std::lock_guard lock(gTimerLock);
        return gTimerGeneration[timer] == generation;
    }
}

// NTSTATUS NtCreateTimer(HANDLE* Handle, OBJECT_ATTRIBUTES* Attributes, TIMER_TYPE Type)
PPC_FUNC(__imp__NtCreateTimer)
{
    NFSC_IMPORT_CALL(NtCreateTimer);
    guest::setBase(base);
    uint32_t object = AllocateObject(kHeaderSize);
    InitialiseHeader(object, ctx.r5.u32 == 0 ? TimerNotification : TimerSynchronization, 0);
    guest::store32(ctx.r3.u32, CreateHandle(object));
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtSetTimerEx(HANDLE Timer, LARGE_INTEGER* DueTime, PTIMER_APC_ROUTINE Apc, KPROCESSOR_MODE Mode,
//                       void* ApcContext, BOOLEAN Resume, LONG Period, BOOLEAN* PreviousState)
// The APC routine isn't called yet; the timer only signals.
PPC_FUNC(__imp__NtSetTimerEx)
{
    NFSC_IMPORT_CALL(NtSetTimerEx);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    auto due = ReadTimeout(ctx.r4.u32).value_or(0);
    // Period is the 7th argument (r9). It was read from the stack before, which gave garbage periods:
    // every timer thread then slept for ages and never exited (about 60 threads leaked a second).
    uint32_t periodMs = ctx.r9.u32;
    if (ctx.r5.u32)
        log("NtSetTimerEx: APC routines aren't supported yet; the timer only signals");

    Reset(object);
    uint64_t generation = bumpGeneration(object);
    int64_t dueNs = (due < 0 ? -due : 0) * 100;  // absolute due times are treated as "now" for simplicity
    std::thread([object, generation, dueNs, periodMs] {
        std::this_thread::sleep_for(std::chrono::nanoseconds(dueNs));
        do
        {
            if (!stillCurrent(object, generation))
                return;
            Signal(object);
            if (periodMs)
                std::this_thread::sleep_for(std::chrono::milliseconds(periodMs));
        } while (periodMs);
    }).detach();
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__NtCancelTimer)
{
    NFSC_IMPORT_CALL(NtCancelTimer);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    bumpGeneration(object);
    if (ctx.r4.u32) base[ctx.r4.u32] = 0;
    ctx.r3.u64 = STATUS_SUCCESS;
}

// ---- Waits ----

// NTSTATUS KeWaitForSingleObject(void* Object, KWAIT_REASON Reason, KPROCESSOR_MODE Mode,
//                                BOOLEAN Alertable, LARGE_INTEGER* Timeout)
PPC_FUNC(__imp__KeWaitForSingleObject)
{
    NFSC_IMPORT_CALL(KeWaitForSingleObject);
    guest::setBase(base);
    uint32_t object = ctx.r3.u32;
    ctx.r3.u64 = Wait(&object, 1, false, ReadTimeout(ctx.r7.u32));
}

// NTSTATUS KeWaitForMultipleObjects(ULONG Count, void** Objects, WAIT_TYPE Type, KWAIT_REASON Reason,
//                                   KPROCESSOR_MODE Mode, BOOLEAN Alertable, LARGE_INTEGER* Timeout,
//                                   KWAIT_BLOCK* WaitBlocks)
// WAIT_TYPE: 0 = wait all, 1 = wait any.
PPC_FUNC(__imp__KeWaitForMultipleObjects)
{
    NFSC_IMPORT_CALL(KeWaitForMultipleObjects);
    guest::setBase(base);
    uint32_t count = ctx.r3.u32;
    uint32_t objects[64];
    if (count > 64) { ctx.r3.u64 = STATUS_INVALID_PARAMETER; return; }
    for (uint32_t i = 0; i < count; i++)
        objects[i] = guest::load32(ctx.r4.u32 + i * 4);
    ctx.r3.u64 = Wait(objects, count, ctx.r5.u32 == 0, ReadTimeout(ctx.r9.u32));
}

// NTSTATUS NtWaitForSingleObjectEx(HANDLE Handle, KPROCESSOR_MODE Mode, BOOLEAN Alertable, LARGE_INTEGER* Timeout)
PPC_FUNC(__imp__NtWaitForSingleObjectEx)
{
    NFSC_IMPORT_CALL(NtWaitForSingleObjectEx);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    ctx.r3.u64 = Wait(&object, 1, false, ReadTimeout(ctx.r6.u32));
}

// NTSTATUS NtWaitForMultipleObjectsEx(ULONG Count, HANDLE* Handles, WAIT_TYPE Type, KPROCESSOR_MODE Mode,
//                                     BOOLEAN Alertable, LARGE_INTEGER* Timeout)
PPC_FUNC(__imp__NtWaitForMultipleObjectsEx)
{
    NFSC_IMPORT_CALL(NtWaitForMultipleObjectsEx);
    guest::setBase(base);
    uint32_t count = ctx.r3.u32;
    uint32_t objects[64];
    if (count > 64) { ctx.r3.u64 = STATUS_INVALID_PARAMETER; return; }
    for (uint32_t i = 0; i < count; i++)
        if (!resolve(ctx, guest::load32(ctx.r4.u32 + i * 4), objects[i])) return;
    ctx.r3.u64 = Wait(objects, count, ctx.r5.u32 == 0, ReadTimeout(ctx.r8.u32));
}

// NTSTATUS NtSignalAndWaitForSingleObjectEx(HANDLE Signal, HANDLE Wait, KPROCESSOR_MODE Mode,
//                                           BOOLEAN Alertable, LARGE_INTEGER* Timeout)
PPC_FUNC(__imp__NtSignalAndWaitForSingleObjectEx)
{
    NFSC_IMPORT_CALL(NtSignalAndWaitForSingleObjectEx);
    guest::setBase(base);
    uint32_t signalObject, waitObject;
    if (!resolve(ctx, ctx.r3.u32, signalObject) || !resolve(ctx, ctx.r4.u32, waitObject)) return;
    Signal(signalObject);
    ctx.r3.u64 = Wait(&waitObject, 1, false, ReadTimeout(ctx.r7.u32));
}

// ---- Handles and object references ----

PPC_FUNC(__imp__NtClose)
{
    NFSC_IMPORT_CALL(NtClose);
    guest::setBase(base);
    files::OnHandleClosed(ctx.r3.u32);
    ctx.r3.u64 = CloseHandle(ctx.r3.u32) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

// NTSTATUS NtDuplicateObject(HANDLE Source, HANDLE* Target, ULONG Options)
PPC_FUNC(__imp__NtDuplicateObject)
{
    NFSC_IMPORT_CALL(NtDuplicateObject);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, CreateHandle(object));
    if (ctx.r5.u32 & 1)  // DUPLICATE_CLOSE_SOURCE
        CloseHandle(ctx.r3.u32);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS ObReferenceObjectByHandle(HANDLE Handle, void* ObjectType, void** Object)
PPC_FUNC(__imp__ObReferenceObjectByHandle)
{
    NFSC_IMPORT_CALL(ObReferenceObjectByHandle);
    guest::setBase(base);
    uint32_t object;
    if (!resolve(ctx, ctx.r3.u32, object)) return;
    if (ctx.r5.u32) guest::store32(ctx.r5.u32, object);
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__ObDereferenceObject)
{
    NFSC_IMPORT_CALL(ObDereferenceObject);
}

// NTSTATUS ObOpenObjectByPointer(void* Object, void* ObjectType, HANDLE* Handle)
PPC_FUNC(__imp__ObOpenObjectByPointer)
{
    NFSC_IMPORT_CALL(ObOpenObjectByPointer);
    guest::setBase(base);
    guest::store32(ctx.r5.u32, CreateHandle(ctx.r3.u32));
    ctx.r3.u64 = STATUS_SUCCESS;
}

// ---- Critical sections and spin locks ----

PPC_FUNC(__imp__RtlInitializeCriticalSection)
{
    NFSC_IMPORT_CALL(RtlInitializeCriticalSection);
    std::memset(base + ctx.r3.u32, 0, 0x1C);
    lockFor(ctx.r3.u32);
}

PPC_FUNC(__imp__RtlEnterCriticalSection)
{
    NFSC_IMPORT_CALL(RtlEnterCriticalSection);
    lockFor(ctx.r3.u32).lock();
}

PPC_FUNC(__imp__RtlLeaveCriticalSection)
{
    NFSC_IMPORT_CALL(RtlLeaveCriticalSection);
    lockFor(ctx.r3.u32).unlock();
}

PPC_FUNC(__imp__RtlTryEnterCriticalSection)
{
    NFSC_IMPORT_CALL(RtlTryEnterCriticalSection);
    ctx.r3.u64 = lockFor(ctx.r3.u32).try_lock() ? 1 : 0;
}

// Spin locks: KIRQL KfAcquireSpinLock(KSPIN_LOCK*) and friends. IRQLs don't mean anything here.
PPC_FUNC(__imp__KfAcquireSpinLock) { NFSC_IMPORT_CALL(KfAcquireSpinLock); lockFor(ctx.r3.u32).lock(); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__KfReleaseSpinLock) { NFSC_IMPORT_CALL(KfReleaseSpinLock); lockFor(ctx.r3.u32).unlock(); }
PPC_FUNC(__imp__KeAcquireSpinLockAtRaisedIrql) { NFSC_IMPORT_CALL(KeAcquireSpinLockAtRaisedIrql); lockFor(ctx.r3.u32).lock(); }
PPC_FUNC(__imp__KeReleaseSpinLockFromRaisedIrql) { NFSC_IMPORT_CALL(KeReleaseSpinLockFromRaisedIrql); lockFor(ctx.r3.u32).unlock(); }
PPC_FUNC(__imp__KeTryToAcquireSpinLockAtRaisedIrql) { NFSC_IMPORT_CALL(KeTryToAcquireSpinLockAtRaisedIrql); ctx.r3.u64 = lockFor(ctx.r3.u32).try_lock() ? 1 : 0; }
PPC_FUNC(__imp__KeRaiseIrqlToDpcLevel) { NFSC_IMPORT_CALL(KeRaiseIrqlToDpcLevel); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__KfLowerIrql) { NFSC_IMPORT_CALL(KfLowerIrql); }
PPC_FUNC(__imp__KeEnterCriticalRegion) { NFSC_IMPORT_CALL(KeEnterCriticalRegion); }
PPC_FUNC(__imp__KeLeaveCriticalRegion) { NFSC_IMPORT_CALL(KeLeaveCriticalRegion); }
