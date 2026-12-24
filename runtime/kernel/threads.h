#pragma once
#include <string>
#include <vector>
#include <ppc_config.h>
#include <ppc_context.h>
#include <cstdint>

namespace nfsc::kernel
{
    // Per-thread guest state. Each guest thread runs on its own host thread.
    struct GuestThread
    {
        uint32_t pcr = 0;      // KPCR, pointed to by r13
        uint32_t kthread = 0;  // KTHREAD (also the thread's dispatcher object)
        uint32_t stackBase = 0, stackSize = 0;
        uint32_t id = 0;
        uint32_t handle = 0;
    };

    // Sets up stack, KPCR and KTHREAD for a new guest thread and initialises `ctx` for it.
    GuestThread SetupThread(PPCContext& ctx, uint32_t stackSize);

    // Registers the calling host thread as `thread` (TLS, current-thread lookups). `ctx` is the
    // thread's guest register state, reported by the crash handler.
    void BindCurrentThread(const GuestThread& thread, PPCContext* ctx = nullptr);
    PPCContext* CurrentContext();

    // The KTHREAD of the calling thread.
    uint32_t CurrentThreadObject();
    uint32_t CurrentThreadId();

    // Sleep/yield bookkeeping for the status report.
    void CountSleep(bool yield);
    void ReportActivity();
    void ReportPositions();
    void StartChangeWatch();
    void StartSampler();
    // A guest thread's current return address and call chain (for rare diagnostics: takes a lock).
    std::string DescribeGuestThread(uint32_t id);
    std::vector<uint32_t> GuestThreadIds();
    void StartSnapshot();

    // Called by ExTerminateThread: unwinds the guest thread back to its host entry point.
    [[noreturn]] void ExitCurrentThread(uint32_t exitCode);
}
