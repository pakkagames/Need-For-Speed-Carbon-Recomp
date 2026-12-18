#include "objects.h"
#include "guest.h"
#include "threads.h"
#include "../log.h"
#include "../memory.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <string>
#include <vector>
#include <cstdio>

namespace nfsc::kernel
{
    namespace
    {
        std::mutex gHandleLock;
        std::unordered_map<uint32_t, uint32_t> gHandles;  // handle -> object address
        uint32_t gNextHandle = 0xF8000004;

        // Small objects the runtime creates get carved out of one committed block.
        constexpr uint32_t kObjectArena = 0x7F000000;
        constexpr uint32_t kObjectArenaSize = 0x00800000;  // 8 MB
        std::mutex gArenaLock;
        uint32_t gArenaNext = 0;

        std::mutex gDispatchLock;
        std::condition_variable gDispatchChanged;

        int32_t loadState(uint32_t address) { return int32_t(guest::load32(address + 4)); }
        void storeState(uint32_t address, int32_t value) { guest::store32(address + 4, uint32_t(value)); }
        uint8_t typeOf(uint32_t address) { return guest::base()[address]; }

        bool signaled(uint32_t address) { return loadState(address) > 0; }

        // What satisfying a wait does to the object: auto-reset events reset, semaphores count down.
        void consume(uint32_t address)
        {
            switch (typeOf(address))
            {
            case EventSynchronization:
            case TimerSynchronization:
                storeState(address, 0);
                break;
            case Semaphore:
            case Mutant:
                storeState(address, loadState(address) - 1);
                break;
            default:
                break;  // notification events, threads and notification timers stay signaled
            }
        }

        // NT system time in 100 ns units since 1601, matching KeQuerySystemTime.
        int64_t systemTimeNow()
        {
            using namespace std::chrono;
            constexpr int64_t kEpochDifference = 116444736000000000ll;
            return kEpochDifference + duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count() / 100;
        }
    }

    uint32_t CreateHandle(uint32_t objectAddress)
    {
        std::lock_guard lock(gHandleLock);
        uint32_t handle = gNextHandle;
        gNextHandle += 4;
        gHandles[handle] = objectAddress;
        return handle;
    }

    std::optional<uint32_t> ResolveHandle(uint32_t handle)
    {
        if (handle == kCurrentThreadHandle)
            return CurrentThreadObject();
        std::lock_guard lock(gHandleLock);
        auto it = gHandles.find(handle);
        if (it == gHandles.end())
            return std::nullopt;
        return it->second;
    }

    bool CloseHandle(uint32_t handle)
    {
        if (handle == kCurrentThreadHandle || handle == kCurrentProcessHandle)
            return true;
        std::lock_guard lock(gHandleLock);
        return gHandles.erase(handle) != 0;
    }

    uint32_t AllocateObject(uint32_t size)
    {
        std::lock_guard lock(gArenaLock);
        if (gArenaNext == 0)
        {
            CommitGuestMemory(guest::base(), kObjectArena, kObjectArenaSize);
            gArenaNext = kObjectArena;
        }
        size = (size + 0xF) & ~0xFu;
        if (gArenaNext + size > kObjectArena + kObjectArenaSize)
        {
            log("kernel object arena is full");
            return 0;
        }
        uint32_t address = gArenaNext;
        gArenaNext += size;
        std::memset(guest::base() + address, 0, size);
        return address;
    }

    void InitialiseHeader(uint32_t address, ObjectType type, int32_t signalState, int32_t limit)
    {
        std::lock_guard lock(gDispatchLock);
        guest::base()[address] = type;
        storeState(address, signalState);
        if (type == Semaphore)
            guest::store32(address + 0x10, uint32_t(limit));
    }

    int32_t Signal(uint32_t address, int32_t value)
    {
        int32_t previous;
        {
            std::lock_guard lock(gDispatchLock);
            previous = loadState(address);
            storeState(address, typeOf(address) == Semaphore || typeOf(address) == Mutant ? previous + value : 1);
        }
        gDispatchChanged.notify_all();
        return previous;
    }

    int32_t Reset(uint32_t address)
    {
        std::lock_guard lock(gDispatchLock);
        int32_t previous = loadState(address);
        storeState(address, 0);
        return previous;
    }

