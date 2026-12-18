#pragma once
// Helpers for kernel imports: guest memory access and the shared base pointer.
#include <ppc_config.h>
#include <ppc_context.h>

namespace nfsc::guest
{
    inline uint8_t*& baseRef() { static uint8_t* b = nullptr; return b; }
    inline uint8_t* base() { return baseRef(); }
    inline void setBase(uint8_t* b) { baseRef() = b; }

    inline uint32_t load32(uint32_t address) { return __builtin_bswap32(*reinterpret_cast<uint32_t*>(base() + address)); }
    inline void store32(uint32_t address, uint32_t value) { *reinterpret_cast<uint32_t*>(base() + address) = __builtin_bswap32(value); }
    inline void store64(uint32_t address, uint64_t value) { *reinterpret_cast<uint64_t*>(base() + address) = __builtin_bswap64(value); }
    template<class T> inline T* ptr(uint32_t address) { return reinterpret_cast<T*>(base() + address); }
}
