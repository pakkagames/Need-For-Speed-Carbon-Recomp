// Finds who makes large over-aligned heap allocations (the race leak: blocks of 3744000 and 131072 bytes
// plus _aligned_malloc's 71-byte overhead). Replaces the aligned operator new/delete in this executable,
// records the host stack of the first few allocations of each watched size, and symbolizes them later
// from DumpAllocTraces() (never inside the allocator).
#include "alloc_trace.h"
#include "log.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#if defined(_WIN32)
#include <windows.h>
#include <dbghelp.h>
#include <malloc.h>
#include <psapi.h>

namespace
{
    constexpr int kFrames = 24;
    constexpr int kRecords = 48;
    constexpr int kPerSize = 12;
    struct Record
    {
        size_t size;
        size_t align;
        uint32_t frames;
        void* stack[kFrames];
    };
    Record gRecords[kRecords];
    std::atomic<int> gNext{ 0 };
    std::atomic<int> gReady{ 0 };
    int gDumped = 0;
    std::atomic<uint64_t> gBigCount{ 0 }, gBigBytes{ 0 };
    // Per watched-size counters so a handful of stacks per size is enough.
    std::atomic<int> gSeen[8];

    int watchSlot(size_t size)
    {
        switch (size)
        {
        case 3744000: return 0;
        case 131072: return 1;
        case 65536: return 2;
        case 32768: return 3;
        case 640: return 4;
        default: return size >= (1u << 20) ? 5 : -1;
        }
    }

    void* alloc(size_t size, size_t align, bool nothrow)
    {
        void* p = _aligned_malloc(size ? size : 1, align);
        if (!p && !nothrow) throw std::bad_alloc();
        if (size >= 4096) { gBigCount++; gBigBytes += size; }
        int slot = align >= 64 ? watchSlot(size) : -1;
        if (slot >= 0 && gSeen[slot].fetch_add(1) < kPerSize)
        {
            int i = gNext.fetch_add(1);
            if (i < kRecords)
            {
                Record& r = gRecords[i];
                r.size = size;
                r.align = align;
                r.frames = CaptureStackBackTrace(1, kFrames, r.stack, nullptr);
                gReady.fetch_add(1);
            }
        }
        return p;
    }
}

namespace
{
    // HeapAlloc hook, patched into the import tables of every loaded module (drivers included), for the
    // full block sizes as the heap sees them.
    using HeapAllocFn = LPVOID(WINAPI*)(HANDLE, DWORD, SIZE_T);
    HeapAllocFn gRealHeapAlloc = nullptr;
    std::atomic<int> gHeapSeen[2];

    LPVOID WINAPI hookedHeapAlloc(HANDLE heap, DWORD flags, SIZE_T size)
    {
        // Only after 4 minutes, when the steady leak runs (not startup allocations).
        static const ULONGLONG start = GetTickCount64();
        int slot = size == 184 && GetTickCount64() - start > 240000 ? 0 : -1;
        if (slot >= 0 && gHeapSeen[slot].fetch_add(1) < kPerSize)
        {
            int i = gNext.fetch_add(1);
            if (i < kRecords)
            {
                Record& r = gRecords[i];
                r.size = size;
                r.align = 0;
                r.frames = CaptureStackBackTrace(1, kFrames, r.stack, nullptr);
                gReady.fetch_add(1);
            }
        }
        return gRealHeapAlloc(heap, flags, size);
    }

    int patchModule(HMODULE module)
    {
        auto* base = reinterpret_cast<uint8_t*>(module);
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return 0;
        int patched = 0;
        for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; imp++)
        {
            for (auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk); thunk->u1.Function; thunk++)
            {
                if (thunk->u1.Function != ULONG_PTR(gRealHeapAlloc)) continue;
                DWORD old;
                if (VirtualProtect(&thunk->u1.Function, sizeof(ULONG_PTR), PAGE_READWRITE, &old))
                {
                    thunk->u1.Function = ULONG_PTR(&hookedHeapAlloc);
                    VirtualProtect(&thunk->u1.Function, sizeof(ULONG_PTR), old, &old);
                    patched++;
                }
            }
        }
        return patched;
    }

    void hookAllModules()
    {
        if (!gRealHeapAlloc)
            gRealHeapAlloc = reinterpret_cast<HeapAllocFn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "HeapAlloc"));
        if (!gRealHeapAlloc) return;
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        HMODULE modules[1024];
        DWORD needed = 0;
        if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return;
        int total = 0, count = int(needed / sizeof(HMODULE));
        for (int m = 0; m < count && m < 1024; m++)
            if (modules[m] != ntdll) total += patchModule(modules[m]);
        if (total) nfsc::log("alloc-trace: hooked HeapAlloc in %d more import slots (%d modules)", total, count);
    }
}

void* operator new(size_t size, std::align_val_t align) { return alloc(size, size_t(align), false); }
void* operator new[](size_t size, std::align_val_t align) { return alloc(size, size_t(align), false); }
void* operator new(size_t size, std::align_val_t align, const std::nothrow_t&) noexcept { return alloc(size, size_t(align), true); }
void* operator new[](size_t size, std::align_val_t align, const std::nothrow_t&) noexcept { return alloc(size, size_t(align), true); }
void operator delete(void* p, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { _aligned_free(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { _aligned_free(p); }

namespace nfsc
{
    void DumpAllocTraces()
    {
        hookAllModules();
        log("alloc-trace: HeapAlloc 184 B seen x%d", gHeapSeen[0].load());
        log("alloc-trace: aligned new: watched sizes seen 3744000 x%d, 131072 x%d, 65536 x%d, 32768 x%d, 640 x%d, >=1MB x%d",
            gSeen[0].load(), gSeen[1].load(), gSeen[2].load(), gSeen[3].load(), gSeen[4].load(), gSeen[5].load());
        int ready = gReady.load();
        if (ready > kRecords) ready = kRecords;
        if (gDumped >= ready) return;
        HANDLE process = GetCurrentProcess();
        static bool symbols = (SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES),
                               SymInitialize(process, nullptr, TRUE));
        (void)symbols;
        for (; gDumped < ready; gDumped++)
        {
            Record& r = gRecords[gDumped];
            log("alloc-trace: #%d %zu bytes, align %zu:", gDumped, r.size, r.align);
            for (uint32_t f = 0; f < r.frames; f++)
            {
                alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
                auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
                symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
                symbol->MaxNameLen = 255;
                DWORD64 displacement = 0, address = DWORD64(r.stack[f]);
                IMAGEHLP_LINE64 line{};
                line.SizeOfStruct = sizeof(line);
                DWORD lineDisp = 0;
                bool hasLine = SymGetLineFromAddr64(process, address, &lineDisp, &line);
                if (SymFromAddr(process, address, &displacement, symbol))
                    log("alloc-trace:   %s+0x%llX %s:%lu", symbol->Name, (unsigned long long)displacement,
                        hasLine ? line.FileName : "", hasLine ? line.LineNumber : 0ul);
                else
                {
                    HMODULE module = nullptr;
                    char name[MAX_PATH] = "?";
                    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                           reinterpret_cast<LPCSTR>(address), &module))
                        GetModuleFileNameA(module, name, MAX_PATH);
                    const char* base = std::strrchr(name, '\\');
                    log("alloc-trace:   %s+0x%llX", base ? base + 1 : name,
                        (unsigned long long)(address - DWORD64(module)));
                }
            }
        }
    }
}
#else
namespace nfsc { void DumpAllocTraces() {} }
#endif
