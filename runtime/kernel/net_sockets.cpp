// Sockets for online play (NFSC_ONLINE=1, or NFSC_NET_PROBE=1): the console's NetDll_* socket calls on
// top of Winsock. Offline (the default) sockets can't be created, as before.
//
// Calling conventions (as in Xenia): the socket calls and XNet* take a "caller" first (r3); the WSA event
// calls, WSAGetLastError, inet_addr and __WSAFDIsSet don't. Guest structures are big-endian: sockaddr_in's
// family is a big-endian u16 (port and address are network order already), fd_set is { u32 count; u32
// sockets[64] }, WSABUF is { u32 len; u32 buf }, WSAOVERLAPPED is { Internal, InternalHigh, Offset,
// OffsetHigh, hEvent }.
//
// Overlapped I/O: tried at once; if it would block, a poll thread retries it, then fills in the
// WSAOVERLAPPED and signals its event. WSAEventSelect: the same thread checks the socket and signals.
//
// Name lookups (XNetDnsLookup) are logged and, with NFSC_DNS_OVERRIDE=<ip>, all answered with that
// address (to point the game at our own server).
#include "guest.h"
#include "objects.h"
#include "../import_stats.h"
#include "../log.h"

#include <ppc_context.h>
#include <algorithm>
#include <atomic>
#include <optional>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

namespace nfsc::net
{
    // Whether the EA Theater server last told this client it hosts the game it entered (EGEG with HOST=1).
    // Theater data is plain text; a game-entry body is the one that carries EKEY.
    std::atomic<bool> gTheaterHost{false};
    bool TheaterHost() { return gTheaterHost.load(); }
    void NoteTheaterData(const uint8_t* data, int n)
    {
        std::string_view v(reinterpret_cast<const char*>(data), size_t(n));
        if (v.find("EKEY=") == std::string_view::npos) return;
        bool host = v.find("HOST=1") != std::string_view::npos;
        gTheaterHost = host;
        nfsc::log("net: theater says this client is %s", host ? "the host" : "joining");
    }
}

#pragma comment(lib, "ws2_32.lib")
#endif

using namespace nfsc;

namespace nfsc::ea { void StartLocalServer(); }

namespace nfsc::net
{
    bool Online()
    {
        static const bool on = [] {
            const char* a = std::getenv("NFSC_ONLINE");
            const char* b = std::getenv("NFSC_NET_PROBE");
            return (a && *a == '1') || (b && *b == '1');
        }();
        return on;
    }
}

#if defined(_WIN32)
namespace
{
    constexpr uint32_t kSocketError = 0xFFFFFFFF;
    constexpr uint32_t kIoPending = 997, kIoIncomplete = 996;

    thread_local uint32_t tLastError = 0;

    struct Pending { uint32_t overlapped; bool recv, from; std::vector<std::pair<uint32_t, uint32_t>> bufs; uint32_t flags, addr, addrLenPtr; std::vector<uint8_t> toAddr; };
    struct Sock
    {
        SOCKET s = INVALID_SOCKET;
        int type = SOCK_STREAM;
        uint32_t event = 0, mask = 0;   // WSAEventSelect
        uint32_t lastSignalled = 0;
        std::vector<Pending> pending;
    };

    std::mutex gLock;
    std::map<uint32_t, Sock> gSocks;
    uint32_t gNext = 0x100;
    std::once_flag gStart;

    void startup()
    {
        std::call_once(gStart, [] {
            WSADATA d;
            WSAStartup(MAKEWORD(2, 2), &d);
        });
    }

    uint32_t fail(int hostError) { tLastError = uint32_t(hostError); return kSocketError; }

    // Guest sockaddr <-> host sockaddr_in (IPv4 only, as on the console).
    sockaddr_in toHost(uint32_t a)
    {
        sockaddr_in s{};
        std::memcpy(&s, guest::ptr<uint8_t>(a), sizeof s);
        s.sin_family = AF_INET;
        return s;
    }
    void toGuest(const sockaddr_in& s, uint32_t a, uint32_t lenPtr)
    {
        if (!a) return;
        std::memcpy(guest::ptr<uint8_t>(a), &s, sizeof s);
        *guest::ptr<uint16_t>(a) = __builtin_bswap16(AF_INET);
        if (lenPtr) guest::store32(lenPtr, sizeof s);
    }
    std::string addrText(const sockaddr_in& s)
    {
        char ip[32];
        inet_ntop(AF_INET, &s.sin_addr, ip, sizeof ip);
        return std::string(ip) + ":" + std::to_string(ntohs(s.sin_port));
    }

    // NFSC_LOBBY_REDIRECT=<ip:port>: TCP connections the game makes go there instead (our server).
    bool redirect(sockaddr_in& s)
    {
        static const char* e = std::getenv("NFSC_LOBBY_REDIRECT");
        if (!e || !*e) return false;
        std::string v = e;
        auto colon = v.find(':');
        sockaddr_in r{};
        r.sin_family = AF_INET;
        inet_pton(AF_INET, v.substr(0, colon).c_str(), &r.sin_addr);
        r.sin_port = htons(uint16_t(colon == std::string::npos ? ntohs(s.sin_port) : std::atoi(v.c_str() + colon + 1)));
        s = r;
        return true;
    }

    Sock* find(uint32_t id) { auto it = gSocks.find(id); return it == gSocks.end() ? nullptr : &it->second; }
    SOCKET hostSock(uint32_t id) { std::lock_guard l(gLock); Sock* s = find(id); return s ? s->s : INVALID_SOCKET; }

