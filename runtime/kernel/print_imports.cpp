// printf-style imports: DbgPrint, sprintf, vsprintf, _vsnprintf.
//
// Arguments follow the Xbox 360 calling convention: every argument has an 8-byte slot. The first
// eight are in r3-r10; the rest are on the caller's stack starting at r1 + 0x50. A va_list is a
// pointer into such a run of slots. 32-bit values sit in the low half of their slot. Floating-point
// varargs are passed as 64-bit doubles in the same slots.
//
// DbgPrint output goes to the log, prefixed "game:", which makes it easy to follow what the game
// is doing.
#include "guest.h"
#include "../import_stats.h"
#include "../log.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>

using namespace nfsc;

namespace
{
    // Reads the n-th 8-byte argument slot.
    using ArgReader = std::function<uint64_t(uint32_t)>;

    ArgReader registerArgs(PPCContext& ctx, uint32_t first)
    {
        return [&ctx, first](uint32_t n) -> uint64_t {
            uint32_t k = first + n;
            switch (k)
            {
            case 0: return ctx.r3.u64;
            case 1: return ctx.r4.u64;
            case 2: return ctx.r5.u64;
            case 3: return ctx.r6.u64;
            case 4: return ctx.r7.u64;
            case 5: return ctx.r8.u64;
            case 6: return ctx.r9.u64;
            case 7: return ctx.r10.u64;
            default: return __builtin_bswap64(*guest::ptr<uint64_t>(ctx.r1.u32 + 0x50 + (k - 8) * 8));
            }
        };
    }

    ArgReader vaListArgs(uint32_t vaList)
    {
        return [vaList](uint32_t n) -> uint64_t { return __builtin_bswap64(*guest::ptr<uint64_t>(vaList + n * 8)); };
    }

    std::string guestString(uint32_t address)
    {
        if (!address) return "(null)";
        return reinterpret_cast<const char*>(guest::base() + address);
    }

    std::string guestWideString(uint32_t address)
    {
        if (!address) return "(null)";
        std::string out;
        for (uint32_t a = address;; a += 2)
        {
            uint16_t c = __builtin_bswap16(*guest::ptr<uint16_t>(a));
            if (!c) break;
            out += c < 0x80 ? char(c) : '?';
        }
        return out;
    }

    // Formats like the console's C library: % [flags] [width] [.precision] [h|hh|l|ll|I64|L] conversion.
    std::string format(const char* fmt, const ArgReader& arg)
    {
        std::string out;
        uint32_t next = 0;
        char buf[512];
        for (const char* p = fmt; *p; p++)
        {
            if (*p != '%') { out += *p; continue; }
            if (p[1] == '%') { out += '%'; p++; continue; }

            std::string spec = "%";
            const char* q = p + 1;
            while (*q && std::strchr("-+ #0", *q)) spec += *q++;
            if (*q == '*') { spec += std::to_string(int32_t(arg(next++))); q++; }
            else while (*q >= '0' && *q <= '9') spec += *q++;
            if (*q == '.')
            {
                spec += *q++;
                if (*q == '*') { spec += std::to_string(int32_t(arg(next++))); q++; }
                else while (*q >= '0' && *q <= '9') spec += *q++;
            }
            bool wide64 = false, wideChar = false;
            if (q[0] == 'l' && q[1] == 'l') { wide64 = true; q += 2; }
            else if (q[0] == 'I' && q[1] == '6' && q[2] == '4') { wide64 = true; q += 3; }
            else if (*q == 'l') { wideChar = true; q++; }  // %ld is 32-bit here; %ls is a wide string
            else if (*q == 'h') { q++; if (*q == 'h') q++; }
            else if (*q == 'L' || *q == 'z' || *q == 't' || *q == 'j') q++;

            char c = *q;
            if (!c) break;
            uint64_t v = (c == 'f' || c == 'F' || c == 'e' || c == 'E' || c == 'g' || c == 'G' || c == 'a' || c == 'A')
                       ? arg(next++) : arg(next++);
            switch (c)
            {
            case 'd': case 'i':
                if (wide64) std::snprintf(buf, sizeof buf, (spec + "lld").c_str(), (long long)int64_t(v));
                else std::snprintf(buf, sizeof buf, (spec + "d").c_str(), int32_t(v));
                break;
            case 'u': case 'x': case 'X': case 'o':
                if (wide64) std::snprintf(buf, sizeof buf, (spec + "ll" + c).c_str(), (unsigned long long)v);
                else std::snprintf(buf, sizeof buf, (spec + c).c_str(), uint32_t(v));
                break;
            case 'p':
                std::snprintf(buf, sizeof buf, "%08X", uint32_t(v));
                break;
            case 'c':
                std::snprintf(buf, sizeof buf, (spec + "c").c_str(), int(uint8_t(v)));
                break;
            case 'C':
                std::snprintf(buf, sizeof buf, (spec + "c").c_str(), int(uint16_t(v) < 0x80 ? uint16_t(v) : '?'));
                break;
            case 's':
                std::snprintf(buf, sizeof buf, (spec + "s").c_str(),
                              (wideChar ? guestWideString(uint32_t(v)) : guestString(uint32_t(v))).c_str());
                break;
            case 'S':
                std::snprintf(buf, sizeof buf, (spec + "s").c_str(), guestWideString(uint32_t(v)).c_str());
                break;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            {
                double d;
                std::memcpy(&d, &v, 8);
                std::snprintf(buf, sizeof buf, (spec + c).c_str(), d);
                break;
            }
            case 'n':
                buf[0] = 0;  // never write through %n
                break;
            default:
                std::snprintf(buf, sizeof buf, "%%%c", c);
                break;
            }
            out += buf;
            p = q;
        }
        return out;
    }

