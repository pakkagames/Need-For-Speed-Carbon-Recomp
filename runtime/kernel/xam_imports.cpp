// XAM imports: controller input, sign-in, notifications, launch data.
//
// One controller is presented as connected on port 0, with nothing pressed. No user is signed in.
// Notification listeners are real (waitable) objects, but no notifications are ever posted.
#include "guest.h"
#include "objects.h"
#include "../log.h"

#include <atomic>
#include <cstring>

using namespace nfsc;

namespace
{
    constexpr uint32_t kErrorSuccess = 0;
    constexpr uint32_t kErrorDeviceNotConnected = 0x48F;
    constexpr uint32_t kErrorNotFound = 0x490;
    constexpr uint32_t kErrorEmpty = 0x10D2;

    std::atomic<uint32_t> gPacketNumber{1};

    void zero(uint32_t address, uint32_t size) { std::memset(guest::ptr<uint8_t>(address), 0, size); }
    bool padConnected(uint32_t user) { return user == 0 || user == 0xFF; }
}

// XamInputGetCapabilities(user, flags, XINPUT_CAPABILITIES* out): Type, SubType, Flags, gamepad, vibration.
PPC_FUNC(__imp__XamInputGetCapabilities)
{
    uint32_t user = ctx.r3.u32, out = ctx.r5.u32;
    if (!padConnected(user)) { ctx.r3.u64 = kErrorDeviceNotConnected; return; }
    if (out)
    {
        zero(out, 20);
        *guest::ptr<uint8_t>(out + 0) = 1;  // XINPUT_DEVTYPE_GAMEPAD
        *guest::ptr<uint8_t>(out + 1) = 1;  // XINPUT_DEVSUBTYPE_GAMEPAD
        // Report every button and axis as present.
        guest::store32(out + 4, 0xFFFFFFFF);
        guest::store32(out + 8, 0xFFFFFFFF);
        guest::store32(out + 12, 0xFFFFFFFF);
        guest::store32(out + 16, 0xFFFFFFFF);
    }
    ctx.r3.u64 = kErrorSuccess;
}

// XamInputGetState(user, flags, XINPUT_STATE* out): packet number, then a neutral gamepad.
PPC_FUNC(__imp__XamInputGetState)
{
    uint32_t user = ctx.r3.u32, out = ctx.r5.u32;
    if (!padConnected(user)) { ctx.r3.u64 = kErrorDeviceNotConnected; return; }
    if (out)
    {
        zero(out, 16);
        guest::store32(out, gPacketNumber.load());
    }
    ctx.r3.u64 = kErrorSuccess;
}

PPC_FUNC(__imp__XamInputSetState)
{
    ctx.r3.u64 = padConnected(ctx.r3.u32) ? kErrorSuccess : kErrorDeviceNotConnected;
}

// XamInputGetKeystrokeEx(user*, flags, XINPUT_KEYSTROKE* out): nothing is ever pressed.
PPC_FUNC(__imp__XamInputGetKeystrokeEx)
{
    ctx.r3.u64 = kErrorEmpty;
}

PPC_FUNC(__imp__XamInputGetKeystroke)
{
    ctx.r3.u64 = kErrorEmpty;
}

// XamUserGetSigninState(user): 0 = not signed in.
PPC_FUNC(__imp__XamUserGetSigninState) { ctx.r3.u64 = 0; }

// XamNotifyCreateListener(areas): a manual-reset event the game can wait on; never signalled.
PPC_FUNC(__imp__XamNotifyCreateListener)
{
    uint64_t areas = ctx.r3.u64;
    uint32_t object = kernel::AllocateObject(0x20);
    kernel::InitialiseHeader(object, kernel::EventNotification, 0);
    ctx.r3.u64 = kernel::CreateHandle(object);
    log("xam: notification listener 0x%08X created for areas 0x%llX", ctx.r3.u32, (unsigned long long)areas);
}

// XNotifyGetNext(listener, id, *id, *param): FALSE, no notification waiting.
PPC_FUNC(__imp__XNotifyGetNext) { ctx.r3.u64 = 0; }

// XamLoaderGetLaunchDataSize(*size): there is no launch data.
PPC_FUNC(__imp__XamLoaderGetLaunchDataSize)
{
    if (ctx.r3.u32) guest::store32(ctx.r3.u32, 0);
    ctx.r3.u64 = kErrorNotFound;
}

PPC_FUNC(__imp__XamLoaderGetLaunchData) { ctx.r3.u64 = kErrorNotFound; }

// XamGetSystemVersion: a late 2.0 dashboard.
PPC_FUNC(__imp__XamGetSystemVersion) { ctx.r3.u64 = 0x20096B00; }
