// Runtime-library imports: strings, memory helpers, time conversion, exceptions.
#include "guest.h"
#include "../import_stats.h"
#include "../log.h"

#include <algorithm>
#include <cstring>
#include <ctime>

using namespace nfsc;

namespace
{
    void store16(uint32_t address, uint16_t value) { *guest::ptr<uint16_t>(address) = __builtin_bswap16(value); }
    uint16_t load16(uint32_t address) { return __builtin_bswap16(*guest::ptr<uint16_t>(address)); }
}

// void RtlInitAnsiString(ANSI_STRING* Destination, const char* Source)
// ANSI_STRING: u16 Length, u16 MaximumLength, char* Buffer.
PPC_FUNC(__imp__RtlInitAnsiString)
{
    NFSC_IMPORT_CALL(RtlInitAnsiString);
    guest::setBase(base);
    uint32_t dest = ctx.r3.u32, source = ctx.r4.u32;
    uint16_t length = source ? uint16_t(std::strlen(reinterpret_cast<const char*>(base + source))) : 0;
    store16(dest + 0, length);
    store16(dest + 2, source ? uint16_t(length + 1) : 0);
    guest::store32(dest + 4, source);
}

// void RtlRaiseException(EXCEPTION_RECORD* Record)
// 0x406D1388 is the debugger convention for naming a thread, which is safe to ignore. Anything else
// would need structured exception handling, which the runtime doesn't have yet, so it's logged.
PPC_FUNC(__imp__RtlRaiseException)
{
    NFSC_IMPORT_CALL(RtlRaiseException);
    guest::setBase(base);
    uint32_t code = guest::load32(ctx.r3.u32);
    if (code == 0x406D1388)
    {
        // EXCEPTION_RECORD +0x14: ExceptionInformation[]: { 0x1000, name, thread id, flags }
        uint32_t name = guest::load32(ctx.r3.u32 + 0x18);
        if (name)
            log("thread name: %s", reinterpret_cast<const char*>(base + name));
        return;
    }
    log("RtlRaiseException: exception 0x%08X isn't handled yet; continuing", code);
}

// SIZE_T RtlCompareMemory(const void* A, const void* B, SIZE_T Length): number of matching leading bytes.
PPC_FUNC(__imp__RtlCompareMemory)
{
    NFSC_IMPORT_CALL(RtlCompareMemory);
    const uint8_t* a = base + ctx.r3.u32;
    const uint8_t* b = base + ctx.r4.u32;
    uint32_t n = ctx.r5.u32, i = 0;
    while (i < n && a[i] == b[i]) i++;
    ctx.r3.u64 = i;
}

// SIZE_T RtlCompareMemoryUlong(const void* Source, SIZE_T Length, ULONG Pattern)
PPC_FUNC(__imp__RtlCompareMemoryUlong)
{
    NFSC_IMPORT_CALL(RtlCompareMemoryUlong);
    guest::setBase(base);
    uint32_t n = ctx.r4.u32 & ~3u, i = 0;
    while (i < n && guest::load32(ctx.r3.u32 + i) == ctx.r5.u32) i += 4;
    ctx.r3.u64 = i;
}

// void RtlFillMemoryUlong(void* Destination, SIZE_T Length, ULONG Pattern)
PPC_FUNC(__imp__RtlFillMemoryUlong)
{
    NFSC_IMPORT_CALL(RtlFillMemoryUlong);
    guest::setBase(base);
    for (uint32_t i = 0; i + 4 <= ctx.r4.u32; i += 4)
        guest::store32(ctx.r3.u32 + i, ctx.r5.u32);
}

// ULONG RtlNtStatusToDosError(NTSTATUS Status): the common ones, else ERROR_MR_MID_NOT_FOUND.
PPC_FUNC(__imp__RtlNtStatusToDosError)
{
    NFSC_IMPORT_CALL(RtlNtStatusToDosError);
    uint32_t s = ctx.r3.u32, e;
    switch (s)
    {
    case 0x00000000: e = 0; break;            // ERROR_SUCCESS
    case 0x00000102: e = 258; break;          // WAIT_TIMEOUT
    case 0xC0000008: e = 6; break;            // ERROR_INVALID_HANDLE
    case 0xC000000D: e = 87; break;           // ERROR_INVALID_PARAMETER
    case 0xC000000F: e = 2; break;            // ERROR_FILE_NOT_FOUND
    case 0xC0000011: e = 38; break;           // ERROR_HANDLE_EOF
    case 0xC0000017: e = 8; break;            // ERROR_NOT_ENOUGH_MEMORY
    case 0xC0000022: e = 5; break;            // ERROR_ACCESS_DENIED
    case 0xC0000034: e = 2; break;            // STATUS_OBJECT_NAME_NOT_FOUND -> ERROR_FILE_NOT_FOUND
    case 0xC000003A: e = 3; break;            // ERROR_PATH_NOT_FOUND
    case 0xC0000035: e = 183; break;          // ERROR_ALREADY_EXISTS
    case 0x80000006: e = 18; break;           // STATUS_NO_MORE_FILES -> ERROR_NO_MORE_FILES
    default: e = (s & 0xFFFF0000) == 0x80070000 ? (s & 0xFFFF) : 317; break;
    }
    ctx.r3.u64 = e;
}