    void hexLog(const char* what, uint32_t id, const uint8_t* p, int n)
    {
        static int logged = 0;
        if (logged++ > 3000 || n <= 0) return;
        std::string text;
        for (int i = 0; i < n && i < 160; i++) text += (p[i] >= 32 && p[i] < 127) ? char(p[i]) : '.';
        log("net: %s socket 0x%X: %d bytes \"%s\"", what, id, n, text.c_str());
    }

    // One attempt at a pending overlapped operation. Returns true when it finished (or failed).
    bool tryPending(Sock& s, Pending& p, uint32_t id)
    {
        {
            // Never block (this runs under gLock): go on only when the socket is ready.
            fd_set set;
            FD_ZERO(&set);
            FD_SET(s.s, &set);
            timeval tv{0, 0};
            int ready = p.recv ? select(0, &set, nullptr, nullptr, &tv) : select(0, nullptr, &set, nullptr, &tv);
            if (ready == 0) return false;
        }
        std::vector<char> tmp;
        uint32_t total = 0;
        for (auto& b : p.bufs) total += b.first;
        int n;
        if (p.recv)
        {
            tmp.resize(total);
            sockaddr_in from{};
            int fromLen = sizeof from;
            n = p.from ? recvfrom(s.s, tmp.data(), int(total), 0, reinterpret_cast<sockaddr*>(&from), &fromLen)
                       : recv(s.s, tmp.data(), int(total), 0);
            if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) return false;
            if (n > 0)
            {
                uint32_t done = 0;
                for (auto& b : p.bufs)
                {
                    uint32_t c = std::min<uint32_t>(b.first, uint32_t(n) - done);
                    std::memcpy(guest::ptr<uint8_t>(b.second), tmp.data() + done, c);
                    done += c;
                    if (done >= uint32_t(n)) break;
                }
                hexLog("recv", id, reinterpret_cast<uint8_t*>(tmp.data()), n);
                nfsc::net::NoteTheaterData(reinterpret_cast<uint8_t*>(tmp.data()), n);
                if (p.from) toGuest(from, p.addr, p.addrLenPtr);
            }
        }
        else
        {
            for (auto& b : p.bufs) tmp.insert(tmp.end(), guest::ptr<char>(b.second), guest::ptr<char>(b.second) + b.first);
            n = p.toAddr.empty() ? send(s.s, tmp.data(), int(tmp.size()), 0)
                                 : sendto(s.s, tmp.data(), int(tmp.size()), 0, reinterpret_cast<const sockaddr*>(p.toAddr.data()), int(p.toAddr.size()));
            if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) return false;
            if (n > 0) hexLog("send", id, reinterpret_cast<uint8_t*>(tmp.data()), n);
        }
        uint32_t o = p.overlapped;
        guest::store32(o + 0, n == SOCKET_ERROR ? uint32_t(WSAGetLastError()) : 0);
        guest::store32(o + 4, n == SOCKET_ERROR ? 0 : uint32_t(n));
        if (uint32_t ev = guest::load32(o + 16))
            if (auto obj = kernel::ResolveHandle(ev)) kernel::Signal(*obj, 1);
        return true;
    }

    // Retries pending overlapped operations and signals WSAEventSelect events.
    void pollThread()
    {
        for (;;)
        {
            {
                std::lock_guard l(gLock);
                for (auto& [id, s] : gSocks)
                {
                    for (size_t i = 0; i < s.pending.size();)
                        if (tryPending(s, s.pending[i], id)) s.pending.erase(s.pending.begin() + long(i));
                        else i++;
                    if (s.event && s.mask)
                    {
                        fd_set r, w, x;
                        FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&x);
                        FD_SET(s.s, &r); FD_SET(s.s, &w); FD_SET(s.s, &x);
                        timeval tv{0, 0};
                        if (select(0, &r, &w, &x, &tv) > 0)
                        {
                            uint32_t got = 0;
                            if (FD_ISSET(s.s, &r)) got |= FD_READ | FD_ACCEPT | FD_CLOSE;
                            if (FD_ISSET(s.s, &w)) got |= FD_WRITE | FD_CONNECT;
                            got &= s.mask;
                            // FD_WRITE is level-triggered here; signal it only once per change.
                            if (got && got != s.lastSignalled)
                                if (auto obj = kernel::ResolveHandle(s.event)) kernel::Signal(*obj, 1);
                            if ((got & ~uint32_t(FD_WRITE | FD_CONNECT)) && got == s.lastSignalled)
                                if (auto obj = kernel::ResolveHandle(s.event)) kernel::Signal(*obj, 1);
                            s.lastSignalled = got;
                        }
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    std::once_flag gPollStart;
    void sniffServer();
    void startPoll()
    {
        std::call_once(gPollStart, [] {
            std::thread(pollThread).detach();
            if (std::getenv("NFSC_LOBBY_SNIFF")) std::thread(sniffServer).detach();
            ea::StartLocalServer();
        });
    }

    // NFSC_LOBBY_SNIFF=<port>: a listener on 127.0.0.1 that logs what the game sends it and answers nothing,
    // to learn the EA Nation protocol the game speaks.
    void sniffServer()
    {
        startup();
        SOCKET l = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(std::atoi(std::getenv("NFSC_LOBBY_SNIFF"))));
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        if (::bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) || ::listen(l, 4))
        {
            log("lobby sniff: can't listen on %s (%d)", addrText(a).c_str(), WSAGetLastError());
            return;
        }
        log("lobby sniff: listening on %s", addrText(a).c_str());
        for (;;)
        {
            SOCKET c = ::accept(l, nullptr, nullptr);
            if (c == INVALID_SOCKET) return;
            std::thread([c] {
                char buf[4096];
                int n;
                while ((n = ::recv(c, buf, sizeof buf, 0)) > 0)
                {
                    std::string hex, text;
                    char b[4];
                    for (int i = 0; i < n && i < 256; i++)
                    {
                        std::snprintf(b, sizeof b, "%02X", uint8_t(buf[i]));
                        hex += b;
                        text += (buf[i] >= 32 && buf[i] < 127) ? buf[i] : '.';
                    }
                    log("lobby sniff: %d bytes: %s | %s", n, text.c_str(), hex.c_str());
                }
                log("lobby sniff: connection closed");
                ::closesocket(c);
            }).detach();
        }
    }

    // Guest fd_set <-> host.
    void readSet(uint32_t a, fd_set& set, std::vector<std::pair<uint32_t, SOCKET>>& map)
    {
        FD_ZERO(&set);
        if (!a) return;
        uint32_t n = std::min<uint32_t>(guest::load32(a), 64);
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t id = guest::load32(a + 4 + i * 4);
            SOCKET s = hostSock(id);
            if (s == INVALID_SOCKET) continue;
            FD_SET(s, &set);
            map.push_back({id, s});
        }
    }
    void writeSet(uint32_t a, const fd_set& set, const std::vector<std::pair<uint32_t, SOCKET>>& map)
    {
        if (!a) return;
        uint32_t n = 0;
        for (auto& [id, s] : map)
            if (FD_ISSET(s, &set)) guest::store32(a + 4 + n++ * 4, id);
        guest::store32(a, n);
    }

    std::vector<std::pair<uint32_t, uint32_t>> readBufs(uint32_t bufs, uint32_t count)
    {
        std::vector<std::pair<uint32_t, uint32_t>> v;
        for (uint32_t i = 0; i < count && i < 64; i++) v.push_back({guest::load32(bufs + i * 8), guest::load32(bufs + i * 8 + 4)});
        return v;
    }

    // WSARecv/WSARecvFrom/WSASend/WSASendTo: done now, or queued with WSA_IO_PENDING.
    uint32_t overlappedIo(uint32_t id, Pending p, uint32_t countPtr)
    {
        static int calls = 0;
        if (calls++ < 100) log("net: overlapped %s on 0x%X (%zu buffers, overlapped %08X)", p.recv ? "receive" : "send", id, p.bufs.size(), p.overlapped);
        startPoll();
        std::lock_guard l(gLock);
        Sock* s = find(id);
        if (!s) return fail(WSAENOTSOCK);
        if (!p.overlapped)
        {
            // No overlapped: an ordinary (non-blocking as set) call.
            thread_local uint32_t fake = kernel::AllocateObject(0x20);
            std::memset(guest::ptr<uint8_t>(fake), 0, 0x20);
            p.overlapped = fake;
            if (!tryPending(*s, p, id)) return fail(WSAEWOULDBLOCK);
            uint32_t err = guest::load32(fake), n = guest::load32(fake + 4);
            if (err) return fail(int(err));
            if (countPtr) guest::store32(countPtr, n);
            return 0;
        }
        guest::store32(p.overlapped + 0, kIoPending);
        if (tryPending(*s, p, id))
        {
            uint32_t err = guest::load32(p.overlapped);
            if (err) return fail(int(err));
            if (countPtr) guest::store32(countPtr, guest::load32(p.overlapped + 4));
            return 0;
        }
        static int queued = 0;
        if (queued++ < 100) log("net: %s on 0x%X queued (overlapped %08X)", p.recv ? "receive" : "send", id, p.overlapped);
        s->pending.push_back(std::move(p));
        return fail(int(kIoPending));
    }

    uint32_t arg9(PPCContext& ctx) { return guest::load32(ctx.r1.u32 + 0x54); }
}

