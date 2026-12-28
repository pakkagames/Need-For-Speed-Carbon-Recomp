// Netplay groundwork: finding the player's car in guest memory.
//
// NFSC_POS_SCAN=<seconds>: at that time after start, snapshot the committed guest memory, again one second
// later, and log the 16-byte-aligned float triples that moved like a car driving (15-80 m in that second,
// little vertical change). Run it while driving straight; the car's position is among them.
#include "guest.h"
#include "../log.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace
{
    struct Region { uint32_t at; std::vector<uint8_t> a, b; };

    float bef(const uint8_t* p)
    {
        uint32_t v;
        std::memcpy(&v, p, 4);
        v = _byteswap_ulong(v);
        float f;
        std::memcpy(&f, &v, 4);
        return f;
    }

    std::vector<Region> committed(uint8_t* base, uint32_t from, uint32_t to, size_t cap)
    {
        std::vector<Region> out;
#if defined(_WIN32)
        size_t total = 0;
        uint64_t a = from;
        while (a < to && total < cap)
        {
            MEMORY_BASIC_INFORMATION mi{};
            if (!VirtualQuery(base + a, &mi, sizeof mi)) break;
            uint64_t start = uint64_t(static_cast<uint8_t*>(mi.BaseAddress) - base);
            uint64_t end = start + mi.RegionSize;
            if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) &&
                !(mi.Protect & PAGE_GUARD))
            {
                uint64_t s = std::max<uint64_t>(start, a), e = std::min<uint64_t>(end, to);
                size_t n = size_t(std::min<uint64_t>(e - s, cap - total));
                Region r;
                r.at = uint32_t(s);
                r.a.assign(base + s, base + s + n);
                total += n;
                out.push_back(std::move(r));
            }
            a = end;
        }
#endif
        return out;
    }

    void scan(double at)
    {
        std::this_thread::sleep_for(std::chrono::duration<double>(at));
        uint8_t* base = nfsc::guest::base();
        std::vector<Region> regions;
        for (auto r : { std::pair<uint32_t, uint32_t>{ 0x40000000, 0x7F000000 }, { 0xA0000000, 0xC0000000 } })
        {
            auto part = committed(base, r.first, r.second, size_t(400) << 20);
            for (auto& p : part) regions.push_back(std::move(p));
        }
        size_t bytes = 0;
        for (auto& r : regions) bytes += r.a.size();
        nfsc::log("pos-scan: first snapshot, %zu regions, %zu MB", regions.size(), bytes >> 20);
        std::this_thread::sleep_for(std::chrono::seconds(1));
        for (auto& r : regions) r.b.assign(base + r.at, base + r.at + r.a.size());
        int found = 0;
        for (auto& r : regions)
            for (size_t i = 0; i + 12 <= r.a.size() && found < 300; i += 16)
            {
                float a[3], b[3];
                bool ok = true;
                for (int k = 0; k < 3; k++)
                {
                    a[k] = bef(&r.a[i + k * 4]);
                    b[k] = bef(&r.b[i + k * 4]);
                    if (!std::isfinite(a[k]) || !std::isfinite(b[k]) || std::fabs(a[k]) > 20000 || std::fabs(b[k]) > 20000) ok = false;
                }
                if (!ok) continue;
                float d[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
                float dist = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (dist < 15 || dist > 80) continue;
                // One axis is up: allow a small change on at least one axis.
                if (std::fabs(d[0]) > 3 && std::fabs(d[1]) > 3 && std::fabs(d[2]) > 3) continue;
                // Positions, not tiny values that happen to move.
                if (std::fabs(a[0]) + std::fabs(a[1]) + std::fabs(a[2]) < 50) continue;
                ++found;
                nfsc::log("pos-scan: %08X (%.1f %.1f %.1f) -> (%.1f %.1f %.1f), moved %.1f", uint32_t(r.at + i), a[0], a[1], a[2],
                    b[0], b[1], b[2], dist);
            }
        nfsc::log("pos-scan: %d candidates", found);
    }

    struct Start
    {
        Start()
        {
            const char* e = std::getenv("NFSC_POS_SCAN");
            if (!e || !*e) return;
            double at = std::atof(e);
            std::thread(scan, at).detach();
        }
    } gStart;
}
