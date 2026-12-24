// Probes: wrappers around a few recompiled game functions, for finding where the game is stuck.
//
// XenonRecomp emits each function as a weak symbol (sub_XXXXXXXX) aliasing its implementation
// (__imp__sub_XXXXXXXX), so defining sub_XXXXXXXX here replaces it everywhere, indirect calls included.
// The wrappers only count calls by return address (ctx.lr) and then run the original.
//
// The ones wrapped are the game's yield and sleep functions; counting their callers shows which
// polling loop a busy thread is in. Off unless NFSC_PROBES=1 (the count takes a global lock on calls
// that run hundreds of thousands of times per 10 s, the audio mixer's among them). NFSC_MIXER_DUMP=1
// also logs the mixer objects every 5 s; that ran on the mixer thread and made it miss frames.
#include "guest.h"
#include "threads.h"
#include "../log.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <cstdio>
#include <cstdlib>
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
    X(826DB3D0) /* D3D: write an indirect-buffer call into the ring */ \
    X(826B5468) /* audio mixer: a voice ran short of decoded data */ \
    X(826A5558) /* sound list update (indirect; calls sub_826A7D38) */ \
    X(826A7938) /* sound: stop request on a handle */ \
    X(826A7BB0) /* sound list operation (indirect) */ \
    X(826A7D38) /* sound list operation */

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

    bool probesOn()
    {
        static const bool on = [] { const char* e = std::getenv("NFSC_PROBES"); return e && *e == '1'; }();
        return on;
    }

    bool mixerDumpOn()
    {
        static const bool on = [] { const char* e = std::getenv("NFSC_MIXER_DUMP"); return e && *e == '1'; }();
        return on;
    }

    void hit(uint32_t helper, uint32_t returnAddress, uint32_t sp, uint8_t* base)
    {
        if (!probesOn()) return;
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

namespace
{
    // Every 5 s, describe the mixer object handed to sub_826B5468 and its XMA voices.
    void describeMixer(uint32_t m)
    {
        using namespace nfsc;
        static std::mutex lock;
        static std::unordered_map<uint32_t, uint64_t> last;
        uint64_t now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        {
            std::lock_guard g(lock);
            if (now - last[m] < 5) return;
            last[m] = now;
        }
        std::string head;
        char buf[64];
        for (uint32_t o = 0; o < 96; o += 4)
        {
            snprintf(buf, sizeof(buf), " %08X", guest::load32(m + o));
            head += buf;
        }
        log("mixer: 0x%08X:%s", m, head.c_str());
        uint32_t voices = guest::load32(m + 52), count = guest::load32(m + 68);
        for (uint32_t i = 0; i < count && i < 6 && voices; i++)
        {
            uint32_t v = voices + i * 24;
            uint32_t ctxPtr = guest::load32(v);
            log("mixer:   voice %u: ctx 0x%08X pos %u channels %u remaining %u, raw %08X %08X %08X %08X %08X %08X", i,
                ctxPtr ? guest::load32(ctxPtr) : 0, guest::load32(v + 8), unsigned(guest::base()[v + 12]), guest::load32(v + 16),
                guest::load32(v), guest::load32(v + 4), guest::load32(v + 8), guest::load32(v + 12),
                guest::load32(v + 16), guest::load32(v + 20));
        }
    }
}

#define NFSC_WRAP(a)                       \
    PPC_FUNC(sub_##a)                      \
    {                                      \
        hit(0x##a, ctx.lr, ctx.r1.u32, base);              \
        if (0x##a == 0x826B5468 && mixerDumpOn()) describeMixer(ctx.r3.u32); \
        __imp__sub_##a(ctx, base);         \
    }
NFSC_PROBES(NFSC_WRAP)

// Workaround: when a career starts, the game asks a sound to stop and then waits in sub_8225E220
// until the sound leaves the active list. With the silent XMA stand-in the mixer never reports the
// voice as finished, so the wait never ends. After about two seconds of polling from that loop the
// sound is reported as stopped; the game's own sound update removes it from the list afterwards.
extern "C" PPC_FUNC(__imp__sub_826A7AC0);
PPC_FUNC(sub_826A7AC0)
{
    // Timed per handle (the wait loop's 1 ms sleeps can each take far longer on some hosts).
    static thread_local std::unordered_map<uint32_t, std::chrono::steady_clock::time_point> firstPoll;
    uint32_t handle = ctx.r3.u32;
    bool fromStopWait = ctx.lr == 0x8225E278;
    __imp__sub_826A7AC0(ctx, base);
    if (!fromStopWait) return;
    if (ctx.r3.u8 != 0) { firstPoll.erase(handle); return; }
    auto now = std::chrono::steady_clock::now();
    auto [it, added] = firstPoll.try_emplace(handle, now);
    if (now - it->second >= std::chrono::seconds(2))
    {
        // Take the sound off the game's active list too (singly linked through +80 of each entry, the
        // handle at +60), so whatever is waiting for its slot (such as a race intro's audio) gets it.
        bool unlinked = false;
        uint32_t link = 0x82FF2B4C;
        for (int guard = 0; guard < 1024; guard++)
        {
            uint32_t next = PPC_LOAD_U32(link);
            if (!next) break;
            if (PPC_LOAD_U32(next - 80 + 60) == handle)
            {
                PPC_STORE_U32(link, PPC_LOAD_U32(next));
                unlinked = true;
                break;
            }
            link = next;
        }
        nfsc::log("sound: handle 0x%08X still playing 2 s after a stop request; treating it as stopped%s", handle,
                  unlinked ? " (removed from the active list)" : " (not found in the active list)");
        firstPoll.erase(it);
        ctx.r3.u64 = 1;
    }
}

// Debug: the career loader advances a state counter at +988 of its object (sub_825D19A0). Log each
// state change, to see how far loading gets and where it stops.
extern "C" PPC_FUNC(__imp__sub_825D1C98);
PPC_FUNC(sub_825D1C98)
{
    static std::mutex lock;
    static std::unordered_map<uint32_t, uint32_t> states;
    uint32_t object = ctx.r3.u32;
    __imp__sub_825D1C98(ctx, base);
    uint32_t state = PPC_LOAD_U32(object + 988);
    std::lock_guard g(lock);
    auto [it, added] = states.try_emplace(object, state);
    if (added || it->second != state)
    {
        nfsc::log("loader: object 0x%08X state %u -> %u", object, added ? 0xFFFFFFFFu : it->second, state);
        it->second = state;
    }
}

// Debug: the game's per-frame task list (sub_82448338 calls vtable slot 4 of each object in it:
// count at +4, object pointers from +8). Log the objects' vtables whenever the set changes, to see
// which game tasks are active while loading and after it stalls.
extern "C" PPC_FUNC(__imp__sub_82448338);
PPC_FUNC(sub_82448338)
{
    uint32_t list = ctx.r3.u32;
    {
        static std::mutex lock;
        static std::string last;
        uint32_t count = PPC_LOAD_U32(list + 4);
        std::string now;
        char buf[24];
        for (uint32_t i = 0; i < count && i < 32; i++)
        {
            uint32_t object = PPC_LOAD_U32(list + 8 + i * 4);
            std::snprintf(buf, sizeof buf, " %08X", object ? PPC_LOAD_U32(object) : 0);
            now += buf;
        }
        std::lock_guard g(lock);
        if (now != last)
        {
            nfsc::log("tasks: list 0x%08X, %u active, vtables:%s", list, count, now.c_str());
            last = now;
        }
    }
    __imp__sub_82448338(ctx, base);
}

// Debug: the race-start step that leads to the cutscene's reverb file (sub_82538888). Log the state it
// branches on, and what its 20-second wait helper (sub_8217D6E0) returns and how long it takes.
extern "C" PPC_FUNC(__imp__sub_82538888);
PPC_FUNC(sub_82538888)
{
    static int logged = 0;
    uint32_t self = ctx.r3.u32;
    if (logged < 40)
    {
        logged++;
        nfsc::log("race-start: sub_82538888(0x%08X): [+964] 0x%08X, [+972] 0x%08X, [+984] 0x%08X, [+1121] %u, flag[82C64190] %u",
                  self, PPC_LOAD_U32(self + 964), PPC_LOAD_U32(self + 972), PPC_LOAD_U32(self + 984),
                  unsigned(PPC_LOAD_U8(self + 1121)), unsigned(PPC_LOAD_U8(0x82C64190)));
    }
    __imp__sub_82538888(ctx, base);
}
extern "C" PPC_FUNC(__imp__sub_8217D6E0);
PPC_FUNC(sub_8217D6E0)
{
    static int logged = 0;
    auto start = std::chrono::steady_clock::now();
    uint32_t r3 = ctx.r3.u32, r4 = ctx.r4.u32;
    __imp__sub_8217D6E0(ctx, base);
    if (logged++ < 40)
        nfsc::log("race-start: sub_8217D6E0(r3 0x%08X, r4 0x%08X) -> r3 0x%08X, r11 0x%08X after %lld ms", r3, r4, ctx.r3.u32,
                  ctx.r11.u32, (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}
