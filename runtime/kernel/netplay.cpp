// Netplay groundwork: finding the player's car in guest memory.
//
// NFSC_POS_SCAN=<seconds>: at that time after start, snapshot the committed guest memory, again one second
// later, and log the 16-byte-aligned float triples that moved like a car driving (15-80 m in that second,
// little vertical change). Run it while driving straight; the car's position is among them.
#include "guest.h"
#include "../log.h"
#include "files.h"
#include "objects.h"
#include "../net/relay_core.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <atomic>
#include <mutex>
#include <set>
#include <map>
#include <random>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#include <natupnp.h>
#include <netfw.h>
#include <oleauto.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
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
    // Each friend's car is a traffic car built as theirs: while our traffic request for friend `id` is being
    // built (sub_82117FD8 hook) gFriendRequest = id, and the next traffic body made belongs to gNextTrafficFriend.
    std::atomic<uint32_t> gNextTrafficFriend{ 0 };
    thread_local uint32_t gFriendRequest = 0;
    std::atomic<uint32_t> gPlayerCarKey{ 0 };
    std::atomic<uint32_t> gRemoteCarKey{ 0 };  // a friend's car record (tuning.cpp's NFSC_NET_COP_SWAP test)
    double secs();
    extern std::atomic<uint32_t> gPuppetBody;
    extern std::mutex gTrafficLock;
    extern std::map<uint32_t, uint32_t> gFriendBodies;  // traffic body -> the friend (player id) it was built for
    void noteTraffic(uint32_t body);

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
                static bool keyLogged = false;
                if (!keyLogged)
                {
                    keyLogged = true;
                    uint32_t rec = guest::load32(b + 0x1D8);
                    bool ok = rec >= 0xA0000000 && rec < 0xC0000000 && !(rec & 3);
                    nfsc::log("netplay: the player's car record %08X (key %08X)", rec, ok ? guest::load32(rec + 16) : 0);
                }
                if (uint32_t q = gPuppetBody.load())
                    nfsc::log("netplay: other car's body %08X at (%.1f %.1f %.1f)", q, f32(q + 0x40), f32(q + 0x44), f32(q + 0x48));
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
    // The player's car is loaded through 825330C0, in races and free roam (opponents through 823BCEA4, the
    // free roam crew wingman through 8211D028, traffic through 82118128 / 82124D9C).
    bool player = false;
    {
        uint32_t f = sp;
        for (int i = 0; i < 20 && f >= 0x70000000 && f < 0x7E000000; i++)
        {
            uint32_t next = nfsc::guest::load32(f);
            if (next <= f || next >= 0x7E000000) break;
            uint32_t ra = nfsc::guest::load32(next - 8);
            if (ra == 0x825330C0) { player = true; break; }
            if (ra == 0x8211D028) break;  // the cop manager's car (not drawn until a chase): not used
            f = next;
        }
    }
    (void)fresh;
    if (player) gPlayerBody = body;
    else
    {
        // A traffic car (loaded through 82118128): the first one shows the other copy's car.
        uint32_t f = sp;
        for (int i = 0; i < 20 && f >= 0x70000000 && f < 0x7E000000; i++)
        {
            uint32_t next = nfsc::guest::load32(f);
            if (next <= f || next >= 0x7E000000) break;
            if (nfsc::guest::load32(next - 8) == 0x82118128)
            {
                // The traffic car built with a friend's car key and parts (sub_821150A8 hook) is theirs.
                if (uint32_t id = gNextTrafficFriend.exchange(0))
                {
                    {
                        std::lock_guard l(gTrafficLock);
                        gFriendBodies[body] = id;
                    }
                    nfsc::log("netplay: built friend %08X's car as traffic body %08X (waits until traffic puts it on the road)", id, body);
                    break;
                }
                noteTraffic(body);
                break;
            }
            f = next;
        }
    }
    static int logged = 0;
    if (traced && logged++ < 40)
        nfsc::log("netplay: body %08X made from %08X%s%s; stack %s", body, lr, chain.empty() ? "" : " (car)", player ? ", the player's" : "",
            nfsc::guest::Backtrace(sp, 16).c_str());
}

// Sending the player's car to another copy and showing theirs (first test version).
// NFSC_NET_PORT=<udp port> to listen on, NFSC_NET_PEER=<ip:port> to send to. About 30 times a second the
// player's car (rotation rows + position, 64 bytes, and velocity, 16 bytes, as the guest stores them) goes to
// the peer. The other copy shows it by taking over one traffic car: each frame, after the game copies the
// simulation's matrix into that car's body (sub_82266A80), the received matrix and velocity are written over
// both the body and the simulation's matrix.

namespace nfsc::netplay
{
    std::atomic<uint32_t> gPuppetBody{ 0 };
    // Traffic bodies and when the game last updated each (sub_82266A80). The other player's car takes over
    // one of them; if the game stops updating it (the car was taken away), another one is used.
    std::map<uint32_t, std::chrono::steady_clock::time_point> gTraffic;
    std::mutex gTrafficLock;
    std::atomic<uint32_t> gFirstTraffic{ 0 };
    std::map<uint32_t, uint32_t> gFriendBodies;  // traffic body -> friend id (guarded by gTrafficLock)
    void noteTraffic(uint32_t body)
    {
        uint32_t none = 0;
        gFirstTraffic.compare_exchange_strong(none, body);
        std::lock_guard l(gTrafficLock);
        gTraffic[body] = std::chrono::steady_clock::time_point{};
    }
    std::mutex gStateLock;

    namespace
    {
        struct Packet
        {
            char magic[4];
            uint32_t seq;
            uint8_t matrix[64];
            uint8_t velocity[16];
            uint32_t carKey;  // the sender's car record (pvehicle key), host byte order
            uint32_t flags;   // 1: the sender gets every player's packets directly (else we send through the relay too)
            uint32_t sender;  // the sender's player id (random, made at start)
        };
        // The car's customization record (16-bit part numbers, FFFF = empty slot; paint is parts too), as the
        // car loader hands it to sub_821150A8 (r10, with r9 = 0x4B). Sent about once a second.
        constexpr uint32_t kPartsBytes = 0x41C;
        struct PartsPacket
        {
            char magic[4];     // "NFSP"
            uint32_t carKey;   // host byte order
            uint32_t flags;    // the r9 value that went with the record
            uint8_t record[kPartsBytes];  // guest byte order, copied as is
            char name[32];     // the sender's name (shown over their car), NUL-terminated
            uint32_t sender;   // the sender's player id
        };
        PartsPacket gMyParts{};
        bool gHaveMyParts = false;
        // Everyone else in the game, by player id (guarded by gStateLock).
        struct Remote
        {
            Packet state{};
            bool haveState = false;
            uint32_t lastSeq = 0;
            std::chrono::steady_clock::time_point at{}, firstContact{}, lastAny{}, lastAsked{};
            PartsPacket parts{};
            bool haveParts = false;
            bool hearsAll = false;  // its last packet said it gets everyone's packets directly
            bool viaRelay = false;  // its last packet came through the relay
            uint32_t body = 0;      // its car on the road (0: none yet)
            std::chrono::steady_clock::time_point bodySeen{};
            // A plain traffic car that shows the friend until their own car is ready (traffic waits about two
            // minutes for a new car to load before it puts it on the road).
            uint32_t standIn = 0;
            std::chrono::steady_clock::time_point standInSeen{};
            bool realShown(std::chrono::steady_clock::time_point now) const { return body && now - bodySeen < std::chrono::seconds(1); }
            std::string name() const
            {
                return haveParts && parts.name[0] ? std::string(parts.name, strnlen(parts.name, sizeof parts.name)) : std::string("Friend");
            }
        };
        std::map<uint32_t, Remote> gRemotes;
        uint32_t gMyId = 0;
        // Addresses we send to directly: the host (joining), everyone who sent to us (hosting), and everyone
        // the relay listed. heard: when a packet last came from there directly.
        struct PeerAddr
        {
            sockaddr_in addr{};
            std::chrono::steady_clock::time_point heard{}, added{};
        };
        std::vector<PeerAddr> gPeers;
#if defined(_WIN32)
        SOCKET gSocket = INVALID_SOCKET;
        sockaddr_in gPeer{};
#endif
        bool gNetOn = false;
        bool gLearnPeer = false;

        // Join codes and the relay. With "relay=server:port" in netplay.ini the host makes up a room code
        // (6 letters) and both players meet at the relay, which tells each where the other is (they then try
        // to reach each other directly) and forwards their packets while that doesn't work. Without a relay the
        // host's code (10 letters) is its public address and port, from the router (UPnP).
        sockaddr_in gRelay{};
        bool gUseRelay = false;
        char gCode[relay::kCodeLen] = {};
        std::chrono::steady_clock::time_point gLastDirect{}, gLastAny{}, gFirstContact{};
        std::mutex gStatusLock;
        std::string gJoinCode;      // shown while hosting and nobody has joined yet
        bool gDropDirect = false;   // NFSC_NET_TEST_NO_DIRECT=1: pretend the routers block direct packets

