// Networking (NetDll_*): an offline console. The address queries answer at once with a fixed local
// address, as Xenia does; without that the game keeps polling for an address that never arrives.
#include "guest.h"
#include "../import_stats.h"
#include "../log.h"

#include <ppc_context.h>
#include <cstring>

using namespace nfsc;

namespace
{
    constexpr uint32_t kXnAddrStatic = 0x04;  // XNET_GET_XNADDR_STATIC

    // XNADDR: ina (4), inaOnline (4), wPortOnline (2), abEnet[6], abOnline[20].
    void fillXnAddr(uint32_t address)
    {
        if (!address) return;
        guest::store32(address + 0, 0x7F000001);  // 127.0.0.1
        guest::store32(address + 4, 0);
        uint8_t* p = guest::base() + address + 8;
        p[0] = p[1] = 0;
        std::memset(p + 2, 0xCC, 6);
        std::memset(p + 8, 0xCC, 20);
    }
}

// DWORD XNetGetTitleXnAddr(DWORD Caller, XNADDR* Address)
PPC_FUNC(__imp__NetDll_XNetGetTitleXnAddr)
{
    NFSC_IMPORT_CALL(NetDll_XNetGetTitleXnAddr);
    guest::setBase(base);
    fillXnAddr(ctx.r4.u32);
    ctx.r3.u64 = kXnAddrStatic;
}

// DWORD XNetGetDebugXnAddr(DWORD Caller, XNADDR* Address)
PPC_FUNC(__imp__NetDll_XNetGetDebugXnAddr)
{
    NFSC_IMPORT_CALL(NetDll_XNetGetDebugXnAddr);
    guest::setBase(base);
    fillXnAddr(ctx.r4.u32);
    ctx.r3.u64 = kXnAddrStatic;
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
PPC_FUNC(__imp__NetDll_XNetGetEthernetLinkStatus) { NFSC_IMPORT_CALL(NetDll_XNetGetEthernetLinkStatus); ctx.r3.u64 = 0; }
