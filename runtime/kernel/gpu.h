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

    // Translates a GPU (physical) address to a guest address in the first physical view (see memory.cpp).
    uint32_t TranslatePhysical(uint32_t address);
}