        const char kCodeChars[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";  // Crockford's base 32 (no I, L, O, U)

        std::string normalizeCode(const std::string& in)
        {
            std::string out;
            for (char c : in)
            {
                c = char(std::toupper(uint8_t(c)));
                if (c == 'O') c = '0';
                if (c == 'I' || c == 'L') c = '1';
                if (std::strchr(kCodeChars, c) && c) out += c;
            }
            return out;
        }

        std::string ipCode(uint32_t ipHost, uint16_t port)
        {
            uint64_t v = (uint64_t(ipHost) << 16) | port;
            std::string c(10, '0');
            for (int i = 9; i >= 0; i--) { c[i] = kCodeChars[v & 31]; v >>= 5; }
            return c.substr(0, 5) + "-" + c.substr(5);
        }

        bool decodeIpCode(const std::string& code, sockaddr_in& out)
        {
            if (code.size() != 10) return false;
            uint64_t v = 0;
            for (char c : code) v = (v << 5) | uint64_t(std::strchr(kCodeChars, c) - kCodeChars);
            out = {};
            out.sin_family = AF_INET;
            out.sin_addr.s_addr = htonl(uint32_t(v >> 16));
            out.sin_port = htons(uint16_t(v & 0xFFFF));
            return out.sin_port != 0;
        }

        void setJoinCode(const std::string& code);
        std::string gHostProblem;  // shown instead of a join code when the host can't be reached directly (gStatusLock)

        // The router's internet address (host byte order) -> the join code; a private or shared address
        // (another router or the provider's in front of this one) can't be reached from outside.
        void hostAddress(uint32_t ip, uint16_t port)
        {
            char text[32];
            std::snprintf(text, sizeof text, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
            bool privateIp = (ip >> 24) == 10 || (ip >> 20) == 0xAC1 || (ip >> 16) == 0xC0A8 || (ip >> 22) == (100u << 2 | 1) || ip == 0;
            nfsc::log("netplay: the router's internet address is %s%s", text, privateIp ? " (private: not reachable from outside)" : "");
            if (gUseRelay) return;
            if (privateIp)
            {
                std::lock_guard l(gStatusLock);
                gHostProblem = "Hosting  -  no join code: your router is behind another network";
                return;
            }
            setJoinCode(ipCode(ip, port));
        }

        void setJoinCode(const std::string& code)
        {
            {
                std::lock_guard l(gStatusLock);
                gJoinCode = code;
            }
            nfsc::log("netplay: join code %s (give it to your friend)", code.c_str());
            if (std::FILE* f = _wfopen((files::DataDir() / "join-code.txt").c_str(), L"w"))
            {
                std::fprintf(f, "%s\n", code.c_str());
                std::fclose(f);
            }
        }

        bool sameAddr(const sockaddr_in& a, const sockaddr_in& b);

        // True when every address we send to answered directly in the last 3 s (and there is one).
        bool hearAllDirectly(std::chrono::steady_clock::time_point now)
        {
            if (gPeers.empty()) return false;
            for (auto& q : gPeers)
                if (now - q.heard > std::chrono::seconds(3)) return false;
            return true;
        }

        // Sends one packet (ours, or one the host passes on) to everyone: directly to each address we know
        // (except `skip`), and through the relay, which hands it to the whole room, while someone isn't
        // reached directly.
        void sendOut(const void* data, size_t n, const sockaddr_in* skip = nullptr)
        {
            auto now = std::chrono::steady_clock::now();
            sockaddr_in to[16];
            int count = 0;
            bool viaRelay;
            {
                std::lock_guard l(gStateLock);
                for (auto& q : gPeers)
                    if (count < 16 && !(skip && sameAddr(*skip, q.addr))) to[count++] = q.addr;
                viaRelay = gUseRelay && !skip && !hearAllDirectly(now);
                if (gUseRelay && !skip)
                    for (auto& [id, r] : gRemotes)
                        if (!r.hearsAll && now - r.lastAny < std::chrono::seconds(5)) viaRelay = true;
            }
            for (int i = 0; i < count; i++)
                sendto(gSocket, static_cast<const char*>(data), int(n), 0, reinterpret_cast<const sockaddr*>(&to[i]), sizeof to[i]);
            if (viaRelay)
            {
                uint8_t buf[2048];
                std::memcpy(buf, "NFSF", 4);
                std::memcpy(buf + 4, gCode, relay::kCodeLen);
                std::memcpy(buf + 4 + relay::kCodeLen, data, n);
                sendto(gSocket, reinterpret_cast<const char*>(buf), int(4 + relay::kCodeLen + n), 0,
                       reinterpret_cast<sockaddr*>(&gRelay), sizeof gRelay);
            }
        }

        // Whether anything has come back from the relay: nothing at all means incoming UDP doesn't reach
        // the game (Windows Firewall or an antivirus blocking nfsc.exe), so this player sees nobody while
        // the others can still see them.
        std::atomic<bool> gRelayHeard{ false };
        std::string gFirewallNote;  // what the firewall check found (gStatusLock)

        // Windows Firewall rules for this exe: a block rule (made when its "allow access?" question was
        // cancelled) stops even the answers to the game's own packets.
        void checkFirewall()
        {
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            INetFwPolicy2* policy = nullptr;
            int blocks = 0, allows = 0;
            if (SUCCEEDED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, __uuidof(INetFwPolicy2),
                                           reinterpret_cast<void**>(&policy))))
            {
                INetFwRules* rules = nullptr;
                IUnknown* unk = nullptr;
                IEnumVARIANT* it = nullptr;
                if (SUCCEEDED(policy->get_Rules(&rules)) && SUCCEEDED(rules->get__NewEnum(&unk)) &&
                    SUCCEEDED(unk->QueryInterface(__uuidof(IEnumVARIANT), reinterpret_cast<void**>(&it))))
                {
                    VARIANT v;
                    ULONG got = 0;
                    VariantInit(&v);
                    while (it->Next(1, &v, &got) == S_OK)
                    {
                        INetFwRule* rule = nullptr;
                        if (v.vt == VT_DISPATCH && v.pdispVal &&
                            SUCCEEDED(v.pdispVal->QueryInterface(__uuidof(INetFwRule), reinterpret_cast<void**>(&rule))))
                        {
                            BSTR app = nullptr;
                            if (SUCCEEDED(rule->get_ApplicationName(&app)) && app)
                            {
                                wchar_t full[MAX_PATH] = {};
                                ExpandEnvironmentStringsW(app, full, MAX_PATH);
                                if (_wcsicmp(full, exe) == 0)
                                {
                                    NET_FW_ACTION action{};
                                    NET_FW_RULE_DIRECTION dir{};
                                    VARIANT_BOOL on = VARIANT_FALSE;
                                    rule->get_Action(&action);
                                    rule->get_Direction(&dir);
                                    rule->get_Enabled(&on);
                                    if (dir == NET_FW_RULE_DIR_IN && on)
                                        (action == NET_FW_ACTION_BLOCK ? blocks : allows)++;
                                }
                                SysFreeString(app);
                            }
                            rule->Release();
                        }
                        VariantClear(&v);
                    }
                }
                if (it) it->Release();
                if (unk) unk->Release();
                if (rules) rules->Release();
                policy->Release();
            }
            if (SUCCEEDED(init)) CoUninitialize();
            nfsc::log("netplay: Windows Firewall has %d blocking and %d allowing rule(s) for this game", blocks, allows);
            if (blocks)
            {
                std::lock_guard l(gStatusLock);
                gFirewallNote = "Windows Firewall is blocking NFS Carbon  -  allow it in Windows Security";
            }
        }

        // Adds an address to send to (caller holds gStateLock). Returns true if it was new.
        bool addPeer(const sockaddr_in& a, const char* why)
        {
            for (auto& q : gPeers)
                if (sameAddr(q.addr, a)) return false;
            if (gPeers.size() >= 16) return false;
            PeerAddr q;
            q.addr = a;
            q.added = std::chrono::steady_clock::now();
            gPeers.push_back(q);
            char ip[64];
            inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
            nfsc::log("netplay: %s %s:%u", why, ip, unsigned(ntohs(a.sin_port)));
            return true;
        }

        bool sameAddr(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }

        void receive()
        {
#if defined(_WIN32)
            int logged = 0;
            for (;;)
            {
                static uint8_t buf[2048];
                sockaddr_in from{};
                int fromLen = sizeof from;
                int n = recvfrom(gSocket, reinterpret_cast<char*>(buf), sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
                if (n <= 0) continue;
                bool viaRelay = false;
                auto now = std::chrono::steady_clock::now();
                if (gUseRelay && sameAddr(from, gRelay))
                {
                    if (!gRelayHeard.exchange(true)) nfsc::log("netplay: %.1f s: the relay answers", secs());
                    if (n >= 5 && !std::memcmp(buf, "NFSL", 4))
                    {
                        // Where the relay sees us (first) and everyone else in the room: send to them directly.
                        int count = std::min<int>(buf[4], (n - 5) / 6);
                        std::lock_guard l(gStateLock);
                        for (int i = 1; i < count; i++)
                        {
                            sockaddr_in at{};
                            at.sin_family = AF_INET;
                            std::memcpy(&at.sin_addr.s_addr, buf + 5 + 6 * i, 4);
                            std::memcpy(&at.sin_port, buf + 9 + 6 * i, 2);
                            addPeer(at, "the relay says a player is at");
                        }
                        continue;
                    }
                    if (n > int(4 + relay::kCodeLen) && !std::memcmp(buf, "NFSF", 4) && !std::memcmp(buf + 4, gCode, relay::kCodeLen))
                    {
                        n -= int(4 + relay::kCodeLen);
                        std::memmove(buf, buf + 4 + relay::kCodeLen, size_t(n));
                        viaRelay = true;
                    }
                    else
                        continue;
                }
                else if (gDropDirect)
                    continue;
                bool isParts = n == int(sizeof(PartsPacket)) && !std::memcmp(buf, "NFSP", 4);
                bool isState = n == int(sizeof(Packet)) && !std::memcmp(buf, "NFSN", 4);
                if (!isParts && !isState) continue;
                uint32_t sender;
                std::memcpy(&sender, buf + n - 4, 4);  // `sender` is the last field of both packets
                if (!sender || sender == gMyId) continue;
                bool passOn = false;
                {
                    std::lock_guard l(gStateLock);
                    if (!viaRelay)
                    {
                        // Hosting: answer whoever sends to us.
                        if (gLearnPeer) addPeer(from, "a player joined from");
                        for (auto& q : gPeers)
                            if (sameAddr(q.addr, from)) q.heard = now;
                        gLastDirect = now;
                        // Hosting without a relay: the others only reach us, so pass each player's packets on.
                        passOn = gLearnPeer && !gUseRelay;
                    }
                    bool isNew = !gRemotes.count(sender);
                    if (isNew && gRemotes.size() >= 7) continue;  // 8 players at most
                    Remote& r = gRemotes[sender];
                    if (isNew || now - r.lastAny > std::chrono::seconds(10))
                    {
                        r.firstContact = now;
                        nfsc::log("netplay: %.1f s: in contact with player %08X (%s)", secs(), sender, viaRelay ? "through the relay" : passOn || !gLearnPeer ? "directly or through the host" : "directly");
                    }
                    r.lastAny = now;
                    r.viaRelay = viaRelay;
                    gLastAny = now;
                    if (isParts)
                    {
                        bool changed = !r.haveParts || std::memcmp(&r.parts, buf, sizeof r.parts);
                        std::memcpy(&r.parts, buf, sizeof r.parts);
                        r.haveParts = true;
                        if (changed) nfsc::log("netplay: %s's parts (car %08X) arrived", r.name().c_str(), r.parts.carKey);
                    }
                    else
                    {
                        Packet p;
                        std::memcpy(&p, buf, sizeof p);
                        // The same packet can come twice (directly and through the relay): keep the newest.
                        if (r.haveState && p.seq <= r.lastSeq && r.lastSeq - p.seq < 1000) continue;
                        r.lastSeq = p.seq;
                        r.hearsAll = (p.flags & 1) != 0;
                        if (!r.haveState) nfsc::log("netplay: first car state from player %08X", sender);
                        if (p.carKey && r.state.carKey != p.carKey) nfsc::log("netplay: player %08X drives car record %08X", sender, p.carKey);
                        if (p.carKey) gRemoteCarKey = p.carKey;
                        r.state = p;
                        r.haveState = true;
                        r.at = now;
                        if (++logged % 150 == 0)
                        {
                            float x, y;
                            uint32_t raw;
                            std::memcpy(&raw, p.matrix + 48, 4);
                            raw = ntohl(raw);
                            std::memcpy(&x, &raw, 4);
                            std::memcpy(&raw, p.matrix + 52, 4);
                            raw = ntohl(raw);
                            std::memcpy(&y, &raw, 4);
                            nfsc::log("netplay: player %08X at (%.1f %.1f), body %08X", sender, x, y, r.body);
                        }
                    }
                }
                if (passOn) sendOut(buf, size_t(n), &from);
            }
#endif
        }

#if defined(_WIN32)
        // Asks the router to forward this UDP port to this PC (UPnP, through Windows' own UPnP support), so
        // a host needs no manual port forwarding. Routers with UPnP turned off say no; then forward it by hand.
        // The same through the UPnP protocol directly (SSDP discovery, the router's description, a SOAP
        // AddPortMapping), for when Windows' UPnP service finds nothing.
        std::string httpRequest(const std::string& host, uint16_t port, const std::string& request)
        {
            SOCKET t = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            DWORD timeout = 3000;
            setsockopt(t, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_port = htons(port);
            inet_pton(AF_INET, host.c_str(), &to.sin_addr);
            std::string reply;
            if (connect(t, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0)
            {
                ::send(t, request.data(), int(request.size()), 0);
                char buf[4096];
                int n;
                while ((n = recv(t, buf, sizeof buf, 0)) > 0) reply.append(buf, n);
            }
            closesocket(t);
            return reply;
        }

        bool openUpnpDirect(uint16_t port, const char* /*local*/)
        {
            // Search from every IPv4 address this PC has: with VPN or virtual adapters (Hyper-V, WSL, Tailscale)
            // the default multicast interface may not be the home network.
            std::vector<std::string> mine;
            {
                char name[256] = {};
                gethostname(name, sizeof name);
                addrinfo hints{}, *res = nullptr;
                hints.ai_family = AF_INET;
                if (getaddrinfo(name, nullptr, &hints, &res) == 0)
                {
                    for (addrinfo* a = res; a; a = a->ai_next)
                    {
                        char ip[64];
                        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr, ip, sizeof ip);
                        if (std::find(mine.begin(), mine.end(), ip) == mine.end()) mine.push_back(ip);
                    }
                    freeaddrinfo(res);
                }
            }
            std::string list;
            for (auto& m : mine) list += " " + m;
            nfsc::log("netplay: UPnP: searching from%s", list.c_str());
            struct Probe { SOCKET s; std::string ip; };
            std::vector<Probe> probes;
            for (auto& ip : mine)
            {
                SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                sockaddr_in me{};
                me.sin_family = AF_INET;
                inet_pton(AF_INET, ip.c_str(), &me.sin_addr);
                if (bind(u, reinterpret_cast<sockaddr*>(&me), sizeof me) != 0) { closesocket(u); continue; }
                in_addr ifaddr = me.sin_addr;
                setsockopt(u, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&ifaddr), sizeof ifaddr);
                DWORD ttl = 2;
                setsockopt(u, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof ttl);
                probes.push_back({ u, ip });
            }
            sockaddr_in group{};
            group.sin_family = AF_INET;
            group.sin_port = htons(1900);
            inet_pton(AF_INET, "239.255.255.250", &group.sin_addr);
            const char* targets[] = { "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                "urn:schemas-upnp-org:device:InternetGatewayDevice:2", "urn:schemas-upnp-org:service:WANIPConnection:1",
                "ssdp:all" };
            std::vector<std::pair<std::string, std::string>> locations;  // (location, our address on that network)
            for (int round = 0; round < 3 && locations.empty(); round++)
            {
                for (auto& p : probes)
                    for (const char* st : targets)
                    {
                        std::string m = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") +
                            st + "\r\n\r\n";
                        sendto(p.s, m.data(), int(m.size()), 0, reinterpret_cast<sockaddr*>(&group), sizeof group);
                    }
                auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (std::chrono::steady_clock::now() < until)
                {
                    fd_set set;
                    FD_ZERO(&set);
                    for (auto& p : probes) FD_SET(p.s, &set);
                    timeval tv{ 0, 200000 };
                    if (select(0, &set, nullptr, nullptr, &tv) <= 0) continue;
                    for (auto& p : probes)
                    {
                        if (!FD_ISSET(p.s, &set)) continue;
                        char buf[2048];
                        int n = recv(p.s, buf, sizeof buf - 1, 0);
                        if (n <= 0) continue;
                        buf[n] = 0;
                        std::string r = buf, lower = r;
                        for (auto& c : lower) c = char(std::tolower(uint8_t(c)));
                        // Only gateways (devices that offer port forwarding) are of use.
                        if (lower.find("internetgatewaydevice") == std::string::npos && lower.find("wanipconnection") == std::string::npos &&
                            lower.find("wanpppconnection") == std::string::npos)
                            continue;
                        size_t at = lower.find("location:");
                        if (at == std::string::npos) continue;
                        size_t start = r.find_first_not_of(' ', at + 9), end = r.find("\r\n", at);
                        std::string loc = r.substr(start, end - start);
                        bool known = false;
                        for (auto& l : locations) known |= l.first == loc;
                        if (!known) locations.push_back({ loc, p.ip });
                    }
                }
            }
            for (auto& p : probes) closesocket(p.s);
            if (locations.empty())
            {
                nfsc::log("netplay: UPnP: no router answered the search (a firewall may be blocking the answers)");
                return false;
            }
            for (auto& found : locations)
            {
                const std::string& loc = found.first;
                const char* local = found.second.c_str();
                // http://host:port/path
                if (loc.rfind("http://", 0) != 0) continue;
                std::string rest = loc.substr(7);
                size_t slash = rest.find('/');
                std::string hostPort = rest.substr(0, slash), path = slash == std::string::npos ? "/" : rest.substr(slash);
                size_t colon = hostPort.find(':');
                std::string host = hostPort.substr(0, colon);
                uint16_t hport = colon == std::string::npos ? 80 : uint16_t(std::atoi(hostPort.substr(colon + 1).c_str()));
                std::string desc = httpRequest(host, hport, "GET " + path + " HTTP/1.0\r\nHost: " + hostPort + "\r\n\r\n");
                const char* services[] = { "urn:schemas-upnp-org:service:WANIPConnection:2", "urn:schemas-upnp-org:service:WANIPConnection:1",
                    "urn:schemas-upnp-org:service:WANPPPConnection:1" };
                for (const char* service : services)
                {
                    size_t at = desc.find(service);
                    if (at == std::string::npos) continue;
                    size_t c0 = desc.find("<controlURL>", at), c1 = desc.find("</controlURL>", at);
                    if (c0 == std::string::npos || c1 == std::string::npos) continue;
                    std::string control = desc.substr(c0 + 12, c1 - c0 - 12);
                    if (control.rfind("http://", 0) == 0)
                    {
                        std::string r = control.substr(7);
                        size_t sl = r.find('/');
                        control = sl == std::string::npos ? "/" : r.substr(sl);
                    }
                    if (control.empty() || control[0] != '/') control = "/" + control;
                    char body[1024];
                    std::snprintf(body, sizeof body,
                        "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:AddPortMapping xmlns:u=\"%s\">"
                        "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>"
                        "<NewInternalPort>%u</NewInternalPort><NewInternalClient>%s</NewInternalClient><NewEnabled>1</NewEnabled>"
                        "<NewPortMappingDescription>NFS Carbon netplay</NewPortMappingDescription><NewLeaseDuration>0</NewLeaseDuration>"
                        "</u:AddPortMapping></s:Body></s:Envelope>", service, unsigned(port), unsigned(port), local);
                    std::string req = "POST " + control + " HTTP/1.0\r\nHost: " + hostPort +
                        "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + service + "#AddPortMapping\"\r\nContent-Length: " +
                        std::to_string(std::strlen(body)) + "\r\n\r\n" + body;
                    std::string reply = httpRequest(host, hport, req);
                    if (reply.find(" 200") != std::string::npos && reply.find(" 200") < 16)
                    {
                        nfsc::log("netplay: UPnP: the router now forwards UDP port %u to this PC", unsigned(port));
                        char b2[512];
                        std::snprintf(b2, sizeof b2,
                            "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                            "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:GetExternalIPAddress xmlns:u=\"%s\">"
                            "</u:GetExternalIPAddress></s:Body></s:Envelope>", service);
                        std::string r2 = httpRequest(host, hport, "POST " + control + " HTTP/1.0\r\nHost: " + hostPort +
                            "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + service + "#GetExternalIPAddress\"\r\nContent-Length: " +
                            std::to_string(std::strlen(b2)) + "\r\n\r\n" + b2);
                        const char* tag = "<NewExternalIPAddress>";
                        size_t i0 = r2.find(tag), i1 = r2.find("</NewExternalIPAddress>");
                        in_addr a{};
                        if (i0 != std::string::npos && i1 != std::string::npos && i1 > i0 &&
                            inet_pton(AF_INET, r2.substr(i0 + std::strlen(tag), i1 - i0 - std::strlen(tag)).c_str(), &a) == 1)
                            hostAddress(ntohl(a.s_addr), port);
                        else
                            nfsc::log("netplay: UPnP: the router didn't say its internet address (%s)", r2.substr(0, r2.find("\r\n")).c_str());
                        return true;
                    }
                    nfsc::log("netplay: UPnP: the router refused the port (%s)", reply.substr(0, reply.find("\r\n")).c_str());
                }
            }
            nfsc::log("netplay: UPnP: the router answered but offered no port forwarding");
            return false;
        }

        void openUpnp(uint16_t port)
        {
            // This PC's address on the home network: the one a socket would use to reach the internet.
            char local[64] = {};
            {
                SOCKET probe = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                sockaddr_in to{};
                to.sin_family = AF_INET;
                to.sin_port = htons(53);
                inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
                sockaddr_in me{};
                int len = sizeof me;
                if (connect(probe, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0 &&
                    getsockname(probe, reinterpret_cast<sockaddr*>(&me), &len) == 0)
                    inet_ntop(AF_INET, &me.sin_addr, local, sizeof local);
                closesocket(probe);
            }
            if (!local[0])
            {
                nfsc::log("netplay: UPnP: no network address found");
                return;
            }
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            IUPnPNAT* nat = nullptr;
            IStaticPortMappingCollection* maps = nullptr;
            HRESULT hr = CoCreateInstance(__uuidof(UPnPNAT), nullptr, CLSCTX_ALL, __uuidof(IUPnPNAT), reinterpret_cast<void**>(&nat));
            // The router list fills in the background; give it a few tries.
            for (int i = 0; SUCCEEDED(hr) && nat && i < 10 && !maps; i++)
            {
                nat->get_StaticPortMappingCollection(&maps);
                if (!maps) std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            if (!maps)
            {
                nfsc::log("netplay: UPnP: Windows' UPnP service found no router; asking the router directly");
                if (!openUpnpDirect(port, local))
                    nfsc::log("netplay: UPnP didn't work: turn UPnP on in the router, or forward UDP port %u by hand", unsigned(port));
                if (nat) nat->Release();
                CoUninitialize();
                return;
            }
            wchar_t wlocal[64];
            std::mbstowcs(wlocal, local, 64);
            BSTR proto = SysAllocString(L"UDP"), client = SysAllocString(wlocal), desc = SysAllocString(L"NFS Carbon netplay");
            maps->Remove(port, proto);  // an old mapping from an earlier session
            IStaticPortMapping* map = nullptr;
            hr = maps->Add(port, proto, port, client, VARIANT_TRUE, desc, &map);
            if (SUCCEEDED(hr) && map)
            {
                nfsc::log("netplay: UPnP: the router now forwards UDP port %u to this PC (%s)", unsigned(port), local);
                BSTR ext = nullptr;
                if (SUCCEEDED(map->get_ExternalIPAddress(&ext)) && ext)
                {
                    char ip[64] = {};
                    std::wcstombs(ip, ext, sizeof ip - 1);
                    in_addr a{};
                    if (inet_pton(AF_INET, ip, &a) == 1) hostAddress(ntohl(a.s_addr), port);
                    SysFreeString(ext);
                }
                map->Release();
            }
            else
                nfsc::log("netplay: UPnP: the router refused (0x%08lX); forward UDP port %u by hand", hr, unsigned(port));
            SysFreeString(proto);
            SysFreeString(client);
            SysFreeString(desc);
            maps->Release();
            nat->Release();
            CoUninitialize();
        }
#endif

        bool startNet()
        {
#if defined(_WIN32)
            // Settings: NFSC_NET_PORT / NFSC_NET_PEER, or nfsc-data/netplay.ini with "port=40001" and
            // "peer=friend.example.com:40001". With a port and no peer this copy hosts: it waits for a friend
            // and answers whoever connects (only the host needs the UDP port forwarded, which it asks the router
            // to do by UPnP unless NFSC_NET_UPNP=0 or "upnp=0").
            std::string port, peer, upnp = "1", code, relayAt;
            if (const char* e = std::getenv("NFSC_NET_CODE")) code = e;
            if (const char* e = std::getenv("NFSC_NET_RELAY")) relayAt = e;
            if (const char* e = std::getenv("NFSC_NET_PORT")) port = e;
            if (const char* e = std::getenv("NFSC_NET_UPNP")) upnp = e;
            if (const char* e = std::getenv("NFSC_NET_PEER")) peer = e;
            if (port.empty())
            {
                std::FILE* f = _wfopen((files::DataDir() / "netplay.ini").c_str(), L"r");
                if (f)
                {
                    char line[256];
                    while (std::fgets(line, sizeof line, f))
                    {
                        std::string l = line;
                        while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
                        if (l.rfind("port=", 0) == 0) port = l.substr(5);
                        if (l.rfind("peer=", 0) == 0) peer = l.substr(5);
                        if (l.rfind("upnp=", 0) == 0) upnp = l.substr(5);
                        if (l.rfind("code=", 0) == 0 && code.empty()) code = l.substr(5);
                        if (l.rfind("relay=", 0) == 0 && relayAt.empty()) relayAt = l.substr(6);
                    }
                    std::fclose(f);
                }
            }
            // The project's relay server (tools/nfsc-relay), unless netplay.ini's relay= names another, or
            // relay=off. Players meet there by a 6-letter code, whatever their routers do.
            if (relayAt.empty()) relayAt = "157.151.163.12:40000";
            if (relayAt == "off" || relayAt == "0") relayAt.clear();
            if (port.empty() && !code.empty()) port = "0";  // joining by code: any free port
            if (port.empty()) return false;
            WSADATA wsa;
            WSAStartup(MAKEWORD(2, 2), &wsa);
            gSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            sockaddr_in me{};
            me.sin_family = AF_INET;
            me.sin_port = htons(uint16_t(std::atoi(port.c_str())));
            me.sin_addr.s_addr = htonl(INADDR_ANY);
            if (bind(gSocket, reinterpret_cast<sockaddr*>(&me), sizeof me) != 0)
            {
                nfsc::log("netplay: can't listen on UDP port %s", port.c_str());
                return false;
            }
            {
                std::random_device rd;
                while (!gMyId) gMyId = rd();
                nfsc::log("netplay: my player id %08X", gMyId);
            }
            gDropDirect = [] { const char* e = std::getenv("NFSC_NET_TEST_NO_DIRECT"); return e && *e == '1'; }();
            // NFSC_NET_TEST_RELAY_PORT: this copy also runs a relay (for the two-copy tests).
            if (const char* e = std::getenv("NFSC_NET_TEST_RELAY_PORT"))
            {
                uint16_t rp = uint16_t(std::atoi(e));
                std::thread([rp] {
                    SOCKET rs = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                    sockaddr_in a{};
                    a.sin_family = AF_INET;
                    a.sin_port = htons(rp);
                    a.sin_addr.s_addr = htonl(INADDR_ANY);
                    if (bind(rs, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { nfsc::log("netplay: test relay can't use port %u", unsigned(rp)); return; }
                    nfsc::log("netplay: test relay on UDP port %u", unsigned(rp));
                    relay::Core core;
                    uint8_t b[2048];
                    for (;;)
                    {
                        sockaddr_in f{};
                        int fl = sizeof f;
                        int n = recvfrom(rs, reinterpret_cast<char*>(b), sizeof b, 0, reinterpret_cast<sockaddr*>(&f), &fl);
                        if (n <= 0) continue;
                        core.Handle(b, size_t(n), { f.sin_addr.s_addr, f.sin_port }, [&](const relay::Endpoint& to, const uint8_t* d, size_t len) {
                            sockaddr_in t{};
                            t.sin_family = AF_INET;
                            t.sin_addr.s_addr = to.ip;
                            t.sin_port = to.port;
                            sendto(rs, reinterpret_cast<const char*>(d), int(len), 0, reinterpret_cast<sockaddr*>(&t), sizeof t);
                        });
                    }
                }).detach();
            }
            if (!relayAt.empty())
            {
                size_t colon = relayAt.rfind(':');
                std::string host = colon == std::string::npos ? relayAt : relayAt.substr(0, colon);
                std::string service = colon == std::string::npos ? "40000" : relayAt.substr(colon + 1);
                addrinfo hints{}, *res = nullptr;
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_DGRAM;
                if (getaddrinfo(host.c_str(), service.c_str(), &hints, &res) == 0 && res)
                {
                    std::memcpy(&gRelay, res->ai_addr, sizeof gRelay);
                    freeaddrinfo(res);
                    gUseRelay = true;
                }
                else
                    nfsc::log("netplay: can't find the relay %s", relayAt.c_str());
            }
            std::string joinCode = normalizeCode(code);
            if (peer.empty() && joinCode.size() == 10)
            {
                // A code made from the host's address: no relay needed.
                if (!decodeIpCode(joinCode, gPeer)) { nfsc::log("netplay: the join code %s isn't valid", code.c_str()); return false; }
                {
                    std::lock_guard l(gStateLock);
                    addPeer(gPeer, "joining the host at");
                }
                char ip[64];
                inet_ntop(AF_INET, &gPeer.sin_addr, ip, sizeof ip);
                peer = std::string(ip) + ":" + std::to_string(ntohs(gPeer.sin_port));
                gUseRelay = false;
            }
            else if (!joinCode.empty() || (peer.empty() && gUseRelay))
            {
                if (!gUseRelay) { nfsc::log("netplay: the join code %s needs a relay (relay= in netplay.ini)", code.c_str()); return false; }
                if (joinCode.empty())
                {
                    // Hosting through the relay: make up a room code (NFSC_NET_TEST_HOST_CODE for tests).
                    const char* fixed = std::getenv("NFSC_NET_TEST_HOST_CODE");
                    joinCode = fixed ? normalizeCode(fixed) : std::string();
                    std::random_device rd;
                    while (joinCode.size() < 6) joinCode += kCodeChars[rd() % 32];
                    setJoinCode(joinCode.substr(0, 3) + "-" + joinCode.substr(3));
                    gLearnPeer = true;
                }
                std::memset(gCode, 0, sizeof gCode);
                std::memcpy(gCode, joinCode.data(), std::min(joinCode.size(), sizeof gCode));
                nfsc::log("netplay: meeting at the relay %s with code %s", relayAt.c_str(), joinCode.c_str());
                std::thread(checkFirewall).detach();
                std::thread([] {
                    std::this_thread::sleep_for(std::chrono::seconds(15));
                    if (!gRelayHeard) nfsc::log("netplay: nothing has come back from the relay in 15 s: incoming packets "
                                                "don't reach the game (Windows Firewall or an antivirus?)");
                }).detach();
                std::thread([] {
                    uint8_t hello[4 + relay::kCodeLen];
                    std::memcpy(hello, "NFSR", 4);
                    std::memcpy(hello + 4, gCode, relay::kCodeLen);
                    for (;;)
                    {
                        sendto(gSocket, reinterpret_cast<const char*>(hello), sizeof hello, 0, reinterpret_cast<sockaddr*>(&gRelay), sizeof gRelay);
                        std::this_thread::sleep_for(std::chrono::seconds(2));
                    }
                }).detach();
                if (gLearnPeer && upnp != "0")
                {
                    uint16_t p = uint16_t(std::atoi(port.c_str()));
                    std::thread([p] { openUpnp(p); }).detach();
                }
                std::thread(receive).detach();
                return true;
            }
            if (peer.empty())
            {
                gLearnPeer = true;
                nfsc::log("netplay: hosting on UDP port %s, waiting for a friend", port.c_str());
                if (upnp != "0")
                {
                    uint16_t p = uint16_t(std::atoi(port.c_str()));
                    std::thread([p] { openUpnp(p); }).detach();
                }
            }
            else
            {
                size_t colon = peer.rfind(':');
                std::string host = colon == std::string::npos ? peer : peer.substr(0, colon);
                std::string service = colon == std::string::npos ? port : peer.substr(colon + 1);
                addrinfo hints{}, *res = nullptr;
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_DGRAM;
                if (getaddrinfo(host.c_str(), service.c_str(), &hints, &res) != 0 || !res)
                {
                    nfsc::log("netplay: can't find %s", peer.c_str());
                    return false;
                }
                std::memcpy(&gPeer, res->ai_addr, sizeof gPeer);
                freeaddrinfo(res);
                {
                    std::lock_guard l(gStateLock);
                    addPeer(gPeer, "sending to");
                }
                nfsc::log("netplay: listening on UDP %s, sending to %s", port.c_str(), peer.c_str());
            }
            std::thread(receive).detach();
            return true;
#else
            return false;
#endif
        }

        void send(uint32_t body)
        {
#if defined(_WIN32)
            static uint32_t seq = 0;
            static auto last = std::chrono::steady_clock::now();
            auto now = std::chrono::steady_clock::now();
            if (now - last < std::chrono::milliseconds(33)) return;
            last = now;
            {
                // Forget players gone for a minute (their cars are left to traffic) and, hosting or with a
                // relay, addresses silent for 30 s.
                std::lock_guard l(gStateLock);
                for (auto it = gRemotes.begin(); it != gRemotes.end();)
                {
                    if (now - it->second.lastAny > std::chrono::seconds(60))
                    {
                        nfsc::log("netplay: %s (player %08X) left", it->second.name().c_str(), it->first);
                        std::lock_guard t(gTrafficLock);
                        for (auto b = gFriendBodies.begin(); b != gFriendBodies.end();)
                            b = b->second == it->first ? gFriendBodies.erase(b) : std::next(b);
                        it = gRemotes.erase(it);
                    }
                    else
                        ++it;
                }
                if (gLearnPeer || gUseRelay)
                    for (size_t i = gPeers.size(); i-- > 0;)
                        if (now - gPeers[i].added > std::chrono::seconds(30) && now - gPeers[i].heard > std::chrono::seconds(30))
                            gPeers.erase(gPeers.begin() + i);
                if (gPeers.empty() && !gUseRelay) return;  // hosting and nobody joined yet
            }
            Packet p;
            std::memcpy(p.magic, "NFSN", 4);
            p.seq = ++seq;
            std::memcpy(p.matrix, guest::base() + body + 0x10, 64);
            std::memcpy(p.velocity, guest::base() + body + 0x50, 16);
            p.carKey = gPlayerCarKey.load();
            {
                std::lock_guard l(gStateLock);
                p.flags = hearAllDirectly(now) ? 1 : 0;
            }
            p.sender = gMyId;
            sendOut(&p, sizeof p);
            static auto lastParts = now - std::chrono::hours(1);
            if (now - lastParts >= std::chrono::seconds(1))
            {
                lastParts = now;
                PartsPacket parts;
                bool have;
                {
                    std::lock_guard l(gStateLock);
                    have = gHaveMyParts;
                    parts = gMyParts;
                }
                parts.sender = gMyId;
                if (have) sendOut(&parts, sizeof parts);
            }
#endif
        }
    }
}

extern "C" PPC_FUNC(__imp__sub_82266A80);
// Per frame and car: copies the simulation's matrix (this+40) into the car's body (this+32, at +0x10).
PPC_FUNC(sub_82266A80)
{
    using namespace nfsc::netplay;
    uint32_t self = ctx.r3.u32;
    __imp__sub_82266A80(ctx, base);
    static const bool on = [] { gNetOn = startNet(); return gNetOn; }();
    if (!on) return;
    nfsc::guest::setBase(base);
    uint32_t body = nfsc::guest::load32(self + 32);
    if (body && body == gPlayerBody.load())
    {
        static bool told = false;
        static const bool stats = [] { const char* e = std::getenv("NFSC_SPAWN_STATS"); return e && *e == '1'; }();
        if (stats && !told) { told = true; nfsc::log("spawn: car bodies are updated on thread %lu", GetCurrentThreadId()); }
        send(body);
        return;
    }
    if (!body) return;
    auto now = std::chrono::steady_clock::now();
    // Each friend's car waits in the traffic pool at the map origin until traffic puts it on the road. Show
    // the friend on it once it's on the road; let go of it if traffic takes it back (back at the origin).
    uint32_t owner = 0;
    {
        std::lock_guard l(gTrafficLock);
        auto it = gFriendBodies.find(body);
        if (it != gFriendBodies.end()) owner = it->second;
    }
    if (owner)
    {
        // NFSC_NET_PUPPET_POOLED=1: a test. Show the friend on their car as soon as it's built, without waiting
        // for traffic to put it on the road.
        static const bool pooled = [] { const char* e = std::getenv("NFSC_NET_PUPPET_POOLED"); return e && *e == '1'; }();
        bool onRoad = pooled || std::fabs(f32(body + 0x40)) + std::fabs(f32(body + 0x44)) > 50.0f;
        std::lock_guard l(gStateLock);
        auto r = gRemotes.find(owner);
        if (r != gRemotes.end())
        {
            Remote& R = r->second;
            if (onRoad && R.body != body && (!R.body || now - R.bodySeen > std::chrono::seconds(1)))
            {
                R.body = body;
                R.bodySeen = now;
                gPuppetBody = body;
                nfsc::log("netplay: %.1f s: traffic put %s's car on the road (body %08X at %.0f %.0f)", secs(), R.name().c_str(), body, f32(body + 0x40), f32(body + 0x44));
            }
            else if (!onRoad && R.body == body)
            {
                R.body = 0;
                nfsc::log("netplay: traffic took %s's car %08X back", R.name().c_str(), body);
            }
            if (R.body == body) R.bodySeen = now;
        }
    }
    // NFSC_TRAFFIC_WATCH=1: a test. Log every traffic car's (and the friends' cars') position every 10 s and
    // don't move any of them, to see when the game puts pooled cars on the road.
    static const bool watch = [] { const char* e = std::getenv("NFSC_TRAFFIC_WATCH"); return e && *e == '1'; }();
    if (watch)
    {
        bool traffic;
        {
            std::lock_guard l(gTrafficLock);
            traffic = gTraffic.count(body) != 0;
        }
        if (!owner && !traffic) return;
        static std::mutex wl;
        static std::map<uint32_t, std::chrono::steady_clock::time_point> lastLog;
        std::lock_guard l(wl);
        auto& t = lastLog[body];
        if (now - t < std::chrono::seconds(10)) return;
        t = now;
        float vx = f32(body + 0x50), vy = f32(body + 0x54), vz = f32(body + 0x58);
        nfsc::log("traffic-watch: %s %08X at (%.1f %.1f %.1f) %.0f mph", owner ? "FRIEND" : "car", body,
            f32(body + 0x40), f32(body + 0x44), f32(body + 0x48), std::sqrt(vx * vx + vy * vy + vz * vz) * 2.237f);
        return;
    }
    if (!owner)
    {
        // A plain traffic car on the road: the stand-in for a friend whose own car isn't on the road yet.
        bool isTraffic;
        {
            std::lock_guard l(gTrafficLock);
            auto it = gTraffic.find(body);
            isTraffic = it != gTraffic.end();
            if (isTraffic) it->second = now;
        }
        if (!isTraffic) return;
        static const bool standInsOn = [] { const char* e = std::getenv("NFSC_NET_STAND_IN"); return !(e && *e == '0'); }();
        if (!standInsOn) return;
        bool onRoad = std::fabs(f32(body + 0x40)) + std::fabs(f32(body + 0x44)) > 50.0f;
        std::lock_guard l(gStateLock);
        for (auto& [id, r] : gRemotes)
            if (r.standIn == body) owner = id;
        if (owner)
        {
            Remote& R = gRemotes[owner];
            if (!onRoad || R.realShown(now))
            {
                R.standIn = 0;
                nfsc::log("netplay: %.1f s: %s's stand-in %08X let go (%s)", secs(), R.name().c_str(), body, onRoad ? "their own car is on the road" : "traffic took it back");
                return;
            }
            R.standInSeen = now;
        }
        else if (onRoad)
        {
            for (auto& [id, r] : gRemotes)
                if (r.haveState && now - r.at < std::chrono::seconds(2) && !r.realShown(now) &&
                    (!r.standIn || now - r.standInSeen > std::chrono::seconds(1)))
                {
                    r.standIn = body;
                    r.standInSeen = now;
                    owner = id;
                    nfsc::log("netplay: %.1f s: traffic car %08X stands in for %s until their own car is ready", secs(), body, r.name().c_str());
                    break;
                }
        }
        if (!owner) return;
    }
    // The friend's latest car state (moved on along its velocity below).
    Packet st;
    std::chrono::steady_clock::time_point at;
    {
        std::lock_guard l(gStateLock);
        auto r = gRemotes.find(owner);
        if (r == gRemotes.end() || (r->second.body != body && r->second.standIn != body) || !r->second.haveState ||
            now - r->second.at > std::chrono::seconds(2)) return;
        st = r->second.state;
        at = r->second.at;
    }
    uint8_t matrix[64];
    std::memcpy(matrix, st.matrix, 64);
    // Between updates, carry the car on along its velocity (up to half a second).
    {
        float dt = std::min(0.5f, std::chrono::duration<float>(now - at).count());
        for (int k = 0; k < 3; k++)
        {
            uint32_t raw, vraw;
            std::memcpy(&raw, matrix + 48 + k * 4, 4);
            std::memcpy(&vraw, st.velocity + k * 4, 4);
            raw = __builtin_bswap32(raw);
            vraw = __builtin_bswap32(vraw);
            float p, v;
            std::memcpy(&p, &raw, 4);
            std::memcpy(&v, &vraw, 4);
            p += v * dt;
            std::memcpy(&raw, &p, 4);
            raw = __builtin_bswap32(raw);
            std::memcpy(matrix + 48 + k * 4, &raw, 4);
        }
        // NFSC_NET_TEST_FACE=1: turn it round to face us (negate the forward and side rows; big-endian floats,
        // so the sign is the top bit of each float's first byte), to see its front, hood and paint.
        static const bool face = [] { const char* e = std::getenv("NFSC_NET_TEST_FACE"); return e && *e == '1'; }();
        if (face)
            for (int row = 0; row < 2; row++)
                for (int k = 0; k < 3; k++) matrix[row * 16 + k * 4] ^= 0x80;
    }
    // NFSC_NET_TEST_AHEAD=<metres>: test the display by putting the other car that far ahead of our own
    // (rotation row 0 is the car's forward direction), facing the same way.
    static const float ahead = [] { const char* e = std::getenv("NFSC_NET_TEST_AHEAD"); return e ? float(std::atof(e)) : 0.0f; }();
    if (ahead != 0 && gPlayerBody.load())
    {
        uint32_t me = gPlayerBody.load();
        std::memcpy(matrix, nfsc::guest::base() + me + 0x10, 64);
        // NFSC_NET_TEST_SIDE="a,b,...": also that many metres to the side (rotation row 1), cycling through
        // the values every 20 s.
        static const std::vector<float> sides = [] {
            std::vector<float> v;
            if (const char* e = std::getenv("NFSC_NET_TEST_SIDE"))
                for (const char* q = e; *q;)
                {
                    char* end;
                    float f = std::strtof(q, &end);
                    if (end == q) break;
                    v.push_back(f);
                    q = *end == ',' ? end + 1 : end;
                }
            return v;
        }();
        float side = 0;
        if (!sides.empty())
        {
            auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            side = sides[size_t(secs / 20) % sides.size()];
        }
        for (int k = 0; k < 3; k++)
        {
            uint32_t raw = nfsc::guest::load32(me + 0x40 + k * 4);
            float p;
            std::memcpy(&p, &raw, 4);
            p += f32(me + 0x10 + k * 4) * ahead + f32(me + 0x20 + k * 4) * side;
            std::memcpy(&raw, &p, 4);
            raw = __builtin_bswap32(raw);
            std::memcpy(matrix + 48 + k * 4, &raw, 4);
        }
    }
    std::memcpy(nfsc::guest::base() + body + 0x10, matrix, 64);
    std::memcpy(nfsc::guest::base() + body + 0x50, st.velocity, 16);
    uint32_t sim = nfsc::guest::load32(self + 40);
    if (sim) std::memcpy(nfsc::guest::base() + sim, matrix, 64);
    static int shown = 0;
    if (++shown % 300 == 1) nfsc::log("netplay: showing player %08X on traffic body %08X (%d frames)", owner, body, shown);
}

// NFSC_FIND_VALUE=<hex>[,<hex>...] and NFSC_FIND_AT=<seconds>: at that time, find every aligned word in
// committed guest memory (and the image's data) holding one of those values and dump the words around it.
// Used to find the car's customization (paint, parts) from the car record key.
namespace
{
    void findValues()
    {
        const char* v = std::getenv("NFSC_FIND_VALUE");
        const char* t = std::getenv("NFSC_FIND_AT");
        if (!v || !t) return;
        std::vector<uint32_t> wanted;
        for (const char* p = v; *p;)
        {
            char* end;
            uint32_t x = uint32_t(std::strtoul(p, &end, 16));
            if (end == p) break;
            wanted.push_back(x);
            p = *end == ',' ? end + 1 : end;
        }
        std::this_thread::sleep_for(std::chrono::duration<double>(std::atof(t)));
        uint8_t* base = nfsc::guest::base();
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        for (auto r : { std::pair<uint32_t, uint32_t>{ 0x40000000, 0x7F000000 }, { 0xA0000000, 0xC0000000 }, { 0x82000000, 0x83000000 } })
        {
            uint64_t a = r.first;
            while (a < r.second)
            {
                MEMORY_BASIC_INFORMATION mi{};
                if (!VirtualQuery(base + a, &mi, sizeof mi)) break;
                uint64_t start = uint64_t(static_cast<uint8_t*>(mi.BaseAddress) - base), end = start + mi.RegionSize;
                if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD))
                    ranges.push_back({ uint32_t(std::max<uint64_t>(start, a)), uint32_t(std::min<uint64_t>(end, r.second) - std::max<uint64_t>(start, a)) });
                a = end;
            }
        }
        int hits = 0;
        for (auto& r : ranges)
            for (uint32_t off = 0; off + 4 <= r.second && hits < 40; off += 4)
            {
                uint32_t x = nfsc::guest::load32(r.first + off);
                if (std::find(wanted.begin(), wanted.end(), x) == wanted.end()) continue;
                ++hits;
                uint32_t at = r.first + off;
                nfsc::log("find: %08X holds %08X", at, x);
                for (int row = -4; row < 8; row++)
                {
                    uint32_t a = at + row * 16;
                    if (a < r.first || a + 16 > r.first + r.second) continue;
                    nfsc::log("find:   %08X  %08X %08X %08X %08X", a, nfsc::guest::load32(a), nfsc::guest::load32(a + 4),
                        nfsc::guest::load32(a + 8), nfsc::guest::load32(a + 12));
                }
            }
        nfsc::log("find: %d places", hits);
        // NFSC_FIND_CARLIST=1: find the save's car list (FECarRecord, 0x14 bytes) from the player's record
        // (handle 0x8A, rx8, rx8), then what points at the list, with the words around each.
        if (std::getenv("NFSC_FIND_CARLIST"))
        {
            uint32_t list = 0;
            for (auto& r : ranges)
                for (uint32_t off = 0; off + 12 <= r.second && !list; off += 4)
                {
                    uint32_t a = r.first + off;
                    if (nfsc::guest::load32(a) == 0x8A && nfsc::guest::load32(a + 4) == 0xD6334437 && nfsc::guest::load32(a + 8) == 0xD6334437)
                        list = a - 0x8A * 0x14;
                }
            nfsc::log("carlist: base %08X", list);
            if (!list) return;
            for (int row = -16; row < 2; row++)
            {
                uint32_t a = list + row * 16;
                nfsc::log("carlist: before %08X  %08X %08X %08X %08X", a, nfsc::guest::load32(a), nfsc::guest::load32(a + 4),
                    nfsc::guest::load32(a + 8), nfsc::guest::load32(a + 12));
            }
            int refs = 0;
            for (auto& r : ranges)
                for (uint32_t off = 0; off + 4 <= r.second && refs < 20; off += 4)
                {
                    uint32_t a = r.first + off, x = nfsc::guest::load32(a);
                    if (x < list - 0x400 || x > list + 0x40) continue;
                    ++refs;
                    nfsc::log("carlist: %08X points to %08X (list %+d)", a, x, int(x - list));
                    for (int row = -6; row < 10; row++)
                    {
                        uint32_t b = (a & ~15u) + row * 16;
                        nfsc::log("carlist:   %08X  %08X %08X %08X %08X", b, nfsc::guest::load32(b), nfsc::guest::load32(b + 4),
                            nfsc::guest::load32(b + 8), nfsc::guest::load32(b + 12));
                    }
                }
            nfsc::log("carlist: %d pointers to it", refs);
            // The object holding the list (vtable at list-0x14) has two pointers just before it; dump what
            // they point at (likely the customization records).
            uint32_t p1 = nfsc::guest::load32(list - 0x10), p2 = nfsc::guest::load32(list - 0x0C);
            uint32_t lo = std::min(p1, p2), hi = std::max(p1, p2) + 0x400;
            if (lo >= 0xA0000000 && hi < 0xC0000000 && hi - lo < 0x10000)
                for (uint32_t a = lo & ~31u; a < hi; a += 32)
                {
                    char line[256];
                    int n = std::snprintf(line, sizeof line, "custdump: %08X", a);
                    for (int i = 0; i < 8; i++) n += std::snprintf(line + n, sizeof line - n, " %08X", nfsc::guest::load32(a + i * 4));
                    nfsc::log("%s", line);
                }
        }
    }
    struct FindStart { FindStart() { if (std::getenv("NFSC_FIND_VALUE")) std::thread(findValues).detach(); } } gFindStart;
}

// NFSC_DUMP_RANGE=<hex from>-<hex to> at NFSC_FIND_AT seconds: dump those guest words (16 per line).
namespace
{
    void dumpRange()
    {
        const char* r = std::getenv("NFSC_DUMP_RANGE");
        const char* t = std::getenv("NFSC_FIND_AT");
        const char* ts = std::getenv("NFSC_RANGE_AT");  // "t1,t2,...": dump at each of these times instead
        if (!r || (!t && !ts)) return;
        std::vector<double> times;
        if (ts)
            for (const char* q = ts; *q;)
            {
                char* e;
                double v = std::strtod(q, &e);
                if (e == q) break;
                times.push_back(v);
                q = *e == ',' ? e + 1 : e;
            }
        else
            times.push_back(std::atof(t) + 2);
        // Parse the ranges once.
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        for (const char* p = r; *p;)
        {
            char* end;
            uint32_t from = uint32_t(std::strtoul(p, &end, 16));
            if (end == p) break;
            uint32_t to = from + 0x1000;
            if (*end == '-') to = uint32_t(std::strtoul(end + 1, &end, 16));
            ranges.push_back({ from & ~31u, to });
            p = *end == ';' ? end + 1 : end;
        }
        // Copy the words at each time (logging is slow), then log: everything for one time, or with several
        // times only the 32-byte lines that differ between them.
        std::vector<std::vector<uint32_t>> snaps;
        auto start = std::chrono::steady_clock::now();
        for (double when : times)
        {
            std::this_thread::sleep_until(start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(when)));
            std::vector<uint32_t> w;
            for (auto& g : ranges)
                for (uint32_t a = g.first; a < g.second; a += 4) w.push_back(nfsc::guest::load32(a));
            snaps.push_back(std::move(w));
        }
        size_t i = 0, shown = 0;
        for (auto& g : ranges)
            for (uint32_t a = g.first; a < g.second; a += 32, i += 8)
            {
                bool whole = g.second - g.first <= 0x800;  // small ranges: shown in full (first time only)
                bool differs = snaps.size() == 1 || whole;
                for (size_t s = 1; s < snaps.size() && !differs; s++)
                    for (int k = 0; k < 8 && i + k < snaps[0].size(); k++) differs |= snaps[s][i + k] != snaps[0][i + k];
                if (!differs || shown++ >= 1500) continue;
                for (size_t s = 0; s < snaps.size(); s++)
                {
                    if (whole && s > 0)
                    {
                        bool same = true;
                        for (int k = 0; k < 8 && i + k < snaps[0].size(); k++) same &= snaps[s][i + k] == snaps[0][i + k];
                        if (same) continue;
                    }
                    char line[256];
                    int n = std::snprintf(line, sizeof line, "dump@%.0f: %08X", times[s], a);
                    for (int k = 0; k < 8 && i + k < snaps[s].size(); k++) n += std::snprintf(line + n, sizeof line - n, " %08X", snaps[s][i + k]);
                    nfsc::log("%s", line);
                }
            }
    }
    struct DumpStart { DumpStart() { if (std::getenv("NFSC_DUMP_RANGE")) std::thread(dumpRange).detach(); } } gDumpStart;
}

// NFSC_DIFF_AT=<t1>,<t2>[,<t3>]: find the memory that changes with one setting. Snapshot committed guest memory
// at t1, keep the words unchanged a second later; at t2 (after the setting changed) keep the ones that changed
// and stay so a second later; at t3 (after it was changed back) keep the ones back at their t1 value. Logs
// what's left with the words around it.
namespace
{
    void diffRun()
    {
        const char* e = std::getenv("NFSC_DIFF_AT");
        if (!e) return;
        double t[3] = {};
        int nt = std::sscanf(e, "%lf,%lf,%lf", &t[0], &t[1], &t[2]);
        if (nt < 2) return;  // two times: a change that stays (a purchase), no going back
        auto start = std::chrono::steady_clock::now();
        auto until = [&](double s) { std::this_thread::sleep_until(start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(s))); };
        struct Region { uint32_t at; std::vector<uint32_t> words; std::vector<uint8_t> stable; };
        std::vector<Region> regions;
        until(t[0]);
        uint8_t* base = nfsc::guest::base();  // (set once the game is running, not at startup)
        for (auto r : { std::pair<uint32_t, uint32_t>{ 0x40000000, 0x7F000000 }, { 0xA0000000, 0xC0000000 } })
        {
            uint64_t a = r.first;
            while (a < r.second)
            {
                MEMORY_BASIC_INFORMATION mi{};
                if (!VirtualQuery(base + a, &mi, sizeof mi)) break;
                uint64_t s0 = uint64_t(static_cast<uint8_t*>(mi.BaseAddress) - base), s1 = s0 + mi.RegionSize;
                if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD))
                {
                    Region g;
                    g.at = uint32_t(std::max<uint64_t>(s0, a));
                    size_t n = size_t((std::min<uint64_t>(s1, r.second) - g.at) / 4);
                    g.words.assign(reinterpret_cast<uint32_t*>(base + g.at), reinterpret_cast<uint32_t*>(base + g.at) + n);
                    regions.push_back(std::move(g));
                }
                a = s1;
            }
        }
        until(t[0] + 1);
        size_t stable = 0;
        for (auto& g : regions)
        {
            g.stable.assign(g.words.size(), 0);
            const uint32_t* live = reinterpret_cast<uint32_t*>(base + g.at);
            for (size_t i = 0; i < g.words.size(); i++)
                if (live[i] == g.words[i]) { g.stable[i] = 1; ++stable; }
        }
        nfsc::log("diff: %zu regions, %zu stable words", regions.size(), stable);
        struct Cand { uint32_t at, before, after; };
        std::vector<Cand> cands;
        until(t[1]);
        for (auto& g : regions)
        {
            const uint32_t* live = reinterpret_cast<uint32_t*>(base + g.at);
            for (size_t i = 0; i < g.words.size(); i++)
                if (g.stable[i] && live[i] != g.words[i]) cands.push_back({ uint32_t(g.at + i * 4), g.words[i], live[i] });
        }
        nfsc::log("diff: %zu words changed with the setting", cands.size());
        until(t[1] + 1);
        std::vector<Cand> kept;
        for (auto& c : cands)
            if (*reinterpret_cast<uint32_t*>(base + c.at) == c.after) kept.push_back(c);
        nfsc::log("diff: %zu of them stayed changed", kept.size());
        std::vector<Cand> back;
        if (nt == 3)
        {
            until(t[2]);
            for (auto& c : kept)
                if (*reinterpret_cast<uint32_t*>(base + c.at) == c.before) back.push_back(c);
            nfsc::log("diff: %zu went back when the setting went back", back.size());
        }
        else
            back = kept;
        // Where they cluster (per 64 KB).
        {
            std::map<uint32_t, int> blocks;
            for (auto& c : back) blocks[c.at >> 16]++;
            std::string line;
            for (auto& b : blocks)
            {
                char buf[32];
                std::snprintf(buf, sizeof buf, " %04X:%d", b.first, b.second);
                line += buf;
                if (line.size() > 180) { nfsc::log("diff: blocks%s", line.c_str()); line.clear(); }
            }
            if (!line.empty()) nfsc::log("diff: blocks%s", line.c_str());
        }
        // What a list of parts should look like: a pointer that moves a little within the parts database, or
        // a 16-bit part number that changes by a little (the other half of the word unchanged).
        {
            std::map<uint32_t, int> count;
            for (auto& c : back) count[c.at >> 16]++;
            int ptrs = 0, idx = 0;
            for (auto& c : back)
            {
                uint32_t b = _byteswap_ulong(c.before), a = _byteswap_ulong(c.after);
                uint32_t d = a > b ? a - b : b - a;
                bool ptr = b >= 0x40000000 && a >= 0x40000000 && d < 0x100000 && count[c.at >> 16] <= 400;
                bool half = ((a ^ b) & 0xFFFF0000) == 0 || ((a ^ b) & 0x0000FFFF) == 0;
                uint32_t hb = ((a ^ b) & 0xFFFF0000) ? b >> 16 : b & 0xFFFF, ha = ((a ^ b) & 0xFFFF0000) ? a >> 16 : a & 0xFFFF;
                bool index = half && !ptr && (ha > hb ? ha - hb : hb - ha) < 0x800 && b != 0 && count[c.at >> 16] <= 400 && (a >> 24) != 0x3F && (a >> 24) != 0xBF && (a >> 24) != 0x40 && (a >> 24) != 0xC0;
                if ((ptr && ptrs++ < 120) || (index && idx++ < 120))
                {
                    uint32_t q = c.at & ~15u;
                    nfsc::log("diff-%s: %08X %08X -> %08X | %08X: %08X %08X %08X %08X | %08X %08X %08X %08X", ptr ? "ptr" : "idx", c.at, b, a, q,
                        nfsc::guest::load32(q - 16), nfsc::guest::load32(q - 12), nfsc::guest::load32(q - 8), nfsc::guest::load32(q - 4),
                        nfsc::guest::load32(q), nfsc::guest::load32(q + 4), nfsc::guest::load32(q + 8), nfsc::guest::load32(q + 12));
                }
            }
            nfsc::log("diff: %d pointer moves, %d part-number changes", ptrs, idx);
        }
        // A table of part pointers: before and after both point into the same 1 MB, and so do the words on
        // either side, which didn't change.
        {
            auto sameMb = [](uint32_t a, uint32_t b) { return a >> 20 == b >> 20 && a >= 0x40000000; };
            std::vector<Cand> tables;
            for (auto& c : back)
            {
                uint32_t b = _byteswap_ulong(c.before), a = _byteswap_ulong(c.after);
                if (!sameMb(a, b)) continue;
                int neighbours = 0;
                for (int d : { -8, -4, 4, 8 })
                {
                    uint32_t n = nfsc::guest::load32(c.at + d);
                    if (sameMb(n, b)) ++neighbours;
                }
                if (neighbours >= 3) tables.push_back(c);
            }
            nfsc::log("diff: %zu look like an entry in a table of pointers", tables.size());
            // Then the quiet places: 64 KB blocks where 12 or fewer words changed (render data changes in
            // thousands; a record of settings in a few).
            std::map<uint32_t, int> count;
            for (auto& c : back) count[c.at >> 16]++;
            std::vector<Cand> quiet = tables;
            for (auto& c : back)
                if (count[c.at >> 16] <= 12 && std::find_if(tables.begin(), tables.end(), [&](const Cand& t) { return t.at == c.at; }) == tables.end())
                    quiet.push_back(c);
            nfsc::log("diff: %zu in quiet places", quiet.size());
            back = quiet;
        }
        int shown = 0;
        for (auto& c : back)
        {
            if (shown++ >= 300) break;
            uint32_t a = c.at & ~15u;
            nfsc::log("diff: %08X %08X -> %08X | %08X: %08X %08X %08X %08X | %08X %08X %08X %08X", c.at, _byteswap_ulong(c.before),
                _byteswap_ulong(c.after), a, nfsc::guest::load32(a - 16), nfsc::guest::load32(a - 12), nfsc::guest::load32(a - 8),
                nfsc::guest::load32(a - 4), nfsc::guest::load32(a), nfsc::guest::load32(a + 4), nfsc::guest::load32(a + 8),
                nfsc::guest::load32(a + 12));
        }
    }
    struct DiffStart { DiffStart() { if (std::getenv("NFSC_DIFF_AT")) std::thread(diffRun).detach(); } } gDiffStart;
}

