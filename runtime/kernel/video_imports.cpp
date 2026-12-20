// Video and console-settings imports: Vd* (video driver), XGetVideoMode and friends, ExGetXConfigSetting.
//
// The console is presented as a 720p, widescreen, NTSC, English, North American system.
#include <cstdlib>
#include "gpu.h"
#include "../render/render.h"
#include "../import_stats.h"
#include "guest.h"
#include "objects.h"
#include "../log.h"

#include <cstring>

using namespace nfsc;

namespace
{
    uint32_t floatBits(float f) { uint32_t b; std::memcpy(&b, &f, 4); return b; }
    void store16(uint32_t a, uint16_t v) { *guest::ptr<uint16_t>(a) = __builtin_bswap16(v); }

    // X_VIDEO_MODE: width, height, interlaced, widescreen, hi-def, refresh rate (float), video
    // standard (1 = NTSC), two flags, reserved. 0x30 bytes.
    void writeVideoMode(uint32_t out)
    {
        std::memset(guest::base() + out, 0, 0x30);
        guest::store32(out + 0x00, 1280);
        guest::store32(out + 0x04, 720);
        guest::store32(out + 0x08, 0);
        guest::store32(out + 0x0C, 1);
        guest::store32(out + 0x10, 1);
        guest::store32(out + 0x14, floatBits(60.0f));
        guest::store32(out + 0x18, 1);
        guest::store32(out + 0x1C, 0x4A);
        guest::store32(out + 0x20, 0x01);
    }
}

PPC_FUNC(__imp__VdQueryVideoMode)
{
    NFSC_IMPORT_CALL(VdQueryVideoMode);
    guest::setBase(base);
    writeVideoMode(ctx.r3.u32);
}

PPC_FUNC(__imp__XGetVideoMode)
{
    NFSC_IMPORT_CALL(XGetVideoMode);
    guest::setBase(base);
    writeVideoMode(ctx.r3.u32);
}

// Bit 0 widescreen, bit 1 720p or better.
PPC_FUNC(__imp__VdQueryVideoFlags) { NFSC_IMPORT_CALL(VdQueryVideoFlags); ctx.r3.u64 = 3; }

PPC_FUNC(__imp__VdInitializeEngines) { NFSC_IMPORT_CALL(VdInitializeEngines); ctx.r3.u64 = 1; }
PPC_FUNC(__imp__VdShutdownEngines) { NFSC_IMPORT_CALL(VdShutdownEngines); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdSetDisplayMode) { NFSC_IMPORT_CALL(VdSetDisplayMode); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdEnableDisableClockGating) { NFSC_IMPORT_CALL(VdEnableDisableClockGating); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdCallGraphicsNotificationRoutines) { NFSC_IMPORT_CALL(VdCallGraphicsNotificationRoutines); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdSetSystemCommandBufferGpuIdentifierAddress) { NFSC_IMPORT_CALL(VdSetSystemCommandBufferGpuIdentifierAddress); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdSetSystemCommandBuffer) { NFSC_IMPORT_CALL(VdSetSystemCommandBuffer); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdQuerySystemCommandBuffer) { NFSC_IMPORT_CALL(VdQuerySystemCommandBuffer); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdRetrainEDRAM) { NFSC_IMPORT_CALL(VdRetrainEDRAM); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdRetrainEDRAMWorker) { NFSC_IMPORT_CALL(VdRetrainEDRAMWorker); ctx.r3.u64 = 0; }
PPC_FUNC(__imp__VdIsHSIOTrainingSucceeded) { NFSC_IMPORT_CALL(VdIsHSIOTrainingSucceeded); ctx.r3.u64 = 1; }
PPC_FUNC(__imp__VdInitializeScalerCommandBuffer) { NFSC_IMPORT_CALL(VdInitializeScalerCommandBuffer); ctx.r3.u64 = 0; }

// void VdGetSystemCommandBuffer(void** Buffer, DWORD* Value)
PPC_FUNC(__imp__VdGetSystemCommandBuffer)
{
    NFSC_IMPORT_CALL(VdGetSystemCommandBuffer);
    guest::setBase(base);
    static uint32_t buffer = 0;
    if (!buffer) buffer = kernel::AllocateObject(0x100);
    if (ctx.r3.u32) guest::store32(ctx.r3.u32, buffer);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, 0xBEEF0001);
}

