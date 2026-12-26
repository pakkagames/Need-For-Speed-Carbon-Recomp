// Kernel memory imports: virtual memory, physical memory, pool allocations and memory queries.
//
// The guest's 4 GB address space is laid out like the console's:
//   0x40000000-0x6FFFFFFF  virtual allocations (NtAllocateVirtualMemory), 64 KB granularity
//   0xA0000000-0xBFFFFFFF  physical allocations (MmAllocatePhysicalMemory*), 64 KB pages; the same
//                          memory also appears at 0xC0000000 and 0xE0000000 (see memory.cpp)
// (0x70000000 and up holds thread stacks and kernel objects; see threads.cpp and objects.cpp.)
//
// Allocations come from a bump allocator and are never handed out twice, but every allocation is
// tracked, so queries work and freed or decommitted memory reads as zeros again, like fresh pages
// on the console. Heaps rely on that: they decommit pages and expect zeros when they commit them again.
#include "guest.h"
#include "../import_stats.h"
#include "../log.h"
#include "../memory.h"

#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <iterator>
#include <map>
#include <mutex>

namespace
{
    constexpr uint32_t STATUS_SUCCESS = 0x00000000;
    constexpr uint32_t STATUS_NO_MEMORY = 0xC0000017;
    constexpr uint32_t STATUS_INVALID_PARAMETER = 0xC000000D;
    constexpr uint32_t STATUS_MEMORY_NOT_ALLOCATED = 0xC00000A0;
    constexpr uint32_t STATUS_CONFLICTING_ADDRESSES = 0xC0000018;

    constexpr uint32_t MEM_COMMIT = 0x00001000;
    constexpr uint32_t MEM_RESERVE = 0x00002000;
    constexpr uint32_t MEM_DECOMMIT = 0x00004000;
    constexpr uint32_t MEM_RELEASE = 0x00008000;
    constexpr uint32_t MEM_FREE = 0x00010000;
    constexpr uint32_t MEM_PRIVATE = 0x00020000;
    constexpr uint32_t PAGE_NOACCESS = 0x01;
    constexpr uint32_t PAGE_READWRITE = 0x04;

    struct Arena { uint32_t next; uint32_t end; };
    struct Allocation { uint32_t size; uint32_t protect; };

    std::mutex gLock;
    Arena gVirtual{ 0x40000000, 0x70000000 };
    Arena gPhysical{ 0xA0000000, 0xC0000000 };
    std::map<uint32_t, Allocation> gAllocations;  // base -> allocation, both arenas
    uint64_t gVirtualBytes = 0, gPhysicalBytes = 0;

    uint32_t alignUp(uint32_t x, uint32_t a) { return (x + a - 1) & ~(a - 1); }

    // The virtual range uses 64 KB pages (as Xenia models the console's 0x40000000 heap): commits and
    // decommits round the base down and the size up to whole pages, and report the rounded range back.
    // The game's heap relies on that; with 4 KB rounding its idea of what's committed drifts from ours.
    constexpr uint32_t kVirtualPage = 0x10000;

    // Physical views alias each other; track allocations by their 0xA0000000-view address.
    uint32_t canonical(uint32_t address)
    {
        return address >= 0xA0000000 ? 0xA0000000 + (address & 0x1FFFFFFF) : address;
    }

    // The allocation containing `address`, if any. Caller holds gLock.
    std::map<uint32_t, Allocation>::iterator find(uint32_t address)
    {
        address = canonical(address);
        auto it = gAllocations.upper_bound(address);
        if (it == gAllocations.begin()) return gAllocations.end();
        --it;
        return address < it->first + it->second.size ? it : gAllocations.end();
    }

    uint32_t allocate(Arena& arena, uint32_t size, uint32_t alignment, uint32_t protect, uint64_t& counter)
    {
        std::lock_guard lock(gLock);
        uint32_t address = alignUp(arena.next, alignment);
        if (size == 0 || address + uint64_t(size) > arena.end)
            return 0;
        if (!nfsc::CommitGuestMemory(nfsc::guest::base(), address, size))
            return 0;
        arena.next = address + size;
        gAllocations[address] = { size, protect };
        counter += size;
        return address;
    }

    // Whether [address, address + size) overlaps any allocation. Caller holds gLock.
    bool overlaps(uint32_t address, uint32_t size)
    {
        auto it = gAllocations.lower_bound(address + size);
        if (it == gAllocations.begin()) return false;
        --it;
        return it->first + it->second.size > address;
    }