// sub_821150A8 sets up the parameters a car is built from. The free-roam player car loader (sub_82532BE8,
// lr 82533090) passes the car key (r6), 0x4B (r9) and the car's customization record (r10: 16-bit part
// numbers, FFFF = empty; paint is parts too). The free-roam wingman (sub_8211CE30, lr 8211CFFC) passes
// r9 = r10 = 0 (no customization). Netplay: keep the player's record to send, and give the wingman the
// friend's car key and record, so the friend's car shows with their parts and paint.
// NFSC_NET_PARTS=0 turns the wingman side off. NFSC_CAR_ARGS=1 logs the calls.
namespace nfsc::netplay
{
    // The name shown over our car on the friends' screens: NFSC_GAMERTAG, else "name=" in netplay.ini, else
    // "Player".
    std::string myName()
    {
        static const std::string name = [] {
            if (const char* e = std::getenv("NFSC_GAMERTAG"); e && *e) return std::string(e);
            std::string n;
            if (std::FILE* f = _wfopen((files::DataDir() / "netplay.ini").c_str(), L"r"))
            {
                char line[256];
                while (std::fgets(line, sizeof line, f))
                {
                    std::string l = line;
                    while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
                    if (l.rfind("name=", 0) == 0) n = l.substr(5);
                }
                std::fclose(f);
            }
            return n.empty() ? std::string("Player") : n;
        }();
        return name;
    }
    // The line shown at the top of the screen (render/name_tags.cpp): the join code while hosting, who
    // joined, or who was lost. Empty when there's nothing to say.
    std::string StatusLine()
    {
        if (!gNetOn) return {};
        auto now = std::chrono::steady_clock::now();
        std::string joined, lost;
        int players = 1;
        bool relayed = false;
        {
            std::lock_guard l(gStateLock);
            for (auto& [id, r] : gRemotes)
            {
                if (now - r.lastAny > std::chrono::seconds(5))
                {
                    if (now - r.lastAny < std::chrono::seconds(20)) lost = r.name();
                    continue;
                }
                players++;
                if (now - r.firstContact < std::chrono::seconds(8)) { joined = r.name(); relayed = r.viaRelay; }
            }
        }
        std::string count = players > 2 ? "  (" + std::to_string(players) + " players)" : "";
        if (!joined.empty()) return joined + " joined" + (relayed ? "  through the relay" : "") + count;
        if (!lost.empty()) return "Lost contact with " + lost;
        if (players > 1) return {};
        std::lock_guard l(gStatusLock);
        bool contact = gLastAny != std::chrono::steady_clock::time_point{};
        if (contact) return {};
        if (!gFirewallNote.empty()) return gFirewallNote;
        if (gUseRelay && !gRelayHeard && secs() > 20) return "No answer from the relay  -  is Windows Firewall blocking NFS Carbon?";
        if (!gJoinCode.empty()) return "Hosting  -  join code: " + gJoinCode;
        if (!gHostProblem.empty()) return gHostProblem;
        return gLearnPeer ? "Hosting  -  waiting for friends" : "Looking for the host...";
    }
    // For the name tags (render/name_tags.cpp): where each friend's car is (world, z up) and their name.
    struct Tag { float x, y, z; std::string name; };
    void FriendTags(std::vector<Tag>& out)
    {
        if (!guest::base()) return;
        auto now = std::chrono::steady_clock::now();
        std::lock_guard l(gStateLock);
        for (auto& [id, r] : gRemotes)
        {
            uint32_t b = r.realShown(now) ? r.body : r.standIn && now - r.standInSeen < std::chrono::seconds(1) ? r.standIn : 0;
            if (!b) continue;
            if (!r.haveState || now - r.at > std::chrono::seconds(2)) continue;
            out.push_back({ f32(b + 0x40), f32(b + 0x44), f32(b + 0x48), r.name() });
        }
    }
    void takeMyParts(uint32_t key, uint32_t flags, uint32_t record)
    {
        uint8_t* b = guest::base();
        MEMORY_BASIC_INFORMATION mi{};
        if (record < 0x40000000 || !VirtualQuery(b + record, &mi, sizeof mi) || mi.State != MEM_COMMIT ||
            static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize < b + record + kPartsBytes) return;
        std::lock_guard l(gStateLock);
        std::memcpy(gMyParts.magic, "NFSP", 4);
        gMyParts.carKey = key;
        gMyParts.flags = flags;
        std::memcpy(gMyParts.record, b + record, kPartsBytes);
        std::snprintf(gMyParts.name, sizeof gMyParts.name, "%s", myName().c_str());
        // NFSC_NET_PARTS_TEST="slot=hex,...": change 16-bit slots in the copy that is sent (a test without
        // shop menus; slot 78 = hood, 0CBA = Beast on the RX-8).
        if (const char* t = std::getenv("NFSC_NET_PARTS_TEST"))
            for (const char* q = t; *q;)
            {
                char* e;
                unsigned long slot = std::strtoul(q, &e, 10);
                if (e == q || *e != '=') break;
                unsigned long v = std::strtoul(e + 1, &e, 16);
                if (slot * 2 + 1 < kPartsBytes)
                {
                    gMyParts.record[slot * 2] = uint8_t(v >> 8);
                    gMyParts.record[slot * 2 + 1] = uint8_t(v);
                    nfsc::log("netplay: test: sent slot %lu = %04lX", slot, v);
                }
                q = *e == ',' ? e + 1 : e;
            }
        gHaveMyParts = true;
        nfsc::log("netplay: my car's parts noted (car %08X)", key);
    }
    bool giveFriendParts(uint32_t id, uint32_t& key, uint32_t& flags, uint32_t& record)
    {
        static const bool off = [] { const char* e = std::getenv("NFSC_NET_PARTS"); return e && *e == '0'; }();
        if (off) return false;
        std::lock_guard l(gStateLock);
        auto r = gRemotes.find(id);
        if (r == gRemotes.end() || !r->second.haveParts || !r->second.parts.carKey) return false;
        // One guest copy of the record per friend (the car keeps pointing at it).
        static std::map<uint32_t, uint32_t> bufs;
        uint32_t& buf = bufs[id];
        if (!buf) buf = kernel::AllocateObject(kPartsBytes + 4);
        if (!buf) return false;
        std::memcpy(guest::base() + buf, r->second.parts.record, kPartsBytes);
        key = r->second.parts.carKey;
        flags = r->second.parts.flags;
        record = buf;
        return true;
    }
}

