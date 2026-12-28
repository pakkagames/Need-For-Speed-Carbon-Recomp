// Netplay groundwork: finding the player's car in guest memory.
//
// NFSC_POS_SCAN=<seconds>: at that time after start, snapshot the committed guest memory, again one second
// later, and log the 16-byte-aligned float triples that moved like a car driving (15-80 m in that second,
// little vertical change). Run it while driving straight; the car's position is among them.
#include "guest.h"
#include "../log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <atomic>
#include <mutex>
#include <set>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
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
        // Car bodies: a position that moved like a car, with its velocity (the second's movement, within 20%)
        // stored close to it.
        struct Body { uint32_t pos, vel; float speed; };
        std::vector<Body> bodies;
        int found = 0;
        for (auto& r : regions)
            for (size_t i = 0; i + 12 <= r.a.size(); i += 16)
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
                if (std::fabs(d[2]) > 4) continue;  // z is up
                if (std::fabs(a[0]) + std::fabs(a[1]) < 50) continue;
                ++found;
                for (long o = -1024; o <= 1024; o += 16)
                {
                    long at = long(i) + o;
                    if (o == 0 || at < 0 || size_t(at) + 12 > r.b.size()) continue;
                    float v[3];
                    for (int k = 0; k < 3; k++) v[k] = bef(&r.b[size_t(at) + k * 4]);
                    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
                    float vm = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                    if (vm < dist * 0.8f || vm > dist * 1.2f) continue;
                    float dot = (v[0] * d[0] + v[1] * d[1] + v[2] * d[2]) / (vm * dist);
                    if (dot < 0.95f) continue;
                    bool known = false;
                    for (auto& k : bodies) known |= k.vel == uint32_t(r.at + at);
                    bodies.push_back({ uint32_t(r.at + i), uint32_t(r.at + at), vm });
                    if (!known) nfsc::log("pos-scan: body pos %08X (%.1f %.1f %.1f) vel %08X (%.1f %.1f %.1f) = %.1f m/s", uint32_t(r.at + i),
                        b[0], b[1], b[2], uint32_t(r.at + at), v[0], v[1], v[2], vm);
                    break;
                }
            }
        nfsc::log("pos-scan: %d moving positions, %zu bodies", found, bodies.size());
        // NFSC_POS_DUMP=<hex address>: dump the words around that body, and every word in memory that points
        // near it (the objects that hold the body).
        if (const char* e = std::getenv("NFSC_POS_DUMP"))
        {
            uint32_t body = uint32_t(std::strtoul(e, nullptr, 16));
            for (int row = -32; row < 32; row++)
            {
                uint32_t a = body + row * 16;
                char buf[160];
                int n = std::snprintf(buf, sizeof buf, "pos-dump: %08X", a);
                for (int q = 0; q < 4; q++)
                {
                    uint32_t raw = nfsc::guest::load32(a + q * 4);
                    float f;
                    std::memcpy(&f, &raw, 4);
                    n += std::snprintf(buf + n, sizeof buf - n, "  %08X %11.4g", raw, f);
                }
                nfsc::log("%s", buf);
            }
            int refs = 0;
            for (auto& r : regions)
                for (size_t i = 0; i + 4 <= r.b.size() && refs < 120; i += 4)
                {
                    uint32_t v = _byteswap_ulong(*reinterpret_cast<const uint32_t*>(&r.b[i]));
                    if (v >= body - 0x800 && v <= body + 0x100)
                    {
                        ++refs;
                        nfsc::log("pos-ref: %08X holds %08X (body %+d)", uint32_t(r.at + i), v, int(v - body));
                    }
                }
            // The image's data (globals) too.
            for (uint32_t a = 0x82000000; a < 0x82200000 && refs < 160; a += 4)
            {
                uint32_t v = nfsc::guest::load32(a);
                if (v >= body - 0x800 && v <= body + 0x100)
                {
                    ++refs;
                    nfsc::log("pos-ref: global %08X holds %08X (body %+d)", a, v, int(v - body));
                }
            }
        }
        // NFSC_POS_LIFT=<seconds>: from then on, every 2 seconds lift the next body 3 m (the screenshot half a
        // second later shows which one is the player's car).
        // NFSC_POS_LIFT=<seconds>: from then on, every 2 seconds, log each car's speed in mph (to match against the
        // speedometer in the screenshot taken then).
        if (const char* e = std::getenv("NFSC_POS_LIFT"))
        {
            std::vector<uint32_t> vels;
            for (auto& b : bodies)
                if (b.speed > 10 && std::find(vels.begin(), vels.end(), b.vel) == vels.end()) vels.push_back(b.vel);
            double lift = std::atof(e);
            auto start = std::chrono::steady_clock::now();
            double now0 = at + 1.0;
            for (int k = 0; k < 12; k++)
            {
                double when = lift + 2.0 * k - now0;
                std::this_thread::sleep_until(start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(std::max(0.0, when))));
                std::string line;
                for (size_t c = 0; c < vels.size() && c < 40; c++)
                {
                    float v[3];
                    for (int q = 0; q < 3; q++)
                    {
                        uint32_t raw = nfsc::guest::load32(vels[c] + q * 4);
                        std::memcpy(&v[q], &raw, 4);
                    }
                    char buf[32];
                    std::snprintf(buf, sizeof buf, " %08X:%.0f", vels[c], std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) * 2.23694f);
                    line += buf;
                }
                nfsc::log("pos-scan: mph at %.0f s:%s", lift + 2.0 * k, line.c_str());
            }
        }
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

