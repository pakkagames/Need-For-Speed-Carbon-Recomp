// Hooks on EA's FESL SDK inside the game (online work): its own error and assert reports, which the
// retail game never prints, go to our log.
//   sub_82964390(this, err, expr, file, line): "error %d from '%s' at %s:%ld"
//   sub_829642C8(this, expr, file, line):      "assert '%s' at %s:%ld failed"
#include "guest.h"
#include "../log.h"

#include <cstdio>
#include <string>

extern "C" PPC_FUNC(__imp__sub_82964390);
extern "C" PPC_FUNC(__imp__sub_829642C8);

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
