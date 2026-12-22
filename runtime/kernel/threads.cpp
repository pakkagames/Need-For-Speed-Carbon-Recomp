#include <cstdio>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <vector>
#include "../import_stats.h"
// Guest threads: ExCreateThread and friends.
//
// Every guest thread gets its own host thread, guest stack, KPCR and KTHREAD. The KTHREAD doubles
// as the thread's dispatcher object: its signal state goes to 1 when the thread exits, so waiting
// on a thread handle works like on the console.
#include "threads.h"
#include "thread_cpu.h"
#include "gpu.h"
#include "objects.h"
#include "guest.h"
#include "../log.h"
#include "../memory.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace nfsc::kernel
{
    namespace
    {
        // Thread stacks and control blocks come from fixed regions, like the console's.
        constexpr uint32_t kStackRegion = 0x70000000, kStackRegionEnd = 0x7E000000;
        constexpr uint32_t kPcrRegion = 0x7E000000, kPcrRegionEnd = 0x7F000000;
        constexpr uint32_t kPcrBlockSize = 0x3000;  // KPCR at +0, KTHREAD at +0x1000, TLS at +0x2000
        constexpr uint32_t kDefaultStackSize = 0x40000;  // 256 KB

        std::mutex gLock;
        uint32_t gNextStack = kStackRegion;
        uint32_t gNextPcr = kPcrRegion;
        std::atomic<uint32_t> gNextThreadId{1};

        std::unordered_map<uint32_t, uint32_t> gThreadsById;  // id -> KTHREAD

        thread_local GuestThread tCurrent;
        thread_local PPCContext* tContext = nullptr;

        struct ThreadExit { uint32_t code; };

        void store32(uint32_t address, uint32_t value) { guest::store32(address, value); }
    }

    GuestThread SetupThread(PPCContext& ctx, uint32_t stackSize)
    {
        GuestThread t;
        stackSize = (std::max(stackSize, kDefaultStackSize) + 0xFFFF) & ~0xFFFFu;
        {
            std::lock_guard lock(gLock);
            if (gNextStack + stackSize > kStackRegionEnd || gNextPcr + kPcrBlockSize > kPcrRegionEnd)
            {
                log("out of space for thread stacks");
                std::abort();
            }
            // Leave a 64 KB gap below each stack, so an overflow hits unmapped memory.
            t.stackBase = gNextStack + 0x10000;
            t.stackSize = stackSize;
            gNextStack = t.stackBase + stackSize;
            t.pcr = gNextPcr;
            gNextPcr += 0x10000;
        }
        CommitGuestMemory(guest::base(), t.stackBase, t.stackSize);
        CommitGuestMemory(guest::base(), t.pcr, kPcrBlockSize);
        std::memset(guest::base() + t.pcr, 0, kPcrBlockSize);

        t.kthread = t.pcr + 0x1000;
        t.id = gNextThreadId.fetch_add(1);
        uint32_t tls = t.pcr + 0x2000;

        // KPCR: 0x000 TLS data, 0x100 current thread, 0x10C processor number.
        store32(t.pcr + 0x000, tls);
        store32(t.pcr + 0x100, t.kthread);
        guest::base()[t.pcr + 0x10C] = uint8_t(t.id % 6);  // six hardware threads on the console

        // KTHREAD: a thread dispatcher object (not signalled until it exits), stack bounds, thread id.
        InitialiseHeader(t.kthread, Thread, 0);
        store32(t.kthread + 0x05C, t.stackBase + t.stackSize);
        store32(t.kthread + 0x060, t.stackBase);
        store32(t.kthread + 0x14C, t.id);

        {
            std::lock_guard lock(gLock);
            gThreadsById[t.id] = t.kthread;
        }

        ctx = PPCContext{};
        ctx.fpscr.csr = ctx.fpscr.getcsr();  // see main.cpp: csr must start from the host's float mode
        ctx.r1.u64 = t.stackBase + t.stackSize - 0x100;
        ctx.r13.u64 = t.pcr;
        return t;
    }

    namespace
    {
        std::mutex gContextsLock;
        std::unordered_map<uint32_t, PPCContext*> gContexts;  // thread id -> its context, for ReportPositions
    }

    void BindCurrentThread(const GuestThread& thread, PPCContext* ctx)
    {
        tCurrent = thread;
        tContext = ctx;
        if (ctx) NoteGuestThread(thread.id);
        importstats::tGuestThread = ctx ? thread.id : 0;
        std::lock_guard lock(gContextsLock);
        if (ctx) gContexts[thread.id] = ctx; else gContexts.erase(thread.id);
    }

    // NFSC_WATCH_CHANGE=address: polls a guest word and, on the first changes, logs every thread's
    // last return address, to find who writes it.
    void StartChangeWatch()
    {
        const char* text = std::getenv("NFSC_WATCH_CHANGE");
        if (!text) return;
        uint32_t address = uint32_t(std::strtoul(text, nullptr, 16));
        std::thread([address] {
            // The word is usually in memory the game allocates during startup: wait for that first.
            std::this_thread::sleep_for(std::chrono::seconds(15));
            uint32_t last = guest::load32(address);
            for (int reports = 0; reports < 20;)
            {
                uint32_t now = guest::load32(address);
                if (now != last)
                {
                    std::string who;
                    {
                        std::lock_guard lock(gContextsLock);
                        for (auto& [id, ctx] : gContexts)
                        {
                            char buf[32];
                            std::snprintf(buf, sizeof buf, " t%u:%08X", id, uint32_t(ctx->lr));
                            who += buf;
                        }
                    }
                    log("watch-change: [%08X] %08X -> %08X;%s", address, last, now, who.c_str());
                    last = now;
                    reports++;
                }
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
        }).detach();
    }

    // Logs where every guest thread is: its last return address and stack chain. The registers are
    // read while the thread runs, so a busy thread's chain can be torn; a blocked thread's is exact.
    // NFSC_SAMPLE_THREAD=id: samples that thread's call chain every 5 ms and, every 10 s, logs the
    // most common chains, to see what a looping thread actually spends its frames on.
    // NFSC_SAMPLE_THREAD=id[,id...]: samples those threads' call chains every millisecond and, every
    // 10 s, logs each thread's most common chains (leaving out chains in NFSC_SAMPLE_SKIP, comma-
    // separated return addresses, such as a GPU wait), to see what looping threads spend time on.
    // Samples since the last frame, for SamplerFrameEnd (a slow frame's dominant chains).
    std::mutex gFrameSamplesLock;
    std::atomic<uint64_t> gSamplerTicks{ 0 };
    std::unordered_map<uint32_t, std::unordered_map<std::string, uint32_t>> gFrameSamples;

    void SamplerFrameEnd(double frameMs)
    {
        std::lock_guard lock(gFrameSamplesLock);
        static uint64_t lastTicks = 0, lastFaults = 0, lastFaultNs = 0;
        uint64_t ticks = gSamplerTicks.load(), faults, faultNs;
        gpu::d3d12::FaultTotals(faults, faultNs);
        if (frameMs >= 250)
        {
            // Sampler ticks: about one per ms when the process runs normally; few means everything stalled.
            log("hitch: %.0f ms frame: %llu sampler ticks, %llu watched-memory faults taking %.0f ms", frameMs,
                (unsigned long long)(ticks - lastTicks), (unsigned long long)(faults - lastFaults),
                double(faultNs - lastFaultNs) / 1e6);
            for (auto& [id, chains] : gFrameSamples)
            {
                std::vector<std::pair<uint32_t, const std::string*>> top;
                for (auto& [chain, n] : chains) top.push_back({ n, &chain });
                std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.first > b.first; });
                for (size_t i = 0; i < top.size() && i < 3; i++)
                    log("hitch:   thread %u %4u x %s", id, top[i].first, top[i].second->c_str());
            }
        }
        gFrameSamples.clear();
        lastTicks = ticks; lastFaults = faults; lastFaultNs = faultNs;
    }

    void StartSampler()
    {
        const char* text = std::getenv("NFSC_SAMPLE_THREAD");
        if (!text) return;
        std::vector<uint32_t> ids;
        for (const char* p = text; *p;)
        {
            char* end;
            ids.push_back(uint32_t(std::strtoul(p, &end, 10)));
            p = *end == ',' ? end + 1 : end;
            if (end == p && *p) break;
        }
        std::vector<std::string> skip;
        if (const char* s = std::getenv("NFSC_SAMPLE_SKIP"))
        {
            std::string all = s;
            for (size_t a = 0; a < all.size();)
            {
                size_t b = all.find(',', a);
                if (b == std::string::npos) b = all.size();
                skip.push_back(all.substr(a, b - a));
                a = b + 1;
            }
        }
        std::thread([ids, skip] {
            std::unordered_map<uint32_t, std::unordered_map<std::string, uint32_t>> counts;
            auto last = std::chrono::steady_clock::now();
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                gSamplerTicks++;
                {
                    std::lock_guard lock(gContextsLock);
                    for (uint32_t id : ids)
                    {
                        auto it = gContexts.find(id);
                        if (it == gContexts.end()) continue;
                        char buf[16];
                        std::snprintf(buf, sizeof buf, "%08X", uint32_t(it->second->lr));
                        std::string chain = buf + guest::Backtrace(it->second->r1.u32, 10);
                        if (id < 64)
                            if (const char* in = importstats::gCurrentImport[id].load(std::memory_order_relaxed))
                                chain = std::string("[") + in + "] " + chain;
                        {
                            std::lock_guard frameLock(gFrameSamplesLock);
                            gFrameSamples[id][chain]++;
                        }
                        bool skipped = false;
                        for (auto& k : skip) if (chain.find(k) != std::string::npos) { skipped = true; break; }
                        counts[id][skipped ? std::string("(skipped)") : chain]++;
                    }
                }
                if (std::chrono::steady_clock::now() - last < std::chrono::seconds(10)) continue;
                last = std::chrono::steady_clock::now();
                for (auto& [id, perThread] : counts)
                {
                    std::vector<std::pair<uint32_t, std::string>> top;
                    for (auto& [chain, n] : perThread) top.push_back({ n, chain });
                    std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.first > b.first; });
                    for (size_t i = 0; i < top.size() && i < 25; i++)
                        log("sample: thread %u %5u x %s", id, top[i].first, top[i].second.c_str());
                }
                counts.clear();
            }
        }).detach();
    }

    // NFSC_SNAPSHOT=start-end@t1,t2,t3 (hex addresses, seconds): copies that guest range at three times
    // and logs the words that changed between t1 and t2 but not between t2 and t3, i.e. state that
    // moved while the game was loading and then froze: candidates for what a stalled game waits on.
    void StartSnapshot()
    {
        const char* text = std::getenv("NFSC_SNAPSHOT");
        if (!text) return;
        uint32_t start = 0, end = 0; unsigned t1 = 0, t2 = 0, t3 = 0;
        if (std::sscanf(text, "%x-%x@%u,%u,%u", &start, &end, &t1, &t2, &t3) != 5 || end <= start) return;
        std::thread([=] {
            auto began = std::chrono::steady_clock::now();
            auto copyAt = [&](unsigned seconds) {
                std::this_thread::sleep_until(began + std::chrono::seconds(seconds));
                std::vector<uint32_t> words((end - start) / 4);
                for (size_t i = 0; i < words.size(); i++) words[i] = guest::load32(start + uint32_t(i) * 4);
                return words;
            };
            auto a = copyAt(t1), b = copyAt(t2), c = copyAt(t3);
            size_t found = 0;
            for (size_t i = 0; i < a.size() && found < 2000; i++)
                if (a[i] != b[i] && b[i] == c[i])
                {
                    log("snapshot: [%08X] %08X -> %08X (then unchanged)", start + uint32_t(i) * 4, a[i], b[i]);
                    found++;
                }
            log("snapshot: %zu words changed between %us and %us and then stayed put until %us", found, t1, t2, t3);
        }).detach();
    }

    void ReportPositions()
    {
        std::lock_guard lock(gContextsLock);
        for (auto& [id, ctx] : gContexts)
            log("where: thread %u at %08X%s", id, uint32_t(ctx->lr), guest::Backtrace(ctx->r1.u32, 12).c_str());
    }
    PPCContext* CurrentContext() { return tContext; }
    uint32_t CurrentThreadObject() { return tCurrent.kthread; }
    uint32_t CurrentThreadId() { return tCurrent.id; }

    [[noreturn]] void ExitCurrentThread(uint32_t exitCode)
    {
        throw ThreadExit{ exitCode };
    }

    // Sleep/yield counts per thread, for the status report: a thread that never waits on an object but
    // keeps sleeping or yielding is usually polling for something.
    namespace
    {
        std::mutex gActivityLock;
        std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> gActivity;  // thread -> (sleeps, yields)
    }

    void CountSleep(bool yield)
    {
        std::lock_guard lock(gActivityLock);
        auto& a = gActivity[CurrentThreadId()];
        (yield ? a.second : a.first)++;
    }

    void ReportActivity()
    {
        std::lock_guard lock(gActivityLock);
        for (auto& [thread, a] : gActivity)
            if (a.first || a.second)
                log("activity: thread %u slept %llu times and yielded %llu times in the last 10 s", thread,
                    (unsigned long long)a.first, (unsigned long long)a.second);
        gActivity.clear();
    }

    uint32_t LookupThreadById(uint32_t id)
    {
        std::lock_guard lock(gLock);
        auto it = gThreadsById.find(id);
        return it == gThreadsById.end() ? 0 : it->second;
    }

    // Runs a guest function on a new host thread until it returns or calls ExTerminateThread.
    void StartThread(GuestThread thread, std::unique_ptr<PPCContext> ctx, PPCFunc* entry, bool suspended,
                     std::shared_ptr<std::atomic<bool>> resume)
    {
        uint8_t* base = guest::base();
        std::thread([thread, ctx = std::move(ctx), entry, base, suspended, resume]() mutable {
            BindCurrentThread(thread, ctx.get());
            if (suspended)
                while (!resume->load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ctx->fpscr.csr = ctx->fpscr.getcsr();
            uint32_t code = 0;
            try
            {
                entry(*ctx, base);
                code = ctx->r3.u32;
            }
            catch (const ThreadExit& e)
            {
                code = e.code;
            }
            log("thread %u exited (code 0x%X)", thread.id, code);
            BindCurrentThread(thread, nullptr);
            Signal(thread.kthread);
        }).detach();
    }
}

