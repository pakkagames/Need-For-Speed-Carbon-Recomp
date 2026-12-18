// NFS Carbon recomp runtime: entry point.
//
// Sets up guest memory the way the recompiled code expects, loads default.xex into it, fills the
// indirect-call table, and calls the game's entry point. All 355 system imports are stubs for now
// (see gen_import_stubs.py), so this gets as far as the game's first real dependency on the kernel.
//
// Usage: nfsc <path to default.xex>
#include "memory.h"
#include "log.h"
#include "imports.h"

#include <ppc_config.h>
#include <ppc_context.h>
#include <image.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace
{
    // Guest addresses used for the main thread. The Xbox 360 puts thread stacks high in user
    // space; these are only placeholders until the runtime has a real thread manager.
    constexpr uint32_t kStackBase = 0x70000000;
    constexpr uint32_t kStackSize = 0x00100000;  // 1 MB
    constexpr uint32_t kPcrAddress = 0x7FFF0000;  // processor control region (KPCR), pointed to by r13
    constexpr uint32_t kPcrSize = 0x00010000;
    // Inside that 64 KB block: the main thread's kernel thread object and its TLS area.
    constexpr uint32_t kThreadAddress = kPcrAddress + 0x1000;  // KTHREAD
    constexpr uint32_t kTlsAddress = kPcrAddress + 0x2000;

    void store32(uint8_t* base, uint32_t address, uint32_t value)
    {
        *reinterpret_cast<uint32_t*>(base + address) = __builtin_bswap32(value);
    }
    constexpr uint32_t kKernelDataAddress = 0x7FFC0000;  // storage for imported kernel/XAM variables
    constexpr uint32_t kKernelDataSize = 0x00020000;
}

int main(int argc, char** argv)
{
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

    nfsc::CommitGuestMemory(base, kKernelDataAddress, kKernelDataSize);
    size_t variables = nfsc::ResolveDataImports(xex.data(), base, kKernelDataAddress, kKernelDataSize);
    nfsc::log("data imports: %zu kernel/XAM variables", variables);

    nfsc::CommitGuestMemory(base, kStackBase, kStackSize);
    nfsc::CommitGuestMemory(base, kPcrAddress, kPcrSize);

    // KPCR fields the game's code reads (offsets from the Xbox 360 kernel's layout):
    //   0x000 TLS data pointer, 0x100 current thread (KTHREAD*), 0x10C current processor number.
    // KTHREAD 0x05C/0x060 hold the stack base and limit. Everything else starts at zero.
    store32(base, kPcrAddress + 0x000, kTlsAddress);
    store32(base, kPcrAddress + 0x100, kThreadAddress);
    base[kPcrAddress + 0x10C] = 0;
    store32(base, kThreadAddress + 0x05C, kStackBase + kStackSize);
    store32(base, kThreadAddress + 0x060, kStackBase);

    PPCContext ctx{};
    // csr must start from the host's float mode. With it at zero, the first VMX instruction would
    // unmask every float exception (found by tests/insn_tests).
    ctx.fpscr.csr = ctx.fpscr.getcsr();
    ctx.r1.u64 = kStackBase + kStackSize - 0x100;
    ctx.r13.u64 = kPcrAddress;

    PPCFunc* entry = PPC_LOOKUP_FUNC(base, image.entry_point);
    if (!entry)
    {
        std::fprintf(stderr, "no recompiled function at the entry point 0x%08zX\n", image.entry_point);
        return 1;
    }

    nfsc::log("calling entry point 0x%08zX", image.entry_point);
    entry(ctx, base);
    nfsc::log("entry point returned (r3 = 0x%08X)", ctx.r3.u32);
    return 0;
}
