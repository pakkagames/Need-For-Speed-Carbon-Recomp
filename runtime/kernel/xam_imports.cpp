// XAM imports: controller input, sign-in, notifications, launch data.
//
// One controller is presented as connected on port 0. Its buttons come from the keyboard (Windows) and
// from NFSC_AUTO_INPUT, a test script of timed presses. No user is signed in.
// Notification listeners are real (waitable) objects, but no notifications are ever posted.
#include "guest.h"
#include "../import_stats.h"
#include "objects.h"
#include "../log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xinput.h>
#endif

using namespace nfsc;

namespace nfsc::input { std::atomic<bool> gPhotoRequest{ false }; }
// The XInput slot of the controller in use (-1: none yet), for rumble.
static std::atomic<int> gXInputUser{ -1 };
#include "../render/video_menu.h"

namespace
{
    constexpr uint32_t kErrorSuccess = 0;
    constexpr uint32_t kErrorDeviceNotConnected = 0x48F;
    constexpr uint32_t kErrorNotFound = 0x490;
    constexpr uint32_t kErrorEmpty = 0x10D2;


    // XINPUT_GAMEPAD button bits.
    enum : uint16_t
    {
        kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
        kLB = 0x0100, kRB = 0x0200, kA = 0x1000, kB = 0x2000, kX = 0x4000, kY = 0x8000,
    };

    struct Pad
    {
        uint16_t buttons = 0;
        uint8_t leftTrigger = 0, rightTrigger = 0;
        int16_t lx = 0, ly = 0, rx = 0, ry = 0;
        bool operator==(const Pad& o) const
        {
            return buttons == o.buttons && leftTrigger == o.leftTrigger && rightTrigger == o.rightTrigger && lx == o.lx &&
                   ly == o.ly && rx == o.rx && ry == o.ry;
        }
    };

