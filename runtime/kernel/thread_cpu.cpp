// Per-thread CPU use every 10 s (logged with the frame rate), to see which threads use the frame time.
// Lists every thread in the process; threads that run guest code are named by their guest thread id.
#include "thread_cpu.h"
#include "../log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>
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

    namespace
    {
        // Watchdog: a thread that only sleeps 1 ms at a time and records its longest wake-up delay.
        // It touches no game locks, so a long delay means the whole process (or machine) stalled.
        std::atomic<uint64_t> gWatchdogMaxUs{ 0 };
        void startWatchdog()
        {
            static bool started = false;
            if (started) return;
            started = true;
            std::thread([] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
                for (;;)
                {
                    auto t0 = std::chrono::steady_clock::now();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
                    uint64_t m = gWatchdogMaxUs.load(std::memory_order_relaxed);
                    if (us > m) gWatchdogMaxUs.store(us, std::memory_order_relaxed);
                }
            }).detach();
        }
        uint64_t fileTime(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
    }

    // A host thread's description (SetThreadDescription; Xenia's threads and ours are named), else
    // "host<id>". Looked up through GetProcAddress (Windows 10 1607 and later).
    std::string HostThreadLabel(DWORD id)
    {
        static std::unordered_map<DWORD, std::string> cache;
        if (auto it = cache.find(id); it != cache.end()) return it->second;
        using GetDesc = HRESULT(WINAPI*)(HANDLE, PWSTR*);
        static auto get = reinterpret_cast<GetDesc>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription"));
        std::string name = "host" + std::to_string(id);
        if (get)
            if (HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id))
            {
                PWSTR w = nullptr;
                if (SUCCEEDED(get(h, &w)) && w && *w)
                {
                    std::string n;
                    for (PWSTR c = w; *c && n.size() < 24; c++) n += (*c > 32 && *c < 127) ? char(*c) : '_';
                    name = n + "#" + std::to_string(id);
                }
                if (w) LocalFree(w);
                CloseHandle(h);
            }
        if (cache.size() < 512) cache[id] = name;
        return name;
    }

    void NameHostThread(const wchar_t* name)
    {
        using SetDesc = HRESULT(WINAPI*)(HANDLE, PCWSTR);
        static auto set = reinterpret_cast<SetDesc>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"));
        if (set) set(GetCurrentThread(), name);
    }

    std::string HostThreadName(uint32_t hostThreadId)
    {
        std::lock_guard lock(gLock);
        auto it = gGuestIds.find(hostThreadId);
        return it != gGuestIds.end() ? "guest" + std::to_string(it->second) : HostThreadLabel(hostThreadId);
    }

    void NoteGuestThread(uint32_t guestId)
    {
        startWatchdog();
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
            else std::snprintf(buf, sizeof buf, " %s=%.0f%%", HostThreadLabel(use[i].second).c_str(), use[i].first);
            text += buf;
        }
        log("cpu: %.0f%% of one core in total; busiest threads:%s", total, text.c_str());
        // Whole machine: busy share of all cores since the last report, and the watchdog's worst delay.
        static uint64_t lastIdle = 0, lastKernel = 0, lastUser = 0;
        FILETIME idleT, kernelT, userT;
        if (GetSystemTimes(&idleT, &kernelT, &userT))
        {
            uint64_t idle = fileTime(idleT), kernel = fileTime(kernelT), user = fileTime(userT);
            uint64_t busy = (kernel - lastKernel) + (user - lastUser) - (idle - lastIdle), all = (kernel - lastKernel) + (user - lastUser);
            if (lastKernel && all)
                log("cpu: machine %.0f%% busy (all cores); watchdog's longest 1 ms sleep took %.1f ms",
                    100.0 * double(busy) / double(all), double(gWatchdogMaxUs.exchange(0)) / 1000.0);
            lastIdle = idle; lastKernel = kernel; lastUser = user;
        }
    }
}
namespace nfsc::kernel
{
    namespace
    {
        struct HostPriority { HANDLE handle = nullptr; bool hasPending = false; int32_t pending = 0; };
        std::mutex gPriorityLock;
        std::unordered_map<uint32_t, HostPriority> gPriorities;  // KTHREAD -> host thread

        // NFSC_THREAD_PRIORITIES: "1" or "all" passes every increment on (clamped to -2..2: most of the
        // game's threads ask for +2 or more, so nearly everything ran at HIGHEST and the audio mixer fell
        // further behind); "critical" raises only threads that ask for +15 or more (time-critical, such
        // as XAudio's) to HIGHEST and leaves the rest alone; anything else, off.
        int priorityMode()
        {
            static const int mode = [] {
                const char* e = std::getenv("NFSC_THREAD_PRIORITIES");
                std::string v = e ? e : "";
                return v == "1" || v == "all" ? 2 : v == "critical" ? 1 : 0;
            }();
            return mode;
        }
        bool prioritiesEnabled() { return priorityMode() != 0; }

        void apply(uint32_t kthread, HANDLE h, int32_t increment)
        {
            if (priorityMode() == 1 && increment < 15) return;
            int p = std::clamp(increment, -2, 2);
            BOOL ok = SetThreadPriority(h, p);
            static int logged = 0;
            if (logged++ < 24) log("thread priority: KTHREAD %08X increment %d -> host priority %d%s", kthread, increment, p, ok ? "" : " (failed)");
        }
    }

    void RegisterHostThread(uint32_t kthread)
    {
        if (!prioritiesEnabled()) return;
        HANDLE h = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, 0);
        if (!h) return;
        std::lock_guard lock(gPriorityLock);
        auto& e = gPriorities[kthread];
        if (e.handle) CloseHandle(e.handle);
        e.handle = h;
        if (e.hasPending) apply(kthread, h, e.pending);
    }

    void SetGuestThreadPriority(uint32_t kthread, int32_t increment)
    {
        if (!prioritiesEnabled()) return;
        std::lock_guard lock(gPriorityLock);
        auto& e = gPriorities[kthread];
        e.hasPending = true;
        e.pending = increment;
        if (e.handle) apply(kthread, e.handle, increment);
    }
}
#else
namespace nfsc::kernel
{
    void RegisterHostThread(uint32_t) {}
    void SetGuestThreadPriority(uint32_t, int32_t) {}
    std::string HostThreadName(uint32_t id) { return "host" + std::to_string(id); }
    void NameHostThread(const wchar_t*) {}
    void NoteGuestThread(uint32_t) {}
    void ReportThreadCpu(double) {}
}
#endif
