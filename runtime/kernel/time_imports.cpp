// Kernel time imports, plus module lookups.
//
// The recompiled `mftb` (timebase) instruction reads the host's timestamp counter (__rdtsc), which
// ticks at the host CPU's rate, not the console's 50 MHz. KeQueryPerformanceFrequency has to report
// that host rate, or the game's timing would be off by the ratio between the two.
#include "guest.h"
#include "../import_stats.h"
#include "../log.h"

#include <chrono>
#include <thread>

namespace
{
    uint64_t measureCounterFrequency()
    {
        using clock = std::chrono::steady_clock;
        auto t0 = clock::now();
        uint64_t c0 = __rdtsc();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        uint64_t c1 = __rdtsc();
        auto t1 = clock::now();
        double seconds = std::chrono::duration<double>(t1 - t0).count();
        return uint64_t(double(c1 - c0) / seconds);
    }

    uint64_t counterFrequency()
    {
        static uint64_t f = [] {
            uint64_t hz = measureCounterFrequency();
            nfsc::log("timestamp counter: %.1f MHz", double(hz) / 1e6);
            return hz;
        }();
        return f;
    }

    // 100 ns intervals since 1601-01-01, like Windows FILETIME.
    uint64_t systemTime()
    {
        using namespace std::chrono;
        constexpr uint64_t kEpochDifference = 116444736000000000ull;  // 1601 to 1970
        auto since1970 = duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
        return kEpochDifference + uint64_t(since1970 / 100);
    }
}

// ULONGLONG KeQueryPerformanceFrequency()
PPC_FUNC(__imp__KeQueryPerformanceFrequency)
{
    NFSC_IMPORT_CALL(KeQueryPerformanceFrequency);
    ctx.r3.u64 = counterFrequency();
}

// void KeQuerySystemTime(LARGE_INTEGER* CurrentTime)
PPC_FUNC(__imp__KeQuerySystemTime)
{
    NFSC_IMPORT_CALL(KeQuerySystemTime);
    nfsc::guest::setBase(base);
    if (ctx.r3.u32)
        nfsc::guest::store64(ctx.r3.u32, systemTime());
}

// NTSTATUS XexGetModuleHandle(const char* ModuleName, HANDLE* Module)
// No other modules are loaded, so every lookup fails cleanly.
PPC_FUNC(__imp__XexGetModuleHandle)
{
    NFSC_IMPORT_CALL(XexGetModuleHandle);
    nfsc::guest::setBase(base);
    const char* name = ctx.r3.u32 ? reinterpret_cast<const char*>(base + ctx.r3.u32) : "(main module)";
    nfsc::log("XexGetModuleHandle(%s): not found", name);
    if (ctx.r4.u32)
        nfsc::guest::store32(ctx.r4.u32, 0);
    ctx.r3.u64 = 0xC0000135;  // STATUS_DLL_NOT_FOUND
}

// NTSTATUS XexGetProcedureAddress(HANDLE Module, ULONG Ordinal, void** Address)
PPC_FUNC(__imp__XexGetProcedureAddress)
{
    NFSC_IMPORT_CALL(XexGetProcedureAddress);
    nfsc::guest::setBase(base);
    if (ctx.r5.u32)
        nfsc::guest::store32(ctx.r5.u32, 0);
    ctx.r3.u64 = 0xC0000139;  // STATUS_ENTRYPOINT_NOT_FOUND
}
