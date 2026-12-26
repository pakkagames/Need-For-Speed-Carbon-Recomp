// A minimal Xenos GPU: command processor and interrupts, without rendering.
//
// The game's Direct3D writes PM4 command packets into a ring buffer and advances the ring's write
// pointer through a GPU register. A real GPU reads the packets, draws, and reports progress by
// moving the read pointer, writing fences to memory and raising interrupts. The game waits on all
// three. This command processor does that bookkeeping and skips the drawing, so the game's frame
// loop can run. Rendering (shaders, textures, render targets) is the next layer on top.
//
// Packet formats follow the Xenos PM4 layout as documented by Xenia and the AMD R500/R600 docs.
#include "gpu.h"
#include "xenia/nfsc_stats.h"
#include "guest.h"
#include "threads.h"
#include "thread_cpu.h"
#include "objects.h"
#include "../render/render.h"
#include "files.h"
#include "../log.h"

#include <atomic>
#include <unordered_set>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <string>
#include <map>
#include <cstdio>

extern "C" volatile uint32_t nfsc_cp_last_opcode = 0, nfsc_cp_wait_addr = 0, nfsc_cp_wait_ref = 0, nfsc_cp_wait_mask = 0,
    nfsc_cp_wait_info = 0, nfsc_cp_wait_value = 0;
extern "C" volatile int64_t nfsc_cp_wait_since_ms = 0;

using namespace nfsc;

namespace nfsc::probes { void Report(); }
namespace nfsc::textscan { void Tick(); }

namespace nfsc::gpu
{
    namespace
    {
        // Registers with side effects (indices into the register file).
        constexpr uint32_t CP_RB_WPTR = 0x01C5;
        constexpr uint32_t SCRATCH_UMSK = 0x01DC;
        constexpr uint32_t SCRATCH_ADDR = 0x01DD;
        constexpr uint32_t SCRATCH_REG0 = 0x0578;

        // PM4 type-3 opcodes the processor acts on. Everything else is skipped over.
        enum Opcode : uint32_t
        {
            PM4_NOP = 0x10,
            PM4_REG_RMW = 0x21,
            PM4_WAIT_REG_MEM = 0x3C,
            PM4_MEM_WRITE = 0x3D,
            PM4_INDIRECT_BUFFER_PFD = 0x37,
            PM4_IM_LOAD = 0x27,              // shader microcode by address
            PM4_IM_LOAD_IMMEDIATE = 0x2B,    // shader microcode inline
            PM4_DRAW_INDX = 0x22,
            PM4_DRAW_INDX_2 = 0x36,
            PM4_SET_CONSTANT = 0x2D,
            PM4_SET_CONSTANT2 = 0x55,
            PM4_LOAD_ALU_CONSTANT = 0x2F,
            PM4_SET_SHADER_CONSTANTS = 0x56,
            PM4_INDIRECT_BUFFER = 0x3F,
            PM4_COND_WRITE = 0x45,
            PM4_EVENT_WRITE = 0x46,
            PM4_ME_INIT = 0x48,
            PM4_INTERRUPT = 0x54,
            PM4_SET_BIN_MASK = 0x50,       // hi, lo
            PM4_SET_BIN_SELECT = 0x51,     // hi, lo
            PM4_SET_BIN_MASK_LO = 0x60,
            PM4_SET_BIN_MASK_HI = 0x61,
            PM4_SET_BIN_SELECT_LO = 0x62,
            PM4_SET_BIN_SELECT_HI = 0x63,
            PM4_EVENT_WRITE_SHD = 0x58,
            PM4_EVENT_WRITE_EXT = 0x5A,  // (0x59 is EVENT_WRITE_CFL)
            PM4_EVENT_WRITE_ZPD = 0x5B,
        };

        std::atomic<uint32_t> gCallback{0}, gCallbackData{0};
        uint64_t gBinMask = ~0ull, gBinSelect = ~0ull;  // predicated tiling (CP thread only)
        std::atomic<uint64_t> gPredicatedSkips{0};
        std::atomic<uint32_t> gRingBase{0}, gRingDwords{0};
        std::atomic<uint32_t> gRingGeneration{0};  // bumped when the game sets up a new ring buffer
        std::atomic<uint32_t> gReadPointerWriteBack{0};
        std::atomic<bool> gRunning{false};
        std::atomic<uint64_t> gFrames{0};
        // Counters for the status report.
        std::atomic<uint64_t> gPackets{0}, gVblanks{0}, gInterruptsQueued{0}, gInterruptsStarted{0}, gInterruptsDone{0};
        std::atomic<uint64_t> gWaitTimeouts{0};
        std::atomic<uint32_t> gReadPointerNow{0};
        std::atomic<uint64_t> gOpcodeCounts[128];
        uint32_t gRegisters[kRegisterCount];

        // Interrupts are delivered on one guest thread, in order, like on the console.
        std::mutex gInterruptLock;
        std::condition_variable gInterruptReady;
        // Pending interrupts: source (0 = vblank, 1 = command processor) and the CPU it's for.
        struct Interrupt { uint32_t source; uint32_t cpu; };
        std::deque<Interrupt> gInterrupts;

        uint32_t loadBE(uint32_t a) { return guest::load32(a); }

        uint8_t* registerMemory(uint32_t index) { return guest::base() + kRegisterBase + index * 4; }

        // The CPU sees registers through memory. This game's Direct3D writes them with plain
        // big-endian stores (found with NFSC_GPU_DEBUG: CP_RB_WPTR read 0x1F000000 for 31).
        uint32_t readRegister(uint32_t index)
        {
            if (index >= kRegisterCount) return 0;
            uint32_t v;
            std::memcpy(&v, registerMemory(index), 4);
            return __builtin_bswap32(v);
        }