    bool debugMemory() { static bool on = nfsc::EnvFlag("NFSC_MEM_DEBUG"); return on; }

    void zero(uint32_t address, uint32_t size)
    {
        std::memset(nfsc::guest::base() + address, 0, size);
    }
}

// NTSTATUS NtAllocateVirtualMemory(void** BaseAddress, SIZE_T* RegionSize, ULONG AllocationType,
//                                  ULONG Protect, BOOL DebugMemory)
PPC_FUNC(__imp__NtAllocateVirtualMemory)
{
    NFSC_IMPORT_CALL(NtAllocateVirtualMemory);
    nfsc::guest::setBase(base);
    uint32_t baseAddressPtr = ctx.r3.u32;
    uint32_t regionSizePtr = ctx.r4.u32;
    uint32_t type = ctx.r5.u32;
    uint32_t protect = ctx.r6.u32 ? ctx.r6.u32 : PAGE_READWRITE;

    uint32_t wanted = nfsc::guest::load32(regionSizePtr);
    uint32_t requested = nfsc::guest::load32(baseAddressPtr);
    if (wanted == 0)
    {
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }

    if (requested != 0 && (type & MEM_RESERVE))
    {
        // Reserving at a chosen address (heaps do this to grow in place): only if it's free, like the
        // real kernel. Handing out memory another allocation owns would let two users share it.
        uint32_t address = requested & ~0xFFFFu;
        uint32_t size = alignUp(wanted + (requested - address), 0x10000);
        std::lock_guard lock(gLock);
        bool inArena = address >= 0x40000000 && address + uint64_t(size) <= gVirtual.end;
        if (!inArena || overlaps(address, size))
        {
            if (debugMemory())
                nfsc::log("mem: reserve at 0x%08X + 0x%X refused (%s)", address, size, inArena ? "in use" : "outside the arena");
            ctx.r3.u64 = STATUS_CONFLICTING_ADDRESSES;
            return;
        }
        nfsc::CommitGuestMemory(base, address, size);
        gAllocations[address] = { size, protect };
        gVirtualBytes += size;
        gVirtual.next = std::max(gVirtual.next, address + size);
        if (debugMemory())
            nfsc::log("mem: reserved at 0x%08X + 0x%X (type 0x%X)", address, size, type);
        nfsc::guest::store32(baseAddressPtr, address);
        nfsc::guest::store32(regionSizePtr, size);
        ctx.r3.u64 = STATUS_SUCCESS;
        return;
    }

    if (requested != 0)
    {
        // Committing inside an allocation the game already got from us. Committed pages keep their
        // contents; decommitted ones were zeroed when they were decommitted.
        uint32_t address = requested & ~(kVirtualPage - 1);
        uint32_t size = alignUp(wanted, kVirtualPage);
        bool known;
        {
            std::lock_guard lock(gLock);
            auto it = find(address);
            known = it != gAllocations.end() && address + uint64_t(size) <= it->first + uint64_t(it->second.size);
        }
        if (!known)
        {
            nfsc::log("NtAllocateVirtualMemory: commit at 0x%08X + 0x%X isn't inside one allocation of ours (type 0x%X)",
                      requested, wanted, type);
            ctx.r3.u64 = STATUS_CONFLICTING_ADDRESSES;
            return;
        }
        nfsc::CommitGuestMemory(base, address, size);
        if (debugMemory())
            nfsc::log("mem: commit at 0x%08X + 0x%X (type 0x%X)", address, size, type);
        nfsc::guest::store32(baseAddressPtr, address);
        nfsc::guest::store32(regionSizePtr, size);
        ctx.r3.u64 = STATUS_SUCCESS;
        return;
    }

    uint32_t size = alignUp(wanted, 0x10000);
    uint32_t address = allocate(gVirtual, size, 0x10000, protect, gVirtualBytes);
    if (address == 0)
    {
        nfsc::log("NtAllocateVirtualMemory: out of memory (0x%X bytes, type 0x%X; %llu MB allocated so far)", wanted, type,
                  (unsigned long long)(gVirtualBytes >> 20));
        ctx.r3.u64 = STATUS_NO_MEMORY;
        return;
    }
    if (debugMemory())
        nfsc::log("mem: allocated 0x%08X + 0x%X (type 0x%X)", address, size, type);
    nfsc::guest::store32(baseAddressPtr, address);
    nfsc::guest::store32(regionSizePtr, size);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtFreeVirtualMemory(void** BaseAddress, SIZE_T* RegionSize, ULONG FreeType, BOOL DebugMemory)
// MEM_DECOMMIT zeroes the range (fresh pages read as zero when committed again). MEM_RELEASE with
// a size of 0 frees the whole allocation; the address space isn't reused yet.
PPC_FUNC(__imp__NtFreeVirtualMemory)
{
    NFSC_IMPORT_CALL(NtFreeVirtualMemory);
    nfsc::guest::setBase(base);
    uint32_t address = nfsc::guest::load32(ctx.r3.u32);
    uint32_t size = ctx.r4.u32 ? nfsc::guest::load32(ctx.r4.u32) : 0;
    uint32_t freeType = ctx.r5.u32;

    std::lock_guard lock(gLock);
    auto it = find(address);
    if (it == gAllocations.end())
    {
        ctx.r3.u64 = STATUS_MEMORY_NOT_ALLOCATED;
        return;
    }
    uint32_t start = address & ~(kVirtualPage - 1);
    uint32_t end = it->first + it->second.size;
    if (size == 0 || (freeType & MEM_RELEASE))
    {
        if (freeType & MEM_RELEASE) start = it->first;
        size = end - start;
    }
    size = std::min<uint32_t>(alignUp(size, kVirtualPage), end - start);
    zero(start, size);
    if (debugMemory())
        nfsc::log("mem: %s 0x%08X + 0x%X", (freeType & MEM_RELEASE) ? "released" : "decommitted", start, size);
    if ((freeType & MEM_RELEASE) && start == it->first)
    {
        gVirtualBytes -= it->second.size;
        gAllocations.erase(it);
    }
    nfsc::guest::store32(ctx.r3.u32, start);
    if (ctx.r4.u32) nfsc::guest::store32(ctx.r4.u32, size);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtQueryVirtualMemory(void* BaseAddress, MEMORY_BASIC_INFORMATION* Info)
// MEMORY_BASIC_INFORMATION: BaseAddress, AllocationBase, AllocationProtect, RegionSize, State, Protect, Type.
PPC_FUNC(__imp__NtQueryVirtualMemory)
{
    NFSC_IMPORT_CALL(NtQueryVirtualMemory);
    nfsc::guest::setBase(base);
    uint32_t address = ctx.r3.u32, info = ctx.r4.u32;
    std::lock_guard lock(gLock);
    auto it = find(address);
    uint32_t page = address & ~0xFFFu;
    if (it != gAllocations.end())
    {
        uint32_t end = it->first + it->second.size;
        nfsc::guest::store32(info + 0x00, page);
        nfsc::guest::store32(info + 0x04, it->first);
        nfsc::guest::store32(info + 0x08, it->second.protect);
        nfsc::guest::store32(info + 0x0C, end - page);
        nfsc::guest::store32(info + 0x10, MEM_COMMIT);
        nfsc::guest::store32(info + 0x14, it->second.protect);
        nfsc::guest::store32(info + 0x18, MEM_PRIVATE);
    }
    else
    {
        auto next = gAllocations.upper_bound(canonical(page));
        uint32_t end = next != gAllocations.end() ? next->first : (page < 0x70000000 ? 0x70000000 : page + 0x1000);
        nfsc::guest::store32(info + 0x00, page);
        nfsc::guest::store32(info + 0x04, 0);
        nfsc::guest::store32(info + 0x08, 0);
        nfsc::guest::store32(info + 0x0C, end > page ? end - page : 0x1000);
        nfsc::guest::store32(info + 0x10, MEM_FREE);
        nfsc::guest::store32(info + 0x14, PAGE_NOACCESS);
        nfsc::guest::store32(info + 0x18, 0);
    }
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtProtectVirtualMemory(void** BaseAddress, SIZE_T* RegionSize, ULONG NewProtect, ULONG* OldProtect, BOOL Debug)
// Protection is recorded but not enforced: all guest memory stays read/write.
PPC_FUNC(__imp__NtProtectVirtualMemory)
{
    NFSC_IMPORT_CALL(NtProtectVirtualMemory);
    nfsc::guest::setBase(base);
    uint32_t address = nfsc::guest::load32(ctx.r3.u32);
    std::lock_guard lock(gLock);
    auto it = find(address);
    uint32_t old = it != gAllocations.end() ? it->second.protect : PAGE_READWRITE;
    if (it != gAllocations.end()) it->second.protect = ctx.r5.u32;
    if (ctx.r6.u32) nfsc::guest::store32(ctx.r6.u32, old);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// ULONG MmQueryAddressProtect(void* Address): the page's protection, or 0 if it isn't allocated.
PPC_FUNC(__imp__MmQueryAddressProtect)
{
    NFSC_IMPORT_CALL(MmQueryAddressProtect);
    std::lock_guard lock(gLock);
    uint32_t address = ctx.r3.u32;
    auto it = find(address);
    if (it != gAllocations.end()) { ctx.r3.u64 = it->second.protect; return; }
    // The image, stacks and kernel objects aren't in the table but are ordinary read/write memory.
    bool image = address >= PPC_IMAGE_BASE && address < PPC_IMAGE_BASE + PPC_IMAGE_SIZE;
    ctx.r3.u64 = (image || (address >= 0x70000000 && address < 0x80000000)) ? PAGE_READWRITE : 0;
}

PPC_FUNC(__imp__MmSetAddressProtect)
{
    NFSC_IMPORT_CALL(MmSetAddressProtect);
    std::lock_guard lock(gLock);
    auto it = find(ctx.r3.u32);
    if (it != gAllocations.end()) it->second.protect = ctx.r5.u32;
}

// SIZE_T MmQueryAllocationSize(void* Address)
PPC_FUNC(__imp__MmQueryAllocationSize)
{
    NFSC_IMPORT_CALL(MmQueryAllocationSize);
    std::lock_guard lock(gLock);
    auto it = find(ctx.r3.u32);
    ctx.r3.u64 = it != gAllocations.end() ? it->second.size : 0;
}

// NTSTATUS MmQueryStatistics(MM_STATISTICS* Stats)
// MM_STATISTICS (0x68 bytes): Length, TotalPhysicalPages, KernelPages, then title and system blocks of
// 11 dwords each (available pages, total/reserved virtual bytes, physical, pool, stack, image, heap,
// virtual, page-table and cache pages), then HighestPhysicalPage. Values follow Xenia's.
PPC_FUNC(__imp__MmQueryStatistics)
{
    NFSC_IMPORT_CALL(MmQueryStatistics);
    nfsc::guest::setBase(base);
    uint32_t s = ctx.r3.u32;
    uint32_t length = nfsc::guest::load32(s);
    if (length < 0x68)
    {
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }
    std::memset(base + s + 4, 0, 0x64);
    uint64_t used;
    {
        std::lock_guard lock(gLock);
        used = (gVirtualBytes + gPhysicalBytes) / 0x1000;
    }
    uint32_t available = used < 0x1C000 ? uint32_t(0x1C000 - used) : 0;  // ~448 MB for the title
    nfsc::guest::store32(s + 0x04, 0x00020000);  // total physical pages: 512 MB of 4 KB pages
    nfsc::guest::store32(s + 0x08, 0x00000300);  // kernel pages
    uint32_t t = s + 0x0C;                       // title block
    nfsc::guest::store32(t + 0x00, available);
    nfsc::guest::store32(t + 0x04, 0x2FFE0000);  // total virtual memory bytes
    nfsc::guest::store32(t + 0x08, 0x00160000);  // reserved virtual memory bytes
    nfsc::guest::store32(t + 0x0C, 0x00001000);  // physical pages
    nfsc::guest::store32(t + 0x10, 0x00000010);  // pool pages
    nfsc::guest::store32(t + 0x14, 0x00000100);  // stack pages
    nfsc::guest::store32(t + 0x18, 0x00000100);  // image pages
    nfsc::guest::store32(t + 0x1C, 0x00000100);  // heap pages
    nfsc::guest::store32(t + 0x20, 0x00000100);  // virtual pages
    nfsc::guest::store32(t + 0x24, 0x00000100);  // page table pages
    nfsc::guest::store32(t + 0x28, 0x00000100);  // cache pages
    nfsc::guest::store32(s + 0x64, 0x0001FFFF);  // highest physical page
    ctx.r3.u64 = STATUS_SUCCESS;
}

// void* MmAllocatePhysicalMemoryEx(ULONG Flags, SIZE_T Size, ULONG Protect, ULONG_PTR MinAddress,
//                                  ULONG_PTR MaxAddress, ULONG_PTR Alignment)
PPC_FUNC(__imp__MmAllocatePhysicalMemoryEx)
{
    NFSC_IMPORT_CALL(MmAllocatePhysicalMemoryEx);
    nfsc::guest::setBase(base);
    uint32_t size = alignUp(ctx.r4.u32, 0x1000);
    uint32_t alignment = ctx.r8.u32 > 0x10000 ? ctx.r8.u32 : 0x10000;
    uint32_t address = allocate(gPhysical, size, alignment, ctx.r5.u32 ? ctx.r5.u32 : PAGE_READWRITE, gPhysicalBytes);
    if (!address)
        nfsc::log("MmAllocatePhysicalMemoryEx: out of memory (0x%X bytes)", size);
    ctx.r3.u64 = address;
}

// void* MmAllocatePhysicalMemory(ULONG Flags, SIZE_T Size, ULONG Protect)
PPC_FUNC(__imp__MmAllocatePhysicalMemory)
{
    NFSC_IMPORT_CALL(MmAllocatePhysicalMemory);
    nfsc::guest::setBase(base);
    uint32_t size = alignUp(ctx.r4.u32, 0x1000);
    ctx.r3.u64 = allocate(gPhysical, size, 0x10000, ctx.r5.u32 ? ctx.r5.u32 : PAGE_READWRITE, gPhysicalBytes);
}

// void MmFreePhysicalMemory(ULONG Type, void* Address)
PPC_FUNC(__imp__MmFreePhysicalMemory)
{
    NFSC_IMPORT_CALL(MmFreePhysicalMemory);
    nfsc::guest::setBase(base);
    std::lock_guard lock(gLock);
    auto it = find(ctx.r4.u32);
    if (it != gAllocations.end())
    {
        zero(it->first, it->second.size);
        gPhysicalBytes -= it->second.size;
        gAllocations.erase(it);
    }
}

// Physical memory is mapped at 0xA0000000, 0xC0000000 and 0xE0000000 (memory.cpp), so a physical
// address is the low 29 bits, as on the console.
PPC_FUNC(__imp__MmGetPhysicalAddress)
{
    NFSC_IMPORT_CALL(MmGetPhysicalAddress);
    ctx.r3.u64 = ctx.r3.u32 & 0x1FFFFFFF;
}

// void* ExAllocatePoolWithTag(SIZE_T Size, ULONG Tag) / ExAllocatePool(SIZE_T Size)
PPC_FUNC(__imp__ExAllocatePoolWithTag)
{
    NFSC_IMPORT_CALL(ExAllocatePoolWithTag);
    nfsc::guest::setBase(base);
    ctx.r3.u64 = allocate(gVirtual, alignUp(ctx.r3.u32 ? ctx.r3.u32 : 1, 0x10), 0x10, PAGE_READWRITE, gVirtualBytes);
}

PPC_FUNC(__imp__ExAllocatePool)
{
    NFSC_IMPORT_CALL(ExAllocatePool);
    nfsc::guest::setBase(base);
    ctx.r3.u64 = allocate(gVirtual, alignUp(ctx.r3.u32 ? ctx.r3.u32 : 1, 0x10), 0x10, PAGE_READWRITE, gVirtualBytes);
}

PPC_FUNC(__imp__ExFreePool)
{
    NFSC_IMPORT_CALL(ExFreePool);
}

// XamAlloc(flags, size, void** out) / XamFree(ptr): XAM's own heap, from the same pool as ExAllocatePool.
PPC_FUNC(__imp__XamAlloc)
{
    NFSC_IMPORT_CALL(XamAlloc);
    nfsc::guest::setBase(base);
    uint32_t size = ctx.r4.u32, out = ctx.r5.u32;
    uint32_t p = allocate(gVirtual, alignUp(size ? size : 1, 0x10), 0x10, PAGE_READWRITE, gVirtualBytes);
    if (p) std::memset(nfsc::guest::ptr<uint8_t>(p), 0, size);
    if (out) nfsc::guest::store32(out, p);
    ctx.r3.u64 = p ? 0 : 0x8007000E;  // E_OUTOFMEMORY
}

PPC_FUNC(__imp__XamFree)
{
    NFSC_IMPORT_CALL(XamFree);
    ctx.r3.u64 = 0;
}
