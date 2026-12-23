// The Direct3D 12 renderer: Xenia's GPU backend (third_party/xenia-gpu) driven by the game's command
// buffer. Chosen with NFSC_GPU=d3d12; the software command processor and renderer are used otherwise.
//
// The runtime still owns the things the console's kernel does: the Vd* imports forward the ring buffer
// setup here, interrupts go to the game's callback through the runtime's interrupt thread, and GPU
// registers the CPU writes (it writes them as plain memory) are passed on: only CP_RB_WPTR matters.

#include "gpu.h"

#include <atomic>
#include <cstdio>
#include <algorithm>
#include <string>
#include <vector>
#include <unordered_map>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

#include "guest.h"
#include "../render/render.h"
#include "../log.h"
#include "files.h"
#include "../alloc_trace.h"
#include "../memory.h"

#ifdef NFSC_HAVE_D3D12
#include "xenia/base/logging.h"
#include "xenia/cpu/processor.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/d3d12/d3d12_graphics_system.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/memory.h"
#include "xenia/nfsc_stats.h"
#include "xenia/ui/d3d12/d3d12_provider.h"
#include <psapi.h>

DECLARE_path(log_file);
DECLARE_bool(log_to_stdout);
#endif

namespace nfsc::gpu::d3d12
{
#ifdef NFSC_HAVE_D3D12
    namespace
    {
        std::unique_ptr<xe::Memory> gMemory;
        std::unique_ptr<xe::cpu::Processor> gProcessor;
        std::unique_ptr<xe::kernel::KernelState> gKernel;
        std::unique_ptr<xe::gpu::d3d12::D3D12GraphicsSystem> gGraphics;
        std::atomic<bool> gActive{false};

        // Xenia dispatches interrupts on its own threads and expects them handled before it goes on
        // (the game's callback reads a record that the next packets reset), like the runtime's own
        // command processor does.
        void onInterrupt(void*, uint32_t, uint32_t, uint32_t source, uint32_t cpu)
        {
            RaiseInterrupt(source, cpu, source == 1);
        }

        // The CPU writes CP_RB_WPTR into register memory; tell Xenia when it changes.
        // The driver uses Present as its frame boundary for some internal bookkeeping. This runtime
        // shows frames itself (read back and drawn to the window), so nothing was ever presented and the
        // NVIDIA driver kept about 64 small allocations a second (184 B each, plus more outside the heap)
        // for good. Present a tiny swap chain on a hidden window once per guest frame.
        // NFSC_FRAME_PRESENT=0 turns this off.
        void presentFrameBoundary()
        {
            static const bool enabled = [] { const char* e = std::getenv("NFSC_FRAME_PRESENT"); return !(e && *e == '0'); }();
            static IDXGISwapChain1* swapChain = nullptr;
            static bool failed = false;
            if (!enabled || failed) return;
            if (!swapChain)
            {
                auto* provider = static_cast<xe::ui::d3d12::D3D12Provider*>(gGraphics ? gGraphics->provider() : nullptr);
                if (!provider) return;
                HWND hwnd = CreateWindowExW(0, L"STATIC", L"nfsc frame boundary", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr,
                                            GetModuleHandleW(nullptr), nullptr);
                DXGI_SWAP_CHAIN_DESC1 desc{};
                desc.Width = 8;
                desc.Height = 8;
                desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                desc.SampleDesc.Count = 1;
                desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                desc.BufferCount = 2;
                desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                HRESULT hr = hwnd ? provider->GetDXGIFactory()->CreateSwapChainForHwnd(provider->GetDirectQueue(), hwnd, &desc,
                                                                                     nullptr, nullptr, &swapChain)
                                  : E_FAIL;
                if (FAILED(hr))
                {
                    failed = true;
                    log("d3d12: frame-boundary swap chain failed (0x%08lX)", (unsigned long)hr);
                    return;
                }
                log("d3d12: presenting a hidden 8x8 swap chain once per frame (driver frame boundary)");
            }
            swapChain->Present(0, 0);
        }

        void writePointerThread()
        {
            constexpr uint32_t CP_RB_WPTR = 0x01C5;
            uint32_t last = 0;
            while (gActive)
            {
                uint32_t value = Register(CP_RB_WPTR);
                if (value != last)
                {
                    last = value;
                    // Through the MMIO callback GraphicsSystem registered (its WriteRegister is protected).
                    if (auto write = gMemory->mmio_write_callback())
                        write(nullptr, gMemory->mmio_context(), kRegisterBase + CP_RB_WPTR * 4, value);
                }
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
        }
    }