using namespace nfsc;
using namespace nfsc::kernel;

namespace
{
    std::mutex gSuspendLock;
    std::unordered_map<uint32_t, std::shared_ptr<std::atomic<bool>>> gSuspended;  // KTHREAD -> resume flag

    void resumeThread(uint32_t kthread)
    {
        std::lock_guard lock(gSuspendLock);
        auto it = gSuspended.find(kthread);
        if (it != gSuspended.end())
        {
            it->second->store(true);
            gSuspended.erase(it);
        }
    }
}

// NTSTATUS ExCreateThread(HANDLE* Handle, DWORD StackSize, DWORD* ThreadId, void* XapiThreadStartup,
//                         void* StartAddress, void* StartContext, DWORD CreationFlags)
// With XapiThreadStartup set, the thread runs XapiThreadStartup(StartAddress, StartContext), which
// is how the game's runtime library wraps thread entry points. Otherwise StartAddress(StartContext).
PPC_FUNC(__imp__ExCreateThread)
{
    NFSC_IMPORT_CALL(ExCreateThread);
    guest::setBase(base);
    uint32_t handlePtr = ctx.r3.u32, stackSize = ctx.r4.u32, idPtr = ctx.r5.u32;
    uint32_t xapiStartup = ctx.r6.u32, start = ctx.r7.u32, startContext = ctx.r8.u32, flags = ctx.r9.u32;
    bool suspended = flags & 1;  // CREATE_SUSPENDED

    auto child = std::make_unique<PPCContext>();
    GuestThread t = SetupThread(*child, stackSize);
    // The top byte of the creation flags is a processor affinity mask (as Xenia reads it).
    if (uint32_t mask = flags >> 24)
    {
        uint8_t cpu = uint8_t(__builtin_ctz(mask));
        if (cpu < 6) guest::base()[t.pcr + 0x10C] = cpu;
    }
    uint32_t entryAddress = xapiStartup ? xapiStartup : start;
    if (xapiStartup)
    {
        child->r3.u64 = start;
        child->r4.u64 = startContext;
    }
    else
    {
        child->r3.u64 = startContext;
    }

    PPCFunc* entry = PPC_LOOKUP_FUNC(base, entryAddress);
    if (!entry)
    {
        log("ExCreateThread: no recompiled function at 0x%08X", entryAddress);
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }

    t.handle = CreateHandle(t.kthread);
    if (handlePtr) guest::store32(handlePtr, t.handle);
    if (idPtr) guest::store32(idPtr, t.id);

    auto resume = std::make_shared<std::atomic<bool>>(!suspended);
    if (suspended)
    {
        std::lock_guard lock(gSuspendLock);
        gSuspended[t.kthread] = resume;
    }
    log("thread %u created: entry 0x%08X (start 0x%08X, context 0x%08X)%s", t.id, entryAddress, start, startContext,
        suspended ? ", suspended" : "");
    StartThread(t, std::move(child), entry, suspended, resume);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// void ExTerminateThread(NTSTATUS ExitStatus)
PPC_FUNC(__imp__ExTerminateThread)
{
    NFSC_IMPORT_CALL(ExTerminateThread);
    ExitCurrentThread(ctx.r3.u32);
}

// NTSTATUS NtResumeThread(HANDLE Thread, DWORD* SuspendCount)
PPC_FUNC(__imp__NtResumeThread)
{
    NFSC_IMPORT_CALL(NtResumeThread);
    guest::setBase(base);
    auto object = ResolveHandle(ctx.r3.u32);
    if (!object) { ctx.r3.u64 = STATUS_INVALID_HANDLE; return; }
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, 1);
    resumeThread(*object);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// ULONG KeResumeThread(KTHREAD* Thread)
PPC_FUNC(__imp__KeResumeThread)
{
    NFSC_IMPORT_CALL(KeResumeThread);
    resumeThread(ctx.r3.u32);
    ctx.r3.u64 = 1;
}

// Suspending a running thread isn't supported yet; report success so the game carries on.
PPC_FUNC(__imp__NtSuspendThread)
{
    NFSC_IMPORT_CALL(NtSuspendThread);
    guest::setBase(base);
    log("NtSuspendThread: not supported, ignored");
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, 0);
    ctx.r3.u64 = STATUS_SUCCESS;
}

