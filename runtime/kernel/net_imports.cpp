// Networking (NetDll_*): an offline console with no network. The address queries answer at once with
// XNET_GET_XNADDR_NONE (no address and none coming); PENDING made the game poll for an address that never
// arrives, and STATIC made it try Xbox Live at the main menu and show "Cannot connect to Xbox Live!".
#include "guest.h"
#include "../import_stats.h"
#include "../log.h"

#include <ppc_context.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

using namespace nfsc;

namespace nfsc::kernel { void NoteCaller(const char* name, uint32_t lr, uint32_t arg); }

namespace
{
    constexpr uint32_t kXnAddrNone = 0x01;  // XNET_GET_XNADDR_NONE

    // NFSC_XNADDR overrides the XNetGet*XnAddr result flags (hex), for testing how the game reacts.
    uint32_t xnAddrResult()
    {
        static const uint32_t v = [] {
            const char* e = std::getenv("NFSC_XNADDR");
            return e && *e ? uint32_t(std::strtoul(e, nullptr, 16)) : kXnAddrNone;
        }();
        return v;
    }

    // XNADDR: ina (4), inaOnline (4), wPortOnline (2), abEnet[6], abOnline[20].
    void fillXnAddr(uint32_t address)
    {
        if (!address) return;
        // NFSC_BIND_IP (default 127.0.0.1): the address this copy's sockets use, so two copies on one PC
        // (127.0.0.1 and 127.0.0.2) or friends' PCs each have their own XNADDR.
        uint32_t ip = 0x7F000001;
        if (const char* e = std::getenv("NFSC_BIND_IP"); e && *e)
        {
            unsigned b[4];
            if (std::sscanf(e, "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]) == 4)
                ip = (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
        }
        guest::store32(address + 0, ip);
        guest::store32(address + 4, 0);
        uint8_t* p = guest::base() + address + 8;
        p[0] = p[1] = 0;
        std::memset(p + 2, 0xCC, 6);
        p[7] = uint8_t(ip);  // abEnet ends with the address's last byte
        std::memset(p + 8, 0xCC, 20);
    }
}

namespace nfsc::kernel { void FillXnAddr(uint32_t address) { fillXnAddr(address); } }

// DWORD XNetGetTitleXnAddr(DWORD Caller, XNADDR* Address)
PPC_FUNC(__imp__NetDll_XNetGetTitleXnAddr)
{
    NFSC_IMPORT_CALL(NetDll_XNetGetTitleXnAddr);
    kernel::NoteCaller("XNetGetTitleXnAddr", uint32_t(ctx.lr), 0);
    guest::setBase(base);
    fillXnAddr(ctx.r4.u32);
    ctx.r3.u64 = xnAddrResult();
}

// DWORD XNetGetDebugXnAddr(DWORD Caller, XNADDR* Address)
PPC_FUNC(__imp__NetDll_XNetGetDebugXnAddr)
{
    NFSC_IMPORT_CALL(NetDll_XNetGetDebugXnAddr);
    guest::setBase(base);
    fillXnAddr(ctx.r4.u32);
    ctx.r3.u64 = xnAddrResult();
}

// int XNetStartup(DWORD Caller, XNetStartupParams* Params) / WSAStartup(DWORD Caller, WORD Version, WSADATA* Data)
PPC_FUNC(__imp__NetDll_XNetStartup) { NFSC_IMPORT_CALL(NetDll_XNetStartup); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__NetDll_XNetCleanup) { NFSC_IMPORT_CALL(NetDll_XNetCleanup); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__NetDll_WSAStartup)
{
    NFSC_IMPORT_CALL(NetDll_WSAStartup);
    guest::setBase(base);
    if (uint32_t data = ctx.r5.u32)
    {
        std::memset(guest::base() + data, 0, 0x190);
        uint8_t* d = guest::base() + data;
        d[0] = uint8_t(ctx.r4.u32 >> 8); d[1] = uint8_t(ctx.r4.u32);  // wVersion (big-endian)
        d[2] = 0x02; d[3] = 0x02;                                      // wHighVersion
    }
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__NetDll_WSACleanup) { NFSC_IMPORT_CALL(NetDll_WSACleanup); ctx.r3.u64 = 0; }
// No cable: the game treats the network as unavailable and stays offline.
PPC_FUNC(__imp__NetDll_XNetGetEthernetLinkStatus)
{
    NFSC_IMPORT_CALL(NetDll_XNetGetEthernetLinkStatus);
    kernel::NoteCaller("XNetGetEthernetLinkStatus", uint32_t(ctx.lr), 0);
    // NFSC_NET_PROBE=1 (online work): a cable at 100 Mbit full duplex.
    static const bool probe = [] { const char* e = std::getenv("NFSC_NET_PROBE"); return e && *e == '1'; }();
    ctx.r3.u64 = probe ? 0x1 | 0x4 | 0x10 : 0;
}
// WSAWaitForMultipleEvents and the WSA event calls are in net_sockets.cpp.