// NTSTATUS RtlMultiByteToUnicodeN(WCHAR* Dest, ULONG DestBytes, ULONG* ResultBytes, const char* Src, ULONG SrcBytes)
// Latin-1 widening; the game's strings are ASCII. Guest WCHARs are big-endian.
PPC_FUNC(__imp__RtlMultiByteToUnicodeN)
{
    NFSC_IMPORT_CALL(RtlMultiByteToUnicodeN);
    guest::setBase(base);
    uint32_t count = std::min(ctx.r4.u32 / 2, ctx.r7.u32);
    for (uint32_t i = 0; i < count; i++)
        store16(ctx.r3.u32 + i * 2, base[ctx.r6.u32 + i]);
    if (ctx.r5.u32) guest::store32(ctx.r5.u32, count * 2);
    ctx.r3.u64 = 0;
}

// NTSTATUS RtlUnicodeToMultiByteN(char* Dest, ULONG DestBytes, ULONG* ResultBytes, const WCHAR* Src, ULONG SrcBytes)
PPC_FUNC(__imp__RtlUnicodeToMultiByteN)
{
    NFSC_IMPORT_CALL(RtlUnicodeToMultiByteN);
    guest::setBase(base);
    uint32_t count = std::min(ctx.r4.u32, ctx.r7.u32 / 2);
    for (uint32_t i = 0; i < count; i++)
    {
        uint16_t c = load16(ctx.r6.u32 + i * 2);
        base[ctx.r3.u32 + i] = c < 0x100 ? uint8_t(c) : '?';
    }
    if (ctx.r5.u32) guest::store32(ctx.r5.u32, count);
    ctx.r3.u64 = 0;
}

// TIME_FIELDS: Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday (all s16).
// void RtlTimeToTimeFields(const LARGE_INTEGER* Time, TIME_FIELDS* Fields)
PPC_FUNC(__imp__RtlTimeToTimeFields)
{
    NFSC_IMPORT_CALL(RtlTimeToTimeFields);
    guest::setBase(base);
    int64_t t = int64_t(__builtin_bswap64(*guest::ptr<uint64_t>(ctx.r3.u32)));
    constexpr int64_t kEpochDifference = 116444736000000000ll;
    std::time_t seconds = std::time_t((t - kEpochDifference) / 10000000);
    int ms = int(((t - kEpochDifference) / 10000) % 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &seconds);
#else
    gmtime_r(&seconds, &tm);
#endif
    uint32_t f = ctx.r4.u32;
    store16(f + 0, uint16_t(tm.tm_year + 1900));
    store16(f + 2, uint16_t(tm.tm_mon + 1));
    store16(f + 4, uint16_t(tm.tm_mday));
    store16(f + 6, uint16_t(tm.tm_hour));
    store16(f + 8, uint16_t(tm.tm_min));
    store16(f + 10, uint16_t(tm.tm_sec));
    store16(f + 12, uint16_t(ms));
    store16(f + 14, uint16_t(tm.tm_wday));
}

// BOOLEAN RtlTimeFieldsToTime(const TIME_FIELDS* Fields, LARGE_INTEGER* Time)
PPC_FUNC(__imp__RtlTimeFieldsToTime)
{
    NFSC_IMPORT_CALL(RtlTimeFieldsToTime);
    guest::setBase(base);
    uint32_t f = ctx.r3.u32;
    std::tm tm{};
    tm.tm_year = int16_t(load16(f + 0)) - 1900;
    tm.tm_mon = int16_t(load16(f + 2)) - 1;
    tm.tm_mday = int16_t(load16(f + 4));
    tm.tm_hour = int16_t(load16(f + 6));
    tm.tm_min = int16_t(load16(f + 8));
    tm.tm_sec = int16_t(load16(f + 10));
    int ms = int16_t(load16(f + 12));
#if defined(_WIN32)
    std::time_t seconds = _mkgmtime(&tm);
#else
    std::time_t seconds = timegm(&tm);
#endif
    constexpr int64_t kEpochDifference = 116444736000000000ll;
    int64_t t = kEpochDifference + int64_t(seconds) * 10000000 + int64_t(ms) * 10000;
    guest::store64(ctx.r4.u32, uint64_t(t));
    ctx.r3.u64 = 1;
}
