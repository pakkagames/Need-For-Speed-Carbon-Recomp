// Audio imports: XMA decoder contexts and the XAudio render driver.
//
// Silent for now. XMA contexts are real blocks of guest memory (the game writes to them), but no
// decoding happens: input buffers are reported as consumed and output stays empty. The render
// driver accepts frames and drops them. Real audio needs an XMA decoder (e.g. FFmpeg's) and a
// host audio backend.
#include "guest.h"
#include "objects.h"
#include "../log.h"

#include <cstring>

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

// DWORD XAudioRegisterRenderDriverClient(XAUDIO_CALLBACK* Callback, XAUDIO_DRIVER** Driver)
// The callback (which the console calls every audio frame) isn't called yet.
PPC_FUNC(__imp__XAudioRegisterRenderDriverClient)
{
    guest::setBase(base);
    static uint32_t driver = 0;
    if (!driver) driver = kernel::AllocateObject(0x20);
    guest::store32(ctx.r4.u32, driver);
    log("audio: render driver registered (silent; callback 0x%08X not called yet)", guest::load32(ctx.r3.u32));
    ctx.r3.u64 = 0;
}

PPC_FUNC(__imp__XAudioUnregisterRenderDriverClient) { ctx.r3.u64 = 0; }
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
