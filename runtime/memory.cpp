#include "memory.h"
#include "log.h"

#if defined(_WIN32)
#   define WIN32_LEAN_AND_MEAN
#   define NOMINMAX
#   include <windows.h>
#else
#   include <sys/mman.h>
#   include <cstdlib>
#   include <unistd.h>
#endif

// Guest address space layout (4 GB):
//   0x00000000-0x9FFFFFFF  ordinary memory: reserved up front, committed on demand
//   0xA0000000-0xBFFFFFFF  physical memory, view 1  \
//   0xC0000000-0xDFFFFFFF  physical memory, view 2   } the same 512 MB, mapped three times,
//   0xE0000000-0xFFFFFFFF  physical memory, view 3  /  as on the console (different cache modes)
// The game and its GPU commands use all three views, so they must alias each other.

namespace nfsc
{
    namespace
    {
        constexpr uint64_t kLowSize = kPhysicalViewBase;
        constexpr uint64_t kViewAddresses[] = { 0xA0000000ull, 0xC0000000ull, 0xE0000000ull };
        uint8_t* gHostPhysicalView = nullptr;
    }

    uint8_t* HostPhysicalView() { return gHostPhysicalView; }

    uint8_t* ReserveGuestMemory()
    {
#if defined(_WIN32)
        // One pagefile-backed section holds physical memory; each view maps it at a fixed address.
        HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_COMMIT,
                                            0, DWORD(kPhysicalMemorySize), nullptr);
        if (!section)
        {
            log("couldn't create the physical memory section (error %lu)", GetLastError());
            return nullptr;
        }
        // Find a free 4 GB range, release it, then claim it again in pieces. Another thread could
        // grab part of it in between, so try a few times.
        for (int attempt = 0; attempt < 16; attempt++)
        {
            auto* probe = static_cast<uint8_t*>(VirtualAlloc(nullptr, kGuestMemorySize, MEM_RESERVE, PAGE_NOACCESS));
            if (!probe) return nullptr;
            VirtualFree(probe, 0, MEM_RELEASE);

            bool ok = VirtualAlloc(probe, kLowSize, MEM_RESERVE, PAGE_NOACCESS) != nullptr;
            size_t views = 0;
            for (; ok && views < 3; views++)
                ok = MapViewOfFileEx(section, FILE_MAP_ALL_ACCESS, 0, 0, kPhysicalMemorySize, probe + kViewAddresses[views]) != nullptr;
            if (ok)
            {
                // A fourth view outside the guest range that is never protected, for host code (the
                // GPU) to read and write physical memory without tripping the watched-page faults.
                gHostPhysicalView = static_cast<uint8_t*>(
                    MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, kPhysicalMemorySize));
                return probe;
            }

            // Undo and retry somewhere else.
            for (size_t v = 0; v < views; v++) UnmapViewOfFile(probe + kViewAddresses[v]);
            VirtualFree(probe, 0, MEM_RELEASE);
        }
        log("couldn't reserve the guest address space");
        return nullptr;
#else
        void* p = mmap(nullptr, kGuestMemorySize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return nullptr;
        auto* base = static_cast<uint8_t*>(p);

        // A shared, sparse file of physical memory, mapped over the three views.
        char path[] = "/tmp/nfsc-physical-XXXXXX";
        int fd = mkstemp(path);
        if (fd < 0) return nullptr;
        unlink(path);
        if (ftruncate(fd, off_t(kPhysicalMemorySize)) != 0) { close(fd); return nullptr; }
        for (uint64_t view : kViewAddresses)
        {
            if (mmap(base + view, kPhysicalMemorySize, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED)
            {
                close(fd);
                return nullptr;
            }
        }
        close(fd);  // the mappings keep it alive
        return base;
#endif
    }

    bool CommitGuestMemory(uint8_t* base, uint64_t guestAddress, uint64_t size)
    {
        // Physical memory is always mapped.
        if (guestAddress >= kPhysicalViewBase)
            return true;
        if (guestAddress + size > kPhysicalViewBase)
            size = kPhysicalViewBase - guestAddress;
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