    // Copies `text` into a guest buffer the way the C library's sprintf family does.
    void writeOut(uint32_t buffer, const std::string& text, uint32_t limit = 0xFFFFFFFF)
    {
        size_t n = std::min<size_t>(text.size(), limit);
        std::memcpy(guest::base() + buffer, text.data(), n);
        if (n < limit) guest::base()[buffer + n] = 0;
    }
}

// ULONG DbgPrint(const char* Format, ...)
PPC_FUNC(__imp__DbgPrint)
{
    NFSC_IMPORT_CALL(DbgPrint);
    guest::setBase(base);
    std::string text = ::format(guestString(ctx.r3.u32).c_str(), registerArgs(ctx, 1));
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    log("game: %s", text.c_str());
    ctx.r3.u64 = 0;
}

// int sprintf(char* Buffer, const char* Format, ...)
PPC_FUNC(__imp__sprintf)
{
    NFSC_IMPORT_CALL(sprintf);
    guest::setBase(base);
    std::string text = ::format(guestString(ctx.r4.u32).c_str(), registerArgs(ctx, 2));
    writeOut(ctx.r3.u32, text);
    ctx.r3.u64 = uint32_t(text.size());
}

// int vsprintf(char* Buffer, const char* Format, va_list Args)
PPC_FUNC(__imp__vsprintf)
{
    NFSC_IMPORT_CALL(vsprintf);
    guest::setBase(base);
    std::string text = ::format(guestString(ctx.r4.u32).c_str(), vaListArgs(ctx.r5.u32));
    writeOut(ctx.r3.u32, text);
    ctx.r3.u64 = uint32_t(text.size());
}

// int _vsnprintf(char* Buffer, size_t Count, const char* Format, va_list Args)
// Microsoft semantics: returns -1 (and doesn't terminate) when the text doesn't fit.
PPC_FUNC(__imp___vsnprintf)
{
    NFSC_IMPORT_CALL(_vsnprintf);
    guest::setBase(base);
    std::string text = ::format(guestString(ctx.r5.u32).c_str(), vaListArgs(ctx.r6.u32));
    uint32_t count = ctx.r4.u32;
    writeOut(ctx.r3.u32, text, count);
    ctx.r3.u64 = text.size() > count ? uint64_t(int64_t(-1)) : uint32_t(text.size());
}
