#include <cstdio>
#include <string>
#include <mutex>
#include <deque>
#include "import_stats.h"
#include "log.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <unordered_map>
#include <vector>

namespace nfsc::importstats
{
    namespace { std::atomic<Counter*> gHead{nullptr}; }

    Counter::Counter(const char* n) : name(n)
    {
        next = gHead.load();
        while (!gHead.compare_exchange_weak(next, this)) {}
    }

    void Start()
    {
        const char* flag = std::getenv("NFSC_IMPORT_STATS");
        if (!flag || flag[0] == '0') return;
        std::thread([] {
            std::unordered_map<Counter*, uint64_t> last;
            std::unordered_map<Counter*, uint64_t> lastNs[3];
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(10));
                std::vector<std::pair<uint64_t, Counter*>> deltas;
                for (Counter* c = gHead.load(); c; c = c->next)
                {
                    uint64_t now = c->calls.load(std::memory_order_relaxed);
                    uint64_t d = now - last[c];
                    last[c] = now;
                    if (d) deltas.push_back({ d, c });
                }
                std::sort(deltas.begin(), deltas.end(), [](auto& a, auto& b) { return a.first > b.first; });
                std::string line;
                for (size_t i = 0; i < deltas.size() && i < 30; i++)
                {
                    char buf[96];
                    std::snprintf(buf, sizeof buf, " %s=%llu", deltas[i].second->name, (unsigned long long)deltas[i].first);
                    line += buf;
                }
                log("imports in the last 10 s:%s", line.c_str());
                // Time inside imports, per guest thread: what the main thread (1) and thread 2 wait on.
                for (int t = 0; t < 3; t++)
                {
                    std::vector<std::pair<uint64_t, Counter*>> times;
                    for (Counter* c = gHead.load(); c; c = c->next)
                    {
                        uint64_t now = c->ns[t].load(std::memory_order_relaxed);
                        uint64_t d = now - lastNs[t][c];
                        lastNs[t][c] = now;
                        if (d >= 1000000) times.push_back({ d, c });
                    }
                    std::sort(times.begin(), times.end(), [](auto& a, auto& b) { return a.first > b.first; });
                    std::string text;
                    for (size_t i = 0; i < times.size() && i < 10; i++)
                    {
                        char buf[96];
                        std::snprintf(buf, sizeof buf, " %s=%.0fms", times[i].second->name, double(times[i].first) / 1e6);
                        text += buf;
                    }
                    static const char* who[3] = { "thread 1", "thread 2", "other threads" };
                    if (!text.empty()) log("import time in the last 10 s, %s:%s", who[t], text.c_str());
                    // Single calls of 100 ms or more: what a thread was blocked in during a hitch.
                    std::string longest;
                    for (Counter* c = gHead.load(); c; c = c->next)
                    {
                        uint64_t m = c->maxNs[t].exchange(0, std::memory_order_relaxed);
                        if (m >= 100000000)
                        {
                            char buf[96];
                            std::snprintf(buf, sizeof buf, " %s=%.0fms", c->name, double(m) / 1e6);
                            longest += buf;
                        }
                    }
                    if (!longest.empty()) log("longest import calls in the last 10 s, %s:%s", who[t], longest.c_str());
                }
            }
        }).detach();
    }
}

void nfsc::importstats::NoteSlowInPass(const char* name, uint64_t ns)
{
    static std::atomic<int> logged{ 0 };
    if (logged++ < 60) nfsc::log("audio mixer: %s took %.1f ms inside a mixer pass", name, double(ns) / 1e6);
}

// Recompiled functions' call counters (runtime/trace_prologue.h).
namespace
{
    struct FunctionEntry { const char* name; unsigned* count; };
    std::mutex gFunctionsLock;
    std::deque<unsigned> gFunctionCounts;    // stable addresses
    std::vector<FunctionEntry> gFunctions;

    void stoppedReporter(long after)
    {
        std::this_thread::sleep_for(std::chrono::seconds(after));
        std::vector<unsigned> last, previousDelta;
        for (int window = 0;; window++)
        {
            std::vector<FunctionEntry> functions;
            {
                std::lock_guard lock(gFunctionsLock);
                functions = gFunctions;
            }
            std::vector<unsigned> delta(functions.size());
            last.resize(functions.size(), 0);
            for (size_t i = 0; i < functions.size(); i++)
            {
                unsigned now = *functions[i].count;
                delta[i] = now - last[i];
                last[i] = now;
            }
            if (window > 0)
            {
                std::string line;
                int n = 0;
                for (size_t i = 0; i < previousDelta.size() && n < 150; i++)
                    if (previousDelta[i] && !delta[i])
                    {
                        line += ' '; line += functions[i].name + 7;  // without "__imp__"
                        char buf[16]; std::snprintf(buf, sizeof buf, "(%u)", previousDelta[i]); line += buf;
                        n++;
                    }
                if (n) nfsc::log("stopped running in the last 10 s (%d, with calls in the 10 s before):%s", n, line.c_str());
            }
            previousDelta = delta;
            std::this_thread::sleep_for(std::chrono::seconds(10));
        }
    }
}

// The first call of each recompiled function. NFSC_TRACE_FIRST_CALLS=seconds logs each function that
// runs for the first time after that many seconds, with the time it did.
extern "C" unsigned* nfsc_register_function(const char* name)
{
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    static const long after = [] { const char* v = std::getenv("NFSC_TRACE_FIRST_CALLS"); return v ? std::atol(v) : -1L; }();
    static std::once_flag reporter;
    std::call_once(reporter, [] {
        if (const char* v = std::getenv("NFSC_TRACE_STOPPED")) std::thread(stoppedReporter, std::atol(v)).detach();
    });
    unsigned* count;
    {
        std::lock_guard lock(gFunctionsLock);
        gFunctionCounts.push_back(0);
        count = &gFunctionCounts.back();
        gFunctions.push_back({ name, count });
    }
    static std::atomic<int> logged{0};
    if (after >= 0)
    {
        double t = duration<double>(steady_clock::now() - start).count();
        if (t >= double(after) && logged.fetch_add(1) < 30000) nfsc::log("first: %.2f %s", t, name);
    }
    return count;
}