// DWORD VdPersistDisplay(DWORD Unknown, DWORD* Result)
PPC_FUNC(__imp__VdPersistDisplay)
{
    NFSC_IMPORT_CALL(VdPersistDisplay);
    guest::setBase(base);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, 0);
    ctx.r3.u64 = 1;
}

// void VdGetCurrentDisplayGamma(DWORD* Type, float* Power)
PPC_FUNC(__imp__VdGetCurrentDisplayGamma)
{
    NFSC_IMPORT_CALL(VdGetCurrentDisplayGamma);
    guest::setBase(base);
    if (ctx.r3.u32) guest::store32(ctx.r3.u32, 2);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, floatBits(2.22222233f));
}

// void VdGetCurrentDisplayInformation(X_DISPLAY_INFO* Info): front buffer and display size.
PPC_FUNC(__imp__VdGetCurrentDisplayInformation)
{
    NFSC_IMPORT_CALL(VdGetCurrentDisplayInformation);
    guest::setBase(base);
    uint32_t out = ctx.r3.u32;
    std::memset(base + out, 0, 0x58);
    store16(out + 0x00, 1280);  // front buffer width
    store16(out + 0x02, 720);   // front buffer height
    store16(out + 0x10, 1280);  // display width
    store16(out + 0x12, 720);   // display height
    guest::store32(out + 0x48, 1280);
    guest::store32(out + 0x4C, 720);
}

// void VdSetGraphicsInterruptCallback(void (*Callback)(DWORD Source, void* Context), void* Context)
PPC_FUNC(__imp__VdSetGraphicsInterruptCallback)
{
    NFSC_IMPORT_CALL(VdSetGraphicsInterruptCallback);
    gpu::SetInterruptCallback(ctx.r3.u32, ctx.r4.u32);
}

// void VdInitializeRingBuffer(void* Buffer, DWORD SizeLog2)
PPC_FUNC(__imp__VdInitializeRingBuffer)
{
    NFSC_IMPORT_CALL(VdInitializeRingBuffer);
    guest::setBase(base);
    gpu::InitialiseRingBuffer(ctx.r3.u32, ctx.r4.u32);
}

// void VdEnableRingBufferRPtrWriteBack(void* Address, DWORD BlockLog2)
PPC_FUNC(__imp__VdEnableRingBufferRPtrWriteBack)
{
    NFSC_IMPORT_CALL(VdEnableRingBufferRPtrWriteBack);
    gpu::EnableReadPointerWriteBack(ctx.r3.u32, ctx.r4.u32);
}

