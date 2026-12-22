// Per-thread CPU use every 10 s (logged with the frame rate), to see which threads use the frame time.
// Lists every thread in the process; threads that run guest code are named by their guest thread id.
#include "thread_cpu.h"
#include "../log.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <tlhelp32.h>

namespace nfsc::kernel
{
    namespace
    {
        std::mutex gLock;
        std::unordered_map<DWORD, uint32_t> gGuestIds;  // host thread id -> guest thread id
        std::unordered_map<DWORD, uint64_t> gLastTimes;  // host thread id -> kernel+user time (100 ns)

        uint64_t threadTime(DWORD id)
        {
            HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
            if (!h) return 0;
            FILETIME c, e, k, u;
            uint64_t t = 0;
            if (GetThreadTimes(h, &c, &e, &k, &u))
                t = ((uint64_t(k.dwHighDateTime) << 32) | k.dwLowDateTime) + ((uint64_t(u.dwHighDateTime) << 32) | u.dwLowDateTime);
            CloseHandle(h);
            return t;
        }
    }

    void NoteGuestThread(uint32_t guestId)
    {
        std::lock_guard lock(gLock);
        gGuestIds[GetCurrentThreadId()] = guestId;
    }

    void ReportThreadCpu(double seconds)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return;
        DWORD pid = GetCurrentProcessId();
        std::vector<std::pair<double, DWORD>> use;
        THREADENTRY32 te{};
        te.dwSize = sizeof(te);
        std::lock_guard lock(gLock);
        std::unordered_map<DWORD, uint64_t> now;
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        {
            if (te.th32OwnerProcessID != pid) continue;
            uint64_t t = threadTime(te.th32ThreadID);
            now[te.th32ThreadID] = t;
            auto it = gLastTimes.find(te.th32ThreadID);
            if (it != gLastTimes.end() && t > it->second)
                use.push_back({ double(t - it->second) / 1e7 / seconds * 100.0, te.th32ThreadID });
        }
        CloseHandle(snap);
        gLastTimes = std::move(now);
        std::sort(use.begin(), use.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::string text;
        double total = 0;
        for (auto& [pct, id] : use) total += pct;
        for (size_t i = 0; i < use.size() && i < 10; i++)
        {
            char buf[64];
            auto g = gGuestIds.find(use[i].second);
            if (g != gGuestIds.end()) std::snprintf(buf, sizeof buf, " guest%u=%.0f%%", g->second, use[i].first);
            else std::snprintf(buf, sizeof buf, " host%lu=%.0f%%", (unsigned long)use[i].second, use[i].first);
            text += buf;
        }
        log("cpu: %.0f%% of one core in total; busiest threads:%s", total, text.c_str());
    }
}
#else
namespace nfsc::kernel
{
    void NoteGuestThread(uint32_t) {}
    void ReportThreadCpu(double) {}
}
#endif