#define NET_ENTRY(name) NFSC_IMPORT_CALL(name); guest::setBase(base)


PPC_FUNC(__imp__NetDll_socket)
{
    NET_ENTRY(NetDll_socket);
    if (!net::Online()) { ctx.r3.u64 = fail(WSAENETDOWN); return; }
    startup();
    startPoll();
    int type = int(ctx.r5.u32), proto = int(ctx.r6.u32);
    // IPPROTO_VDP (254, voice and data over UDP) and other console protocols: plain UDP / TCP.
    int hostProto = type == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP;
    SOCKET s = ::socket(AF_INET, type, hostProto);
    if (s == INVALID_SOCKET) { ctx.r3.u64 = fail(WSAGetLastError()); return; }
    u_long nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    std::lock_guard l(gLock);
    uint32_t id = gNext++;
    gSocks[id].s = s;
    gSocks[id].type = type;
    log("net: socket 0x%X (type %d, protocol %d)", id, type, proto);
    ctx.r3.u64 = id;
}

PPC_FUNC(__imp__NetDll_closesocket)
{
    NET_ENTRY(NetDll_closesocket);
    std::lock_guard l(gLock);
    Sock* s = find(ctx.r4.u32);
    if (!s) { ctx.r3.u64 = fail(WSAENOTSOCK); return; }
    ::closesocket(s->s);
    log("net: closesocket 0x%X", ctx.r4.u32);
    gSocks.erase(ctx.r4.u32);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__NetDll_shutdown)
{
    NET_ENTRY(NetDll_shutdown);
    SOCKET s = hostSock(ctx.r4.u32);
    ctx.r3.u64 = ::shutdown(s, int(ctx.r5.u32)) == 0 ? 0 : fail(WSAGetLastError());
}

PPC_FUNC(__imp__NetDll_ioctlsocket)
{
    NET_ENTRY(NetDll_ioctlsocket);
    SOCKET s = hostSock(ctx.r4.u32);
    u_long v = ctx.r6.u32 ? guest::load32(ctx.r6.u32) : 0;
    int r = ::ioctlsocket(s, long(ctx.r5.u32), &v);
    if (ctx.r6.u32) guest::store32(ctx.r6.u32, uint32_t(v));
    ctx.r3.u64 = r == 0 ? 0 : fail(WSAGetLastError());
}