        // GPU addresses carry an endian-swap mode in their low two bits.
        uint32_t swapForMode(uint32_t value, uint32_t mode)
        {
            switch (mode)
            {
            case 1: return ((value & 0x00FF00FF) << 8) | ((value >> 8) & 0x00FF00FF);  // 8-in-16
            case 2: return __builtin_bswap32(value);                                     // 8-in-32
            case 3: return (value << 16) | (value >> 16);                                // 16-in-32
            default: return value;
            }
        }

        void writeMemory(uint32_t gpuAddress, uint32_t value)
        {
            static std::atomic<int> logged{0};
            if (std::getenv("NFSC_GPU_DEBUG") && logged++ < 20)
                log("gpu debug: memory write 0x%08X <- 0x%08X", gpuAddress, value);
            uint32_t address = TranslatePhysical(gpuAddress & ~3u);
            uint32_t v = swapForMode(value, gpuAddress & 3);
            std::memcpy(guest::base() + address, &v, 4);
        }

        uint32_t readMemory(uint32_t gpuAddress)
        {
            uint32_t address = TranslatePhysical(gpuAddress & ~3u);
            uint32_t v;
            std::memcpy(&v, guest::base() + address, 4);
            return swapForMode(v, gpuAddress & 3);
        }

        void writeRegister(uint32_t index, uint32_t value)
        {
            if (index >= kRegisterCount) return;
            gRegisters[index] = value;
            uint32_t be = __builtin_bswap32(value);
            std::memcpy(registerMemory(index), &be, 4);
            // Scratch registers can mirror themselves to memory; Direct3D uses this for fences.
            if (index >= SCRATCH_REG0 && index < SCRATCH_REG0 + 8)
            {
                uint32_t slot = index - SCRATCH_REG0;
                bool mirrored = gRegisters[SCRATCH_UMSK] & (1u << slot);
                if (mirrored)
                    guest::store32(TranslatePhysical(gRegisters[SCRATCH_ADDR] + slot * 4), value);
                static std::atomic<int> logged{0};
                if (logged++ < 60)
                    log("gpu: scratch %u = 0x%08X (%s 0x%08X)", slot, value, mirrored ? "mirrored to" : "not mirrored, mask",
                        mirrored ? TranslatePhysical(gRegisters[SCRATCH_ADDR] + slot * 4) : gRegisters[SCRATCH_UMSK]);
            }
        }

        // The game's handler acknowledges an interrupt by clearing the bit for the CPU it runs on
        // (it reads the processor number from its KPCR), so each interrupt has to arrive "on" the
        // CPU it was sent to. Vblank goes to CPU 2, as in Xenia.
        // Queues an interrupt; returns its ticket (interrupts are delivered in order, so it has been
        // handled once gInterruptsDone reaches the ticket).
        uint64_t raiseInterrupt(uint32_t source, uint32_t cpu)
        {
            if (!gCallback) return 0;
            uint64_t ticket;
            {
                std::lock_guard lock(gInterruptLock);
                ticket = ++gInterruptsQueued;
                gInterrupts.push_back({ source, cpu });
            }
            gInterruptReady.notify_one();
            return ticket;
        }

        bool compare(uint32_t function, uint32_t value, uint32_t reference)
        {
            switch (function & 7)
            {
            case 0: return false;
            case 1: return value < reference;
            case 2: return value <= reference;
            case 3: return value == reference;
            case 4: return value != reference;
            case 5: return value >= reference;
            case 6: return value > reference;
            default: return true;
            }
        }

        // Polls a register or memory location until the condition holds. Waits that a real GPU
        // would satisfy by itself (e.g. on display registers) give up after a while, so the game
        // doesn't hang on hardware this runtime doesn't model.
        bool waitFor(uint32_t info, uint32_t address, uint32_t reference, uint32_t mask)
        {
            bool memory = info & 0x10;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
            for (;;)
            {
                uint32_t value = (memory ? readMemory(address) : readRegister(address)) & mask;
                if (compare(info, value, reference)) return true;
                if (std::chrono::steady_clock::now() > deadline)
                {
                    gWaitTimeouts++;
                    static std::atomic<int> warned{0};
                    if (warned++ < 10)
                        log("gpu: gave up waiting on %s 0x%08X (function %u, want 0x%X under mask 0x%X, have 0x%X; "
                            "CPU address 0x%08X, read pointer %u)", memory ? "memory" : "register", address, info & 7,
                            reference, mask, value, memory ? TranslatePhysical(address & ~3u) : kRegisterBase + address * 4,
                            gReadPointerNow.load());
                    return false;
                }
                std::this_thread::yield();
            }
        }

        void executeBuffer(uint32_t address, uint32_t dwords, int depth);

        // ---- Shader capture: every distinct microcode program the game uploads is written once to
        // nfsc-data/shaders/<vs|ps>_<hash>.bin (big-endian dwords, as the GPU reads them), for the
        // shader translator to work from.
        std::atomic<uint64_t> gDraws{0}, gShaderLoads{0};
        std::mutex gShaderLock;
        std::unordered_set<uint64_t> gShadersSeen;

