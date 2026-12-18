// Kernel memory imports: virtual memory, physical memory and pool allocations.
//
// The guest's 4 GB address space is laid out like the console's:
//   0x40000000-0x7EFFFFFF  virtual allocations (NtAllocateVirtualMemory), 64 KB granularity
//   0xA0000000-0xBFFFFFFF  physical allocations (MmAllocatePhysicalMemory*), 64 KB pages; the same
//                          memory also appears at 0xC0000000 and 0xE0000000 (see memory.cpp)
// Allocations are a simple bump allocator for now. Frees succeed but don't reuse memory yet.
#include "guest.h"
#include "../log.h"
#include "../memory.h"

#include <mutex>

namespace
{
    constexpr uint32_t STATUS_SUCCESS = 0x00000000;
    constexpr uint32_t STATUS_NO_MEMORY = 0xC0000017;
    constexpr uint32_t STATUS_INVALID_PARAMETER = 0xC000000D;

    constexpr uint32_t MEM_COMMIT = 0x00001000;
    constexpr uint32_t MEM_RESERVE = 0x00002000;

    struct Region { uint32_t next; uint32_t end; };
    std::mutex gLock;
    Region gVirtual{ 0x40000000, 0x7F000000 };
    Region gPhysical{ 0xA0000000, 0xC0000000 };

    uint32_t alignUp(uint32_t x, uint32_t a) { return (x + a - 1) & ~(a - 1); }

    uint32_t bump(Region& r, uint32_t size, uint32_t alignment)
    {
        std::lock_guard lock(gLock);
        uint32_t address = alignUp(r.next, alignment);
        if (size == 0 || address + uint64_t(size) > r.end)
            return 0;
        r.next = address + size;
        if (!nfsc::CommitGuestMemory(nfsc::guest::base(), address, size))
            return 0;
        return address;
    }
}

// NTSTATUS NtAllocateVirtualMemory(void** BaseAddress, SIZE_T* RegionSize, ULONG AllocationType,
//                                  ULONG Protect, BOOL DebugMemory)
PPC_FUNC(__imp__NtAllocateVirtualMemory)
{
    nfsc::guest::setBase(base);
    uint32_t baseAddressPtr = ctx.r3.u32;
    uint32_t regionSizePtr = ctx.r4.u32;
    uint32_t type = ctx.r5.u32;

    uint32_t wanted = nfsc::guest::load32(regionSizePtr);
    uint32_t requested = nfsc::guest::load32(baseAddressPtr);
    if (wanted == 0)
    {
        ctx.r3.u64 = STATUS_INVALID_PARAMETER;
        return;
    }

    uint32_t size = alignUp(wanted, 0x10000);
    uint32_t address;
    if (requested != 0)
    {
        // Committing (or re-reserving) at an address the game already got from us.
        address = requested & ~0xFFFu;
        size = alignUp(wanted + (requested & 0xFFF), 0x1000);
        nfsc::CommitGuestMemory(base, address, size);
    }
    else
    {
        address = bump(gVirtual, size, 0x10000);
    }

    if (address == 0)
    {
        nfsc::log("NtAllocateVirtualMemory: out of memory (0x%X bytes, type 0x%X)", wanted, type);
        ctx.r3.u64 = STATUS_NO_MEMORY;
        return;
    }

    nfsc::guest::store32(baseAddressPtr, address);
    nfsc::guest::store32(regionSizePtr, size);
    ctx.r3.u64 = STATUS_SUCCESS;
}

// NTSTATUS NtFreeVirtualMemory(void** BaseAddress, SIZE_T* RegionSize, ULONG FreeType, BOOL DebugMemory)
PPC_FUNC(__imp__NtFreeVirtualMemory)
{
    ctx.r3.u64 = STATUS_SUCCESS;  // memory isn't reused yet
}

// void* MmAllocatePhysicalMemoryEx(ULONG Flags, SIZE_T Size, ULONG Protect, ULONG_PTR MinAddress,
//                                  ULONG_PTR MaxAddress, ULONG_PTR Alignment)
PPC_FUNC(__imp__MmAllocatePhysicalMemoryEx)
{
    nfsc::guest::setBase(base);
    uint32_t size = alignUp(ctx.r4.u32, 0x1000);
    uint32_t alignment = ctx.r8.u32 > 0x10000 ? ctx.r8.u32 : 0x10000;
    uint32_t address = bump(gPhysical, size, alignment);
    if (!address)
        nfsc::log("MmAllocatePhysicalMemoryEx: out of memory (0x%X bytes)", size);
    ctx.r3.u64 = address;
}

// void* MmAllocatePhysicalMemory(ULONG Flags, SIZE_T Size, ULONG Protect)
PPC_FUNC(__imp__MmAllocatePhysicalMemory)
{
    nfsc::guest::setBase(base);
    uint32_t size = alignUp(ctx.r4.u32, 0x1000);
    ctx.r3.u64 = bump(gPhysical, size, 0x10000);
}

PPC_FUNC(__imp__MmFreePhysicalMemory)
{
    ctx.r3.u64 = 0;
}

// Physical memory is mapped at 0xA0000000, 0xC0000000 and 0xE0000000 (memory.cpp), so a physical
// address is the low 29 bits, as on the console.
PPC_FUNC(__imp__MmGetPhysicalAddress)
{
    ctx.r3.u64 = ctx.r3.u32 & 0x1FFFFFFF;
}

// void* ExAllocatePoolWithTag(SIZE_T Size, ULONG Tag) / ExAllocatePool(SIZE_T Size)
PPC_FUNC(__imp__ExAllocatePoolWithTag)
{
    nfsc::guest::setBase(base);
    ctx.r3.u64 = bump(gVirtual, alignUp(ctx.r3.u32 ? ctx.r3.u32 : 1, 0x10), 0x10);
}

PPC_FUNC(__imp__ExAllocatePool)
{
    nfsc::guest::setBase(base);
    ctx.r3.u64 = bump(gVirtual, alignUp(ctx.r3.u32 ? ctx.r3.u32 : 1, 0x10), 0x10);
}

PPC_FUNC(__imp__ExFreePool)
{
}
