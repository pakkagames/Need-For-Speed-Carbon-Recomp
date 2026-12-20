#pragma once
#include <cstddef>
#include <cstdint>

namespace nfsc
{
    // Reserves the 4 GB guest address space and maps physical memory at its three views (see
    // memory.cpp). Returns the host pointer that guest address 0 maps to.
    uint8_t* ReserveGuestMemory();

    // Makes a range of guest memory usable (zero-filled, read/write).
    // An unprotected host-only view of physical memory (Windows; nullptr elsewhere).
    uint8_t* HostPhysicalView();
    bool CommitGuestMemory(uint8_t* base, uint64_t guestAddress, uint64_t size);

    constexpr uint64_t kGuestMemorySize = 0x100000000ull;
    constexpr uint64_t kPhysicalViewBase = 0xA0000000ull;
    constexpr uint64_t kPhysicalMemorySize = 0x20000000ull;  // 512 MB, as on the console
}
