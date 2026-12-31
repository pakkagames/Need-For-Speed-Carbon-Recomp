// The Direct3D 12 renderer: Xenia's GPU backend (third_party/xenia-gpu) driven by the game's command
// buffer. Chosen with NFSC_GPU=d3d12; the software command processor and renderer are used otherwise.
//
// The runtime still owns the things the console's kernel does: the Vd* imports forward the ring buffer
// setup here, interrupts go to the game's callback through the runtime's interrupt thread, and GPU
// registers the CPU writes (it writes them as plain memory) are passed on: only CP_RB_WPTR matters.

#include "gpu.h"
#include "xenia/gpu/gpu_flags.h"
#include "../render/settings.h"

// Defined in Xenia's texture_cache.cc (no header declares them).
DECLARE_int32(draw_resolution_scale_x);
DECLARE_int32(draw_resolution_scale_y);
#include "thread_cpu.h"

#include <atomic>
#include <cstdio>
#include <algorithm>
#include <string>
#include <vector>
#include <unordered_map>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <thread>
#include <immintrin.h>

#include "guest.h"
#include "../render/render.h"
#include "../log.h"
#include "files.h"
#include "../audio_out.h"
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
        //
        // A sleep here lasts 1-3 ms on Windows whatever is asked for, and the game waits for the GPU's
        // fences in a spin loop (sub_826E0250), so every kick of the ring waited that long before Xenia
        // saw it: in free roam the main thread spent about 40% of its time in that loop. Within
        // NFSC_WPTR_SPIN_US (default 3000) of the last change the pointer is polled without sleeping
        // (pause hints and yields); after that, back to sleeping. 0 = always sleep (the old way).
        void writePointerThread()
        {
            nfsc::kernel::NameHostThread(L"gpu-wptr");
            constexpr uint32_t CP_RB_WPTR = 0x01C5;
            static const int spinUs = [] { const char* e = std::getenv("NFSC_WPTR_SPIN_US"); return e ? std::atoi(e) : 3000; }();
            using clock = std::chrono::steady_clock;
            auto lastChange = clock::now();
            uint32_t last = 0;
            while (gActive)
            {
                uint32_t value = Register(CP_RB_WPTR);
                if (value != last)
                {
                    last = value;
                    lastChange = clock::now();
                    // Through the MMIO callback GraphicsSystem registered (its WriteRegister is protected).
                    if (auto write = gMemory->mmio_write_callback())
                        write(nullptr, gMemory->mmio_context(), kRegisterBase + CP_RB_WPTR * 4, value);
                    continue;
                }
                if (spinUs > 0 && clock::now() - lastChange < std::chrono::microseconds(spinUs))
                {
                    for (int i = 0; i < 64; i++) _mm_pause();
                    SwitchToThread();
                    continue;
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

    // Frames from Xenia's swap readback are copied here and shown by a thread of their own: converting
    // and showing them on Xenia's command thread held up its GPU work (1440p ran at 30 fps that way).
    // The newest frame wins; one the presenter hasn't got to yet is replaced.
    namespace
    {
        std::mutex gFrameLock;
        std::condition_variable gFrameReady;
        std::vector<uint8_t> gPendingFrame, gPresentFrame;
        uint32_t gPendingW = 0, gPendingH = 0, gPendingPitch = 0, gPendingFormat = 0;
        bool gHavePending = false;

        void presentThread()
        {
            nfsc::kernel::NameHostThread(L"present");
            for (;;)
            {
                uint32_t w, h, pitch, format;
                {
                    std::unique_lock l(gFrameLock);
                    gFrameReady.wait(l, [] { return gHavePending; });
                    std::swap(gPendingFrame, gPresentFrame);
                    w = gPendingW; h = gPendingH; pitch = gPendingPitch; format = gPendingFormat;
                    gHavePending = false;
                }
                render::ShowHostFrame(gPresentFrame.data(), w, h, pitch, format);
            }
        }

        void queueHostFrame(const void* data, uint32_t width, uint32_t height, uint32_t pitch, uint32_t format)
        {
            static std::once_flag started;
            std::call_once(started, [] { std::thread(presentThread).detach(); });
            std::lock_guard l(gFrameLock);
            size_t bytes = size_t(pitch) * height;
            if (gPendingFrame.size() < bytes) gPendingFrame.resize(bytes);
            std::memcpy(gPendingFrame.data(), data, bytes);
            gPendingW = width; gPendingH = height; gPendingPitch = pitch; gPendingFormat = format;
            gHavePending = true;
            gFrameReady.notify_one();
        }
    }

    bool Start()
    {
        if (gActive) return true;
        if (!Requested()) return false;
        // Xenia's log goes to its own file next to nfsc's.
        if (const char* dir = std::getenv("NFSC_DATA_DIR"))
            cvars::log_file = std::filesystem::path(dir) / "xenia-gpu.log";
        cvars::log_to_stdout = false;
        // NFSC_FPS_LIMIT=30: Xenia's vblank rate (its framerate_limit), for comparing the game at the
        // console's 30 fps (the cutscene camera looked jittery at 60). Default 60.
        if (const char* f = std::getenv("NFSC_FPS_LIMIT"); f && std::atoi(f) > 0)
        {
            cvars::framerate_limit = uint64_t(std::atoi(f));
            log("d3d12: vblanks at %d Hz (NFSC_FPS_LIMIT)", std::atoi(f));
        }
        // Options > Video > Advanced (render/settings.h): resolution and texture filtering are read here, once.
        {
            nfsc::settings::Graphics g = nfsc::settings::Get();
            if (!std::getenv("NFSC_RESOLUTION_SCALE"))
                cvars::draw_resolution_scale_x = cvars::draw_resolution_scale_y = g.resolutionScale;
            else
                cvars::draw_resolution_scale_x = cvars::draw_resolution_scale_y = std::atoi(std::getenv("NFSC_RESOLUTION_SCALE"));
            cvars::anisotropic_override = g.anisotropic;
            nfsc::settings::MarkStarted();
        }
        xe::InitializeLogging("nfsc");
        if (!xe::gpu::d3d12::D3D12GraphicsSystem::IsAvailable())
        {
            log("d3d12: Direct3D 12 is not available; using the software renderer");
            return false;
        }
        // Resolves are not copied back to guest memory (Xenia's "none"): Carbon doesn't read its render
        // targets with the CPU, and "full" made Xenia's command processor wait for the GPU at every
        // resolve while the game spun on its fence (free roam about 45 fps with full, 55 with none;
        // menus, races, HUD, mirror and pause blur look the same). NFSC_READBACK_RESOLVE=full or fast
        // brings it back; NFSC_GUEST_FRONTBUFFER (frames shown from guest memory) needs full.
        // Default "auto": "none", except for resolves into memory the CPU has written over GPU-written
        // data (Xenia then uploads that memory again from the CPU's old copy: patches of a stale frame
        // flashed in the pause-menu background). Those go through "full" (see nfsc_stats.h).
        const char* readback = std::getenv("NFSC_READBACK_RESOLVE");
        const char* mode = readback && *readback ? readback : (std::getenv("NFSC_GUEST_FRONTBUFFER") ? "full" : "auto");
        xe::nfsc_stats::readback_auto = std::string(mode) == "auto";
        xe::gpu::SetReadbackResolveMode(xe::nfsc_stats::readback_auto ? "none" : mode);
        log("d3d12: resolve readback %s", mode);
        // Occlusion queries (light and glow visibility) answered from the GPU's real counts ("strict"):
        // Xenia's "fast" answers from a cache when the count isn't back yet, which can switch a light on and
        // off between frames. Free roam ran at the same fps with strict (59.5-59.8). NFSC_OCCLUSION_QUERY=
        // fake|fast|fast-alt|strict chooses another.
        {
            const char* zpd = std::getenv("NFSC_OCCLUSION_QUERY");
            const char* zpdMode = zpd && *zpd ? zpd : "strict";
            xe::gpu::SetZPDMode(zpdMode);
            log("d3d12: occlusion queries %s", zpdMode);
        }
        gMemory = std::make_unique<xe::Memory>(guest::base(), std::getenv("NFSC_GPU_PROTECTED_VIEW") ? nullptr : nfsc::HostPhysicalView());
        gProcessor = std::make_unique<xe::cpu::Processor>(gMemory.get());
        gKernel = std::make_unique<xe::kernel::KernelState>(gMemory.get(), onInterrupt, nullptr);
        // While Xenia presents directly, a frame is still read back every NFSC_READBACK_INTERVAL frames
        // (default 4: menu detection, screenshots, photos).
        if (const char* e = std::getenv("NFSC_READBACK_INTERVAL"); e && std::atoi(e) > 0)
            xe::nfsc_stats::readback_interval = std::atoi(e);
        // NFSC_NO_DISPLAY=1 (a test): no swap readback and nothing shown, to measure the display path.
        if (!std::getenv("NFSC_GUEST_FRONTBUFFER") && !std::getenv("NFSC_NO_DISPLAY"))
            xe::nfsc_stats::swap_output = [](const void* data, uint32_t width, uint32_t height, uint32_t pitch,
                                             uint32_t format) { queueHostFrame(data, width, height, pitch, format); };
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
        if (st::cpu_over_gpu_pages || st::auto_readbacks)
            log("d3d12: CPU writes over GPU-written pages %llu, auto readbacks %llu",
                (unsigned long long)st::cpu_over_gpu_pages.load(), (unsigned long long)st::auto_readbacks.load());
        // HeapSummary and HeapWalk lock the process heap: every thread that allocates waits for them
        // (a walk of a large heap froze the race for 0.3-2 s every report). Only with NFSC_HEAP_REPORT=1.
        static const bool heapReport = [] { const char* e = std::getenv("NFSC_HEAP_REPORT"); return e && *e == '1'; }();
        log("d3d12: pipelines %llu, shaders %llu", (unsigned long long)st::pipelines.load(),
            (unsigned long long)st::shaders.load());
        nfsc::audio::Report();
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
