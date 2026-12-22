#pragma once
#include <cstdint>

namespace nfsc::gpu
{
    // Where the console maps the GPU's registers (one dword each, big-endian as the CPU sees them).
    constexpr uint32_t kRegisterBase = 0x7FC80000;
    constexpr uint32_t kRegisterCount = 0x6000;

    // The opcode of the swap marker VdSwap writes into the command buffer (unused by the hardware).
    constexpr uint32_t kSwapOpcode = 0x64;

    // A GPU register, as the command processor and the CPU last wrote it.
    uint32_t Register(uint32_t index);

    // Called by the Vd* imports.
    void SetInterruptCallback(uint32_t callback, uint32_t userData);
    void InitialiseRingBuffer(uint32_t address, uint32_t sizeLog2);
    void EnableReadPointerWriteBack(uint32_t address, uint32_t blockLog2);
    void OnSwap();

    // Starts a status line every 10 seconds (GPU counters and long guest waits).
    void StartStatusReports();

    // Queues an interrupt for the game's callback (source 0 = vblank, 1 = command processor), and if
    // wait is set, returns once the callback has run (or after 2 s).
    void RaiseInterrupt(uint32_t source, uint32_t cpu, bool wait);

    // The Direct3D 12 renderer (Xenia's GPU backend), chosen with NFSC_GPU=d3d12 (gpu_d3d12.cpp).
    namespace d3d12
    {
        bool Requested();
        bool Active();
        bool Start();  // false: not requested or not available (the software renderer is used)
        void SetInterruptCallback(uint32_t callback, uint32_t userData);
        void InitialiseRingBuffer(uint32_t address, uint32_t sizeLog2);
        void EnableReadPointerWriteBack(uint32_t address, uint32_t blockLog2);
        // Before the host writes guest memory other than with CPU stores (file reads into guest buffers).
        void BeforeHostWrite(uint32_t guestAddress, uint32_t length);
        void Report();  // one status line (with the runtime's status every 10 s)
        // Watched-memory faults so far: count and total nanoseconds spent handling them.
        void FaultTotals(uint64_t& count, uint64_t& nanoseconds);
    }

    // Translates a GPU (physical) address to a guest address in the first physical view (see memory.cpp).
    uint32_t TranslatePhysical(uint32_t address);
}