// setsockopt: console-only options (XNet's SO_*, 0x5801 and up) are accepted and ignored.
PPC_FUNC(__imp__NetDll_setsockopt)
{
    NET_ENTRY(NetDll_setsockopt);
    SOCKET s = hostSock(ctx.r4.u32);
    int level = int(ctx.r5.u32), name = int(ctx.r6.u32), len = int(ctx.r8.u32);
    std::vector<char> v(std::max(len, 4));
    if (ctx.r7.u32 && len >= 4)
    {
        uint32_t x = guest::load32(ctx.r7.u32);  // the usual options are one BOOL/int
        std::memcpy(v.data(), &x, 4);
    }
    else if (ctx.r7.u32 && len > 0) std::memcpy(v.data(), guest::ptr<char>(ctx.r7.u32), size_t(len));
    if (level == SOL_SOCKET && name > 0x5800) { ctx.r3.u64 = 0; return; }
    int r = ::setsockopt(s, level, name, v.data(), len);
    static int logged = 0;
    if (logged++ < 30) log("net: setsockopt 0x%X level 0x%X option 0x%X -> %d", ctx.r4.u32, level, name, r);
    ctx.r3.u64 = 0;  // as on the console, don't fail the title over an option
}

PPC_FUNC(__imp__NetDll_getsockopt)
{
    NET_ENTRY(NetDll_getsockopt);
    SOCKET s = hostSock(ctx.r4.u32);
    int v = 0, len = sizeof v;
    int r = ::getsockopt(s, int(ctx.r5.u32), int(ctx.r6.u32), reinterpret_cast<char*>(&v), &len);
    if (ctx.r7.u32) guest::store32(ctx.r7.u32, uint32_t(v));
    if (ctx.r8.u32) guest::store32(ctx.r8.u32, 4);
    ctx.r3.u64 = r == 0 ? 0 : fail(WSAGetLastError());
}

PPC_FUNC(__imp__NetDll_bind)
{
    NET_ENTRY(NetDll_bind);
    SOCKET s = hostSock(ctx.r4.u32);
    sockaddr_in a = toHost(ctx.r5.u32);
    // NFSC_BIND_IP: bind to this copy's own address instead of all addresses (see fillXnAddr).
    if (a.sin_addr.s_addr == INADDR_ANY)
        if (const char* e = std::getenv("NFSC_BIND_IP"); e && *e) inet_pton(AF_INET, e, &a.sin_addr);
    int r = ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    log("net: bind 0x%X to %s -> %d", ctx.r4.u32, addrText(a).c_str(), r == 0 ? 0 : WSAGetLastError());
    ctx.r3.u64 = r == 0 ? 0 : fail(WSAGetLastError());
}

PPC_FUNC(__imp__NetDll_connect)
{
    NET_ENTRY(NetDll_connect);
    SOCKET s = hostSock(ctx.r4.u32);
    sockaddr_in a = toHost(ctx.r5.u32), original = a;
    bool moved = redirect(a);
    int r = ::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    int err = r == 0 ? 0 : WSAGetLastError();
    log("net: connect 0x%X to %s%s%s -> %d", ctx.r4.u32, addrText(original).c_str(), moved ? " (redirected to " : "",
        moved ? (addrText(a) + ")").c_str() : "", err);
    ctx.r3.u64 = r == 0 ? 0 : fail(err);
}

PPC_FUNC(__imp__NetDll_listen)
{
    NET_ENTRY(NetDll_listen);
    SOCKET s = hostSock(ctx.r4.u32);
    ctx.r3.u64 = ::listen(s, int(ctx.r5.u32)) == 0 ? 0 : fail(WSAGetLastError());
}

PPC_FUNC(__imp__NetDll_accept)
{
    NET_ENTRY(NetDll_accept);
    SOCKET s = hostSock(ctx.r4.u32);
    sockaddr_in a{};
    int len = sizeof a;
    SOCKET n = ::accept(s, reinterpret_cast<sockaddr*>(&a), &len);
    if (n == INVALID_SOCKET) { ctx.r3.u64 = fail(WSAGetLastError()); return; }
    toGuest(a, ctx.r5.u32, ctx.r6.u32);
    std::lock_guard l(gLock);
    uint32_t id = gNext++;
    gSocks[id].s = n;
    log("net: accepted 0x%X from %s", id, addrText(a).c_str());
    ctx.r3.u64 = id;
}

PPC_FUNC(__imp__NetDll_getsockname)
{
    NET_ENTRY(NetDll_getsockname);
    sockaddr_in a{};
    int len = sizeof a;
    int r = ::getsockname(hostSock(ctx.r4.u32), reinterpret_cast<sockaddr*>(&a), &len);
    if (r == 0) toGuest(a, ctx.r5.u32, ctx.r6.u32);
    ctx.r3.u64 = r == 0 ? 0 : fail(WSAGetLastError());
}

PPC_FUNC(__imp__NetDll_getpeername)
{
    NET_ENTRY(NetDll_getpeername);
    sockaddr_in a{};
    int len = sizeof a;
    int r = ::getpeername(hostSock(ctx.r4.u32), reinterpret_cast<sockaddr*>(&a), &len);
    if (r == 0) toGuest(a, ctx.r5.u32, ctx.r6.u32);
    ctx.r3.u64 = r == 0 ? 0 : fail(WSAGetLastError());
}