// void VdSwap(DWORD* Buffer, ...): the game reserves 64 dwords in its command buffer for the
// presentation packet. Without a renderer there's nothing to present, so they become one no-op
// packet, and the frame is counted.
PPC_FUNC(__imp__VdSwap)
{
    NFSC_IMPORT_CALL(VdSwap);
    guest::setBase(base);
    uint32_t buffer = ctx.r3.u32;
    static int logged = 0;
    if (logged++ < 3)
        log("VdSwap: buffer 0x%08X, fetch 0x%08X, front buffer ptr 0x%08X (-> 0x%08X), width ptr 0x%08X, height ptr 0x%08X",
            buffer, ctx.r4.u32, ctx.r8.u32, ctx.r8.u32 ? guest::load32(ctx.r8.u32) : 0, guest::load32(ctx.r1.u32 + 0x54),
            guest::load32(ctx.r1.u32 + 0x5C));
    if (buffer && gpu::d3d12::Active())
    {
        // Xenia's command processor: the front buffer's texture fetch constant into fetch constant 0
        // (a type-0 packet of 6 registers from SHADER_CONSTANT_FETCH_00_0 = 0x4800), then Xenia's swap
        // packet: 'SWAP', the front buffer's physical address, width, height; type-2 no-ops after it.
        uint32_t fetch = ctx.r4.u32;
        uint32_t front = ctx.r8.u32 ? guest::load32(ctx.r8.u32) : 0;
        uint32_t widthPtr = guest::load32(ctx.r1.u32 + 0x54), heightPtr = guest::load32(ctx.r1.u32 + 0x5C);
        uint32_t width = widthPtr ? guest::load32(widthPtr) : 1280, height = heightPtr ? guest::load32(heightPtr) : 720;
        uint32_t words[6];
        for (int i = 0; i < 6; i++) words[i] = fetch ? guest::load32(fetch + i * 4) : 0;
        uint32_t physical = front & 0x1FFFFFFF;
        words[1] = (words[1] & 0xFFFu) | (physical & ~0xFFFu);  // base address: physical, in 4 KB units
        uint32_t i = 0;
        guest::store32(buffer + 4 * i++, (0u << 30) | ((6u - 1) << 16) | 0x4800u);
        for (uint32_t w : words) guest::store32(buffer + 4 * i++, w);
        guest::store32(buffer + 4 * i++, 0xC0000000u | ((4u - 1) << 16) | (gpu::kSwapOpcode << 8));
        guest::store32(buffer + 4 * i++, 0x53574150);  // 'SWAP'
        guest::store32(buffer + 4 * i++, physical);
        guest::store32(buffer + 4 * i++, width);
        guest::store32(buffer + 4 * i++, height);
        for (; i < 64; i++) guest::store32(buffer + 4 * i, 0x80000000u);  // type-2 no-op
        // The window normally shows the renderer's own swap texture (gpu_d3d12.cpp); the front
        // buffer in guest memory can be shown instead for comparison.
        static const bool guestFrontBuffer = std::getenv("NFSC_GUEST_FRONTBUFFER") != nullptr;
        if (guestFrontBuffer) render::SaveGuestFrontBuffer(physical, width, height, words[1] & 0x3F);
    }
    else if (buffer)
    {
        // A swap marker for the command processor (as Xenia does): type 3 packet with 63 data dwords,
        // "SWAP", then the front buffer's physical address, width and height. The frame is presented
        // when the GPU reaches it, after everything before it has been drawn.
        uint32_t front = ctx.r8.u32 ? guest::load32(ctx.r8.u32) : 0;
        uint32_t widthPtr = guest::load32(ctx.r1.u32 + 0x54), heightPtr = guest::load32(ctx.r1.u32 + 0x5C);
        uint32_t width = widthPtr ? guest::load32(widthPtr) : 1280, height = heightPtr ? guest::load32(heightPtr) : 720;
        guest::store32(buffer, 0xC0000000u | (62u << 16) | (gpu::kSwapOpcode << 8));
        guest::store32(buffer + 4, 0x53574150);  // 'SWAP'
        guest::store32(buffer + 8, front & 0x1FFFFFFF);
        guest::store32(buffer + 12, width);
        guest::store32(buffer + 16, height);
        for (uint32_t i = 5; i < 64; i++)
            guest::store32(buffer + i * 4, 0);
    }
    gpu::OnSwap();
    ctx.r3.u64 = 0;
}

// ---- Console settings ----

// DWORD XGetAVPack(): 6 = HDMI.
PPC_FUNC(__imp__XGetAVPack) { NFSC_IMPORT_CALL(XGetAVPack); ctx.r3.u64 = 6; }
// DWORD XGetGameRegion(): North America.
PPC_FUNC(__imp__XGetGameRegion) { NFSC_IMPORT_CALL(XGetGameRegion); ctx.r3.u64 = 0x00FF; }
// DWORD XGetLanguage(): 1 = English.
PPC_FUNC(__imp__XGetLanguage) { NFSC_IMPORT_CALL(XGetLanguage); ctx.r3.u64 = 1; }

// NTSTATUS ExGetXConfigSetting(WORD Category, WORD Setting, void* Buffer, WORD Size, WORD* RequiredSize)
// Known settings get real values; anything else reads as zeros, which means "default" for most.
PPC_FUNC(__imp__ExGetXConfigSetting)
{
    NFSC_IMPORT_CALL(ExGetXConfigSetting);
    guest::setBase(base);
    uint16_t category = ctx.r3.u16, setting = ctx.r4.u16;
    uint32_t buffer = ctx.r5.u32, size = ctx.r6.u16, required = ctx.r7.u32;
    uint32_t value = 0, valueSize = 4;
    bool known = true;
    if (category == 3 && setting == 9) value = 1;                 // user: language (English)
    else if (category == 3 && setting == 10) value = 0x00040000;  // user: video flags (widescreen)
    else if (category == 3 && setting == 0x0E) value = 0x00000000;  // user: retail flags
    else if (category == 2 && setting == 4) value = 0x00000001;   // console: AV region (NTSC-M)
    else known = false;

    if (buffer && size)
    {
        std::memset(base + buffer, 0, size);
        if (known && size >= 4) guest::store32(buffer, value);
    }
    if (required) store16(required, uint16_t(known ? valueSize : size));
    if (!known)
    {
        static int logged = 0;
        if (logged++ < 10) log("ExGetXConfigSetting(%u, %u): not known, returning zeros", category, setting);
    }
    ctx.r3.u64 = 0;
}
