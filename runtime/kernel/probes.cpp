// Probes: wrappers around a few recompiled game functions, for finding where the game is stuck.
//
// XenonRecomp emits each function as a weak symbol (sub_XXXXXXXX) aliasing its implementation
// (__imp__sub_XXXXXXXX), so defining sub_XXXXXXXX here replaces it everywhere, indirect calls included.
// The wrappers only count calls by return address (ctx.lr) and then run the original.
//
// sub_829246D0 and sub_826D2738 are the game's "yield or sleep" helpers (they call NtYieldExecution
// or KeDelayExecutionThread); counting their callers shows which polling loop a busy thread is in.
#include "guest.h"
#include "../log.h"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

extern "C" PPC_FUNC(__imp__sub_829246D0);
extern "C" PPC_FUNC(__imp__sub_826D2738);

namespace
{
    std::mutex gLock;
    std::unordered_map<uint64_t, uint64_t> gCallers;  // (helper << 32 | return address) -> calls

    void hit(uint32_t helper, uint32_t returnAddress)
    {
        std::lock_guard lock(gLock);
        gCallers[(uint64_t(helper) << 32) | returnAddress]++;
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
        for (size_t i = 0; i < top.size() && i < 6; i++)
            log("probe: yield helper 0x%08X called %llu times from 0x%08X in the last 10 s",
                uint32_t(top[i].first >> 32), (unsigned long long)top[i].second, uint32_t(top[i].first));
    }
}

PPC_FUNC(sub_829246D0)
{
    hit(0x829246D0, ctx.lr);
    __imp__sub_829246D0(ctx, base);
}

PPC_FUNC(sub_826D2738)
{
    hit(0x826D2738, ctx.lr);
    __imp__sub_826D2738(ctx, base);
}