// select(caller, nfds, read, write, except, timeval*): timeval is two big-endian s32.
PPC_FUNC(__imp__NetDll_select)
{
    NET_ENTRY(NetDll_select);
    fd_set r, w, x;
    std::vector<std::pair<uint32_t, SOCKET>> mr, mw, mx;
    readSet(ctx.r5.u32, r, mr); readSet(ctx.r6.u32, w, mw); readSet(ctx.r7.u32, x, mx);
    timeval tv{}, *ptv = nullptr;
    if (ctx.r8.u32) { tv.tv_sec = long(guest::load32(ctx.r8.u32)); tv.tv_usec = long(guest::load32(ctx.r8.u32 + 4)); ptv = &tv; }
    int n;
    if (mr.empty() && mw.empty() && mx.empty())
    {
        if (ptv) std::this_thread::sleep_for(std::chrono::microseconds(int64_t(tv.tv_sec) * 1000000 + tv.tv_usec));
        n = 0;
    }
    else n = ::select(0, mr.empty() ? nullptr : &r, mw.empty() ? nullptr : &w, mx.empty() ? nullptr : &x, ptv);
    if (n == SOCKET_ERROR) { ctx.r3.u64 = fail(WSAGetLastError()); return; }
    writeSet(ctx.r5.u32, r, mr); writeSet(ctx.r6.u32, w, mw); writeSet(ctx.r7.u32, x, mx);
    ctx.r3.u64 = uint32_t(n);
}

PPC_FUNC(__imp__NetDll_recv)
{
    NET_ENTRY(NetDll_recv);
    int n = ::recv(hostSock(ctx.r4.u32), guest::ptr<char>(ctx.r5.u32), int(ctx.r6.u32), int(ctx.r7.u32));
    if (n > 0) hexLog("recv", ctx.r4.u32, guest::ptr<uint8_t>(ctx.r5.u32), n);
    if (n > 0) nfsc::net::NoteTheaterData(guest::ptr<uint8_t>(ctx.r5.u32), n);
    if (n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) log("net: recv 0x%X: %d (error %d)", ctx.r4.u32, n, WSAGetLastError());
    ctx.r3.u64 = n == SOCKET_ERROR ? fail(WSAGetLastError()) : uint32_t(n);
}

PPC_FUNC(__imp__NetDll_send)
{
    NET_ENTRY(NetDll_send);
    hexLog("send", ctx.r4.u32, guest::ptr<uint8_t>(ctx.r5.u32), int(ctx.r6.u32));
    int n = ::send(hostSock(ctx.r4.u32), guest::ptr<char>(ctx.r5.u32), int(ctx.r6.u32), int(ctx.r7.u32));
    if (n != int(ctx.r6.u32)) log("net: send 0x%X: %d of %u bytes (error %d)", ctx.r4.u32, n, ctx.r6.u32, WSAGetLastError());
    ctx.r3.u64 = n == SOCKET_ERROR ? fail(WSAGetLastError()) : uint32_t(n);
}

// recvfrom(caller, s, buf, len, flags, from, int* fromlen)
PPC_FUNC(__imp__NetDll_recvfrom)
{
    NET_ENTRY(NetDll_recvfrom);
    sockaddr_in a{};
    int len = sizeof a;
    int n = ::recvfrom(hostSock(ctx.r4.u32), guest::ptr<char>(ctx.r5.u32), int(ctx.r6.u32), int(ctx.r7.u32),
                       reinterpret_cast<sockaddr*>(&a), &len);
    if (n >= 0) toGuest(a, ctx.r8.u32, ctx.r9.u32);
    if (n > 0) hexLog("recvfrom", ctx.r4.u32, guest::ptr<uint8_t>(ctx.r5.u32), n);
    ctx.r3.u64 = n == SOCKET_ERROR ? fail(WSAGetLastError()) : uint32_t(n);
}

// sendto(caller, s, buf, len, flags, to, tolen)
PPC_FUNC(__imp__NetDll_sendto)
{
    NET_ENTRY(NetDll_sendto);
    sockaddr_in a = toHost(ctx.r8.u32);
    static int logged = 0;
    if (logged++ < 40) log("net: sendto 0x%X -> %s, %u bytes", ctx.r4.u32, addrText(a).c_str(), ctx.r6.u32);
    int n = ::sendto(hostSock(ctx.r4.u32), guest::ptr<char>(ctx.r5.u32), int(ctx.r6.u32), int(ctx.r7.u32),
                     reinterpret_cast<sockaddr*>(&a), sizeof a);
    ctx.r3.u64 = n == SOCKET_ERROR ? fail(WSAGetLastError()) : uint32_t(n);
}

// WSARecv(caller, s, WSABUF*, count, DWORD* received, DWORD* flags, WSAOVERLAPPED*, completion)
PPC_FUNC(__imp__NetDll_WSARecv)
{
    NET_ENTRY(NetDll_WSARecv);
    Pending p{ctx.r10.u32, true, false, readBufs(ctx.r5.u32, ctx.r6.u32), 0, 0, 0, {}};
    ctx.r3.u64 = overlappedIo(ctx.r4.u32, std::move(p), ctx.r7.u32);
}

// WSARecvFrom(caller, s, bufs, count, received, flags, from, fromlen, overlapped, completion)
PPC_FUNC(__imp__NetDll_WSARecvFrom)
{
    NET_ENTRY(NetDll_WSARecvFrom);
    Pending p{arg9(ctx), true, true, readBufs(ctx.r5.u32, ctx.r6.u32), 0, ctx.r9.u32, ctx.r10.u32, {}};
    ctx.r3.u64 = overlappedIo(ctx.r4.u32, std::move(p), ctx.r7.u32);
}

