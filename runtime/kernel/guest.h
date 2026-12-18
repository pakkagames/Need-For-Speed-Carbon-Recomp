#pragma once
// Helpers for kernel imports: guest memory access and the shared base pointer.
#include <ppc_config.h>
#include <cstdio>
#include <string>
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

    // The guest call chain from a stack pointer: each frame's back-chain word at [sp] points at the
    // caller's frame, and the return address into the caller is saved 8 bytes below that.
    inline std::string Backtrace(uint32_t sp, int maxDepth = 16)
    {
        std::string out;
        for (int depth = 0; depth < maxDepth; depth++)
        {
            if (sp < 0x70000000 || sp >= 0x7E000000) break;
            uint32_t next = load32(sp);
            if (next <= sp || next >= 0x7E000000) break;
            char buf[12];
            std::snprintf(buf, sizeof buf, " %08X", load32(next - 8));
            out += buf;
            sp = next;
        }
        return out;
    }
}