extern "C" PPC_FUNC(__imp__sub_821150A8);
PPC_FUNC(sub_821150A8)
{
    nfsc::guest::setBase(base);
    uint32_t lr = uint32_t(ctx.lr);
    if (lr == 0x82533090) nfsc::netplay::takeMyParts(ctx.r6.u32, ctx.r9.u32, ctx.r10.u32);
    // Traffic (lr 82118100, r9 = r10 = 0): while our traffic request for the friend's car is being built
    // (sub_82117FD8 hook), hand over their parts; the next traffic body is theirs.
    if (lr == 0x82118100 && nfsc::netplay::gFriendRequest)
    {
        using namespace nfsc::netplay;
        uint32_t key = ctx.r6.u32, flags = ctx.r9.u32, record = ctx.r10.u32;
        if (giveFriendParts(gFriendRequest, key, flags, record) && key == ctx.r6.u32)
        {
            ctx.r9.u32 = flags;
            ctx.r10.u32 = record;
            nfsc::log("netplay: player %08X's traffic car %08X gets their parts", gFriendRequest, key);
        }
        gNextTrafficFriend = gFriendRequest;
    }
    static const bool logArgs = [] { const char* e = std::getenv("NFSC_CAR_ARGS"); return e && *e == '1'; }();
    static int calls = 0;
    if (logArgs && calls++ < 12)
        nfsc::log("car-args: #%d lr %08X r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X r8 %08X r9 %08X r10 %08X", calls, lr,
            ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, ctx.r9.u32, ctx.r10.u32);
    __imp__sub_821150A8(ctx, base);
}

