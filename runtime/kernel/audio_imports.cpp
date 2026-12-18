// Audio imports: XMA decoder contexts and the XAudio render driver.
//
// Silent for now. XMA contexts are real blocks of guest memory (the game writes to them), but no
// decoding happens: input buffers are reported as consumed and output stays empty. The render
// driver calls the game's frame callback at the hardware rate and drops the frames it gets. Real audio needs an XMA decoder (e.g. FFmpeg's) and a
// host audio backend.
#include "guest.h"
#include "objects.h"
#include "../log.h"

#include "threads.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

using namespace nfsc;

namespace
{
    constexpr uint32_t kXmaContextSize = 0x40;  // XMA_CONTEXT_DATA on the console
}

// DWORD XMACreateContext(XMA_CONTEXT** Context)
PPC_FUNC(__imp__XMACreateContext)
{
    guest::setBase(base);
    uint32_t context = kernel::AllocateObject(kXmaContextSize);
    guest::store32(ctx.r3.u32, context);
    ctx.r3.u64 = 0;
}

// DWORD XMAInitializeContext(XMA_CONTEXT* Context, XMA_CONTEXT_INIT* Init)
PPC_FUNC(__imp__XMAInitializeContext)
{
    std::memset(base + ctx.r3.u32, 0, kXmaContextSize);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XMAReleaseContext) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMAEnableContext) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMADisableContext) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetInputBuffer0) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetInputBuffer1) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetInputBuffer0Valid) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetInputBuffer1Valid) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetOutputBufferValid) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMASetOutputBufferReadOffset) { ctx.r3.u64 = 0; }
// Input buffers look consumed straight away, so the game keeps feeding (and not waiting on) them.
PPC_FUNC(__imp__XMAIsInputBuffer0Valid) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMAIsInputBuffer1Valid) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMAIsOutputBufferValid) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMAGetOutputBufferReadOffset) { ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XMAGetOutputBufferWriteOffset) { ctx.r3.u64 = 0; }

namespace
{
    // The console's audio hardware asks for a new frame of 256 samples at 48 kHz (187.5 times a
    // second) by calling the client's callback. The game's audio engine paces itself on those calls,
    // so they have to happen even though the frames it submits are thrown away for now.
    std::atomic<uint32_t> gAudioCallback{0}, gAudioCallbackArg{0};
    std::atomic<uint64_t> gAudioCallbacks{0};

    void audioThread()
    {
        static PPCContext ctx;
        kernel::GuestThread thread = kernel::SetupThread(ctx, 0x10000);
        kernel::BindCurrentThread(thread, &ctx);
        uint8_t* base = guest::base();
        using clock = std::chrono::steady_clock;
        auto next = clock::now();
        const auto period = std::chrono::microseconds(5333);  // 256 / 48000 s
        for (;;)
        {
            next += period;
            std::this_thread::sleep_until(next);
            if (clock::now() - next > std::chrono::milliseconds(100))
                next = clock::now();  // fell far behind (e.g. a breakpoint): don't try to catch up
            uint32_t address = gAudioCallback.load();
            if (!address) continue;
            PPCFunc* callback = PPC_LOOKUP_FUNC(base, address);
            if (!callback)
            {
                static bool warned = false;
                if (!warned) { warned = true; log("audio: no recompiled function at callback 0x%08X", address); }
                continue;
            }
            if (gAudioCallbacks == 0)
                log("audio: calling the frame callback for the first time");
            ctx.r3.u64 = gAudioCallbackArg;
            callback(ctx, base);
            if (++gAudioCallbacks == 1)
                log("audio: first frame callback done");
        }
    }
}

// DWORD XAudioRegisterRenderDriverClient(XAUDIO_CALLBACK* Callback, XAUDIO_DRIVER** Driver)
// XAUDIO_CALLBACK: { function, argument }.
PPC_FUNC(__imp__XAudioRegisterRenderDriverClient)
{
    guest::setBase(base);
    static uint32_t driver = 0;
    if (!driver) driver = kernel::AllocateObject(0x20);
    guest::store32(ctx.r4.u32, driver);
    gAudioCallbackArg = guest::load32(ctx.r3.u32 + 4);
    gAudioCallback = guest::load32(ctx.r3.u32);
    log("audio: render driver registered (silent): callback 0x%08X, argument 0x%08X", gAudioCallback.load(), gAudioCallbackArg.load());
    static std::once_flag started;
    std::call_once(started, [] { std::thread(audioThread).detach(); });
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XAudioUnregisterRenderDriverClient) { gAudioCallback = 0; ctx.r3.u64 = 0; }
PPC_FUNC(__imp__XAudioSubmitRenderDriverFrame) { ctx.r3.u64 = 0; }

// Volumes: full volume for every category, nothing changed.
PPC_FUNC(__imp__XAudioGetVoiceCategoryVolume)
{
    guest::setBase(base);
    float one = 1.0f;
    uint32_t bits;
    std::memcpy(&bits, &one, 4);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, bits);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XAudioGetVoiceCategoryVolumeChangeMask)
{
    guest::setBase(base);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, 0);
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XAudioQueryDriverPerformance)
{
    ctx.r3.u64 = 0;
}
