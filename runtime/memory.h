#pragma once
#include <cstddef>
#include <cstdint>

namespace nfsc
{
    // Reserves the whole 4 GB guest address space (plus the indirect-call table past the image),
    // without committing it. Returns the host pointer that guest address 0 maps to.
    uint8_t* ReserveGuestMemory();

    // Makes a range of guest memory usable (zero-filled, read/write).
    bool CommitGuestMemory(uint8_t* base, uint64_t guestAddress, uint64_t size);

    constexpr uint64_t kGuestMemorySize = 0x100000000ull;
}