// The player's car body. Rigid bodies are made by sub_82253440 (r3 = the body) when the cars are loaded.
// Body layout: +0x10 rotation (3 rows of 16 bytes, z up), +0x40 position (x, y, z, 1; metres), +0x50 velocity
// (m/s).
namespace nfsc::netplay
{
    std::atomic<uint32_t> gPlayerBody{ 0 };

    namespace
    {
        std::vector<uint32_t> carChain(uint32_t sp)
        {
            std::vector<uint32_t> chain;
            bool past = false;
            for (int i = 0; i < 20; i++)
            {
                if (sp < 0x70000000 || sp >= 0x7E000000) break;
                uint32_t next = guest::load32(sp);
                if (next <= sp || next >= 0x7E000000) break;
                uint32_t ra = guest::load32(next - 8);
                chain.push_back(ra);
                if (past) return chain;
                if (ra == 0x82480034 || ra == 0x8211D028) past = true;
                sp = next;
            }
            if (past) return chain;
            chain.clear();
            return chain;
        }

        float f32(uint32_t a)
        {
            uint32_t raw = guest::load32(a);
            float f;
            std::memcpy(&f, &raw, 4);
            return f;
        }

        // NFSC_NET_TRACE=1: log the player's body every 2 seconds.
        void trace()
        {
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                uint32_t b = gPlayerBody.load();
                if (!b) continue;
                float vx = f32(b + 0x50), vy = f32(b + 0x54), vz = f32(b + 0x58);
                nfsc::log("netplay: player body %08X at (%.1f %.1f %.1f), %.0f mph", b, f32(b + 0x40), f32(b + 0x44), f32(b + 0x48),
                    std::sqrt(vx * vx + vy * vy + vz * vz) * 2.23694f);
            }
        }
    }
}

extern "C" PPC_FUNC(__imp__sub_82253440);
PPC_FUNC(sub_82253440)
{
    using namespace nfsc::netplay;
    uint32_t body = ctx.r3.u32, sp = ctx.r1.u32, lr = uint32_t(ctx.lr);
    __imp__sub_82253440(ctx, base);
    nfsc::guest::setBase(base);
    static std::mutex lock;
    static std::set<std::vector<uint32_t>> seen;
    static auto last = std::chrono::steady_clock::now() - std::chrono::hours(1);
    static const bool traced = [] {
        const char* e = std::getenv("NFSC_NET_TRACE");
        bool on = e && *e == '1';
        if (on) std::thread(trace).detach();
        return on;
    }();
    std::lock_guard l(lock);
    auto now = std::chrono::steady_clock::now();
    bool fresh = now - last > std::chrono::seconds(10);
    if (fresh) seen.clear();
    last = now;
    std::vector<uint32_t> chain = carChain(sp);
    // The player's car is loaded through 825330C0 in a race and 8211D028 in free roam (opponents through
    // 823BCEA4, traffic through 82118128/82124D9C).
    bool player = false;
    {
        uint32_t f = sp;
        for (int i = 0; i < 20 && f >= 0x70000000 && f < 0x7E000000; i++)
        {
            uint32_t next = nfsc::guest::load32(f);
            if (next <= f || next >= 0x7E000000) break;
            uint32_t ra = nfsc::guest::load32(next - 8);
            if (ra == 0x825330C0 || ra == 0x8211D028) { player = true; break; }
            f = next;
        }
    }
    (void)fresh;
    if (player) gPlayerBody = body;
    static int logged = 0;
    if (traced && logged++ < 40)
        nfsc::log("netplay: body %08X made from %08X%s%s; stack %s", body, lr, chain.empty() ? "" : " (car)", player ? ", the player's" : "",
            nfsc::guest::Backtrace(sp, 16).c_str());
}
