#pragma once
#include <cstddef>
#include <cstdint>

namespace nfsc
{
    // Gives every data import (kernel/XAM variable) zeroed storage in [storageAddress, +storageSize)
    // and writes its address into the game's import slot. `xex` is the raw default.xex file; `base`
    // is guest memory with the image already copied in. Returns how many were resolved.
    size_t ResolveDataImports(const uint8_t* xex, uint8_t* base, uint32_t storageAddress, uint32_t storageSize);
}