// WSASend(caller, s, bufs, count, DWORD* sent, flags, overlapped, completion)
PPC_FUNC(__imp__NetDll_WSASend)
{
    NET_ENTRY(NetDll_WSASend);
    Pending p{ctx.r10.u32, false, false, readBufs(ctx.r5.u32, ctx.r6.u32), 0, 0, 0, {}};
    ctx.r3.u64 = overlappedIo(ctx.r4.u32, std::move(p), ctx.r7.u32);
}

// WSASendTo(caller, s, bufs, count, sent, flags, to, tolen, overlapped, completion)
PPC_FUNC(__imp__NetDll_WSASendTo)
{
    NET_ENTRY(NetDll_WSASendTo);
    sockaddr_in a = toHost(ctx.r9.u32);
    std::vector<uint8_t> to(sizeof a);
    std::memcpy(to.data(), &a, sizeof a);
    Pending p{arg9(ctx), false, false, readBufs(ctx.r5.u32, ctx.r6.u32), 0, 0, 0, to};
    ctx.r3.u64 = overlappedIo(ctx.r4.u32, std::move(p), ctx.r7.u32);
}

// WSAGetOverlappedResult(caller, s, overlapped, DWORD* bytes, BOOL wait, DWORD* flags)
PPC_FUNC(__imp__NetDll_WSAGetOverlappedResult)
{
    NET_ENTRY(NetDll_WSAGetOverlappedResult);
    uint32_t o = ctx.r5.u32;
    if (!o) { ctx.r3.u64 = 0; tLastError = WSAEINVAL; return; }
    while (guest::load32(o) == kIoPending && ctx.r7.u32) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    uint32_t status = guest::load32(o);
    if (status == kIoPending) { tLastError = kIoIncomplete; ctx.r3.u64 = 0; return; }
    if (ctx.r6.u32) guest::store32(ctx.r6.u32, guest::load32(o + 4));
    if (ctx.r8.u32) guest::store32(ctx.r8.u32, 0);
    if (status) { tLastError = status; ctx.r3.u64 = 0; return; }
    ctx.r3.u64 = 1;
}

PPC_FUNC(__imp__NetDll_WSACancelOverlappedIO)
{
    NET_ENTRY(NetDll_WSACancelOverlappedIO);
    std::lock_guard l(gLock);
    if (Sock* s = find(ctx.r4.u32))
        for (auto& p : s->pending) guest::store32(p.overlapped, WSA_OPERATION_ABORTED);
    if (Sock* s = find(ctx.r4.u32)) s->pending.clear();
    ctx.r3.u64 = 0;
}

// WSAEventSelect(caller, s, event, mask)
PPC_FUNC(__imp__NetDll_WSAEventSelect)
{
    NET_ENTRY(NetDll_WSAEventSelect);
    startPoll();
    std::lock_guard l(gLock);
    Sock* s = find(ctx.r4.u32);
    if (!s) { ctx.r3.u64 = fail(WSAENOTSOCK); return; }
    s->event = ctx.r5.u32;
    s->mask = ctx.r6.u32;
    s->lastSignalled = 0;
    u_long nb = 1;
    ioctlsocket(s->s, FIONBIO, &nb);
    ctx.r3.u64 = 0;
}

// The WSA event calls are thin names for kernel events. Whether they take a caller argument first isn't
// certain, so the handle is taken from r3 if it is one, else r4. Offline they do what they always did.
namespace
{
    std::optional<uint32_t> eventArg(PPCContext& ctx)
    {
        if (auto o = kernel::ResolveHandle(ctx.r3.u32)) return o;
        return kernel::ResolveHandle(ctx.r4.u32);
    }
}
PPC_FUNC(__imp__NetDll_WSACreateEvent)
{
    NET_ENTRY(NetDll_WSACreateEvent);
    if (!net::Online()) { ctx.r3.u64 = 0; return; }
    uint32_t object = kernel::AllocateObject(0x20);
    kernel::InitialiseHeader(object, kernel::EventNotification, 0);
    ctx.r3.u64 = kernel::CreateHandle(object);
}
PPC_FUNC(__imp__NetDll_WSACloseEvent) { NET_ENTRY(NetDll_WSACloseEvent); ctx.r3.u64 = 1; }
PPC_FUNC(__imp__NetDll_WSASetEvent)
{
    NET_ENTRY(NetDll_WSASetEvent);
    if (net::Online()) if (auto o = eventArg(ctx)) kernel::Signal(*o, 1);
    ctx.r3.u64 = 1;
}
PPC_FUNC(__imp__NetDll_WSAResetEvent)
{
    NET_ENTRY(NetDll_WSAResetEvent);
    if (net::Online()) if (auto o = eventArg(ctx)) kernel::Reset(*o);
    ctx.r3.u64 = 1;
}

// WSAWaitForMultipleEvents([caller,] count, HANDLE* events, waitAll, timeout ms, alertable). With no events
// to wait on (offline), wait out the timeout (at most 100 ms at a time) and report WSA_WAIT_TIMEOUT;
// returning at once made the game's network thread spin on a core.
PPC_FUNC(__imp__NetDll_WSAWaitForMultipleEvents)
{
    NET_ENTRY(NetDll_WSAWaitForMultipleEvents);
    bool callerForm = ctx.r4.u32 < 0x10000;  // r4 a count, not a pointer
    uint32_t count = callerForm ? ctx.r4.u32 : ctx.r3.u32, events = callerForm ? ctx.r5.u32 : ctx.r4.u32;
    uint32_t waitAll = callerForm ? ctx.r6.u32 : ctx.r5.u32, timeout = callerForm ? ctx.r7.u32 : ctx.r6.u32;
    static bool logged = false;
    if (!logged && net::Online()) { logged = true; log("net: WSAWaitForMultipleEvents takes %s", callerForm ? "a caller first" : "no caller"); }
    std::vector<uint32_t> objects;
    if (net::Online())
        for (uint32_t i = 0; i < count && i < 64 && events; i++)
            if (auto o = kernel::ResolveHandle(guest::load32(events + i * 4))) objects.push_back(*o);
    if (objects.empty())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(timeout == 0 ? 1 : std::min<uint32_t>(timeout, 100)));
        ctx.r3.u64 = 0x102;
        return;
    }
    std::optional<int64_t> t;
    if (timeout != 0xFFFFFFFF) t = -int64_t(timeout) * 10000;
    uint32_t r = kernel::Wait(objects.data(), uint32_t(objects.size()), waitAll != 0, t);
    ctx.r3.u64 = r == 0x102 ? 0x102 : r;  // STATUS_TIMEOUT (a macro in winnt.h)
}