    bool Requested()
    {
        static bool requested = [] {
            // D3D12 (Xenia's GPU) is the default; NFSC_GPU=software selects the old software renderer.
            const char* v = std::getenv("NFSC_GPU");
            return !(v && std::strcmp(v, "software") == 0);
        }();
        return requested;
    }

    bool Active() { return gActive; }

    bool Start()
    {
        if (gActive) return true;
        if (!Requested()) return false;
        // Xenia's log goes to its own file next to nfsc's.
        if (const char* dir = std::getenv("NFSC_DATA_DIR"))
            cvars::log_file = std::filesystem::path(dir) / "xenia-gpu.log";
        cvars::log_to_stdout = false;
        xe::InitializeLogging("nfsc");
        if (!xe::gpu::d3d12::D3D12GraphicsSystem::IsAvailable())
        {
            log("d3d12: Direct3D 12 is not available; using the software renderer");
            return false;
        }
        // Resolves are copied back to guest memory too, so frames can be saved from the front buffer
        // (and for games that read their render targets with the CPU).
        // NFSC_READBACK_RESOLVE=fast reads them back a frame late without waiting for the GPU; none skips it.
        const char* readback = std::getenv("NFSC_READBACK_RESOLVE");
        xe::gpu::SetReadbackResolveMode(readback && *readback ? readback : "full");
        log("d3d12: resolve readback %s", readback && *readback ? readback : "full");
        gMemory = std::make_unique<xe::Memory>(guest::base(), std::getenv("NFSC_GPU_PROTECTED_VIEW") ? nullptr : nfsc::HostPhysicalView());
        gProcessor = std::make_unique<xe::cpu::Processor>(gMemory.get());
        gKernel = std::make_unique<xe::kernel::KernelState>(gMemory.get(), onInterrupt, nullptr);
        if (!std::getenv("NFSC_GUEST_FRONTBUFFER"))
            xe::nfsc_stats::swap_output = [](const void* data, uint32_t width, uint32_t height, uint32_t pitch,
                                             uint32_t format) {
                presentFrameBoundary();
                render::ShowHostFrame(data, width, height, pitch, format);
            };
        gGraphics = std::make_unique<xe::gpu::d3d12::D3D12GraphicsSystem>();
        if (gGraphics->Setup(gProcessor.get(), gKernel.get(), nullptr, false) != 0)
        {
            log("d3d12: setting up Xenia's Direct3D 12 GPU failed (see xenia-gpu.log); using the software renderer");
            gGraphics.reset();
            return false;
        }
        // Xenia's shader and pipeline storage on disk, so shaders translated and pipelines created in one
        // run are loaded at the start of the next instead of being made mid-race (each made pipeline is
        // a hitch). The title id only names the files.
        {
            auto cacheRoot = nfsc::files::DataDir() / "shader-cache";
            std::error_code ec;
            std::filesystem::create_directories(cacheRoot, ec);
            auto started = std::chrono::steady_clock::now();
            gGraphics->InitializeShaderStorage(cacheRoot, 0x454107DCu, true);
            log("d3d12: shader storage %s loaded in %.1f s", cacheRoot.string().c_str(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
        }
        gActive = true;
        std::thread(writePointerThread).detach();
        log("d3d12: Xenia's Direct3D 12 renderer is running");
        return true;
    }

    void SetInterruptCallback(uint32_t callback, uint32_t userData)
    {
        if (gGraphics) gGraphics->SetInterruptCallback(callback, userData);
    }

    void InitialiseRingBuffer(uint32_t address, uint32_t sizeLog2)
    {
        if (gGraphics) gGraphics->InitializeRingBuffer(address, sizeLog2);
    }

    void EnableReadPointerWriteBack(uint32_t address, uint32_t blockLog2)
    {
        if (gGraphics) gGraphics->EnableReadPointerWriteBack(address, blockLog2);
    }

    void Report()
    {
        static uint64_t lastCount = 0, lastNs = 0;
        if (!gActive || !gMemory) return;
        uint64_t count = gMemory->fault_count(), ns = gMemory->fault_nanoseconds();
        log("d3d12: %llu watched-memory faults in the last 10 s, %.0f ms handling them",
            (unsigned long long)(count - lastCount), double(ns - lastNs) / 1e6);
        log("d3d12: faults: %s", gMemory->FaultReport().c_str());
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
        HRESULT removed = S_OK;
        if (auto* provider = static_cast<xe::ui::d3d12::D3D12Provider*>(gGraphics ? gGraphics->provider() : nullptr))
            removed = provider->GetDevice()->GetDeviceRemovedReason();
        log("d3d12: device %s (0x%08lX), process private memory %.0f MB, host physical view %p",
            removed == S_OK ? "ok" : "REMOVED", (unsigned long)removed, double(pmc.PrivateUsage) / 1048576.0,
            (void*)nfsc::HostPhysicalView());
        namespace st = xe::nfsc_stats;
        log("d3d12: upload pages %llu (%.0f MB), readback buffers %.0f MB, textures %llu (%.0f MB)",
            (unsigned long long)st::upload_pages.load(), double(st::upload_page_bytes) / 1048576.0,
            double(st::readback_bytes) / 1048576.0, (unsigned long long)st::texture_count.load(),
            double(st::texture_bytes) / 1048576.0);
        // HeapSummary and HeapWalk lock the process heap: every thread that allocates waits for them
        // (a walk of a large heap froze the race for 0.3-2 s every report). Only with NFSC_HEAP_REPORT=1.
        static const bool heapReport = [] { const char* e = std::getenv("NFSC_HEAP_REPORT"); return e && *e == '1'; }();
        log("d3d12: pipelines %llu, shaders %llu", (unsigned long long)st::pipelines.load(),
            (unsigned long long)st::shaders.load());
        if (heapReport)
        {
        HEAP_SUMMARY heap{};
        heap.cb = sizeof(heap);
        HeapSummary(GetProcessHeap(), 0, &heap);
        log("d3d12: process heap %.0f MB allocated / %.0f MB committed",
            double(heap.cbAllocated) / 1048576.0, double(heap.cbCommitted) / 1048576.0);
        // Every 30 s: which block sizes grew in the process heap (to find a leak by its size).
        static int walks = 0;
        static std::unordered_map<size_t, uint64_t> lastCounts;
        if (walks++ % 3 == 0)
        {
            std::unordered_map<size_t, uint64_t> counts;
            HANDLE h = GetProcessHeap();
            if (HeapLock(h))
            {
                PROCESS_HEAP_ENTRY entry{};
                while (HeapWalk(h, &entry))
                    if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) counts[entry.cbData]++;
                HeapUnlock(h);
            }
            std::vector<std::pair<int64_t, size_t>> growth;
            for (auto& [size, n] : counts)
            {
                int64_t delta = int64_t(n) - int64_t(lastCounts.count(size) ? lastCounts[size] : 0);
                if (delta > 0) growth.push_back({ delta * int64_t(size), size });
            }
            std::sort(growth.begin(), growth.end(), [](auto& a, auto& b) { return a.first > b.first; });
            std::string text;
            for (size_t i = 0; i < growth.size() && i < 8; i++)
            {
                char buf[64];
                std::snprintf(buf, sizeof buf, " %zu B x +%lld", growth[i].second, (long long)(growth[i].first / int64_t(growth[i].second)));
                text += buf;
            }
            if (!lastCounts.empty()) log("d3d12: heap growth in 30 s:%s", text.c_str());
            nfsc::DumpAllocTraces();
            lastCounts = std::move(counts);
        }
        }  // heapReport
        // Time in the GPU paths that can stall a frame (per 10 s: total ms, calls, longest call).
        auto timer = [](const char* name, st::Timer& t) {
            uint64_t ns = t.ns.exchange(0), n = t.count.exchange(0), mx = t.max_ns.exchange(0);
            char buf[96];
            std::snprintf(buf, sizeof buf, " %s %.0f ms/%llu (max %.1f ms)", name, double(ns) / 1e6,
                          (unsigned long long)n, double(mx) / 1e6);
            return std::string(buf);
        };
        log("d3d12: stalls:%s%s%s%s", timer("gpu-wait", st::gpu_wait).c_str(), timer("tex-create", st::texture_create).c_str(),
            timer("tex-load", st::texture_load).c_str(), timer("resolve-wait", st::resolve_wait).c_str());
        lastCount = count; lastNs = ns;
    }

    void BeforeHostWrite(uint32_t guestAddress, uint32_t length)
    {
        // Physical memory views are 0xA0000000 and up; watched pages there must be released before the
        // host writes them other than with CPU stores (ReadFile would fail on a protected page).
        if (gActive && gMemory && guestAddress >= 0xA0000000u)
            gMemory->TriggerPhysicalWrite(guestAddress & 0x1FFFFFFF, length);
    }
#else
    bool Requested() { return false; }
    bool Active() { return false; }
    bool Start() { return false; }
    void SetInterruptCallback(uint32_t, uint32_t) {}
    void InitialiseRingBuffer(uint32_t, uint32_t) {}
    void EnableReadPointerWriteBack(uint32_t, uint32_t) {}
    void BeforeHostWrite(uint32_t, uint32_t) {}
    void Report() {}
#endif
}
