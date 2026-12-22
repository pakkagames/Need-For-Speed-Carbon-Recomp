// NFS Carbon recomp runtime: entry point.
//
// Sets up guest memory the way the recompiled code expects, loads default.xex into it, fills the
// indirect-call table, resolves the kernel variables the game imports, and calls the game's entry
// point on a main guest thread. System imports are implemented in kernel/ or stubbed by
// gen_import_stubs.py.
//
// Usage: nfsc <path to default.xex>
// The game folder is the one holding default.xex (or NFSC_GAME_DIR); see kernel/file_imports.cpp.
#include "memory.h"
#include "log.h"
#include "imports.h"
#include "crash.h"
#include "kernel/guest.h"
#include "kernel/threads.h"
#include "kernel/files.h"
#include "kernel/gpu.h"
#include "import_stats.h"

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#endif
#include <ppc_config.h>
#include <ppc_context.h>
#include <image.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace
{
    // The XEX asks for a default stack size; 1 MB covers it for this game.
    constexpr uint32_t kMainStackSize = 0x00100000;
    constexpr uint32_t kKernelDataAddress = 0x7F800000;  // storage for imported kernel/XAM variables
    constexpr uint32_t kKernelDataSize = 0x00020000;
    // The console maps the GPU's registers here. Until there's a GPU layer, this is plain memory:
    // register reads return whatever was last written (initially 0).
    constexpr uint32_t kGpuRegistersAddress = 0x7FC80000;
    constexpr uint32_t kGpuRegistersSize = 0x00380000;
}

int main(int argc, char** argv)
{
#ifdef _WIN32
    // The game sleeps for 1 ms at a time in its polling loops; Windows' default 15.6 ms timer makes
    // each of those sleeps 15 times longer.
    timeBeginPeriod(1);
    // Windows 11 ignores that request while the window is minimized or hidden (and may run the process
    // as EcoQoS), which turned every short sleep into 15+ ms: frames of 400 ms and more. Opt out.
    {
        PROCESS_POWER_THROTTLING_STATE throttling{};
        throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
        throttling.StateMask = 0;  // neither throttled nor timer requests ignored
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
    }
#endif
    if (argc != 2)
    {
        std::fprintf(stderr, "usage: %s <path to default.xex>\n", argv[0]);
        return 1;
    }

    std::ifstream file(argv[1], std::ios::binary);
    if (!file)
    {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    std::vector<uint8_t> xex((std::istreambuf_iterator<char>(file)), {});

    Image image = Image::ParseImage(xex.data(), xex.size());
    if (!image.data || image.base != PPC_IMAGE_BASE)
    {
        std::fprintf(stderr, "default.xex didn't load, or isn't the release this build was recompiled from\n");
        return 1;
    }
    nfsc::log("loaded image: base 0x%08zX, size 0x%08X, entry 0x%08zX", image.base, image.size, image.entry_point);

    uint8_t* base = nfsc::ReserveGuestMemory();
    if (!base)
    {
        std::fprintf(stderr, "couldn't reserve guest memory\n");
        return 1;
    }
    nfsc::guest::setBase(base);
    nfsc::InstallCrashHandler(base);
    nfsc::files::Initialise(argv[1]);

    // The image goes at its own address. The indirect-call table sits right after it: one host
    // function pointer for every 4-byte instruction slot in the code range (see PPC_LOOKUP_FUNC).
    nfsc::CommitGuestMemory(base, PPC_IMAGE_BASE, PPC_IMAGE_SIZE + PPC_CODE_SIZE * 2);
    std::memcpy(base + image.base, image.data.get(), image.size);

    size_t mapped = 0;
    for (auto* m = PPCFuncMappings; m->host != nullptr; m++)
    {
        PPC_LOOKUP_FUNC(base, m->guest) = m->host;
        mapped++;
    }
    nfsc::log("indirect-call table: %zu functions", mapped);

    nfsc::CommitGuestMemory(base, kGpuRegistersAddress, kGpuRegistersSize);
    nfsc::CommitGuestMemory(base, kKernelDataAddress, kKernelDataSize);
    size_t variables = nfsc::ResolveDataImports(xex.data(), base, kKernelDataAddress, kKernelDataSize);
    nfsc::log("data imports: %zu kernel/XAM variables", variables);

    // The main thread gets its stack, KPCR and KTHREAD the same way as threads the game creates.
    // (PPCContext is 64-byte aligned and large, so it lives on the heap.)
    auto* ctx = new PPCContext();
    nfsc::kernel::GuestThread mainThread = nfsc::kernel::SetupThread(*ctx, kMainStackSize);
    nfsc::kernel::BindCurrentThread(mainThread, ctx);
    nfsc::log("main thread %u: stack 0x%08X-0x%08X, KPCR 0x%08X", mainThread.id, mainThread.stackBase,
              mainThread.stackBase + mainThread.stackSize, mainThread.pcr);

    PPCFunc* entry = PPC_LOOKUP_FUNC(base, image.entry_point);
    if (!entry)
    {
        std::fprintf(stderr, "no recompiled function at the entry point 0x%08zX\n", image.entry_point);
        return 1;
    }

    nfsc::gpu::StartStatusReports();
    nfsc::kernel::StartChangeWatch();
    nfsc::kernel::StartSampler();
    nfsc::kernel::StartSnapshot();
    nfsc::importstats::Start();
    nfsc::log("calling entry point 0x%08zX", image.entry_point);
    entry(*ctx, base);
    nfsc::log("entry point returned (r3 = 0x%08X)", ctx->r3.u32);
    return 0;
}
