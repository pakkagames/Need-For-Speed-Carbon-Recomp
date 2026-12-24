// Timing of the game's audio mixer (XAudio's thread). When a pass of the mixer takes longer than one
// 5.3 ms audio frame, the render-driver callback submits silence and the voices pause for a frame (no
// audio is lost: see docs/HANDOFF.md). These wrappers measure:
//   sub_826C69E0  one mixer pass (called once per wake by the mixer loop sub_826C6AB0);
//   sub_826B40C8  a scalar per-sample IIR filter loop (r3 = samples), where the mixer was found most
//                 often when it was late.
// The 10 s report (from audio_out's Report) gives the pass count, the slowest pass, how many passes
// went over 5.3 ms, and the filter's calls, samples and time.
#include "guest.h"
#include "../log.h"
#include <string>
#include <cstdio>
#include "../import_stats.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

extern "C" PPC_FUNC(__imp__sub_826C69E0);
extern "C" PPC_FUNC(__imp__sub_826B40C8);

namespace nfsc::audiohooks
{
    namespace
    {
        using clock = std::chrono::steady_clock;
        std::atomic<uint64_t> gPasses{ 0 }, gPassNs{ 0 }, gPassMaxNs{ 0 }, gPassOver{ 0 }, gPassOver2{ 0 };
        std::atomic<uint64_t> gFilterCalls{ 0 }, gFilterSamples{ 0 }, gFilterNs{ 0 }, gFilterMaxNs{ 0 }, gFilterMaxSamples{ 0 };
        thread_local uint64_t tFilterNsInPass = 0;
        std::atomic<uint64_t> gFilterNsInSlowPass{ 0 }, gImportNsInSlowPass{ 0 };

        void noteMax(std::atomic<uint64_t>& m, uint64_t v)
        {
            uint64_t cur = m.load();
            while (v > cur && !m.compare_exchange_weak(cur, v)) {}
        }
        uint64_t ns(clock::time_point a, clock::time_point b) { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count()); }
    }

    void Report()
    {
        uint64_t passes = gPasses.exchange(0);
        if (!passes) return;
        log("audio mixer: %llu passes, average %.2f ms, slowest %.1f ms, %llu over 5.3 ms (%llu over 10 ms; in the slowest: filter %.1f ms, system calls %.1f ms); "
            "filter sub_826B40C8: %llu calls, %llu samples (largest call %llu), %.1f ms in all, slowest call %.2f ms",
            (unsigned long long)passes, gPassNs.exchange(0) / 1e6 / double(passes), gPassMaxNs.exchange(0) / 1e6,
            (unsigned long long)gPassOver.exchange(0), (unsigned long long)gPassOver2.exchange(0), gFilterNsInSlowPass.exchange(0) / 1e6, gImportNsInSlowPass.exchange(0) / 1e6,
            (unsigned long long)gFilterCalls.exchange(0), (unsigned long long)gFilterSamples.exchange(0),
            (unsigned long long)gFilterMaxSamples.exchange(0), gFilterNs.exchange(0) / 1e6, gFilterMaxNs.exchange(0) / 1e6);
    }
}

using namespace nfsc::audiohooks;

PPC_FUNC(sub_826C69E0)
{
    auto t0 = clock::now();
    tFilterNsInPass = 0;
    nfsc::importstats::tImportNsInPass = 0;
    nfsc::importstats::tPassEntryCount = 0;
    nfsc::importstats::tInMixerPass = true;
    __imp__sub_826C69E0(ctx, base);
    nfsc::importstats::tInMixerPass = false;
    uint64_t d = ns(t0, clock::now());
    gPasses++;
    gPassNs += d;
    if (d > gPassMaxNs.load())
    {
        noteMax(gPassMaxNs, d);
        gFilterNsInSlowPass = tFilterNsInPass;
        gImportNsInSlowPass = nfsc::importstats::tImportNsInPass;
        static std::atomic<int> described{ 0 };
        if (d >= 20000000 && described++ < 40)
        {
            std::string text;
            for (int i = 0; i < nfsc::importstats::tPassEntryCount; i++)
            {
                auto& e = nfsc::importstats::tPassEntries[i];
                if (e.ns < 500000) continue;
                char buf[128];
                std::snprintf(buf, sizeof buf, " %s=%.1fms/%u", e.counter->name, e.ns / 1e6, e.calls);
                text += buf;
            }
            nfsc::log("audio mixer: slow pass %.1f ms, system calls:%s", d / 1e6, text.c_str());
        }
    }
    if (d > 5333000) gPassOver++;
    if (d > 10000000) gPassOver2++;
}

PPC_FUNC(sub_826B40C8)
{
    uint32_t samples = ctx.r3.u32;
    auto t0 = clock::now();
    __imp__sub_826B40C8(ctx, base);
    uint64_t d = ns(t0, clock::now());
    tFilterNsInPass += d;
    gFilterCalls++;
    gFilterSamples += samples;
    gFilterNs += d;
    noteMax(gFilterMaxNs, d);
    noteMax(gFilterMaxSamples, samples);
}
