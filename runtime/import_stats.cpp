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
            }
        }).detach();
    }
}

// First calls of recompiled functions (runtime/trace_prologue.h). NFSC_TRACE_FIRST_CALLS=seconds logs
// each function that runs for the first time after that many seconds, with the time it did.
extern "C" void nfsc_first_call(const char* name)
{
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    static const long after = [] { const char* v = std::getenv("NFSC_TRACE_FIRST_CALLS"); return v ? std::atol(v) : -1L; }();
    static std::atomic<int> logged{0};
    if (after < 0) return;
    double t = duration<double>(steady_clock::now() - start).count();
    if (t < double(after) || logged.fetch_add(1) >= 30000) return;
    nfsc::log("first: %.2f %s", t, name);
}