    int32_t Pulse(uint32_t address)
    {
        int32_t previous = Signal(address);
        // Give the threads that were waiting a moment to see the signal before it goes away again.
        std::this_thread::yield();
        Reset(address);
        return previous;
    }

    namespace
    {
        // Who is waiting on what, for DumpWaits(). Guarded by gDispatchLock.
        struct Waiter
        {
            uint32_t thread;
            std::vector<uint32_t> objects;
            bool all;
            std::chrono::steady_clock::time_point since;
            uint32_t lr = 0, sp = 0;
        };
        std::unordered_map<uint64_t, Waiter> gWaiters;
        uint64_t gNextWaiter = 1;

        const char* typeName(uint8_t t)
        {
            switch (t)
            {
            case EventNotification: return "manual event";
            case EventSynchronization: return "auto event";
            case Mutant: return "mutant";
            case Semaphore: return "semaphore";
            case Thread: return "thread";
            case TimerNotification: return "timer";
            case TimerSynchronization: return "auto timer";
            default: return "object";
            }
        }
    }

    void DumpWaits(double minimumSeconds)
    {
        std::lock_guard lock(gDispatchLock);
        auto now = std::chrono::steady_clock::now();
        for (auto& [id, w] : gWaiters)
        {
            double seconds = std::chrono::duration<double>(now - w.since).count();
            if (seconds < minimumSeconds) continue;
            std::string what;
            for (uint32_t o : w.objects)
            {
                char buf[96];
                std::snprintf(buf, sizeof buf, "%s%s 0x%08X (state %d)", what.empty() ? "" : (w.all ? " and " : " or "),
                              typeName(typeOf(o)), o, loadState(o));
                what += buf;
            }
            log("waits: thread %u has waited %.0f s for %s; from %08X%s", w.thread, seconds, what.c_str(), w.lr,
                guest::Backtrace(w.sp).c_str());
        }
    }

    uint32_t Wait(const uint32_t* addresses, uint32_t count, bool waitAll, std::optional<int64_t> timeout100ns)
    {
        using clock = std::chrono::steady_clock;
        std::optional<clock::time_point> deadline;
        if (timeout100ns)
        {
            int64_t relative = *timeout100ns < 0 ? -*timeout100ns : std::max<int64_t>(0, *timeout100ns - systemTimeNow());
            deadline = clock::now() + std::chrono::nanoseconds(relative * 100);
        }

        std::unique_lock lock(gDispatchLock);
        uint64_t waiterId = gNextWaiter++;
        gWaiters[waiterId] = Waiter{ CurrentThreadId(), std::vector<uint32_t>(addresses, addresses + count), waitAll, clock::now() };
        if (PPCContext* c = CurrentContext()) { gWaiters[waiterId].lr = uint32_t(c->lr); gWaiters[waiterId].sp = c->r1.u32; }
        struct Unregister { uint64_t id; ~Unregister() { gWaiters.erase(id); } } unregister{ waiterId };
        for (;;)
        {
            if (waitAll)
            {
                bool all = true;
                for (uint32_t i = 0; i < count; i++)
                    all &= signaled(addresses[i]);
                if (all)
                {
                    for (uint32_t i = 0; i < count; i++)
                        consume(addresses[i]);
                    return STATUS_WAIT_0;
                }
            }
            else
            {
                for (uint32_t i = 0; i < count; i++)
                {
                    if (signaled(addresses[i]))
                    {
                        consume(addresses[i]);
                        return STATUS_WAIT_0 + i;
                    }
                }
            }

            if (!deadline)
                gDispatchChanged.wait(lock);
            else if (gDispatchChanged.wait_until(lock, *deadline) == std::cv_status::timeout && clock::now() >= *deadline)
            {
                // One last look: something may have been signalled right at the deadline.
                bool any = false;
                for (uint32_t i = 0; i < count && !waitAll; i++)
                    any |= signaled(addresses[i]);
                if (!any)
                    return STATUS_TIMEOUT;
            }
        }
    }

    std::optional<int64_t> ReadTimeout(uint32_t largeIntegerAddress)
    {
        if (largeIntegerAddress == 0)
            return std::nullopt;
        uint64_t raw = __builtin_bswap64(*guest::ptr<uint64_t>(largeIntegerAddress));
        return int64_t(raw);
    }
}