PPC_FUNC(__imp__NetDll_WSAGetLastError) { NET_ENTRY(NetDll_WSAGetLastError); ctx.r3.u64 = tLastError; }
PPC_FUNC(__imp__NetDll_WSASetLastError) { NET_ENTRY(NetDll_WSASetLastError); tLastError = ctx.r3.u32; ctx.r3.u64 = 0; }

PPC_FUNC(__imp__NetDll___WSAFDIsSet)
{
    NET_ENTRY(NetDll___WSAFDIsSet);
    uint32_t id = ctx.r3.u32, set = ctx.r4.u32, found = 0;
    if (set)
    {
        uint32_t n = std::min<uint32_t>(guest::load32(set), 64);
        for (uint32_t i = 0; i < n; i++) if (guest::load32(set + 4 + i * 4) == id) found = 1;
    }
    ctx.r3.u64 = found;
}

PPC_FUNC(__imp__NetDll_inet_addr)
{
    NET_ENTRY(NetDll_inet_addr);
    std::string s;
    for (uint32_t a = ctx.r3.u32; a && *guest::ptr<char>(a) && s.size() < 64; a++) s += *guest::ptr<char>(a);
    in_addr v{};
    uint32_t r = inet_pton(AF_INET, s.c_str(), &v) == 1 ? v.s_addr : 0xFFFFFFFF;
    // s_addr is network order in memory; the guest reads it as a big-endian word.
    ctx.r3.u64 = __builtin_bswap32(r);
}

// XNetDnsLookup(caller, const char* name, WSAEVENT event, XNDNS** out). XNDNS: s32 status, u32 count,
// u32 addresses[8] (network order).
PPC_FUNC(__imp__NetDll_XNetDnsLookup)
{
    NET_ENTRY(NetDll_XNetDnsLookup);
    std::string name;
    for (uint32_t a = ctx.r4.u32; a && *guest::ptr<char>(a) && name.size() < 255; a++) name += *guest::ptr<char>(a);
    uint32_t x = kernel::AllocateObject(40);
    std::memset(guest::ptr<uint8_t>(x), 0, 40);
    std::vector<uint32_t> found;
    static const char* override = std::getenv("NFSC_DNS_OVERRIDE");
    startup();
    if (override && *override)
    {
        in_addr v{};
        if (inet_pton(AF_INET, override, &v) == 1) found.push_back(v.s_addr);
    }
    else
    {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        if (getaddrinfo(name.c_str(), nullptr, &hints, &res) == 0)
        {
            for (addrinfo* r = res; r && found.size() < 8; r = r->ai_next)
                found.push_back(reinterpret_cast<sockaddr_in*>(r->ai_addr)->sin_addr.s_addr);
            freeaddrinfo(res);
        }
    }
    guest::store32(x + 0, found.empty() ? uint32_t(WSAHOST_NOT_FOUND) : 0);
    guest::store32(x + 4, uint32_t(found.size()));
    for (size_t i = 0; i < found.size(); i++) std::memcpy(guest::ptr<uint8_t>(x + 8 + uint32_t(i) * 4), &found[i], 4);
    log("net: DNS lookup \"%s\" -> %zu address(es)%s", name.c_str(), found.size(), override && *override ? " (override)" : "");
    if (ctx.r6.u32) guest::store32(ctx.r6.u32, x);
    if (ctx.r5.u32)
        if (auto o = kernel::ResolveHandle(ctx.r5.u32)) kernel::Signal(*o, 1);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__NetDll_XNetDnsRelease) { NET_ENTRY(NetDll_XNetDnsRelease); ctx.r3.u64 = 0; }

