// Hooks on EA's FESL SDK inside the game (online work): its own error and assert reports, which the
// retail game never prints, go to our log.
//   sub_82964390(this, err, expr, file, line): "error %d from '%s' at %s:%ld"
//   sub_829642C8(this, expr, file, line):      "assert '%s' at %s:%ld failed"
#include "guest.h"
#include "../log.h"
#include "objects.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>
#include <mutex>
#include <set>

extern "C" PPC_FUNC(__imp__sub_82964390);
extern "C" PPC_FUNC(__imp__sub_829642C8);
extern "C" PPC_FUNC(__imp__sub_829641D8);
namespace nfsc::kernel { uint32_t CreateEmptyEnumerator(); }
extern "C" PPC_FUNC(__imp__sub_82A2AED0);
extern "C" PPC_FUNC(__imp__sub_829A9C78);
extern "C" PPC_FUNC(__imp__sub_829A15D8);
extern "C" PPC_FUNC(__imp__sub_82993428);
extern "C" PPC_FUNC(__imp__sub_82991B18);
extern "C" PPC_FUNC(__imp__sub_8298D8C8);
extern "C" PPC_FUNC(__imp__sub_8298F6D0);
extern "C" PPC_FUNC(__imp__sub_82991658);
extern "C" PPC_FUNC(__imp__sub_82A2A1F8);
extern "C" PPC_FUNC(__imp__sub_82A2AFB8);
extern "C" PPC_FUNC(__imp__sub_82A2B038);
extern "C" PPC_FUNC(__imp__sub_82A2B190);
extern "C" PPC_FUNC(__imp__sub_82A2B218);
extern "C" PPC_FUNC(__imp__sub_82A2F380);

extern "C" PPC_FUNC(__imp__sub_8298E5D8);

namespace
{
    std::string text(uint32_t a)
    {
        std::string s;
        if (a < 0x40000000 || a >= 0xA0000000) return s;
        for (uint32_t i = 0; i < 200; i++)
        {
            char c = *nfsc::guest::ptr<char>(a + i);
            if (!c) break;
            s += (c >= 32 && c < 127) ? c : '?';
        }
        return s;
    }
    std::string shortFile(std::string f)
    {
        auto p = f.find_last_of("\\/");
        return p == std::string::npos ? f : f.substr(p + 1);
    }
}

PPC_FUNC(sub_82964390)
{
    nfsc::guest::setBase(base);
    static int n = 0;
    if (n++ < 200)
        nfsc::log("fesl: error %d from '%s' at %s:%d", int(ctx.r4.u32), text(ctx.r5.u32).c_str(),
            shortFile(text(ctx.r6.u32)).c_str(), int(ctx.r7.u32));
    __imp__sub_82964390(ctx, base);
}

PPC_FUNC(sub_829642C8)
{
    nfsc::guest::setBase(base);
    {
        // Once: where the SDK's logger object (sub_829640A8 returns the word at 0x82B9BB44) and its
        // methods are, to hook its printf next.
        static bool shown = false;
        if (!shown)
        {
            shown = true;
            uint32_t logger = nfsc::guest::load32(0x82B9BB44), vt = logger ? nfsc::guest::load32(logger) : 0;
            std::string m;
            char b[16];
            for (int i = 0; vt && i < 8; i++) { std::snprintf(b, sizeof b, " %08X", nfsc::guest::load32(vt + i * 4)); m += b; }
            nfsc::log("fesl: logger %08X, vtable %08X:%s", logger, vt, m.c_str());
        }
    }
    static int n = 0;
    if (n++ < 200)
        nfsc::log("fesl: assert '%s' at %s:%d (r3 %08X)", text(ctx.r4.u32).c_str(), shortFile(text(ctx.r5.u32)).c_str(),
            int(ctx.r6.u32), ctx.r3.u32);
    __imp__sub_829642C8(ctx, base);
}