        void captureShader(uint32_t type, uint32_t address, uint32_t dwords)
        {
            gShaderLoads++;
            if (!dwords || dwords > 0x10000) return;
            const uint8_t* code = guest::base() + address;
            uint64_t hash = 0xCBF29CE484222325ull;  // FNV-1a
            for (uint32_t i = 0; i < dwords * 4; i++) hash = (hash ^ code[i]) * 0x100000001B3ull;
            hash ^= type;
            {
                std::lock_guard lock(gShaderLock);
                if (!gShadersSeen.insert(hash).second) return;
            }
            std::filesystem::path dir = files::DataDir() / "shaders";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            char name[64];
            std::snprintf(name, sizeof name, "%s_%016llX.bin", type == 1 ? "ps" : "vs", (unsigned long long)hash);
            std::ofstream out(dir / name, std::ios::binary);
            out.write(reinterpret_cast<const char*>(code), dwords * 4);
            if (gShadersSeen.size() <= 5 || gShadersSeen.size() % 50 == 0)
                log("gpu: captured %zu shaders so far (latest %s, %u dwords)", gShadersSeen.size(), name, dwords);
        }

        // A packet's size in dwords, from its header alone.
        uint32_t packetSize(uint32_t header)
        {
            switch (header >> 30)
            {
            case 0: return 1 + ((header >> 16) & 0x3FFF) + 1;
            case 1: return 3;
            case 2: return 1;
            default: return 1 + ((header >> 16) & 0x3FFF) + 1;
            }
        }