// ---- XNet: no Xbox Live security layer. A peer's IN_ADDR is its real IPv4 address (the XNADDR's ina). ----
PPC_FUNC(__imp__NetDll_XNetRandom)
{
    NET_ENTRY(NetDll_XNetRandom);
    static uint64_t x = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) | 1;
    for (uint32_t i = 0; i < ctx.r5.u32; i++)
    {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        *guest::ptr<uint8_t>(ctx.r4.u32 + i) = uint8_t(x);
    }
    ctx.r3.u64 = 0;
}
// XNetCreateKey(caller, XNKID* id (8 bytes), XNKEY* key (16 bytes))
PPC_FUNC(__imp__NetDll_XNetCreateKey)
{
    NET_ENTRY(NetDll_XNetCreateKey);
    static uint64_t x = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) * 2654435761u | 1;
    auto fill = [&](uint32_t a, uint32_t n) { for (uint32_t i = 0; a && i < n; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; *guest::ptr<uint8_t>(a + i) = uint8_t(x); } };
    fill(ctx.r4.u32, 8);
    fill(ctx.r5.u32, 16);
    log("net: XNetCreateKey");
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__NetDll_XNetRegisterKey) { NET_ENTRY(NetDll_XNetRegisterKey); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__NetDll_XNetUnregisterKey) { NET_ENTRY(NetDll_XNetUnregisterKey); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__NetDll_XNetUnregisterInAddr) { NET_ENTRY(NetDll_XNetUnregisterInAddr); ctx.r3.u64 = 0; }
// XNetXnAddrToInAddr(caller, XNADDR*, XNKID*, IN_ADDR* out)
PPC_FUNC(__imp__NetDll_XNetXnAddrToInAddr)
{
    NET_ENTRY(NetDll_XNetXnAddrToInAddr);
    if (ctx.r6.u32 && ctx.r4.u32) guest::store32(ctx.r6.u32, guest::load32(ctx.r4.u32));
    ctx.r3.u64 = 0;
}
// XNetInAddrToXnAddr(caller, IN_ADDR, XNADDR* out, XNKID* kid)
PPC_FUNC(__imp__NetDll_XNetInAddrToXnAddr)
{
    NET_ENTRY(NetDll_XNetInAddrToXnAddr);
    if (uint32_t a = ctx.r5.u32)
    {
        std::memset(guest::ptr<uint8_t>(a), 0, 36);
        guest::store32(a, ctx.r4.u32);
        guest::store32(a + 4, ctx.r4.u32);
    }
    ctx.r3.u64 = 0;
}
// XNetServerToInAddr(caller, IN_ADDR, serviceId, IN_ADDR* out) and XNetTsAddrToInAddr: the same address.
PPC_FUNC(__imp__NetDll_XNetServerToInAddr)
{
    NET_ENTRY(NetDll_XNetServerToInAddr);
    log("net: XNetServerToInAddr %08X (service %08X)", ctx.r4.u32, ctx.r5.u32);
    if (ctx.r6.u32) guest::store32(ctx.r6.u32, ctx.r4.u32);
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__NetDll_XNetInAddrToServer)
{
    NET_ENTRY(NetDll_XNetInAddrToServer);
    if (ctx.r5.u32) guest::store32(ctx.r5.u32, ctx.r4.u32);
    ctx.r3.u64 = 0;
}
// XNetGetConnectStatus(caller, IN_ADDR): XNET_CONNECT_STATUS_CONNECTED.
PPC_FUNC(__imp__NetDll_XNetGetConnectStatus) { NET_ENTRY(NetDll_XNetGetConnectStatus); ctx.r3.u64 = 2; }
PPC_FUNC(__imp__NetDll_XNetConnect) { NET_ENTRY(NetDll_XNetConnect); ctx.r3.u64 = 0; }

// ---- QoS: every probe answered at once, 20 ms, 10 Mbit/s each way. ----
// XNQOS: u32 count, u32 pending, then XNQOSINFO[count] (24 bytes: u8 flags, u8 reserved, u16 probes sent,
// u16 probes received, u16 data size, u32 data pointer, u16 min RTT, u16 median RTT, u32 up bps, u32 down bps).
namespace
{
    uint32_t makeQos(uint32_t count)
    {
        uint32_t x = kernel::AllocateObject(8 + 24 * std::max<uint32_t>(count, 1));
        std::memset(guest::ptr<uint8_t>(x), 0, 8 + 24 * std::max<uint32_t>(count, 1));
        guest::store32(x, count);
        for (uint32_t i = 0; i < count; i++)
        {
            uint32_t e = x + 8 + i * 24;
            *guest::ptr<uint8_t>(e) = 0x01 | 0x02;  // XNET_XNQOSINFO_COMPLETE | TARGET_CONTACTED
            *guest::ptr<uint16_t>(e + 2) = __builtin_bswap16(4);
            *guest::ptr<uint16_t>(e + 4) = __builtin_bswap16(4);
            *guest::ptr<uint16_t>(e + 12) = __builtin_bswap16(20);
            *guest::ptr<uint16_t>(e + 14) = __builtin_bswap16(20);
            guest::store32(e + 16, 10000000);
            guest::store32(e + 20, 10000000);
        }
        return x;
    }
    void signalEvent(uint32_t handle)
    {
        if (handle) if (auto o = kernel::ResolveHandle(handle)) kernel::Signal(*o, 1);
    }
}
// XNetQosServiceLookup(caller, flags, event, XNQOS** out)
PPC_FUNC(__imp__NetDll_XNetQosServiceLookup)
{
    NET_ENTRY(NetDll_XNetQosServiceLookup);
    if (ctx.r6.u32) guest::store32(ctx.r6.u32, makeQos(1));
    signalEvent(ctx.r5.u32);
    ctx.r3.u64 = 0;
}
// XNetQosLookup(caller, cxna, apxna, apxnkid, apxnkey, cina, aina, adwServiceId, [stack] probes, bps, flags,
// event, XNQOS** out)
PPC_FUNC(__imp__NetDll_XNetQosLookup)
{
    NET_ENTRY(NetDll_XNetQosLookup);
    uint32_t count = ctx.r4.u32 + ctx.r8.u32, out = guest::load32(ctx.r1.u32 + 0x74);
    log("net: QoS lookup of %u peers and %u servers", ctx.r4.u32, ctx.r8.u32);
    if (out) guest::store32(out, makeQos(count));
    signalEvent(guest::load32(ctx.r1.u32 + 0x6C));
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__NetDll_XNetQosListen) { NET_ENTRY(NetDll_XNetQosListen); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__NetDll_XNetQosRelease) { NET_ENTRY(NetDll_XNetQosRelease); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__NetDll_XNetQosGetListenStats) { NET_ENTRY(NetDll_XNetQosGetListenStats); ctx.r3.u64 = 0; }
#endif