namespace
{
    // A guest thread that only ever yields (polling a flag) can starve the threads it waits for on a
    // PC with fewer cores than it has spinning threads. Every 64th yield in a row sleeps briefly.
    thread_local uint32_t tYieldsInARow = 0;
    void guestYield()
    {
        if (++tYieldsInARow % 64 == 0)
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        else
            std::this_thread::yield();
    }
}

// NTSTATUS KeDelayExecutionThread(MODE WaitMode, BOOLEAN Alertable, LARGE_INTEGER* Interval)
namespace
{
    // Sleeps for the guest's interval with a high-resolution waitable timer (not limited to the
    // system timer's period, which Windows may raise for a background process).
    void PreciseSleep100ns(int64_t ticks)
    {
#if defined(_WIN32)
        thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (timer)
        {
            LARGE_INTEGER due;
            due.QuadPart = -ticks;  // relative, in 100 ns
            if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
            {
                WaitForSingleObject(timer, INFINITE);
                return;
            }
        }
#endif
        std::this_thread::sleep_for(std::chrono::nanoseconds(ticks * 100));
    }
}

PPC_FUNC(__imp__KeDelayExecutionThread)
{
    NFSC_IMPORT_CALL(KeDelayExecutionThread);
    guest::setBase(base);
    auto interval = ReadTimeout(ctx.r5.u32);
    int64_t ticks = interval ? (*interval < 0 ? -*interval : 0) : 0;
    CountSleep(ticks == 0);
    if (ticks == 0)
        guestYield();
    else
    {
        tYieldsInARow = 0;
        PreciseSleep100ns(ticks);
    }
    ctx.r3.u64 = STATUS_SUCCESS;
}