        // Executes one packet at `p` (a guest address) and returns its size in dwords.
        uint32_t executePacket(uint32_t p, int depth)
        {
            uint32_t header = loadBE(p);
            switch (header >> 30)
            {
            case 0:  // Type 0: write `count` registers starting at `index` (or one register, repeatedly)
            {
                uint32_t count = ((header >> 16) & 0x3FFF) + 1;
                uint32_t index = header & 0x7FFF;
                bool one = header & 0x8000;
                for (uint32_t i = 0; i < count; i++)
                    writeRegister(one ? index : index + i, loadBE(p + 4 + i * 4));
                return 1 + count;
            }
            case 1:  // Type 1: two registers
                writeRegister(header & 0x7FF, loadBE(p + 4));
                writeRegister((header >> 11) & 0x7FF, loadBE(p + 8));
                return 3;
            case 2:  // Type 2: no-op
                return 1;
            default:  // Type 3: an opcode with `count` dwords of data
            {
                uint32_t opcode = (header >> 8) & 0x7F;
                uint32_t count = ((header >> 16) & 0x3FFF) + 1;
                gOpcodeCounts[opcode]++;
                auto arg = [&](uint32_t i) { return loadBE(p + 4 + i * 4); };
                // Predicated packets (bit 0) run only for the selected tiles ("bins"): Direct3D's
                // predicated tiling sends each tile's commands once and lets the GPU skip the rest.
                if (render::Capturing())
                {
                    // While a frame is captured: summarise predication per bin selection.
                    static uint64_t lastSelect = ~0ull; static uint32_t ran = 0, skipped = 0, draws = 0; static std::map<uint64_t, uint32_t> masks;
                    bool isDraw = opcode == PM4_DRAW_INDX || opcode == PM4_DRAW_INDX_2;
                    if (gBinSelect != lastSelect || opcode == PM4_SET_BIN_SELECT_HI)
                    {
                        if (lastSelect != ~0ull || ran || skipped)
                        {
                            std::string m;
                            int shown = 0;
                            for (auto& [k, v] : masks) { if (shown++ < 8) { char b[48]; std::snprintf(b, sizeof b, " %llX:%u", (unsigned long long)k, v); m += b; } }
                            log("capture: bin select %llX: %u predicated packets ran, %u skipped, %u draws; masks%s", (unsigned long long)lastSelect, ran, skipped, draws, m.c_str());
                        }
                        lastSelect = gBinSelect; ran = skipped = draws = 0; masks.clear();
                    }
                    if (header & 1) { ((gBinSelect & gBinMask) ? ran : skipped)++; if (isDraw) masks[gBinMask]++; }
                    if (isDraw && (!(header & 1) || (gBinSelect & gBinMask))) draws++;
                }
                if ((header & 1) && (gBinSelect & gBinMask) == 0)
                {
                    gPredicatedSkips++;
                    return 1 + count;
                }
                switch (opcode)
                {
                case PM4_SET_BIN_MASK_LO: gBinMask = (gBinMask & 0xFFFFFFFF00000000ull) | arg(0); break;
                case PM4_SET_BIN_MASK_HI: gBinMask = (gBinMask & 0xFFFFFFFFull) | (uint64_t(arg(0)) << 32); break;
                case PM4_SET_BIN_SELECT_LO: gBinSelect = (gBinSelect & 0xFFFFFFFF00000000ull) | arg(0); break;
                case PM4_SET_BIN_SELECT_HI: gBinSelect = (gBinSelect & 0xFFFFFFFFull) | (uint64_t(arg(0)) << 32); break;
                case PM4_SET_BIN_MASK: gBinMask = (uint64_t(arg(0)) << 32) | arg(1); break;
                case PM4_SET_BIN_SELECT: gBinSelect = (uint64_t(arg(0)) << 32) | arg(1); break;
                case PM4_INDIRECT_BUFFER:
                case PM4_INDIRECT_BUFFER_PFD:
                    if (depth < 4)
                        executeBuffer(TranslatePhysical(arg(0) & ~3u), arg(1) & 0xFFFFF, depth + 1);
                    break;
                case PM4_IM_LOAD:  // address | type, (start << 16) | size in dwords
                    captureShader(arg(0) & 3, TranslatePhysical(arg(0) & ~3u), arg(1) & 0xFFFF);
                    render::LoadShader(arg(0) & 3, TranslatePhysical(arg(0) & ~3u), arg(1) & 0xFFFF);
                    break;
                case PM4_IM_LOAD_IMMEDIATE:  // type, (start << 16) | size, then the microcode
                    captureShader(arg(0) & 3, p + 12, arg(1) & 0xFFFF);
                    render::LoadShader(arg(0) & 3, p + 12, arg(1) & 0xFFFF);
                    break;
                case PM4_DRAW_INDX:  // viz query, VGT_DRAW_INITIATOR, [index base, index size]
                {
                    gDraws++;
                    uint32_t initiator = arg(1);
                    writeRegister(0x21FC, initiator);
                    bool dma = ((initiator >> 6) & 3) == 0;
                    render::Draw(initiator, dma ? TranslatePhysical(arg(2)) : 0, dma ? arg(3) : 0, false);
                    break;
                }
                case PM4_DRAW_INDX_2:  // VGT_DRAW_INITIATOR, then immediate indices
                {
                    gDraws++;
                    uint32_t initiator = arg(0);
                    writeRegister(0x21FC, initiator);
                    render::Draw(initiator, p + 8, 0, true);
                    break;
                }
                case PM4_SET_CONSTANT:  // (type << 16) | index, then values
                case PM4_SET_CONSTANT2:
                {
                    uint32_t offsetType = arg(0), index = offsetType & 0x7FF;
                    switch ((offsetType >> 16) & 0xFF)
                    {
                    case 0: index += 0x4000; break;  // ALU (float) constants
                    case 1: index += 0x4800; break;  // fetch constants
                    case 2: index += 0x4900; break;  // bool constants
                    case 3: index += 0x4908; break;  // loop constants
                    case 4: index += 0x2000; break;  // registers
                    default: index = 0xFFFFFFFF; break;
                    }
                    if (index != 0xFFFFFFFF)
                        for (uint32_t i = 1; i < count; i++) writeRegister(index + i - 1, arg(i));
                    break;
                }
                case PM4_LOAD_ALU_CONSTANT:  // address, (type << 16) | index, size in dwords: constants from memory
                {
                    uint32_t address = TranslatePhysical(arg(0) & 0x3FFFFFFF), offsetType = arg(1), index = offsetType & 0x7FF;
                    uint32_t size = arg(2) & 0xFFF;
                    switch ((offsetType >> 16) & 0xFF)
                    {
                    case 0: index += 0x4000; break;
                    case 1: index += 0x4800; break;
                    case 2: index += 0x4900; break;
                    case 3: index += 0x4908; break;
                    case 4: index += 0x2000; break;
                    default: size = 0; break;
                    }
                    for (uint32_t i = 0; i < size; i++) writeRegister(index + i, loadBE(address + i * 4));
                    break;
                }
                case PM4_SET_SHADER_CONSTANTS:  // (index << 16?) ... : float constants by register index
                {
                    uint32_t index = arg(0) & 0xFFFF;
                    for (uint32_t i = 1; i < count; i++) writeRegister(index + i - 1, arg(i));
                    break;
                }
                case kSwapOpcode:  // VdSwap's marker
                    if (arg(0) == 0x53574150) render::Present(arg(1), arg(2), arg(3));
                    break;
                case PM4_MEM_WRITE:
                    for (uint32_t i = 1; i < count; i++)
                        writeMemory(arg(0) + (i - 1) * 4, arg(i));
                    break;
                case PM4_EVENT_WRITE_EXT:  // initiator, address: write the screen extents of the last draws
                {
                    // Direct3D's predicated tiling reads these back to decide which tiles each draw
                    // touches; without them every draw is treated as unknown and only drawn in the
                    // first tile. Report the whole screen (as Xenia does): min x, max x, min y, max y
                    // in units of 8 pixels, then min z, max z; 16-bit big-endian values.
                    uint32_t address = arg(1) & ~3u;
                    if (!address) break;
                    uint8_t* d = guest::base() + TranslatePhysical(address);
                    const uint16_t extents[6] = { 0, 8192 >> 3, 0, 8192 >> 3, 0, 1 };
                    for (int i = 0; i < 6; i++) { d[i * 2] = uint8_t(extents[i] >> 8); d[i * 2 + 1] = uint8_t(extents[i]); }
                    break;
                }
                case PM4_EVENT_WRITE_SHD:  // initiator, address, value: a fence
                    writeMemory(arg(1), arg(2));
                    break;
                case PM4_EVENT_WRITE_ZPD:
                {
                    // End of an occlusion query: D3D marks the sample-count record with 0xFFFFFEED and
                    // polls until the GPU fills it in. Report the query as finished with some visible
                    // samples (as Xenia does), so nothing waits for it or treats objects as hidden.
                    uint32_t address = readRegister(0x2325);  // RB_SAMPLE_COUNT_ADDR
                    if (!address) break;
                    uint8_t* p = guest::base() + TranslatePhysical(address);
                    auto word = [&](int i) { uint32_t v; std::memcpy(&v, p + i * 4, 4); return v; };
                    auto finished = [](uint32_t v) { return v == 0xFFFFFEEDu || v == 0xEDFEFFFFu; };
                    bool ended = (finished(word(4)) && finished(word(5))) || (finished(word(2)) && finished(word(3)));
                    std::memset(p, 0, 32);
                    if (ended)
                    {
                        // The GPU writes these little-endian.
                        uint32_t count = 1000;
                        std::memcpy(p + 0, &count, 4);   // Total_A
                        std::memcpy(p + 16, &count, 4);  // ZPass_A
                    }
                    static std::atomic<int> logged{0};
                    if (logged++ < 5) log("gpu: occlusion query at 0x%08X %s", address, ended ? "ended" : "updated");
                    break;
                }
                case PM4_REG_RMW:
                {
                    uint32_t index = arg(0) & 0x1FFF;
                    writeRegister(index, (readRegister(index) & arg(1)) | arg(2));
                    break;
                }
                case PM4_WAIT_REG_MEM:
                {
                    auto start = std::chrono::steady_clock::now();
                    bool ok = waitFor(arg(0), arg(1), arg(2), arg(3));
                    static std::atomic<int> logged{0};
                    if (arg(1) != 0xA31 && logged++ < 40)
                        log("gpu: WAIT_REG_MEM info 0x%X addr 0x%08X ref 0x%X mask 0x%X wait %u: %s after %lld us", arg(0),
                            arg(1), arg(2), arg(3), arg(4), ok ? "met" : "gave up",
                            (long long)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
                    break;
                }
                case PM4_COND_WRITE:  // checks once (no waiting), writes if the condition holds
                {
                    uint32_t info = arg(0);
                    uint32_t value = ((info & 0x10) ? readMemory(arg(1)) : readRegister(arg(1))) & arg(3);
                    if (compare(info, value, arg(2)))
                    {
                        if (info & 0x100) writeMemory(arg(4), arg(5));
                        else writeRegister(arg(4), arg(5));
                    }
                    break;
                }
                case PM4_INTERRUPT:  // data: a mask of the CPUs to interrupt
                {
                    uint32_t mask = count >= 1 ? arg(0) : 1;
                    {
                        uint32_t record = TranslatePhysical(gRegisters[SCRATCH_ADDR]);
                        static std::atomic<int> warned{0};
                        if (record && guest::load32(record + 16) == 0x0BADF00D && warned++ < 6)
                        {
                            char prev[200]; int n = 0;
                            for (int i = 12; i >= 1; i--)
                                n += snprintf(prev + n, sizeof prev - n, " %08X", loadBE(p - 4 * i));
                            log("gpu: PM4_INTERRUPT (header 0x%08X at 0x%08X, depth %d) with no callback set; bin select %016llX mask %016llX; before:%s",
                                header, p, depth, (unsigned long long)gBinSelect, (unsigned long long)gBinMask, prev);
                        }
                    }
                    static std::atomic<int> logged{0};
                    if (logged++ < 20) log("gpu: PM4_INTERRUPT mask 0x%X", mask);
                    uint64_t last = 0;
                    for (uint32_t cpu = 0; cpu < 6; cpu++)
                        if (mask & (1u << cpu))
                            last = raiseInterrupt(1, cpu);
                    // The command processor runs the CPU's callback before it goes on (as Xenia does): the
                    // callback reads a record that the very next packets reset.
                    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    while (last && gInterruptsDone.load() < last && std::chrono::steady_clock::now() < deadline)
                        std::this_thread::yield();
                    break;
                }
                default:
                {
                    static std::mutex seenLock;
                    static bool seen[128] = {};
                    std::lock_guard g(seenLock);
                    if (!seen[opcode & 0x7F]) { seen[opcode & 0x7F] = true; log("gpu: first packet with unhandled opcode 0x%02X (%u dwords)", opcode, count); }
                    break;
                }
                }
                return 1 + count;
            }
            }
        }

        void executeBuffer(uint32_t address, uint32_t dwords, int depth)
        {
            static bool debug = nfsc::EnvFlag("NFSC_GPU_DEBUG");
            static std::atomic<int> logged{0};
            if (debug && logged < 400)
                log("gpu debug: indirect buffer 0x%08X, %u dwords (depth %d)", address, dwords, depth);
            uint32_t i = 0;
            while (i < dwords)
            {
                uint32_t header = loadBE(address + i * 4);
                if (debug && logged++ < 400)
                    log("gpu debug:   ib+%u: header 0x%08X (type %u, opcode 0x%02X)", i, header, header >> 30, (header >> 8) & 0x7F);
                i += executePacket(address + i * 4, depth);
            }
        }

        // With NFSC_GPU_DEBUG set, every 5 seconds: which GPU registers the CPU has written, and how
        // much of the ring buffer has data in it. Useful when the game isn't submitting anything.
        void debugReport()
        {
            static auto last = std::chrono::steady_clock::now();
            static bool enabled = nfsc::EnvFlag("NFSC_GPU_DEBUG");
            if (!enabled || std::chrono::steady_clock::now() - last < std::chrono::seconds(5)) return;
            last = std::chrono::steady_clock::now();
            int shown = 0;
            for (uint32_t i = 0; i < kRegisterCount && shown < 24; i++)
                if (uint32_t v = readRegister(i); v != gRegisters[i] && v != 0)
                {
                    log("gpu debug: register 0x%04X = 0x%08X (written by the CPU)", i, v);
                    shown++;
                }
            uint32_t used = 0, first = 0xFFFFFFFF;
            for (uint32_t i = 0; i < gRingDwords; i++)
                if (loadBE(gRingBase + i * 4)) { used++; if (first == 0xFFFFFFFF) first = i; }
            log("gpu debug: ring buffer has %u non-zero dwords (first at %d), write pointer %u", used, int(first),
                readRegister(CP_RB_WPTR));
        }

        void commandProcessorThread()
        {
            nfsc::kernel::NameHostThread(L"gpu-cp");
            uint32_t readPointer = 0, generation = gRingGeneration;
            uint64_t packets = 0;
            static bool debug = nfsc::EnvFlag("NFSC_GPU_DEBUG");
            int dumped = 0;
            while (gRunning)
            {
                debugReport();
                if (generation != gRingGeneration)
                {
                    // A new ring buffer: start reading it from the beginning.
                    generation = gRingGeneration;
                    readPointer = 0;
                    dumped = 0;
                }
                uint32_t ringDwords = gRingDwords, ringBase = gRingBase;
                uint32_t writePointer = readRegister(CP_RB_WPTR) % ringDwords;
                static uint32_t lastWritePointer = 0xFFFFFFFF;
                static int writeLogs = 0;
                if (debug && writePointer != lastWritePointer && writeLogs < 60)
                {
                    writeLogs++;
                    log("gpu debug: ring %u write pointer %u (read pointer %u)", generation, writePointer, readPointer);
                }
                lastWritePointer = writePointer;
                if (writePointer == readPointer)
                {
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                    continue;
                }
                while (readPointer != writePointer && generation == gRingGeneration)
                {
                    uint32_t available = (writePointer + ringDwords - readPointer) % ringDwords;
                    uint32_t header = loadBE(ringBase + readPointer * 4);
                    if (debug && dumped < 80)
                    {
                        dumped++;
                        log("gpu debug: ring %u @%u: header 0x%08X (type %u, opcode 0x%02X, %u dwords)", generation, readPointer, header,
                            header >> 30, (header >> 8) & 0x7F, (header >> 30) == 3 ? ((header >> 16) & 0x3FFF) + 2 : 0);
                    }
                    // A packet can run past the end of the ring and continue at its start. Such a packet is
                    // copied to a linear staging buffer and executed from there.
                    uint32_t packetAddress = ringBase + readPointer * 4;
                    uint32_t length = packetSize(header);
                    if (readPointer + length > ringDwords && length <= available)
                    {
                        static uint32_t staging = kernel::AllocateObject(0x4002 * 4);
                        for (uint32_t i = 0; i < length; i++)
                            std::memcpy(guest::base() + staging + i * 4,
                                        guest::base() + ringBase + ((readPointer + i) % ringDwords) * 4, 4);
                        packetAddress = staging;
                        static std::atomic<int> logged{0};
                        if (logged++ < 3)
                            log("gpu: packet at %u (header 0x%08X, %u dwords) wraps around the ring", readPointer, header, length);
                    }
                    uint32_t size = executePacket(packetAddress, 0);
                    if (size > available)
                    {
                        // The packet claims to run past what the CPU has written: we're out of step with the
                        // command stream. Resynchronise at the write pointer instead of running round the ring.
                        static std::atomic<int> warned{0};
                        if (warned++ < 10)
                            log("gpu: packet at %u (header 0x%08X) is %u dwords but only %u are written; skipping to %u",
                                readPointer, header, size, available, writePointer);
                        readPointer = writePointer;
                    }
                    else
                        readPointer = (readPointer + size) % ringDwords;
                    gReadPointerNow = readPointer;
                    packets++;
                    gPackets++;
                    // Report progress as it happens: the game waits on this for ring space, and a long
                    // batch would otherwise hold it back until the whole batch is done.
                    if (uint32_t wb = gReadPointerWriteBack)
                        guest::store32(TranslatePhysical(wb), readPointer);
                }
                if (uint32_t wb = gReadPointerWriteBack)
                    guest::store32(TranslatePhysical(wb), readPointer);
                writeRegister(0x01C4, readPointer);  // CP_RB_RPTR
            }
        }

        void interruptThread()
        {
            nfsc::kernel::NameHostThread(L"gpu-interrupt");
            // Interrupt callbacks are guest code, so they need a guest thread of their own.
            static PPCContext ctx;
            kernel::GuestThread thread = kernel::SetupThread(ctx, 0x10000);
            kernel::BindCurrentThread(thread, &ctx);
            uint8_t* base = guest::base();
            for (;;)
            {
                Interrupt interrupt;
                {
                    std::unique_lock lock(gInterruptLock);
                    gInterruptReady.wait(lock, [] { return !gInterrupts.empty(); });
                    interrupt = gInterrupts.front();
                    gInterrupts.pop_front();
                }
                uint32_t source = interrupt.source;
                base[thread.pcr + 0x10C] = uint8_t(interrupt.cpu);  // KPCR processor number
                PPCFunc* callback = PPC_LOOKUP_FUNC(base, gCallback.load());
                if (!callback) continue;
                ctx.r3.u64 = source;
                ctx.r4.u64 = gCallbackData;
                gInterruptsStarted++;
                // Debug: the fields of the game's Direct3D device that its vblank handler (sub_826E3278)
                // uses: vblank callback, vblank count, flips done, and the flip queue's head and tail.
                static bool debug = nfsc::EnvFlag("NFSC_GPU_DEBUG");
                if (debug && source == 0 && (gInterruptsStarted % 600) == 1)
                {
                    uint32_t d = gCallbackData;
                    log("gpu debug: D3D device 0x%08X: vblank callback 0x%08X, vblanks %u, flips done %u, flip queue %u..%u",
                        d, guest::load32(d + 16168), guest::load32(d + 16172), guest::load32(d + 16192),
                        guest::load32(d + 16324), guest::load32(d + 16328));
                }
                callback(ctx, base);
                gInterruptsDone++;
            }
        }

        // Display and memory-controller registers the game reads directly. Real hardware updates these
        // itself; the values match what Xenia reports for a 1280x720 display.
        constexpr uint32_t RB_EDRAM_TIMING = 0x0F00;
        constexpr uint32_t RB_BC_CONTROL = 0x0F01;
        constexpr uint32_t D1MODE_V_COUNTER = 0x194C;
        constexpr uint32_t D1MODE_VBLANK_STATUS = 0x1951;  // bit 0: a vblank has happened
        constexpr uint32_t D1MODE_VIEWPORT_SIZE = 0x1961;

        void initialiseDisplayRegisters()
        {
            writeRegister(RB_EDRAM_TIMING, 0x08100748);
            writeRegister(RB_BC_CONTROL, 0x0000200E);
            writeRegister(D1MODE_V_COUNTER, 0x000002D0);
            writeRegister(D1MODE_VIEWPORT_SIZE, 0x050002D0);  // 1280 x 720
            writeRegister(D1MODE_VBLANK_STATUS, 1);
        }

        void vblankThread()
        {
            nfsc::kernel::NameHostThread(L"gpu-vblank");
            using clock = std::chrono::steady_clock;
            auto next = clock::now();
            for (;;)
            {
                next += std::chrono::microseconds(16667);  // 60 Hz
                std::this_thread::sleep_until(next);
                gVblanks++;
                // The game's interrupt handler only does its vblank work when this bit is set
                // (it reads the register at 0x7FC86544 on every source-0 interrupt).
                writeRegister(D1MODE_VBLANK_STATUS, readRegister(D1MODE_VBLANK_STATUS) | 1);
                if (!d3d12::Active()) raiseInterrupt(0, 2);  // Xenia raises its own vblank interrupts
            }
        }
    }

