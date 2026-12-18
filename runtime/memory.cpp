#include "memory.h"
#include "log.h"

#if defined(_WIN32)
#   define WIN32_LEAN_AND_MEAN
#   define NOMINMAX
#   include <windows.h>
#else
#   include <sys/mman.h>
#endif

namespace nfsc
{
    // The indirect-call table can extend a little past 4 GB on some images, so reserve some slack.
    static constexpr uint64_t kReserveSize = kGuestMemorySize + 0x10000000ull;

    uint8_t* ReserveGuestMemory()
    {
#if defined(_WIN32)
        void* p = VirtualAlloc(nullptr, kReserveSize, MEM_RESERVE, PAGE_NOACCESS);
        return static_cast<uint8_t*>(p);
#else
        void* p = mmap(nullptr, kReserveSize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
    }

    bool CommitGuestMemory(uint8_t* base, uint64_t guestAddress, uint64_t size)
    {
#if defined(_WIN32)
        bool ok = VirtualAlloc(base + guestAddress, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
        bool ok = mprotect(base + (guestAddress & ~0xFFFull), size + (guestAddress & 0xFFF), PROT_READ | PROT_WRITE) == 0;
#endif
        if (!ok)
            log("failed to commit guest memory 0x%08llX + 0x%llX", (unsigned long long)guestAddress, (unsigned long long)size);
        return ok;
    }
}
