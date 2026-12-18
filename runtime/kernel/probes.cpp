// Probes: wrappers around a few recompiled game functions, for finding where the game is stuck.
//
// XenonRecomp emits each function as a weak symbol (sub_XXXXXXXX) aliasing its implementation
// (__imp__sub_XXXXXXXX), so defining sub_XXXXXXXX here replaces it everywhere, indirect calls included.
// The wrappers only count calls by return address (ctx.lr) and then run the original.
//
// The ones wrapped are the game's yield and sleep functions; counting their callers shows which
// polling loop a busy thread is in.
#include "guest.h"
#include "threads.h"
#include "../log.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <vector>

// Functions wrapped here, as (address, name).
#define NFSC_PROBES(X) \
    X(829246D0) /* yield-or-sleep helper */ \
    X(826D2738) /* yield-or-sleep helper */ \
    X(8294ACC0) /* yield (NtYieldExecution) */ \
    X(82943510) /* sleep (KeDelayExecutionThread) */ \
    X(82943548) /* sleep, alertable variant */ \
    X(826E3278) /* the game's vblank handler (called from its GPU interrupt callback) */ \
    X(8250ABE8) /* frame tick: sets the main loop's "go" flag via sub_824E9A80 */ \
    X(824E9A80) /* sets the flag the main loop at 0x824E9768 waits for */ \
    X(826E04E8) /* D3D: suspend (sets device flag 4) */ \
    X(826E0580) /* D3D: resume (clears device flag 4) */ \
    X(826E3A28) /* D3D: worker's timeout path while suspended */ \
    X(82706208) /* D3D: CP interrupt callback (wakes the worker) */ \
    X(82705E70) /* D3D: worker handles an end-of-block marker (pending--) */ \
    X(827063D0) /* D3D: inserts a callback block (pending++) */ \
    X(826DBA88) /* D3D: kick off the command buffer */ \
    X(826DB3D0) /* D3D: write an indirect-buffer call into the ring */

#define NFSC_DECLARE(a) extern "C" PPC_FUNC(__imp__sub_##a);
NFSC_PROBES(NFSC_DECLARE)

namespace
{
    std::mutex gLock;
    std::unordered_map<uint64_t, uint64_t> gCallers;  // (helper << 32 | return address) -> calls

    void backtrace(uint32_t helper, uint32_t returnAddress, uint32_t sp, uint8_t*)
    {
        nfsc::log("probe: first call of sub_%08X from 0x%08X on thread %u, chain:%s", helper, returnAddress,
                  nfsc::kernel::CurrentThreadId(), nfsc::guest::Backtrace(sp).c_str());
    }

    void hit(uint32_t helper, uint32_t returnAddress, uint32_t sp, uint8_t* base)
    {
        bool first;
        {
            std::lock_guard lock(gLock);
            first = gCallers[(uint64_t(helper) << 32) | returnAddress]++ == 0;
        }
        static std::unordered_map<uint64_t, bool> seen;
        static std::mutex seenLock;
        if (first)
        {
            std::lock_guard lock(seenLock);
            if (seen.emplace((uint64_t(helper) << 32) | returnAddress, true).second)
                backtrace(helper, returnAddress, sp, base);
        }
    }
}

namespace nfsc::probes
{
    void Report()
    {
        std::vector<std::pair<uint64_t, uint64_t>> top;
        {
            std::lock_guard lock(gLock);
            top.assign(gCallers.begin(), gCallers.end());
            gCallers.clear();
        }
        std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.second > b.second; });
        for (size_t i = 0; i < top.size() && i < 12; i++)
            log("probe: sub_%08X called %llu times from 0x%08X in the last 10 s",
                uint32_t(top[i].first >> 32), (unsigned long long)top[i].second, uint32_t(top[i].first));
    }
}

#define NFSC_WRAP(a)                       \
    PPC_FUNC(sub_##a)                      \
    {                                      \
        hit(0x##a, ctx.lr, ctx.r1.u32, base);              \
        __imp__sub_##a(ctx, base);         \
    }
NFSC_PROBES(NFSC_WRAP)