    // NFSC_AUTO_INPUT="start@20,a@30,down@31": press a button at each time (seconds after start). A press
    // is held for at least 0.2 s and until the game has read the controller 4 times during it, so a game
    // slowed down by the software renderer still sees it.
    // Also gas, brake (triggers) and steerleft, steerright (left stick), lookleft, lookright (right stick), and "+seconds" to hold a press
    // for that long: "gas@300+20".
    enum class PressKind { Button, Gas, Brake, SteerLeft, SteerRight, LookLeft, LookRight };
    struct Press { uint16_t button; double at; int reads = 0; bool done = false; PressKind kind = PressKind::Button; double hold = 0; };
    std::vector<Press>& autoPresses()
    {
        static std::vector<Press> presses = [] {
            std::vector<Press> out;
            const char* text = std::getenv("NFSC_AUTO_INPUT");
            if (!text) return out;
            struct { const char* name; uint16_t bit; } names[] = {
                {"up", kUp}, {"down", kDown}, {"left", kLeft}, {"right", kRight}, {"start", kStart}, {"back", kBack},
                {"lb", kLB}, {"rb", kRB}, {"a", kA}, {"b", kB}, {"x", kX}, {"y", kY} };
            std::string all = text;
            size_t pos = 0;
            while (pos < all.size())
            {
                size_t comma = all.find(',', pos);
                std::string item = all.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                size_t at = item.find('@');
                if (at != std::string::npos)
                {
                    std::string name = item.substr(0, at);
                    double when = std::atof(item.c_str() + at + 1), hold = 0;
                    if (size_t plus = item.find('+', at); plus != std::string::npos) hold = std::atof(item.c_str() + plus + 1);
                    for (auto& n : names)
                        if (name == n.name) { Press p{ n.bit, when }; p.hold = hold; out.push_back(p); }
                    struct { const char* name; PressKind kind; } analog[] = {
                        {"gas", PressKind::Gas}, {"brake", PressKind::Brake}, {"steerleft", PressKind::SteerLeft}, {"steerright", PressKind::SteerRight},
                        {"lookleft", PressKind::LookLeft}, {"lookright", PressKind::LookRight} };
                    for (auto& a : analog)
                        if (name == a.name) { Press p{ 0, when }; p.kind = a.kind; p.hold = hold; out.push_back(p); }
                }
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            log("input: %zu scripted presses", out.size());
            return out;
        }();
        return presses;
    }

    double secondsSinceStart()
    {
        static auto start = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    Pad readPad()
    {
        Pad pad;
        double now = secondsSinceStart();
        static std::mutex pressLock;
        {
            std::lock_guard lock(pressLock);
            for (auto& p : autoPresses())
            {
                if (p.done || now < p.at) continue;
                switch (p.kind)
                {
                case PressKind::Button: pad.buttons |= p.button; break;
                case PressKind::Gas: pad.rightTrigger = 255; break;
                case PressKind::Brake: pad.leftTrigger = 255; break;
                case PressKind::SteerLeft: pad.lx = -32767; break;
                case PressKind::SteerRight: pad.lx = 32767; break;
                case PressKind::LookLeft: pad.rx = -32767; break;
                case PressKind::LookRight: pad.rx = 32767; break;
                }
                if (++p.reads >= 4 && now >= p.at + std::max(0.2, p.hold)) p.done = true;
            }
        }
#if defined(_WIN32)
        // Keyboard: arrows = d-pad, Enter = Start, Esc/Backspace = Back, Space = A, Ctrl = B, X = X, Y = Y,
        // Q/E = shoulder buttons, W/S = accelerate/brake (triggers), A/D = steer (left stick),
        // I/J/K/L = right stick (the camera: photo mode's rotate, looking around).
        auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
        if (down(VK_UP)) pad.buttons |= kUp;
        if (down(VK_DOWN)) pad.buttons |= kDown;
        if (down(VK_LEFT)) pad.buttons |= kLeft;
        if (down(VK_RIGHT)) pad.buttons |= kRight;
        if (down(VK_RETURN)) pad.buttons |= kStart;
        if (down(VK_ESCAPE) || down(VK_BACK)) pad.buttons |= kBack;
        if (down(VK_SPACE)) pad.buttons |= kA;
        if (down(VK_CONTROL)) pad.buttons |= kB;
        if (down('X')) pad.buttons |= kX;
        if (down('Y')) pad.buttons |= kY;
        if (down('Q')) pad.buttons |= kLB;
        if (down('E')) pad.buttons |= kRB;
        if (down('W')) pad.rightTrigger = 255;
        if (down('S')) pad.leftTrigger = 255;
        if (down('A')) pad.lx = -32767;
        if (down('D')) pad.lx = 32767;
        if (down('J')) pad.rx = -32767;
        if (down('L')) pad.rx = 32767;
        if (down('I')) pad.ry = 32767;
        if (down('K')) pad.ry = -32767;
        // A controller on the PC (XInput, the first one connected), on top of the keyboard.
        {
            static auto getState = [] {
                using Fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
                HMODULE lib = LoadLibraryW(L"xinput1_4.dll");
                if (!lib) lib = LoadLibraryW(L"xinput9_1_0.dll");
                return lib ? reinterpret_cast<Fn>(GetProcAddress(lib, "XInputGetState")) : Fn(nullptr);
            }();
            XINPUT_STATE state{};
            for (DWORD user = 0; getState && user < 4; user++)
                if (getState(user, &state) == ERROR_SUCCESS)
                {
                    gXInputUser = int(user);
                    const XINPUT_GAMEPAD& g = state.Gamepad;
                    pad.buttons |= g.wButtons;
                    pad.leftTrigger = std::max(pad.leftTrigger, g.bLeftTrigger);
                    pad.rightTrigger = std::max(pad.rightTrigger, g.bRightTrigger);
                    if (std::abs(g.sThumbLX) > XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) pad.lx = g.sThumbLX;
                    if (std::abs(g.sThumbLY) > XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) pad.ly = g.sThumbLY;
                    if (std::abs(g.sThumbRX) > XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE) pad.rx = g.sThumbRX;
                    if (std::abs(g.sThumbRY) > XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE) pad.ry = g.sThumbRY;
                    break;
                }
        }
        // Save a photo (the frame on screen, to nfsc-data/photos): F12, or LB + Y on a controller (hold LB, press Y). The
        // game's own "Take Photo" only uploads to NeedforSpeed.com, which needs Xbox Live. LB + Y is
        // kept from the game, so it doesn't open the "You must Sign In" message.
        {
            bool combo = (pad.buttons & kLB) && (pad.buttons & kY);
            if (combo) pad.buttons &= uint16_t(~(kLB | kY));
            static bool wasDown = false;
            bool isDown = combo || down(VK_F12);
            if (isDown && !wasDown) nfsc::input::gPhotoRequest = true;
            wasDown = isDown;
        }
        // Options > Video > Advanced (render/video_menu.cpp): while it's open the game gets no input.
        if (nfsc::videomenu::FilterPad(pad.buttons, pad.lx, pad.ly, down(VK_F10), down(VK_F9)))
        {
            pad.buttons = 0;
            pad.lx = pad.ly = pad.rx = pad.ry = 0;
            pad.leftTrigger = pad.rightTrigger = 0;
        }
#endif
        return pad;
    }

    // The current state, with a packet number that changes whenever the state does.
    std::mutex gPadLock;
    Pad gLastPad;
    uint32_t gPacket = 1;
    uint16_t gKeystrokeButtons = 0;  // buttons already reported as pressed through keystrokes

    Pad currentPad(uint32_t* packet)
    {
        Pad pad = readPad();
        std::lock_guard lock(gPadLock);
        if (!(pad == gLastPad))
        {
            gLastPad = pad;
            gPacket++;
            if (pad.buttons) log("input: buttons 0x%04X", pad.buttons);
        }
        if (packet) *packet = gPacket;
        return pad;
    }

    void zero(uint32_t address, uint32_t size) { std::memset(guest::ptr<uint8_t>(address), 0, size); }
    bool padConnected(uint32_t user) { return user == 0 || user == 0xFF; }
}

// XamInputGetCapabilities(user, flags, XINPUT_CAPABILITIES* out): Type, SubType, Flags, gamepad, vibration.
PPC_FUNC(__imp__XamInputGetCapabilities)
{
    NFSC_IMPORT_CALL(XamInputGetCapabilities);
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
    NFSC_IMPORT_CALL(XamInputGetState);
    uint32_t user = ctx.r3.u32, out = ctx.r5.u32;
    if (!padConnected(user)) { ctx.r3.u64 = kErrorDeviceNotConnected; return; }
    if (out)
    {
        uint32_t packet;
        Pad pad = currentPad(&packet);
        zero(out, 16);
        guest::store32(out, packet);
        auto store16 = [](uint32_t a, uint16_t v) { *guest::ptr<uint16_t>(a) = __builtin_bswap16(v); };
        store16(out + 4, pad.buttons);
        *guest::ptr<uint8_t>(out + 6) = pad.leftTrigger;
        *guest::ptr<uint8_t>(out + 7) = pad.rightTrigger;
        store16(out + 8, uint16_t(pad.lx));
        store16(out + 10, uint16_t(pad.ly));
        store16(out + 12, uint16_t(pad.rx));
        store16(out + 14, uint16_t(pad.ry));
    }
    ctx.r3.u64 = kErrorSuccess;
}

// XamInputSetState(user, flags, XINPUT_VIBRATION* in): two big-endian motor speeds, passed on to the PC controller
// (rumble). NFSC_RUMBLE=0 turns it off. The game's own vibration setting still applies: when it is off the game
// sends zeros.
PPC_FUNC(__imp__XamInputSetState)
{
    NFSC_IMPORT_CALL(XamInputSetState);
    uint32_t user = ctx.r3.u32, in = ctx.r5.u32;
    if (!padConnected(user)) { ctx.r3.u64 = kErrorDeviceNotConnected; return; }
#ifdef _WIN32
    static const bool enabled = [] { const char* v = std::getenv("NFSC_RUMBLE"); return !v || std::atoi(v) != 0; }();
    using Fn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    static Fn setState = [] {
        HMODULE lib = LoadLibraryW(L"xinput1_4.dll");
        if (!lib) lib = LoadLibraryW(L"xinput9_1_0.dll");
        Fn fn = lib ? reinterpret_cast<Fn>(GetProcAddress(lib, "XInputSetState")) : Fn(nullptr);
        if (fn)
            std::atexit([] {
                XINPUT_VIBRATION off{};
                int u = gXInputUser;
                if (u >= 0) setState(DWORD(u), &off);
            });
        return fn;
    }();
    if (in)
    {
        XINPUT_VIBRATION v{};
        v.wLeftMotorSpeed = __builtin_bswap16(*guest::ptr<uint16_t>(in));
        v.wRightMotorSpeed = __builtin_bswap16(*guest::ptr<uint16_t>(in + 2));
        static uint16_t lastL = 0, lastR = 0;
        static int logged = 0;
        if (v.wLeftMotorSpeed != lastL || v.wRightMotorSpeed != lastR)
        {
            int u = gXInputUser;
            if ((v.wLeftMotorSpeed || v.wRightMotorSpeed) && logged < 3)
            {
                logged++;
                std::fprintf(stderr, "[nfsc] rumble: %u / %u (%s)\n", v.wLeftMotorSpeed, v.wRightMotorSpeed,
                    !enabled ? "off: NFSC_RUMBLE=0" : u < 0 ? "no controller" : "sent to the controller");
            }
            lastL = v.wLeftMotorSpeed;
            lastR = v.wRightMotorSpeed;
            if (enabled && setState && u >= 0) setState(DWORD(u), &v);
        }
    }
#endif
    ctx.r3.u64 = kErrorSuccess;
}

namespace
{
    // Reports one button change as an XINPUT_KEYSTROKE: VirtualKey, Unicode, Flags, UserIndex, HidCode.
    uint32_t keystroke(uint32_t out)
    {
        static const struct { uint16_t bit, vk; } keys[] = {
            {kA, 0x5800}, {kB, 0x5801}, {kX, 0x5802}, {kY, 0x5803}, {kRB, 0x5804}, {kLB, 0x5805},
            {kUp, 0x5810}, {kDown, 0x5811}, {kLeft, 0x5812}, {kRight, 0x5813}, {kStart, 0x5814}, {kBack, 0x5815} };
        uint16_t buttons = currentPad(nullptr).buttons;
        std::lock_guard lock(gPadLock);
        for (auto& k : keys)
        {
            bool now = buttons & k.bit, before = gKeystrokeButtons & k.bit;
            if (now == before) continue;
            gKeystrokeButtons ^= k.bit;
            if (out)
            {
                zero(out, 8);
                *guest::ptr<uint16_t>(out) = __builtin_bswap16(k.vk);
                *guest::ptr<uint16_t>(out + 4) = __builtin_bswap16(now ? 1 : 2);  // XINPUT_KEYSTROKE_KEYDOWN / KEYUP
            }
            return kErrorSuccess;
        }
        return kErrorEmpty;
    }
}

// XamInputGetKeystrokeEx(user*, flags, XINPUT_KEYSTROKE* out)
PPC_FUNC(__imp__XamInputGetKeystrokeEx)
{
    NFSC_IMPORT_CALL(XamInputGetKeystrokeEx);
    uint32_t user = ctx.r3.u32 ? guest::load32(ctx.r3.u32) : 0;
    if (!padConnected(user)) { ctx.r3.u64 = kErrorDeviceNotConnected; return; }
    uint32_t r = keystroke(ctx.r5.u32);
    if (r == kErrorSuccess && ctx.r3.u32) guest::store32(ctx.r3.u32, 0);
    ctx.r3.u64 = r;
}

// XamInputGetKeystroke(user, flags, XINPUT_KEYSTROKE* out)
PPC_FUNC(__imp__XamInputGetKeystroke)
{
    NFSC_IMPORT_CALL(XamInputGetKeystroke);
    ctx.r3.u64 = padConnected(ctx.r3.u32) ? keystroke(ctx.r5.u32) : kErrorDeviceNotConnected;
}

// ---- The profile: one local (offline) profile signed in on port 0, as Xenia presents by default. ----
namespace
{
    // The signed-in profile: NFSC_XUID (hex, default an offline XUID) and NFSC_GAMERTAG (default "Player"),
    // so two copies of the game, or friends, can be told apart online.
    uint64_t profileXuid()
    {
        static uint64_t x = [] {
            const char* e = std::getenv("NFSC_XUID");
            return e && *e ? std::strtoull(e, nullptr, 16) : 0xE000000000000001ull;
        }();
        return x;
    }
    const char* profileName()
    {
        const char* e = std::getenv("NFSC_GAMERTAG");
        return e && *e ? e : "Player";
    }
    constexpr uint32_t kErrorInsufficientBuffer = 0x7A;
    constexpr uint32_t kErrorIoPending = 997;
    constexpr uint32_t kErrorNoSuchUser = 0x525;

    // XOVERLAPPED: InternalLow (result), InternalHigh (length), InternalContext, hEvent, completion
    // routine and context, extended error. Async calls complete at once and signal the event.
    uint32_t completeOverlapped(uint32_t overlapped, uint32_t result, uint32_t length = 0)
    {
        if (!overlapped) return result;
        static const bool trace = std::getenv("NFSC_NET_PROBE") != nullptr;
        static int traced = 0;
        if (trace && traced++ < 300) log("overlapped 0x%08X completed: result 0x%X, %u", overlapped, result, length);
        guest::store32(overlapped + 0, result);
        guest::store32(overlapped + 4, length);
        guest::store32(overlapped + 24, result);
        if (uint32_t event = guest::load32(overlapped + 12))
            if (auto object = kernel::ResolveHandle(event)) kernel::Signal(*object, 1);
        return kErrorIoPending;
    }
}

namespace nfsc::kernel
{
    // Logs the first call of an import from each return address, with the run time (to tie Live checks
    // to what the screen shows).
    void NoteCaller(const char* name, uint32_t lr, uint32_t arg)
    {
        static std::mutex lock;
        static std::map<std::pair<const char*, uint32_t>, int> seen;
        static const auto t0 = std::chrono::steady_clock::now();
        std::lock_guard g(lock);
        if (seen.size() > 64 || seen[{ name, lr }]++) return;
        log("live: %s from %08X (arg %u) at %.1f s", name, lr, arg,
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
}

// XamUserGetSigninState(user): 1 = signed in locally.
PPC_FUNC(__imp__XamUserGetSigninState)
{
    NFSC_IMPORT_CALL(XamUserGetSigninState);
    kernel::NoteCaller("XamUserGetSigninState", uint32_t(ctx.lr), ctx.r3.u32);
    // NFSC_NET_PROBE=1 (online work): signed in to Xbox Live (2).
    static const bool probe = [] { const char* e = std::getenv("NFSC_NET_PROBE"); return e && *e == '1'; }();
    ctx.r3.u64 = ctx.r3.u32 == 0 ? (probe ? 2 : 1) : 0;
}

// XamUserGetXUID(user, type, XUID* out)
PPC_FUNC(__imp__XamUserGetXUID)
{
    NFSC_IMPORT_CALL(XamUserGetXUID);
    if (ctx.r3.u32 != 0) { ctx.r3.u64 = kErrorNoSuchUser; return; }
    if (ctx.r5.u32) guest::store64(ctx.r5.u32, profileXuid());
    ctx.r3.u64 = kErrorSuccess;
}

// XamUserGetName(user, char* buffer, size)
PPC_FUNC(__imp__XamUserGetName)
{
    NFSC_IMPORT_CALL(XamUserGetName);
    if (ctx.r3.u32 != 0) { ctx.r3.u64 = kErrorNoSuchUser; return; }
    const char* name = profileName();
    uint32_t size = ctx.r5.u32;
    if (ctx.r4.u32 && size)
    {
        uint32_t n = std::min<uint32_t>(size - 1, uint32_t(std::strlen(name)));
        std::memcpy(guest::ptr<char>(ctx.r4.u32), name, n);
        *guest::ptr<char>(ctx.r4.u32 + n) = 0;
    }
    ctx.r3.u64 = kErrorSuccess;
}

// XamUserCheckPrivilege(user, privilege, BOOL* result): everything allowed offline, unless
// NFSC_DENY_PRIVILEGES lists the privilege (decimal, comma separated) or is "all".
PPC_FUNC(__imp__XamUserCheckPrivilege)
{
    NFSC_IMPORT_CALL(XamUserCheckPrivilege);
    kernel::NoteCaller("XamUserCheckPrivilege", uint32_t(ctx.lr), ctx.r4.u32);
    static const std::string deny = [] { const char* e = std::getenv("NFSC_DENY_PRIVILEGES"); return std::string(e ? e : ""); }();
    bool allowed = true;
    if (deny == "all") allowed = false;
    else if (!deny.empty())
        allowed = ("," + deny + ",").find("," + std::to_string(ctx.r4.u32) + ",") == std::string::npos;
    if (ctx.r5.u32) guest::store32(ctx.r5.u32, allowed ? 1 : 0);
    ctx.r3.u64 = ctx.r3.u32 == 0 ? kErrorSuccess : kErrorNoSuchUser;
}

// XamUserReadProfileSettings(title, user, xuidCount, const XUID* xuids, settingCount, const DWORD* ids,
//                            DWORD* resultsSize, XUSER_READ_PROFILE_SETTING_RESULT* results, XOVERLAPPED*)
// The 9th argument is on the stack. The result is {count, pointer to settings}, then
// XUSER_PROFILE_SETTING entries of 40 bytes: source, user index or XUID (+8), setting id (+16),
// XUSER_DATA (+24: type byte, value at +32). One entry per setting per player (xuidCount players, or the
// signed-in user when it's 0). Every setting comes back as "no value", so the game uses its defaults.
PPC_FUNC(__imp__XamUserReadProfileSettings)
{
    NFSC_IMPORT_CALL(XamUserReadProfileSettings);
    uint32_t user = ctx.r4.u32, xuidCount = ctx.r5.u32, xuids = ctx.r6.u32, count = ctx.r7.u32,
             ids = ctx.r8.u32, sizePtr = ctx.r9.u32, results = ctx.r10.u32;
    uint32_t overlapped = guest::load32(ctx.r1.u32 + 0x54);
    uint32_t players = xuidCount ? xuidCount : 1;
    uint32_t entries = count * players;
    uint32_t needed = 8 + entries * 40;
    static int logged = 0;
    if (logged++ < 4) log("xam: XamUserReadProfileSettings user %u, %u players, %u settings, buffer %u bytes", user,
                          xuidCount, count, sizePtr ? guest::load32(sizePtr) : 0);
    if (!sizePtr) { ctx.r3.u64 = completeOverlapped(overlapped, 0x57); return; }  // ERROR_INVALID_PARAMETER
    uint32_t have = guest::load32(sizePtr);
    guest::store32(sizePtr, needed);
    if (!results || have < needed) { ctx.r3.u64 = completeOverlapped(overlapped, kErrorInsufficientBuffer); return; }
    zero(results, needed);
    guest::store32(results, entries);
    guest::store32(results + 4, results + 8);
    for (uint32_t p = 0; p < players; p++)
        for (uint32_t i = 0; i < count; i++)
        {
            uint32_t setting = results + 8 + (p * count + i) * 40;
            guest::store32(setting + 0, 0);  // XSOURCE_NO_VALUE
            if (xuidCount) guest::store64(setting + 8, xuids ? __builtin_bswap64(*guest::ptr<uint64_t>(xuids + p * 8)) : profileXuid());
            else guest::store32(setting + 8, user);
            guest::store32(setting + 16, ids ? guest::load32(ids + i * 4) : 0);
        }
    ctx.r3.u64 = completeOverlapped(overlapped, kErrorSuccess);
}

// XamUserWriteProfileSettings(title, user, count, settings, XOVERLAPPED*): accepted, not stored yet.
PPC_FUNC(__imp__XamUserWriteProfileSettings) { NFSC_IMPORT_CALL(XamUserWriteProfileSettings); ctx.r3.u64 = completeOverlapped(ctx.r7.u32, kErrorSuccess); }

// ---- Notifications ----
// A listener is a manual-reset event plus a queue. A notification id's area is id >> 25 (system = 0,
// Live = 1, ...), and a listener takes the areas whose bits are set in its mask.
namespace
{
    constexpr uint32_t kNotifySystemUi = 0x00000009, kNotifySigninChanged = 0x0000000A,
                       kNotifyStorageChanged = 0x0000000B;
    struct Listener { uint32_t object; uint64_t areas; std::vector<std::pair<uint32_t, uint32_t>> queue; };
    std::mutex gNotifyLock;
    std::map<uint32_t, Listener> gListeners;  // by handle

    void postNotification(uint32_t id, uint32_t param)
    {
        std::lock_guard lock(gNotifyLock);
        for (auto& [handle, l] : gListeners)
            if (l.areas & (1ull << (id >> 25)))
            {
                l.queue.push_back({ id, param });
                kernel::Signal(l.object, 1);
            }
    }
}

// XamNotifyCreateListener(areas)
PPC_FUNC(__imp__XamNotifyCreateListener)
{
    NFSC_IMPORT_CALL(XamNotifyCreateListener);
    uint64_t areas = ctx.r3.u64;
    uint32_t object = kernel::AllocateObject(0x20);
    kernel::InitialiseHeader(object, kernel::EventNotification, 0);
    uint32_t handle = kernel::CreateHandle(object);
    {
        std::lock_guard lock(gNotifyLock);
        gListeners[handle] = Listener{ object, areas, {} };
    }
    log("xam: notification listener 0x%08X created for areas 0x%llX", handle, (unsigned long long)areas);
    // The signed-in user is announced to a new system listener, as the console does at boot.
    if (areas & 1)
    {
        std::lock_guard lock(gNotifyLock);
        gListeners[handle].queue.push_back({ kNotifySigninChanged, 1 });
        kernel::Signal(object, 1);
    }
    ctx.r3.u64 = handle;
}

// XNotifyGetNext(listener, matchId, DWORD* id, DWORD* param): TRUE if a notification was taken.
PPC_FUNC(__imp__XNotifyGetNext)
{
    NFSC_IMPORT_CALL(XNotifyGetNext);
    uint32_t handle = ctx.r3.u32, match = ctx.r4.u32, idPtr = ctx.r5.u32, paramPtr = ctx.r6.u32;
    std::lock_guard lock(gNotifyLock);
    auto it = gListeners.find(handle);
    if (it == gListeners.end()) { ctx.r3.u64 = 0; return; }
    auto& q = it->second.queue;
    auto n = q.begin();
    if (match) n = std::find_if(q.begin(), q.end(), [&](auto& e) { return e.first == match; });
    if (n == q.end()) { ctx.r3.u64 = 0; return; }
    if (idPtr) guest::store32(idPtr, n->first);
    if (paramPtr) guest::store32(paramPtr, n->second);
    static int logged = 0;
    if (logged++ < 20) log("xam: notification 0x%08X (param %u) delivered", n->first, n->second);
    q.erase(n);
    if (q.empty()) kernel::Reset(it->second.object);
    ctx.r3.u64 = 1;
}

// XamShowSigninUI(panes, flags): the local profile is already signed in; the "UI" opens and closes.
PPC_FUNC(__imp__XamShowSigninUI)
{
    NFSC_IMPORT_CALL(XamShowSigninUI);
    log("xam: sign-in UI requested (profile already signed in)");
    postNotification(kNotifySystemUi, 1);
    postNotification(kNotifySigninChanged, 1);
    postNotification(kNotifySystemUi, 0);
    ctx.r3.u64 = kErrorSuccess;
}

// XamLoaderGetLaunchDataSize(*size): there is no launch data.
PPC_FUNC(__imp__XamLoaderGetLaunchDataSize)
{
    NFSC_IMPORT_CALL(XamLoaderGetLaunchDataSize);
    if (ctx.r3.u32) guest::store32(ctx.r3.u32, 0);
    ctx.r3.u64 = kErrorNotFound;
}

PPC_FUNC(__imp__XamLoaderGetLaunchData) { NFSC_IMPORT_CALL(XamLoaderGetLaunchData); ctx.r3.u64 = kErrorNotFound; }

// XamGetSystemVersion: a late 2.0 dashboard.
PPC_FUNC(__imp__XamGetSystemVersion) { NFSC_IMPORT_CALL(XamGetSystemVersion); ctx.r3.u64 = 0x20096B00; }

// XamShowDeviceSelectorUI(user, contentType, flags, totalRequested (64-bit), DWORD* deviceId, XOVERLAPPED*):
// picks the hard drive without showing anything.
PPC_FUNC(__imp__XamShowDeviceSelectorUI)
{
    NFSC_IMPORT_CALL(XamShowDeviceSelectorUI);
    if (ctx.r7.u32) guest::store32(ctx.r7.u32, 1);
    log("xam: device selector: picked the hard drive");
    postNotification(kNotifySystemUi, 1);
    ctx.r3.u64 = completeOverlapped(ctx.r8.u32, kErrorSuccess);
    postNotification(kNotifySystemUi, 0);
}

// XamShowKeyboardUI(user, flags, const WCHAR* defaultText, title, description, WCHAR* buffer, bufferLength,
//                   XOVERLAPPED*): the on-screen keyboard. Answers at once with NFSC_ALIAS (default "Player").
PPC_FUNC(__imp__XamShowKeyboardUI)
{
    NFSC_IMPORT_CALL(XamShowKeyboardUI);
    const char* text = std::getenv("NFSC_ALIAS");
    std::string name = text && *text ? text : profileName();
    uint32_t buffer = ctx.r8.u32, length = ctx.r9.u32, overlapped = ctx.r10.u32;
    if (buffer && length)
    {
        uint32_t n = std::min<uint32_t>(uint32_t(name.size()), length - 1);
        for (uint32_t i = 0; i < n; i++) *guest::ptr<uint16_t>(buffer + i * 2) = __builtin_bswap16(uint16_t(uint8_t(name[i])));
        *guest::ptr<uint16_t>(buffer + n * 2) = 0;
    }
    log("xam: keyboard UI answered \"%s\"", name.c_str());
    postNotification(kNotifySystemUi, 1);
    ctx.r3.u64 = completeOverlapped(overlapped, kErrorSuccess);
    postNotification(kNotifySystemUi, 0);
}

// XamShowMessageBoxUI(user, title, text, buttonCount, buttons, focusButton, flags, MESSAGEBOX_RESULT*, XOVERLAPPED*):
// picks the focused button.
PPC_FUNC(__imp__XamShowMessageBoxUI)
{
    NFSC_IMPORT_CALL(XamShowMessageBoxUI);
    uint32_t focus = ctx.r8.u32, result = ctx.r10.u32;
    uint32_t overlapped = guest::load32(ctx.r1.u32 + 0x54);
    if (result) guest::store32(result, focus);
    log("xam: message box answered with button %u", focus);
    postNotification(kNotifySystemUi, 1);
    ctx.r3.u64 = completeOverlapped(overlapped, kErrorSuccess);
    postNotification(kNotifySystemUi, 0);
}


// ---- XSession (XGI, app 0xFB) ----
// Sessions live only in our EA stand-in's game list, so XAM's side is bookkeeping: a handle per session,
// a host session gets a made-up id and key, and a search by id finds the one session it names.
namespace nfsc::kernel { void FillXnAddr(uint32_t address); }
namespace
{
    std::atomic<uint32_t> gNextSession{1};
    void randomBytes(uint8_t* p, size_t n)
    {
        static std::atomic<uint64_t> x{0x9E3779B97F4A7C15ull ^ uint64_t(GetTickCount64())};
        for (size_t i = 0; i < n; i++)
        {
            uint64_t v = x.fetch_add(0x9E3779B97F4A7C15ull);
            v ^= v >> 31; v *= 0xBF58476D1CE4E5B9ull; v ^= v >> 29;
            p[i] = uint8_t(v);
        }
    }
    // XSESSION_INFO: XNKID sessionID[8], XNADDR hostAddress[36], XNKEY keyExchangeKey[16].
    void fillSessionInfo(uint32_t info, const uint8_t* id)
    {
        uint8_t* p = guest::ptr<uint8_t>(info);
        if (id) std::memcpy(p, id, 8);
        else { randomBytes(p, 8); p[0] = (p[0] & 0x0F) | 0x80; }  // an online peer session id
        nfsc::kernel::FillXnAddr(info + 8);
        std::memset(p + 44, 0x5A, 16);
    }

    // Requests to XGI that need an answer filled in; true if handled.
    bool xgiRequest(uint32_t message, uint32_t buffer)
    {
        if (!buffer) return false;
        if (message == 0x000B0010)  // XSessionCreate { obj, flags, user, public, private, XSESSION_INFO*, nonce* }
        {
            uint32_t flags = guest::load32(buffer + 4), info = guest::load32(buffer + 20), nonce = guest::load32(buffer + 24);
            bool host = flags & 1;  // XSESSION_CREATE_HOST
            if (host && info) fillSessionInfo(info, nullptr);
            if (nonce) randomBytes(guest::ptr<uint8_t>(nonce), 8);
            uint8_t* id = info ? guest::ptr<uint8_t>(info) : nullptr;
            log("xsession: create flags 0x%X (%s), %u public slots, id %02X%02X%02X%02X%02X%02X%02X%02X", flags,
                host ? "host" : "join", guest::load32(buffer + 12), id ? id[0] : 0, id ? id[1] : 0, id ? id[2] : 0,
                id ? id[3] : 0, id ? id[4] : 0, id ? id[5] : 0, id ? id[6] : 0, id ? id[7] : 0);
            return true;
        }
        if (message == 0x000B001B)  // XSessionSearchByID { user, XNKID, cbResults, XSESSION_SEARCHRESULT_HEADER* }
        {
            uint32_t results = guest::load32(buffer + 16);
            uint8_t id[8];
            std::memcpy(id, guest::ptr<uint8_t>(buffer + 4), 8);
            log("xsession: search for id %02X%02X%02X%02X%02X%02X%02X%02X", id[0], id[1], id[2], id[3], id[4], id[5],
                id[6], id[7]);
            if (!results) return true;
            // Header { results, pResults } then one XSESSION_SEARCHRESULT (info, 4 slot counts, 2 counts, 2 pointers).
            uint32_t r = results + 8;
            std::memset(guest::ptr<uint8_t>(r), 0, 92);
            fillSessionInfo(r, id);
            guest::store32(r + 60, 7);  // open public slots
            guest::store32(r + 68, 1);  // filled public slots
            guest::store32(results + 0, 1);
            guest::store32(results + 4, r);
            return true;
        }
        return false;
    }
}

// XamSessionCreateHandle(HANDLE* out) / XamSessionRefObjByHandle(HANDLE, void** object): any distinct
// non-zero values do; XGI requests carry the object only to name the session.
PPC_FUNC(__imp__XamSessionCreateHandle)
{
    NFSC_IMPORT_CALL(XamSessionCreateHandle);
    guest::setBase(base);
    if (ctx.r3.u32) guest::store32(ctx.r3.u32, 0xF5000000 | gNextSession++);
    ctx.r3.u64 = 0;
}
PPC_FUNC(__imp__XamSessionRefObjByHandle)
{
    NFSC_IMPORT_CALL(XamSessionRefObjByHandle);
    guest::setBase(base);
    if (ctx.r4.u32) guest::store32(ctx.r4.u32, ctx.r3.u32);
    ctx.r3.u64 = 0;
}

// ---- XMsg: requests to XAM's built-in apps (profile, achievements, storage and so on) ----
// None are implemented; each is logged, and asynchronous ones complete at once with success, so a
// title waiting on the overlapped result goes on.

// DWORD XMsgStartIORequestEx(DWORD App, DWORD Message, XOVERLAPPED* Overlapped, void* Buffer, DWORD Size, void* Info)
PPC_FUNC(__imp__XMsgStartIORequestEx)
{
    NFSC_IMPORT_CALL(XMsgStartIORequestEx);
    guest::setBase(base);
    static int logged = 0;
    // XMP's 0x7001A (music playback state) repeats all game long; don't let it use up the log.
    if (ctx.r3.u32 != 0xFA && logged++ < 200)
        log("xmsg: async request to app 0x%08X, message 0x%08X, buffer 0x%08X (%u bytes)", ctx.r3.u32, ctx.r4.u32,
            ctx.r6.u32, ctx.r7.u32);
    if (ctx.r3.u32 == 0xFB) xgiRequest(ctx.r4.u32, ctx.r6.u32);
    ctx.r3.u64 = completeOverlapped(ctx.r5.u32, kErrorSuccess);
}

// DWORD XMsgStartIORequest(DWORD App, DWORD Message, XOVERLAPPED* Overlapped, void* Buffer, DWORD Size)
PPC_FUNC(__imp__XMsgStartIORequest)
{
    NFSC_IMPORT_CALL(XMsgStartIORequest);
    guest::setBase(base);
    static int logged = 0;
    // XMP's 0x7001A (music playback state) repeats all game long; don't let it use up the log.
    if (ctx.r3.u32 != 0xFA && logged++ < 200)
        log("xmsg: async request to app 0x%08X, message 0x%08X, buffer 0x%08X (%u bytes)", ctx.r3.u32, ctx.r4.u32,
            ctx.r6.u32, ctx.r7.u32);
    if (ctx.r3.u32 == 0xFB) xgiRequest(ctx.r4.u32, ctx.r6.u32);
    ctx.r3.u64 = completeOverlapped(ctx.r5.u32, kErrorSuccess);
}

// DWORD XMsgInProcessCall(DWORD App, DWORD Message, void* Param1, void* Param2)
PPC_FUNC(__imp__XMsgInProcessCall)
{
    NFSC_IMPORT_CALL(XMsgInProcessCall);
    static int logged = 0;
    guest::setBase(base);
    if (logged++ < 200)
    {
        auto dump = [](uint32_t a) {
            std::string s;
            char b[12];
            // Only what is plainly a pointer to committed memory (a parameter may be a plain value).
            MEMORY_BASIC_INFORMATION mbi{};
            if (a < 0x40000000 || a >= 0xA0000000 || !VirtualQuery(guest::base() + a, &mbi, sizeof mbi) ||
                mbi.State != MEM_COMMIT)
                return std::string(" (value)");
            std::string strings;
            for (int i = 0; i < 32; i += 4)
            {
                uint32_t w = guest::load32(a + i);
                std::snprintf(b, sizeof b, " %08X", w);
                s += b;
                // A word that points at text: show the text too.
                MEMORY_BASIC_INFORMATION m2{};
                if (w >= 0x40000000 && w < 0xA0000000 && VirtualQuery(guest::base() + w, &m2, sizeof m2) && m2.State == MEM_COMMIT)
                {
                    std::string t;
                    for (uint32_t k = 0; k < 64; k++)
                    {
                        char ch = *guest::ptr<char>(w + k);
                        if (ch == 0) break;
                        if (ch < 32 || ch > 126) { t.clear(); break; }
                        t += ch;
                    }
                    if (t.size() >= 4) strings += " [+" + std::to_string(i) + "]=\"" + t + "\"";
                }
            }
            return s + strings;
        };
        log("xmsg: call to app 0x%08X, message 0x%08X, param1 0x%08X [%s ], param2 0x%08X [%s ]", ctx.r3.u32, ctx.r4.u32,
            ctx.r5.u32, dump(ctx.r5.u32).c_str(), ctx.r6.u32, dump(ctx.r6.u32).c_str());
    }
    // XLiveBase (app 0xFC) 0x58007 = XOnlineGetServiceInfo(serviceId, XONLINE_SERVICE_INFO* out): where a
    // title server is (u32 service id, IN_ADDR, u16 port, u16 reserved). Online, every service is our
    // server: NFSC_EA_SERVICE=<ip:port> (default 127.0.0.1:20920).
    if (ctx.r3.u32 == 0xFC && ctx.r4.u32 == 0x00058007 && ctx.r6.u32 && std::getenv("NFSC_NET_PROBE")) {
        const char* e = std::getenv("NFSC_EA_SERVICE");
        std::string v = e && *e ? e : "127.0.0.1:20920";
        unsigned a = 127, b = 0, c = 0, d = 1, port = 20920;
        std::sscanf(v.c_str(), "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port);
        guest::store32(ctx.r6.u32 + 0, ctx.r5.u32);
        guest::store32(ctx.r6.u32 + 4, (a << 24) | (b << 16) | (c << 8) | d);
        *guest::ptr<uint16_t>(ctx.r6.u32 + 8) = __builtin_bswap16(uint16_t(port));
        *guest::ptr<uint16_t>(ctx.r6.u32 + 10) = 0;
        log("xlive: service 0x%08X is at %s", ctx.r5.u32, v.c_str());
    }
    // XMP (app 0xFA) 0x7001B = XMPGetPlaybackController: Param1 -> { client, controller*, locked* }.
    // Report that the game controls music playback and that it is not locked (as Xenia does).
    if (ctx.r3.u32 == 0xFA && ctx.r4.u32 == 0x0007001B && ctx.r5.u32) {
        uint32_t controllerPtr = guest::load32(ctx.r5.u32 + 4);
        uint32_t lockedPtr = guest::load32(ctx.r5.u32 + 8);
        if (controllerPtr) guest::store32(controllerPtr, 0);
        if (lockedPtr) guest::store32(lockedPtr, 0);
    }
    // XLiveBase (0xFC) requests that go to Xbox Live services (friends, messages, ...) fail, as with no
    // Live connection; answering them "done" with an empty reply made the game's friends code assert.
    if (ctx.r3.u32 == 0xFC && ctx.r4.u32 != 0x00058004 && ctx.r4.u32 != 0x00058007 && ctx.r4.u32 != 0x00058046)
    {
        ctx.r3.u64 = 0x80004005;  // E_FAIL
        return;
    }
    ctx.r3.u64 = kErrorSuccess;
}

// XMsgCancelIORequest(XOVERLAPPED*, BOOL wait): nothing is ever left pending, so there is nothing to cancel.
PPC_FUNC(__imp__XMsgCancelIORequest)
{
    NFSC_IMPORT_CALL(XMsgCancelIORequest);
    log("xmsg: cancel request 0x%08X (lr %08X)", ctx.r3.u32, uint32_t(ctx.lr));
    ctx.r3.u64 = 0;
}

namespace nfsc::kernel { uint64_t ProfileXuid() { return profileXuid(); } }