PPC_FUNC(__imp__NtYieldExecution)
{
    NFSC_IMPORT_CALL(NtYieldExecution);
    CountSleep(true);
    guestYield();
    ctx.r3.u64 = STATUS_SUCCESS;
}

// Priorities and affinity: accepted and ignored; the host scheduler decides.
PPC_FUNC(__imp__KeSetBasePriorityThread) { NFSC_IMPORT_CALL(KeSetBasePriorityThread); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__KeQueryBasePriorityThread) { NFSC_IMPORT_CALL(KeQueryBasePriorityThread); ctx.r3.u64 = 0; }
// KeSetAffinityThread(KTHREAD* thread, KAFFINITY affinity, KAFFINITY* previous): moves the thread "onto"
// the lowest CPU in the mask by changing the processor number in its KPCR. The host scheduler still
// decides where it runs, but code that reads the processor number (KPCR + 0x10C) sees the right CPU:
// XAudio's workers meet at a barrier where each sets the byte for its own CPU.
PPC_FUNC(__imp__KeSetAffinityThread)
{
    NFSC_IMPORT_CALL(KeSetAffinityThread);
    uint32_t kthread = ctx.r3.u32, affinity = ctx.r4.u32, previousPtr = ctx.r5.u32;
    uint32_t pcr = kthread - 0x1000;
    if (kthread < 0x7E000000 + 0x1000 || kthread >= 0x7F000000)
    {
        ctx.r3.u64 = 0xC0000008;  // STATUS_INVALID_HANDLE
        return;
    }
    uint8_t& processor = guest::base()[pcr + 0x10C];
    if (previousPtr) guest::store32(previousPtr, 1u << processor);
    if (affinity)
    {
        uint8_t cpu = uint8_t(__builtin_ctz(affinity));
        if (cpu < 6)
        {
            static int logged = 0;
            if (logged++ < 20) log("thread %u: affinity 0x%X, now on CPU %u", guest::load32(kthread + 0x14C), affinity, cpu);
            processor = cpu;
        }
    }
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__KeSetDisableBoostThread) { NFSC_IMPORT_CALL(KeSetDisableBoostThread); ctx.r3.u64 = 0; }

// NTSTATUS ObLookupThreadByThreadId(DWORD ThreadId, KTHREAD** Thread)
PPC_FUNC(__imp__ObLookupThreadByThreadId)
{
    NFSC_IMPORT_CALL(ObLookupThreadByThreadId);
    guest::setBase(base);
    uint32_t kthread = LookupThreadById(ctx.r3.u32);
    if (!kthread) { ctx.r3.u64 = STATUS_INVALID_PARAMETER; return; }
    guest::store32(ctx.r4.u32, kthread);
    ctx.r3.u64 = STATUS_SUCCESS;
}