    namespace
    {
        // Every 10 seconds: what the GPU has done, and which guest threads are stuck waiting.
        void statusThread()
        {
            nfsc::kernel::NameHostThread(L"gpu-status");
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(10));
                std::string ops;
                for (uint32_t i = 0; i < 128; i++)
                    if (uint64_t n = gOpcodeCounts[i]) { char b[32]; std::snprintf(b, sizeof b, " %02X:%llu", i, (unsigned long long)n); ops += b; }
                log("status: gpu %llu packets, read %u / write %u, %llu frames, %llu vblanks, interrupts %llu queued / %llu started / %llu done, %llu GPU waits timed out, %llu predicated packets skipped, %llu draws, %llu shader loads, %zu distinct shaders",
                    (unsigned long long)gPackets.load(), gReadPointerNow.load(), gRingDwords ? readRegister(CP_RB_WPTR) % gRingDwords : 0,
                    (unsigned long long)gFrames.load(), (unsigned long long)gVblanks.load(),
                    (unsigned long long)gInterruptsQueued.load(), (unsigned long long)gInterruptsStarted.load(),
                    (unsigned long long)gInterruptsDone.load(), (unsigned long long)gWaitTimeouts.load(),
                    (unsigned long long)gPredicatedSkips.load(), (unsigned long long)gDraws.load(),
                    (unsigned long long)gShaderLoads.load(), gShadersSeen.size());
                log("status: type-3 opcodes seen:%s", ops.c_str());
                d3d12::Report();
                kernel::DumpWaits(2.0);
                kernel::ReportActivity();
                kernel::ReportPositions();
                probes::Report();
                // The game's D3D device (the interrupt callback's argument): pending-work counter
                // (+10872, the main thread spins until it is 0), the CP callback record (+10772) and its
                // function/argument, and the submitted vs GPU-retired fence (+10780 vs [+10768]).
                if (uint32_t d = gCallbackData)
                {
                    uint32_t record = guest::load32(d + 10772), fence = guest::load32(d + 10768);
                    log("d3d: device 0x%08X pending %d, cp record 0x%08X (fn 0x%08X arg 0x%08X mask 0x%X), fence submitted %u / retired %u at 0x%08X",
                        d, int32_t(guest::load32(d + 10872)), record, record ? guest::load32(record + 16) : 0,
                        record ? guest::load32(record + 20) : 0, record ? guest::load32(record) : 0,
                        guest::load32(d + 10780), fence ? guest::load32(fence) : 0, fence);
                }
                // NFSC_WATCH=addr,addr,...: guest words (hex addresses) to log with each report.
                if (const char* watch = getenv("NFSC_WATCH"))
                {
                    char line[512]; int n = 0;
                    for (const char* p = watch; *p && n < 440;)
                    {
                        char* end;
                        unsigned long a = strtoul(p, &end, 16);
                        if (end == p) break;
                        n += snprintf(line + n, sizeof(line) - n, " [%08lX]=%08X", a, guest::load32(uint32_t(a)));
                        p = *end ? end + 1 : end;
                    }
                    log("watch:%s", line);
                }
                // NFSC_DUMP=addr:words,addr:words: guest memory to dump with each report.
                if (const char* dump = getenv("NFSC_DUMP"))
                {
                    for (const char* p = dump; *p;)
                    {
                        char* end;
                        uint32_t a = uint32_t(strtoul(p, &end, 16));
                        if (end == p) break;
                        uint32_t words = 16;
                        if (*end == ':') words = uint32_t(strtoul(end + 1, &end, 10));
                        for (uint32_t i = 0; i < words; i += 8)
                        {
                            char line[160]; int n = snprintf(line, sizeof line, "dump %08X:", a + i * 4);
                            for (uint32_t j = i; j < words && j < i + 8; j++)
                                n += snprintf(line + n, sizeof line - n, " %08X", guest::load32(a + j * 4));
                            log("%s", line);
                        }
                        p = *end ? end + 1 : end;
                    }
                }
            }
        }
    }

    void StartStatusReports()
    {
        static std::once_flag started;
        std::call_once(started, [] { std::thread(statusThread).detach(); });
    }

    // GPU addresses are physical; any of the three physical views would do, so use the first.
    uint32_t Register(uint32_t index) { return readRegister(index); }

    uint32_t TranslatePhysical(uint32_t address)
    {
        return (address & 0x1FFFFFFF) + 0xA0000000;
    }

    void RaiseInterrupt(uint32_t source, uint32_t cpu, bool wait)
    {
        uint64_t ticket = raiseInterrupt(source, cpu);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (wait && ticket && gInterruptsDone.load() < ticket && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
    }

    void SetInterruptCallback(uint32_t callback, uint32_t userData)
    {
        gCallbackData = userData;
        gCallback = callback;
        d3d12::Start();
        d3d12::SetInterruptCallback(callback, userData);
        static std::once_flag started;
        std::call_once(started, [] {
            initialiseDisplayRegisters();
            std::thread(interruptThread).detach();
            std::thread(vblankThread).detach();
            log("gpu: interrupt callback set, vblank running at 60 Hz");
        });
    }

    void InitialiseRingBuffer(uint32_t address, uint32_t sizeLog2)
    {
        // A new ring starts empty, like on the hardware: read and write pointers go back to 0 (the old
        // ring's write pointer would otherwise make the new, still-empty ring look full of packets).
        writeRegister(CP_RB_WPTR, 0);
        writeRegister(0x01C4, 0);  // CP_RB_RPTR
        if (uint32_t wb = gReadPointerWriteBack)
            guest::store32(TranslatePhysical(wb), 0);
        gRingBase = TranslatePhysical(address);
        gRingDwords = (1u << (sizeLog2 + 3)) / 4;
        gRingGeneration++;
        log("gpu: ring buffer at 0x%08X, %u dwords", gRingBase.load(), gRingDwords.load());
        if (d3d12::Start())
        {
            // Xenia's command processor reads the ring.
            d3d12::InitialiseRingBuffer(address, sizeLog2);
            return;
        }
        if (!gRunning.exchange(true))
            std::thread(commandProcessorThread).detach();
    }

    void EnableReadPointerWriteBack(uint32_t address, uint32_t blockLog2)
    {
        if (d3d12::Active())
        {
            d3d12::EnableReadPointerWriteBack(address, blockLog2);
            log("gpu: read pointer written back to 0x%08X (by Xenia's command processor)", TranslatePhysical(address));
            return;
        }
        gReadPointerWriteBack = address;
        guest::store32(TranslatePhysical(address), gReadPointerNow.load());
        log("gpu: read pointer written back to 0x%08X", TranslatePhysical(address));
    }

    // A frame that takes over 2 s: log what Xenia's command processor is doing (set in
    // third_party/xenia-gpu/src/xenia/gpu/pm4_command_processor_implement.h), once per freeze.
    std::atomic<int64_t> gLastSwapMs{ 0 };
    int64_t steadyMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void freezeWatch()
    {
        nfsc::kernel::NameHostThread(L"gpu-freeze-watch");
        bool reported = false;
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            int64_t stalled = steadyMs() - gLastSwapMs.load();
            if (stalled < 2000) { reported = false; continue; }
            if (reported) continue;
            reported = true;
            int64_t since = nfsc_cp_wait_since_ms;
            if (since)
                log("gpu: no frame for %.1f s; Xenia's command processor waits (WAIT_REG_MEM) for %s 0x%08X & 0x%08X vs 0x%08X "
                    "(info 0x%X, last value 0x%08X) for %.1f s",
                    stalled / 1000.0, (nfsc_cp_wait_info & 0x10) ? "memory" : "register", nfsc_cp_wait_addr, nfsc_cp_wait_mask,
                    nfsc_cp_wait_ref, nfsc_cp_wait_info, nfsc_cp_wait_value, (steadyMs() - since) / 1000.0);
            else
                log("gpu: no frame for %.1f s; Xenia's command processor isn't in a wait (last packet opcode 0x%02X)",
                    stalled / 1000.0, nfsc_cp_last_opcode);
        }
    }

    void OnSwap()
    {
        gLastSwapMs = steadyMs();
        static bool watchStarted = [] { std::thread(freezeWatch).detach(); return true; }();
        (void)watchStarted;
        uint64_t n = ++gFrames;
        nfsc::textscan::Tick();
        if (n == 1 || n % 300 == 0)
            log("gpu: frame %llu presented", (unsigned long long)n);
        // Frame rate every 10 s: average, and the slowest frame.
        using clock = std::chrono::steady_clock;
        static clock::time_point windowStart = clock::now(), lastSwap = clock::now();
        static uint64_t windowFrames = 0;
        static double worstMs = 0;
        auto now = clock::now();
        double ms = std::chrono::duration<double, std::milli>(now - lastSwap).count();
        lastSwap = now;
        if (ms > worstMs) worstMs = ms;
        windowFrames++;
        double seconds = std::chrono::duration<double>(now - windowStart).count();
        if (seconds >= 10)
        {
            static uint64_t lastPresented = 0;
            uint64_t presented = xe::nfsc_stats::presented_frames.load();
            log("gpu: %.1f fps over %.0f s (%llu frames, slowest %.0f ms; %llu presented directly)", windowFrames / seconds,
                seconds, (unsigned long long)windowFrames, worstMs, (unsigned long long)(presented - lastPresented));
            lastPresented = presented;
            nfsc::kernel::ReportThreadCpu(seconds);
            windowStart = now;
            windowFrames = 0;
            worstMs = 0;
        }
    }
}