// sub_8211CE30(r3 = car manager, r4 = car name string) puts an AI car in the world: it looks for a car of
// that name in the manager's list (+184), hashes the name (sub_8218FF78, seed 0xABCDEF00 = the attrib key)
// and builds the car (sub_821150A8 at lr 8211CFFC, sub_8215F508). The free roam wingman comes from here.
// One car per friend: after the game's own call, call it again with our own name for each friend.
// NFSC_SPAWN_LOG=1 logs the calls; NFSC_SPAWN_TEST=<car name> spawns one extra car (test).
extern "C" PPC_FUNC(__imp__sub_8211CE30);
PPC_FUNC(sub_8211CE30)
{
    nfsc::guest::setBase(base);
    static const bool logOn = [] { const char* e = std::getenv("NFSC_SPAWN_LOG"); return e && *e == '1'; }();
    static const char* test = std::getenv("NFSC_SPAWN_TEST");
    static thread_local int depth = 0;
    uint32_t manager = ctx.r3.u32, name = ctx.r4.u32, lr = uint32_t(ctx.lr);
    char text[32] = {};
    if (name >= 0x40000000 || (name >= 0x82000000 && name < 0x83000000))
        for (int i = 0; i < 31; i++)
        {
            char c = char(nfsc::guest::base()[name + i]);
            if (!c) break;
            text[i] = (c >= 32 && c < 127) ? c : '?';
        }
    depth++;
    __imp__sub_8211CE30(ctx, base);
    depth--;
    uint32_t car = ctx.r3.u32;
    static int calls = 0;
    if ((logOn || test) && calls++ < 20)
        nfsc::log("spawn: lr %08X manager %08X (vtable %08X) name \"%s\" -> car %08X%s", lr, manager,
            nfsc::guest::load32(manager), text, car, depth ? " (ours)" : "");
    static bool spawned = false;
    if (test && *test && !spawned && depth == 0 && car)
    {
        spawned = true;
        uint32_t str = nfsc::kernel::AllocateObject(32);
        if (!str) return;
        size_t n = std::min<size_t>(std::strlen(test), 31);
        std::memcpy(nfsc::guest::base() + str, test, n);
        nfsc::guest::base()[str + n] = 0;
        PPCContext c = ctx;
        c.r3.u32 = manager;
        c.r4.u32 = str;
        c.lr = lr;
        depth++;
        sub_8211CE30(c, base);
        depth--;
        nfsc::log("spawn: test car \"%s\" -> %08X", test, c.r3.u32);
    }
}