// The SDK logger's printf (vtable slot 3 of the object at *0x82B9BB44): (this, level, format, ...). Integer
// and string arguments come in r6..r10, then on the stack from r1+0x54.
PPC_FUNC(sub_829641D8)
{
    nfsc::guest::setBase(base);
    {
        // NFSC_DUMP_AT=addr:len,... (hex): log guest memory once (strings the SDK compares with, etc.).
        static bool dumped = false;
        if (!dumped)
        {
            dumped = true;
            if (const char* e = std::getenv("NFSC_DUMP_AT"))
            {
                std::string v = e;
                size_t pos = 0;
                while (pos < v.size())
                {
                    size_t comma = v.find(',', pos);
                    std::string item = v.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                    uint32_t a = uint32_t(std::strtoul(item.c_str(), nullptr, 16));
                    size_t colon = item.find(':');
                    uint32_t len = colon == std::string::npos ? 32 : uint32_t(std::strtoul(item.c_str() + colon + 1, nullptr, 10));
                    std::string t;
                    for (uint32_t i = 0; i < len; i++)
                    {
                        char ch = *nfsc::guest::ptr<char>(a + i);
                        t += ch == 0 ? '|' : (ch >= 32 && ch < 127 ? ch : '.');
                    }
                    nfsc::log("dump %08X: %s", a, t.c_str());
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
            }
        }
    }
    static int n = 0;
    if (n < 3000)
    {
        uint32_t regs[5] = {ctx.r6.u32, ctx.r7.u32, ctx.r8.u32, ctx.r9.u32, ctx.r10.u32};
        int next = 0;
        auto arg = [&]() -> uint32_t {
            uint32_t v = next < 5 ? regs[next] : nfsc::guest::load32(ctx.r1.u32 + 0x54 + uint32_t(next - 5) * 8 + 4);
            next++;
            return v;
        };
        std::string fmt = text(ctx.r5.u32), out;
        for (size_t i = 0; i < fmt.size(); i++)
        {
            if (fmt[i] != '%') { out += fmt[i]; continue; }
            size_t j = i + 1;
            while (j < fmt.size() && std::strchr("0123456789.-+ #lhI64", fmt[j])) j++;
            if (j >= fmt.size()) break;
            char conv = fmt[j], b[64];
            if (conv == '%') out += '%';
            else if (conv == 's') out += text(arg());
            else if (conv == 'd' || conv == 'i') { std::snprintf(b, sizeof b, "%d", int(arg())); out += b; }
            else if (conv == 'u') { std::snprintf(b, sizeof b, "%u", arg()); out += b; }
            else if (conv == 'x' || conv == 'X' || conv == 'p') { std::snprintf(b, sizeof b, "%x", arg()); out += b; }
            else if (conv == 'c') out += char(arg());
            else { arg(); out += '?'; }
            i = j;
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        // Skip the base64 pieces of big messages (metrics, stats): long runs with no '=' or space.
        bool blob = out.size() > 40 && out.find(' ') == std::string::npos && out.find('=') == std::string::npos;
        if (!blob) { n++; nfsc::log("fesl log[%u]: %s", ctx.r4.u32, out.c_str()); }
    }
    __imp__sub_829641D8(ctx, base);
}

// XFriendsCreateEnumerator(user, start, count, DWORD* bufferSize, HANDLE* enumerator) in the game's Xbox Live
// library: on the console it asks Xbox Live through XLiveBase's marshalled calls. There is no Xbox Live, so
// the friends list is empty: an enumerator that lists nothing. (Failing it left EA's Communicator, which
// reads the Xbox friends list, never connected: "ConnMgr: Unable to connect to Communicator (-403)".)
PPC_FUNC(sub_82914AF0)
{
    nfsc::guest::setBase(base);
    uint32_t sizePtr = ctx.r6.u32, out = ctx.r7.u32;
    if (sizePtr) nfsc::guest::store32(sizePtr, 0);
    if (out) nfsc::guest::store32(out, nfsc::kernel::CreateEmptyEnumerator());
    static int n = 0;
    if (n++ < 5) nfsc::log("xlive: friends list for user %u: empty", ctx.r3.u32);
    ctx.r3.u64 = 0;
}

// Tracing the Communicator connection (online work): ConnMgr's "communicator connected" callback
// (this, error) and the Communicator's Connect (this, ...; -403 when its state at +132 isn't idle).
PPC_FUNC(sub_82A2AED0)
{
    nfsc::guest::setBase(base);
    nfsc::log("fesl: ConnMgr communicator callback, error %d, from %08X", int(ctx.r4.u32), uint32_t(ctx.lr));
    __imp__sub_82A2AED0(ctx, base);
}
// When ConnMgr asks an already connected Communicator (state 2) to connect again, the SDK answers -403
// and ConnMgr gives up on EA Nation. Answer "connected" instead, the way its -403 path reports a result
// (sub_829A15D8(this + 76, 0x829A00E8, error)) but with no error.
PPC_FUNC(sub_829A9C78)
{
    nfsc::guest::setBase(base);
    uint32_t self = ctx.r3.u32;
    int state = int(nfsc::guest::load32(self + 132));
    nfsc::log("fesl: Communicator connect, state %d, from %08X", state, uint32_t(ctx.lr));
    if (state == 2)
    {
        uint64_t lr = ctx.lr;
        ctx.r3.u64 = self + 76;
        ctx.r4.u64 = 0x829A00E8;
        ctx.r5.u64 = 0;
        __imp__sub_829A15D8(ctx, base);
        ctx.lr = lr;
        return;
    }
    __imp__sub_829A9C78(ctx, base);
}

uint32_t gGameBrowser = 0;
extern "C" PPC_FUNC(__imp__sub_829513A8);

// The same for the GameBrowser (Theater) connect, sub_82993428(this, flags): -602 unless its state (+148) is
// 0. Already logged in: set it back to "logged in" (see below); still connecting: do nothing (reporting
// success through sub_8298E5D8 crashed: its callback is gone by then).
PPC_FUNC(sub_82993428)
{
    nfsc::guest::setBase(base);
    uint32_t self = ctx.r3.u32;
    int state = int(nfsc::guest::load32(self + 148));
    nfsc::log("fesl: GameBrowser connect, state %d, flags 0x%X, from %08X", state, ctx.r4.u32, uint32_t(ctx.lr));
    gGameBrowser = self;
    // Flag 1 makes this client a game server (it sets +152, and the connect then calls sub_829513A8, which
    // sets up the game object and the host side). NFSC_EA_BE_SERVER=1 asks for it.
    if (state == 0 && std::getenv("NFSC_EA_BE_SERVER") && *std::getenv("NFSC_EA_BE_SERVER") == '1')
        ctx.r4.u64 = ctx.r4.u32 | 1;
    if (state >= 3)
    {
        // Logged in already: back to "logged in" (3, as the USER answer leaves it, sub_8298CB28) with no
        // error pending at +1408, so ConnMgr sees a finished connection.
        // Then tell its listeners the connect finished with no error, the way its own error path tells
        // them about -602: sub_8298E5D8(this + 68, 0x8298D878, code).
        nfsc::guest::store32(self + 148, 3);
        nfsc::guest::store32(self + 1408, 0);
        uint64_t lr = ctx.lr;
        ctx.r3.u64 = self + 68;
        ctx.r4.u64 = 0x8298D878;
        ctx.r5.u64 = 0;
        __imp__sub_8298E5D8(ctx, base);
        ctx.lr = lr;
        ctx.r3.u64 = 0;
        return;
    }
    if (state != 0) return;
    __imp__sub_82993428(ctx, base);
}

// Tracing ConnMgr (online work): its service callbacks (this, error) and StartConnections.
#define NFSC_TRACE_HOOK(addr, what)                                                                 \
    PPC_FUNC(sub_##addr)                                                                            \
    {                                                                                               \
        nfsc::guest::setBase(base);                                                                 \
        static int n = 0;                                                                           \
        if (n++ < 30) nfsc::log("fesl: %s (r4 %d) from %08X", what, int(ctx.r4.u32), uint32_t(ctx.lr)); \
        __imp__sub_##addr(ctx, base);                                                               \
    }
NFSC_TRACE_HOOK(82A2AFB8, "ConnMgr callback AFB8")
NFSC_TRACE_HOOK(82A2B038, "ConnMgr gamebrowser callback")
NFSC_TRACE_HOOK(82A2B190, "ConnMgr callback B190")
NFSC_TRACE_HOOK(82A2B218, "ConnMgr callback B218")
PPC_FUNC(sub_82A2F380)
{
    nfsc::guest::setBase(base);
    static int n = 0;
    if (n++ < 30) nfsc::log("fesl: ConnMgr StartConnections from %08X", uint32_t(ctx.lr));
    __imp__sub_82A2F380(ctx, base);
}

// ConnMgr's state machine: ChangeState(this, stateId, param).
PPC_FUNC(sub_82A2A1F8)
{
    nfsc::guest::setBase(base);
    static int n = 0;
    if (n++ < 60) nfsc::log("fesl: ConnMgr state -> %08X (param %08X) from %08X", ctx.r4.u32, ctx.r5.u32, uint32_t(ctx.lr));
    __imp__sub_82A2A1F8(ctx, base);
}

// An Xbox Live request (XLive protocol 1540) that ConnMgr's "connected" state (sub_82A30668) makes with a
// 1502-byte result buffer and an XOVERLAPPED: sub_82916270(user, size, buffer, overlapped). With no Xbox
// Live it failed (1627) and ConnMgr went back to connecting, over and over. Answer it: an empty result,
// completed at once.
PPC_FUNC(sub_82916270)
{
    nfsc::guest::setBase(base);
    uint32_t size = ctx.r4.u32, buffer = ctx.r5.u32, overlapped = ctx.r6.u32;
    if (buffer && size && size < 0x100000) std::memset(nfsc::guest::ptr<uint8_t>(buffer), 0, size);
    static int n = 0;
    if (n++ < 5) nfsc::log("xlive: request 1540 (%u-byte result) answered empty", size);
    if (!overlapped) { ctx.r3.u64 = 0; return; }
    nfsc::guest::store32(overlapped + 0, 0);
    nfsc::guest::store32(overlapped + 4, 0);
    nfsc::guest::store32(overlapped + 24, 0);
    if (uint32_t event = nfsc::guest::load32(overlapped + 12))
        if (auto o = nfsc::kernel::ResolveHandle(event)) nfsc::kernel::Signal(*o, 1);
    ctx.r3.u64 = 997;  // ERROR_IO_PENDING (and already complete)
}

// GameBrowser OnPlayNowStatus(this, message): acts only if the message's id.id equals the session id at
// this+360 (64-bit). Log what it holds.
PPC_FUNC(sub_82991B18)
{
    nfsc::guest::setBase(base);
    uint32_t self = ctx.r3.u32;
    uint64_t id = (uint64_t(nfsc::guest::load32(self + 360)) << 32) | nfsc::guest::load32(self + 364);
    nfsc::log("fesl: OnPlayNowStatus, session id here %lld", (long long)id);
    {
        // The result-type table it compares props.{resultType} with (pointers at 0x82B657B0..0x82B657C4).
        std::string t;
        for (uint32_t a = 0x82B657B0; a <= 0x82B657CC; a += 4) t += " " + text(nfsc::guest::load32(a));
        nfsc::log("fesl: result types:%s", t.c_str());
    }
    __imp__sub_82991B18(ctx, base);
    // As a game server, the host setup (sub_829513A8) first ran at sign-in, before the Theater connection was
    // up. Run it again once PlayNow has answered, when Theater is connected (NFSC_EA_BE_SERVER=1).
    static bool again = false;
    const char* e = std::getenv("NFSC_EA_BE_SERVER");
    if (!again && e && *e == '1' && gGameBrowser)
    {
        again = true;
        uint64_t r3 = ctx.r3.u64, lr = ctx.lr;
        ctx.r3.u64 = nfsc::guest::load32(gGameBrowser + 128);
        nfsc::log("fesl: running the GameBrowser host setup again (%08X)", ctx.r3.u32);
        __imp__sub_829513A8(ctx, base);
        ctx.r3.u64 = r3;
        ctx.lr = lr;
    }
}

// PlayNow "create": sub_8298F6D0(this, message) builds the game settings and hands them to each listener
// (this+16..20) through sub_8298D8C8(listener, settings, props).
PPC_FUNC(sub_8298F6D0)
{
    nfsc::guest::setBase(base);
    uint32_t self = ctx.r3.u32;
    nfsc::log("fesl: PlayNow create, %u listeners", (nfsc::guest::load32(self + 20) - nfsc::guest::load32(self + 16)) / 4);
    __imp__sub_8298F6D0(ctx, base);
}
PPC_FUNC(sub_8298D8C8)
{
    nfsc::guest::setBase(base);
    uint32_t listener = ctx.r3.u32, vt = listener ? nfsc::guest::load32(listener) : 0;
    std::string slots;
    char b[16];
    for (int i = 0; vt && i < 24; i++) { std::snprintf(b, sizeof b, " %08X", nfsc::guest::load32(vt + i * 4)); slots += b; }
    nfsc::log("fesl: PlayNow create -> listener %08X, vtable %08X:%s", listener, vt, slots.c_str());
    __imp__sub_8298D8C8(ctx, base);
}

PPC_FUNC(sub_82991658)
{
    nfsc::guest::setBase(base);
    nfsc::log("fesl: PlayNow join/list result");
    __imp__sub_82991658(ctx, base);
}

// Xb360Session::UpdateState: runs the session request at the front of its queue (+196 -> request, whose
// +28 is 0 = create as host, 1 = join by id, ...). A client that the Theater server names as the host of the
// game it entered (EGEG HOST=1) is sent down the join path by the game; make that a create as host instead.
namespace nfsc::net { bool TheaterHost(); }
extern "C" PPC_FUNC(__imp__sub_82A3E4B0);
PPC_FUNC(sub_82A3E4B0)
{
    nfsc::guest::setBase(base);
    uint32_t self = ctx.r3.u32;
    uint32_t q = nfsc::guest::load32(self + 196);
    {
        static int n = 0;
        static uint32_t lastQ = 1;
        if (q != lastQ && n++ < 30)
        {
            lastQ = q;
            uint32_t r = (q >= 0x10000000 && q < 0xC0000000) ? nfsc::guest::load32(q) : 0;
            nfsc::log("xsession: update this %08X queue front %08X request %08X type %u current %08X", self, q, r,
                (r >= 0x10000000 && r < 0xC0000000) ? nfsc::guest::load32(r + 28) : 0xFFFFFFFFu,
                nfsc::guest::load32(self + 240));
        }
    }
    uint32_t req = (q >= 0x40000000 && q < 0xC0000000) ? nfsc::guest::load32(q) : 0;
    if (req >= 0x40000000 && req < 0xC0000000 && req != 0xAAAAAAAA)
    {
        uint32_t type = nfsc::guest::load32(req + 28);
        static uint32_t lastReq = 0;
        if (req != lastReq)
        {
            lastReq = req;
            nfsc::log("xsession: game asks for session request %u", type);
            const char* conv = std::getenv("NFSC_JOIN_TO_CREATE");  // experiment; fails with 87 (see HANDOFF)
            if (type == 1 && conv && *conv == '1' && nfsc::net::TheaterHost())
            {
                nfsc::guest::store32(req + 28, 0);
                nfsc::log("xsession: this client hosts, so the join becomes a create");
            }
        }
    }
    __imp__sub_82A3E4B0(ctx, base);
}

// Which Xb360Session step runs: 82A3DBB0 creates a session as host, 82A3E278 looks one up to join it.
extern "C" PPC_FUNC(__imp__sub_82A3DBB0);
extern "C" PPC_FUNC(__imp__sub_82A3E278);
PPC_FUNC(sub_82A3DBB0) { nfsc::log("xsession: game creates a session as host"); __imp__sub_82A3DBB0(ctx, base); }
PPC_FUNC(sub_82A3E278) { nfsc::log("xsession: game looks up a session to join"); __imp__sub_82A3E278(ctx, base); }

// The host side of the GameBrowser (sub_829513A8) and the Theater game create (sub_829DBD30): trace them.
extern "C" PPC_FUNC(__imp__sub_829513A8);
extern "C" PPC_FUNC(__imp__sub_829DBD30);
PPC_FUNC(sub_829513A8)
{
    nfsc::guest::setBase(base);
    uint32_t self = ctx.r3.u32, obj = nfsc::guest::load32(self + 8);
    uint32_t vt = obj ? nfsc::guest::load32(obj) : 0;
    nfsc::log("fesl: GameBrowser host setup from %08X: +292=%u +1168=%d, +8 object %08X vtable %08X slots %08X %08X %08X %08X %08X",
        uint32_t(ctx.lr), unsigned(*nfsc::guest::ptr<uint8_t>(self + 292)), int32_t(nfsc::guest::load32(self + 1168)), obj, vt,
        vt ? nfsc::guest::load32(vt) : 0, vt ? nfsc::guest::load32(vt + 4) : 0, vt ? nfsc::guest::load32(vt + 8) : 0,
        vt ? nfsc::guest::load32(vt + 12) : 0, vt ? nfsc::guest::load32(vt + 16) : 0);
    {
        // Which objects can create a Theater game: find the code pointers to sub_829DA480 (it calls the CGAM
        // builder, sub_829DBD30) in the image, and print the +8 object's vtable in full.
        static bool once = false;
        if (!once && vt)
        {
            once = true;
            std::string t;
            for (int i = 0; i < 40; i++)
            {
                char b[16];
                std::snprintf(b, sizeof b, " %08X", nfsc::guest::load32(vt + i * 4));
                t += b;
            }
            nfsc::log("fesl: +8 vtable %08X:%s", vt, t.c_str());
            for (uint32_t a = 0x82000000; a < 0x82C00000; a += 4)
            {
                uint32_t v = nfsc::guest::load32(a);
                if (v == 0x829DA480 || v == 0x829DBD30 || v == 0x829DC230)
                    nfsc::log("fesl: code pointer %08X at %08X", v, a);
            }
        }
    }
    __imp__sub_829513A8(ctx, base);
}
// The host setup's answer: sub_8294F410(this, port, result) keeps the address and tells the game object.
extern "C" PPC_FUNC(__imp__sub_8294F410);
PPC_FUNC(sub_8294F410)
{
    nfsc::log("fesl: host address answer: port %u, result %d", ctx.r4.u32 & 0xFFFF, int32_t(ctx.r5.u32));
    __imp__sub_8294F410(ctx, base);
}
PPC_FUNC(sub_829DBD30) { nfsc::log("fesl: Theater create game from %08X", uint32_t(ctx.lr)); __imp__sub_829DBD30(ctx, base); }

// GameManager games: sub_82999810(GM, ...) makes one (2528-byte object, its player pool at +276 set up by
// sub_82A017C0). It is reached from sub_8299AE98 (flag 0) and sub_82A0FFC8 (flag 1, port 28775), both only
// through vtables. Trace which one each copy takes.
extern "C" PPC_FUNC(__imp__sub_82999810);
extern "C" PPC_FUNC(__imp__sub_8299AE98);
extern "C" PPC_FUNC(__imp__sub_82A0FFC8);
PPC_FUNC(sub_82999810)
{
    nfsc::log("fesl: GameManager makes a game (flag %u, %u) from %08X", ctx.r5.u32, ctx.r6.u32, uint32_t(ctx.lr));
    __imp__sub_82999810(ctx, base);
}
PPC_FUNC(sub_8299AE98) { nfsc::log("fesl: GameManager game via 8299AE98 from %08X", uint32_t(ctx.lr)); __imp__sub_8299AE98(ctx, base); }
PPC_FUNC(sub_82A0FFC8) { nfsc::log("fesl: GameManager game via 82A0FFC8 from %08X", uint32_t(ctx.lr)); __imp__sub_82A0FFC8(ctx, base); }

// ---- Tuning discovery: which physics values each Attrib collection holds ----
// Attrib::Instance::Change (sub_821914C8: instance+0 = collection, +4 = its layout). After it, look up a list
// of known physics attribute names (keys: Jenkins lookup2 hash, init 0xABCDEF00, as the game's class keys)
// with the game's own lookup, sub_8218D560(collection, key, index) -> pointer or 0, and log what each
// collection has (NFSC_TUNING_SCAN=1; first 80 collections that have any).
extern "C" PPC_FUNC(__imp__sub_821914C8);
extern "C" PPC_FUNC(__imp__sub_8218D560);
namespace
{
    struct AttrName { const char* name; uint32_t key; };
    const AttrName kAttrNames[] = {
        {"GEAR_RATIO", 0x17144A84u},
        {"FINAL_GEAR", 0xDDB32B64u},
        {"GEAR_EFFICIENCY", 0x5250EB92u},
        {"CLUTCH_SLIP", 0xCF5DD4E9u},
        {"SHIFT_SPEED", 0xDD806309u},
        {"TORQUE_CONVERTER", 0x53C717ECu},
        {"TORQUE_SPLIT", 0x7381EE38u},
        {"DIFFERENTIAL", 0x30B5E627u},
        {"OPTIMAL_SHIFT", 0x8DC16371u},
        {"TORQUE", 0xAFCD67BCu},
        {"RED_LINE", 0xE00B01BFu},
        {"MAX_RPM", 0xC5561812u},
        {"IDLE", 0x9319476Au},
        {"FLYWHEEL_MASS", 0xCCBB0245u},
        {"SPEED_LIMITER", 0xA2D9ECB4u},
        {"ENGINE_BRAKING", 0x82C55940u},
        {"PSI", 0xBA0A7D04u},
        {"SPOOL", 0xCF11AF87u},
        {"SPOOL_TIME_UP", 0xAC1C0D2Fu},
        {"SPOOL_TIME_DOWN", 0x1F158097u},
        {"HIGH_BOOST", 0x7168EF58u},
        {"LOW_BOOST", 0x7A3181C0u},
        {"VACUUM", 0xEE2C326Fu},
        {"NOS_CAPACITY", 0xAA032196u},
        {"NOS_DISENGAGE", 0xAC733DE3u},
        {"TORQUE_BOOST", 0x8DE27C3Cu},
        {"FLOW_RATE", 0x3F3B1976u},
        {"RECHARGE_MIN", 0x0A03C0EBu},
        {"RECHARGE_MAX", 0x12A14452u},
        {"GRIP_SCALE", 0xF177BE1Bu},
        {"DYNAMIC_GRIP", 0xAAFC01B3u},
        {"STATIC_GRIP", 0xEC096166u},
        {"ASPECT_RATIO", 0xDEFC0B82u},
        {"RIM_SIZE", 0xB698BE9Fu},
        {"SECTION_WIDTH", 0x5161D2EEu},
        {"YAW_SPEED", 0xC2094707u},
        {"YAW_CONTROL", 0x64C43C4Bu},
        {"STEERING", 0xFEF5CC35u},
        {"SPRING_STIFFNESS", 0x802E05DFu},
        {"SPRING_PROGRESSION", 0xA0B49FC2u},
        {"SHOCK_STIFFNESS", 0x4BC16211u},
        {"SHOCK_EXT_STIFFNESS", 0x54680830u},
        {"SHOCK_DIGRESSION", 0xAA13AE7Bu},
        {"SHOCK_VALVING", 0x42C42B3Fu},
        {"SWAYBAR_STIFFNESS", 0x61CA75F2u},
        {"RIDE_HEIGHT", 0x46C189B0u},
        {"TRAVEL", 0x7E01B96Du},
        {"TOE", 0x3717272Eu},
        {"CAMBER", 0xD20D447Bu},
        {"BRAKES", 0x3A377301u},
        {"EBRAKE", 0xDC965A0Cu},
        {"BRAKE_LOCK", 0xF5BEC23Du},
        {"MASS", 0x4A56503Du},
        {"ROLL_CENTER", 0x6702CFF9u},
        {"FRONT_WEIGHT_BIAS", 0xE56DEE24u},
        {"AERO_CG", 0xA073DE78u},
        {"AERO_COEFFICIENT", 0xC29B0F17u},
        {"DRAG_COEFFICIENT", 0x3C860745u},
        {"TRACK_WIDTH", 0xA738AEDFu},
        {"WHEEL_BASE", 0x2D1375A1u},
        {"INERTIA_SCALE", 0x56172F9Cu},
        {"TRACTION_BOOST", 0xDC18BA2Au},
    };
}
PPC_FUNC(sub_821914C8)
{
    uint32_t collection = ctx.r4.u32;
    __imp__sub_821914C8(ctx, base);
    static const bool scan = [] { const char* e = std::getenv("NFSC_TUNING_SCAN"); return e && *e == '1'; }();
    if (!scan || !collection) return;
    {
        // NFSC_TUNING_LOG_AFTER=seconds: from then on, log every instance that gets a physics collection, with
        // the code that asked (to tell the player's car from the others).
        static const int after = [] { const char* e = std::getenv("NFSC_TUNING_LOG_AFTER"); return e ? std::atoi(e) : -1; }();
        static const auto start = std::chrono::steady_clock::now();
        static std::atomic<int> count{0};
        if (after >= 0 && std::chrono::steady_clock::now() - start > std::chrono::seconds(after) && count < 400)
        {
            const char* cls = nullptr;
            PPCContext saved = ctx;
            const AttrName* tests[] = {&kAttrNames[0], &kAttrNames[9], &kAttrNames[16], &kAttrNames[23], &kAttrNames[29],
                &kAttrNames[38], &kAttrNames[49], &kAttrNames[52]};
            const char* names[] = {"transmission", "engine", "induction", "nos", "tires", "chassis", "brakes", "mass"};
            for (int i = 0; i < 8 && !cls; i++)
            {
                ctx.r3.u64 = collection; ctx.r4.u64 = tests[i]->key; ctx.r5.u64 = 0;
                __imp__sub_8218D560(ctx, base);
                if (ctx.r3.u32) cls = names[i];
            }
            uint32_t lr = uint32_t(saved.lr);
            ctx = saved;
            if (cls && std::strcmp(cls, "engine") == 0)
            {
                // NFSC_TUNING_TEST_AT=seconds: the first engine set up after NFSC_TUNING_LOG_AFTER (the player's
                // car, if it is built first) loses all its torque at that time; if the car slows down while the
                // gas is held, edits to the values apply while driving, and the first car is the player's.
                // (All engines now: the first one was not the player's, or values are read only once.)
                static int armed = 0;
                const char* e = std::getenv("NFSC_TUNING_TEST_AT");
                if (armed < 1 && e)
                {
                    armed++;
                    std::vector<uint32_t> points;
                    for (uint32_t i = 0; i < 32; i++)
                    {
                        ctx.r3.u64 = collection; ctx.r4.u64 = kAttrNames[9].key; ctx.r5.u64 = i;
                        __imp__sub_8218D560(ctx, base);
                        if (!ctx.r3.u32) break;
                        points.push_back(ctx.r3.u32);
                    }
                    ctx = saved;
                    int at = std::atoi(e);
                    nfsc::log("tuning: test will zero %zu torque points of engine collection %08X at %d s", points.size(),
                        collection, at);
                    if (at == 0)
                    {
                        // At once, as the car is built (the game copies the values when it builds the car).
                        for (uint32_t p : points) nfsc::guest::store32(p, 0);
                        nfsc::log("tuning: test zeroed the torque as the car was built");
                    }
                    else std::thread([points, at] {
                        std::this_thread::sleep_until(start + std::chrono::seconds(at));
                        for (uint32_t p : points) nfsc::guest::store32(p, 0);
                        nfsc::log("tuning: test zeroed the torque");
                    }).detach();
                }
            }
            if (cls)
            {
                count++;
                nfsc::log("tuning: instance %08X gets %s collection %08X (layout %08X) from %08X", saved.r3.u32, cls,
                    collection, nfsc::guest::load32(collection + 24), lr);
            }
        }
    }
    static std::mutex lock;
    static std::set<uint32_t> seen;
    static int logged = 0;
    {
        std::lock_guard l(lock);
        if (logged >= 80 || !seen.insert(collection).second) return;
    }
    PPCContext saved = ctx;
    std::string found;
    for (const auto& a : kAttrNames)
    {
        ctx.r3.u64 = collection;
        ctx.r4.u64 = a.key;
        ctx.r5.u64 = 0;
        __imp__sub_8218D560(ctx, base);
        uint32_t p = ctx.r3.u32;
        if (!p) continue;
        char b[160];
        uint32_t w0 = nfsc::guest::load32(p), w1 = nfsc::guest::load32(p + 4), w2 = nfsc::guest::load32(p + 8);
        float f0, f1, f2;
        std::memcpy(&f0, &w0, 4); std::memcpy(&f1, &w1, 4); std::memcpy(&f2, &w2, 4);
        std::snprintf(b, sizeof b, " %s@%08X=%g,%g,%g", a.name, p, f0, f1, f2);
        found += b;
    }
    ctx = saved;
    if (found.empty()) return;
    {
        std::lock_guard l(lock);
        logged++;
    }
    nfsc::log("tuning: collection %08X (layout %08X, words %08X %08X %08X):%s", collection,
        nfsc::guest::load32(collection + 24), nfsc::guest::load32(collection), nfsc::guest::load32(collection + 4),
        nfsc::guest::load32(collection + 8), found.c_str());
}