// sub_82117FD8(r3 = traffic manager, r4 = car key, r5 = may build): gives traffic a car of that type: a free
// one from its list (+88) or, with r5, a new one (sub_821150A8 at lr 82118100, sub_8215F508). The traffic
// code then puts it on the road. A car built there as another type (changing the key at sub_821150A8) was
// never put on the road, so ask for the friend's car type here instead, when the friend has no car on the
// road. NFSC_NET_FRIEND_CAR=0 turns it off; NFSC_TRAFFIC_LOG=1 logs the requests.
// The traffic spawner: sub_82119C68(r3 = traffic manager) puts one car on the road (picks a spot and a
// type, asks for a car with sub_82117CF8 -> sub_82117FD8, places it). The game calls it from a timer event
// (sub_82117858). NFSC_SPAWN_STATS=1 logs how often it runs and how often it gets as far as asking for a car.
namespace nfsc::netplay
{
    std::atomic<uint32_t> gTrafficManager{ 0 };
    // Seconds since the first call (for timing logs).
    double secs()
    {
        static const auto t0 = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    thread_local bool gInSpawn = false, gSpawnAsked = false;
    std::atomic<uint32_t> gSpawnCalls{ 0 }, gSpawnAsks{ 0 };
}
extern "C" PPC_FUNC(__imp__sub_82119C68);
PPC_FUNC(sub_82119C68)
{
    using namespace nfsc::netplay;
    nfsc::guest::setBase(base);
    static const bool stats = [] { const char* e = std::getenv("NFSC_SPAWN_STATS"); return e && *e == '1'; }();
    gTrafficManager = ctx.r3.u32;
    gInSpawn = true;
    gSpawnAsked = false;
    uint32_t sp = ctx.r1.u32;
    static int traced = 0;
    if (stats && traced++ < 3)
        nfsc::log("spawn: called (manager %08X, thread %lu); stack %s", ctx.r3.u32, GetCurrentThreadId(), nfsc::guest::Backtrace(sp, 8).c_str());
    __imp__sub_82119C68(ctx, base);
    gInSpawn = false;
    gSpawnCalls++;
    if (gSpawnAsked) gSpawnAsks++;
    static auto last = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (stats && now - last > std::chrono::seconds(10))
    {
        last = now;
        nfsc::log("spawn: %u calls, %u asked for a car (since the last line)", gSpawnCalls.exchange(0), gSpawnAsks.exchange(0));
    }
}

// NFSC_REQ_TRACE=1: a test. For traffic requests that ask for a friend's car, log which of the helpers that
// sub_82117CF8 calls were reached (and what each returned), to see where a friend's car stops on its way to
// the road.
namespace nfsc::netplay
{
    thread_local bool gReqTrace = false, gReqMine = false;
    thread_local std::string gReqSteps;
    bool reqTraceOn() { static const bool on = [] { const char* e = std::getenv("NFSC_REQ_TRACE"); return e && *e == '1'; }(); return on; }
}
#define NFSC_REQ_STEP(addr)                                                                     \
    extern "C" PPC_FUNC(__imp__sub_##addr);                                                     \
    PPC_FUNC(sub_##addr)                                                                        \
    {                                                                                           \
        __imp__sub_##addr(ctx, base);                                                           \
        if (nfsc::netplay::gReqTrace)                                                           \
        {                                                                                       \
            char b[32];                                                                         \
            std::snprintf(b, sizeof b, " %s=%X", #addr, ctx.r3.u32);                           \
            nfsc::netplay::gReqSteps += b;                                                      \
        }                                                                                       \
    }
NFSC_REQ_STEP(82117C50)
NFSC_REQ_STEP(82117AB0)
NFSC_REQ_STEP(82116DF0)
NFSC_REQ_STEP(825EFFB0)
NFSC_REQ_STEP(825F00B0)
NFSC_REQ_STEP(823A6260)
NFSC_REQ_STEP(82116E38)
NFSC_REQ_STEP(82116E80)
NFSC_REQ_STEP(822D5C88)
NFSC_REQ_STEP(82116960)
NFSC_REQ_STEP(82118EF8)
extern "C" PPC_FUNC(__imp__sub_82117CF8);
PPC_FUNC(sub_82117CF8)
{
    using namespace nfsc::netplay;
    bool trace = reqTraceOn() && !gReqTrace;
    if (trace)
    {
        gReqTrace = true;
        gReqMine = false;
        gReqSteps.clear();
    }
    __imp__sub_82117CF8(ctx, base);
    if (trace)
    {
        gReqTrace = false;
        static int logged = 0;
        if (gReqMine && (logged++ < 30 || logged % 25 == 0))
            nfsc::log("req-trace: %.1f s: friend request ->%s ; returned %X", secs(), gReqSteps.c_str(), ctx.r3.u32);
    }
}

extern "C" PPC_FUNC(__imp__sub_82117FD8);
PPC_FUNC(sub_82117FD8)
{
    using namespace nfsc::netplay;
    nfsc::guest::setBase(base);
    static const bool off = [] { const char* e = std::getenv("NFSC_NET_FRIEND_CAR"); return e && *e == '0'; }();
    static const bool logOn = [] { const char* e = std::getenv("NFSC_TRAFFIC_LOG"); return e && *e == '1'; }();
    uint32_t asked = ctx.r4.u32, mayBuild = ctx.r5.u32 & 0xFF;
    gSpawnAsked = true;
    auto now = std::chrono::steady_clock::now();
    // A request is a few calls in a row for the same type: look for a free one (r5 = 0), build one (r5 = 1),
    // take it (r5 = 0). Once we take a request over, ask for the friend's car in each of its calls, until a
    // car comes back from a look-up call (the one the traffic code then puts on the road).
    static uint32_t hijacked = 0, hijackFor = 0, hijackKey = 0;
    static auto hijackedAt = std::chrono::steady_clock::time_point{};
    static auto lastAsk = std::chrono::steady_clock::time_point{};
    if (hijacked && now - hijackedAt > std::chrono::seconds(2)) hijacked = 0;
    // A friend whose car is built and waiting (it loads for about two minutes; a stand-in shows them
    // meanwhile) is asked for once a second; building a new car waits 1.5 s between tries.
    bool waiting = false;
    {
        std::vector<uint32_t> built;  // friends who have a car (copied first: gStateLock is taken before gTrafficLock elsewhere)
        {
            std::lock_guard l(gTrafficLock);
            for (auto& [b, id] : gFriendBodies) built.push_back(id);
        }
        std::lock_guard l(gStateLock);
        for (uint32_t id : built)
        {
            auto r = gRemotes.find(id);
            if (r != gRemotes.end() && (!r->second.body || now - r->second.bodySeen > std::chrono::seconds(2))) { waiting = true; break; }
        }
    }
    if (!off && asked && !hijacked && now - lastAsk > (waiting ? std::chrono::milliseconds(1000) : std::chrono::milliseconds(1500)))
    {
        // The friend who has waited longest for a car on the road (and is still here) gets this one.
        std::lock_guard l(gStateLock);
        Remote* pick = nullptr;
        uint32_t pickId = 0;
        for (auto& [id, r] : gRemotes)
        {
            bool needs = r.haveParts && r.parts.carKey && now - r.lastAny < std::chrono::seconds(5) &&
                         (!r.body || now - r.bodySeen > std::chrono::seconds(2)) && r.parts.carKey != asked;
            if (needs && (!pick || r.lastAsked < pick->lastAsked)) { pick = &r; pickId = id; }
        }
        if (pick)
        {
            pick->lastAsked = now;
            lastAsk = now;
            hijacked = asked;
            hijackFor = pickId;
            hijackKey = pick->parts.carKey;
            hijackedAt = now;
            nfsc::log("netplay: traffic asked for %08X; asking for %s's car %08X instead", asked, pick->name().c_str(), hijackKey);
        }
    }
    bool mine = !off && hijacked && hijacked == asked;
    if (mine) gReqMine = true;
    if (mine) ctx.r4.u32 = hijackKey;
    gFriendRequest = mine && mayBuild ? hijackFor : 0;
    __imp__sub_82117FD8(ctx, base);
    gFriendRequest = 0;
    // A friend's car still waiting to load after 20 s and 60 s: log what it waits on once each (into the
    // play log), to find out why loads are sometimes slow (see docs/HANDOFF.md).
    if (mine && ctx.r3.u32 && !reqTraceOn())
    {
        static std::map<uint32_t, std::chrono::steady_clock::time_point> firstSeen;
        static std::map<uint32_t, int> told;
        uint32_t car = ctx.r3.u32;
        auto& first = firstSeen[car];
        if (first == std::chrono::steady_clock::time_point{}) first = now;
        int& n = told[car];
        auto waited = now - first;
        if ((n == 0 && waited > std::chrono::seconds(20)) || (n == 1 && waited > std::chrono::seconds(60)))
        {
            n++;
            uint32_t o = nfsc::guest::load32(car + 84), child = o ? nfsc::guest::load32(o + 64) : 0;
            std::string w;
            for (int i = 0; child && i < 16; i++)
            {
                char b[12];
                std::snprintf(b, sizeof b, " %08X", nfsc::guest::load32(child + i * 4));
                w += b;
            }
            nfsc::log("netplay: player %08X's car %08X still loading after %.0f s: +84 %08X child %08X (vt %08X):%s", hijackFor, car,
                      std::chrono::duration<double>(waited).count(), o, child, child ? nfsc::guest::load32(child) : 0, w.c_str());
        }
    }
    if (mine && ctx.r3.u32 && reqTraceOn())
    {
        // What makes the car busy (sub_8247EFC8, its virtual +112): the object at +84 isn't done (its virtual
        // +8). Calling that changed the game's behaviour, so only read it: every 5 s while the car waits, the
        // object's first 64 bytes and the function behind its +8, to see what changes when the car is ready.
        static auto lastBusy = std::chrono::steady_clock::time_point{};
        if (now - lastBusy > std::chrono::seconds(5))
        {
            lastBusy = now;
            uint32_t car = ctx.r3.u32, o = nfsc::guest::load32(car + 84);
            // sub_824C81E8 (o's +8): done when o+64 holds a child whose byte +12 is 0 and whose virtual +8 says 1.
            auto words = [](uint32_t at, int n) {
                std::string w;
                for (int i = 0; i < n; i++)
                {
                    char b[12];
                    std::snprintf(b, sizeof b, " %08X", nfsc::guest::load32(at + i * 4));
                    w += b;
                }
                return w;
            };
            if (o)
            {
                uint32_t child = nfsc::guest::load32(o + 64);
                nfsc::log("req-trace: %.1f s: car %08X +84 %08X:%s | child %08X", secs(), car, o, words(o + 40, 8).c_str(), child);
                if (child)
                    nfsc::log("req-trace: %.1f s:   child %08X (vt %08X, +8 fn %08X):%s", secs(), child, nfsc::guest::load32(child),
                              nfsc::guest::load32(nfsc::guest::load32(child) + 8), words(child, 16).c_str());
            }
        }
        // What sub_82117CF8 asks the car next (its virtual functions at +112, +20, +192).
        static int told = 0;
        uint32_t car = ctx.r3.u32, vt = nfsc::guest::load32(car);
        if (told++ < 3)
            nfsc::log("req-trace: car %08X vtable %08X: +112 %08X +20 %08X +192 %08X +156 %08X; words %08X %08X %08X %08X %08X %08X %08X %08X",
                car, vt, nfsc::guest::load32(vt + 112), nfsc::guest::load32(vt + 20), nfsc::guest::load32(vt + 192), nfsc::guest::load32(vt + 156),
                nfsc::guest::load32(car + 4), nfsc::guest::load32(car + 8), nfsc::guest::load32(car + 12), nfsc::guest::load32(car + 16),
                nfsc::guest::load32(car + 20), nfsc::guest::load32(car + 24), nfsc::guest::load32(car + 28), nfsc::guest::load32(car + 32));
    }
    if (mine && !mayBuild && ctx.r3.u32)
    {
        nfsc::log("netplay: traffic takes player %08X's car %08X", hijackFor, ctx.r3.u32);
        hijacked = 0;
    }
    // If the friend's car was built, its body was noted while building (sub_82253440 hook clears the id).
    // An id still set means no body came: clear it so a later request can try again.
    if (mine && mayBuild && gNextTrafficFriend.exchange(0))
        nfsc::log("netplay: player %08X's traffic car was built but no body came with it", hijackFor);
    static int logged = 0;
    static const int logMax = [] { const char* e = std::getenv("NFSC_TRAFFIC_LOG"); return e && std::atoi(e) > 1 ? std::atoi(e) : 40; }();
    if (logOn && (mine || logged++ < logMax))
        nfsc::log("traffic: %.1f s: asked %08X build %u -> car %08X%s", secs(), asked, mayBuild,
                  ctx.r3.u32, mine ? " (the friend's)" : "");
}

// NFSC_CAM_SCAN_AT=<t>[,<t>...]: find the camera's view matrix (for name tags over cars). At each time, walk
// guest memory for 4x4 float matrices (guest byte order) whose rotation rows are unit length and orthogonal,
// and that put the player's car 2-25 m from the origin when used as a world-to-view transform: row-vector
// convention (D3D: v = p * M, translation in row 3) or column-vector convention (v = M * p, translation in
// column 3). Logs up to 80 per scan with the player's position in that view space.
namespace
{
    float camBef(const uint8_t* p)
    {
        uint32_t raw = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
        float f;
        std::memcpy(&f, &raw, 4);
        return f;
    }
    float f32be(uint32_t a) { return camBef(nfsc::guest::base() + a); }
    void camScan()
    {
        const char* e = std::getenv("NFSC_CAM_SCAN_AT");
        if (!e) return;
        std::vector<double> times;
        for (const char* q = e; *q;)
        {
            char* end;
            double v = std::strtod(q, &end);
            if (end == q) break;
            times.push_back(v);
            q = *end == ',' ? end + 1 : end;
        }
        auto start = std::chrono::steady_clock::now();
        for (double when : times)
        {
            std::this_thread::sleep_until(start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(when)));
            uint8_t* base = nfsc::guest::base();
            uint32_t body = nfsc::netplay::gPlayerBody.load();
            if (!base || !body) { nfsc::log("cam-scan: no player car yet"); continue; }
            float px = f32be(body + 0x40), py = f32be(body + 0x44), pz = f32be(body + 0x48);
            nfsc::log("cam-scan @%.0f: player at (%.1f %.1f %.1f)", when, px, py, pz);
            int hits = 0;
            for (auto r : { std::pair<uint32_t, uint32_t>{ 0x40000000, 0x7F000000 }, { 0xA0000000, 0xC0000000 }, { 0x82000000, 0x83000000 } })
                for (uint32_t a = r.first; a < r.second && hits < 80;)
                {
                    MEMORY_BASIC_INFORMATION mi{};
                    if (!VirtualQuery(base + a, &mi, sizeof mi)) break;
                    uint32_t regionEnd = uint32_t(std::min<uint64_t>(uint64_t(static_cast<uint8_t*>(mi.BaseAddress) - base) + mi.RegionSize, r.second));
                    if (regionEnd <= a) break;
                    bool ok = mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD);
                    if (ok)
                        for (uint32_t m = (a + 15) & ~15u; m + 64 <= regionEnd && hits < 80; m += 16)
                        {
                            const uint8_t* p = base + m;
                            float f[16];
                            for (int i = 0; i < 16; i++) f[i] = camBef(p + i * 4);
                            auto len = [&](int r0) { return f[r0] * f[r0] + f[r0 + 1] * f[r0 + 1] + f[r0 + 2] * f[r0 + 2]; };
                            auto dot = [&](int r0, int r1) { return f[r0] * f[r1] + f[r0 + 1] * f[r1 + 1] + f[r0 + 2] * f[r1 + 2]; };
                            bool unit = std::fabs(len(0) - 1) < 0.02f && std::fabs(len(4) - 1) < 0.02f && std::fabs(len(8) - 1) < 0.02f;
                            if (!unit) continue;
                            if (std::fabs(dot(0, 4)) > 0.02f || std::fabs(dot(0, 8)) > 0.02f || std::fabs(dot(4, 8)) > 0.02f) continue;
                            // Row-vector: w of rows 0-2 ~ 0, row 3 = translation with w ~ 1.
                            if (std::fabs(f[3]) < 0.01f && std::fabs(f[7]) < 0.01f && std::fabs(f[11]) < 0.01f && std::fabs(f[15] - 1) < 0.01f)
                            {
                                float vx = px * f[0] + py * f[4] + pz * f[8] + f[12];
                                float vy = px * f[1] + py * f[5] + pz * f[9] + f[13];
                                float vz = px * f[2] + py * f[6] + pz * f[10] + f[14];
                                float d = std::sqrt(vx * vx + vy * vy + vz * vz);
                                if (d > 2 && d < 25)
                                {
                                    hits++;
                                    nfsc::log("cam-scan:   %08X row-vector  player in view (%.2f %.2f %.2f) dist %.1f  t=(%.1f %.1f %.1f)", m, vx, vy, vz, d, f[12], f[13], f[14]);
                                }
                            }
                            // Column-vector: row 3 = (0 0 0 1), translation in column 3.
                            else if (std::fabs(f[12]) < 0.01f && std::fabs(f[13]) < 0.01f && std::fabs(f[14]) < 0.01f && std::fabs(f[15] - 1) < 0.01f)
                            {
                                float vx = f[0] * px + f[1] * py + f[2] * pz + f[3];
                                float vy = f[4] * px + f[5] * py + f[6] * pz + f[7];
                                float vz = f[8] * px + f[9] * py + f[10] * pz + f[11];
                                float d = std::sqrt(vx * vx + vy * vy + vz * vz);
                                if (d > 2 && d < 25)
                                {
                                    hits++;
                                    nfsc::log("cam-scan:   %08X column-vector player in view (%.2f %.2f %.2f) dist %.1f", m, vx, vy, vz, d);
                                }
                            }
                        }
                    a = regionEnd;
                }
            nfsc::log("cam-scan @%.0f: %d matrices", when, hits);
        }
    }
    struct CamScanStart { CamScanStart() { if (std::getenv("NFSC_CAM_SCAN_AT")) std::thread(camScan).detach(); } } gCamScanStart;
}
