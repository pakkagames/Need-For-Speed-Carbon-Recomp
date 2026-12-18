#pragma once
// Kernel objects: handles and dispatcher objects (events, semaphores, threads, timers).
//
// A dispatcher object's state lives in guest memory, in its DISPATCHER_HEADER, exactly where the
// game's own code expects it:
//   +0x00 u8  Type          (see ObjectType)
//   +0x04 s32 SignalState   (event: 0/1, semaphore: current count, thread: 1 once it has exited)
//   +0x10 s32 Limit         (semaphores only)
// Keeping the state there (not in a host-side table) means objects the game initialises itself,
// including ones on its stack that get reused, always behave correctly. All waits and signals are
// serialised by one lock; that's simple and correct, and fast enough for a game's thread count.
#include <cstdint>
#include <optional>

namespace nfsc::kernel
{
    enum ObjectType : uint8_t
    {
        EventNotification = 0,  // manual-reset event
        EventSynchronization = 1,  // auto-reset event
        Mutant = 2,
        Semaphore = 5,
        Thread = 6,
        TimerNotification = 8,
        TimerSynchronization = 9,
    };

    constexpr uint32_t STATUS_SUCCESS = 0x00000000;
    constexpr uint32_t STATUS_WAIT_0 = 0x00000000;
    constexpr uint32_t STATUS_TIMEOUT = 0x00000102;
    constexpr uint32_t STATUS_INVALID_HANDLE = 0xC0000008;
    constexpr uint32_t STATUS_INVALID_PARAMETER = 0xC000000D;
    constexpr uint32_t STATUS_NO_MEMORY = 0xC0000017;
    constexpr uint32_t STATUS_SEMAPHORE_LIMIT_EXCEEDED = 0xC0000047;

    constexpr uint32_t kCurrentThreadHandle = 0xFFFFFFFE;
    constexpr uint32_t kCurrentProcessHandle = 0xFFFFFFFF;

    // ---- Handles: a handle names the guest address of an object's header. ----
    uint32_t CreateHandle(uint32_t objectAddress);
    std::optional<uint32_t> ResolveHandle(uint32_t handle);  // resolves the pseudo-handles too
    bool CloseHandle(uint32_t handle);

    // ---- Guest memory for objects the runtime creates (Nt* events, threads...). ----
    uint32_t AllocateObject(uint32_t size);
    void InitialiseHeader(uint32_t address, ObjectType type, int32_t signalState, int32_t limit = 0);

    // ---- Dispatcher operations. ----
    // Sets the signal state and wakes waiters. For a semaphore, `value` is added to the count.
    // Returns the previous signal state.
    int32_t Signal(uint32_t address, int32_t value = 1);
    int32_t Reset(uint32_t address);
    // Signal, wake whoever is waiting right now, then reset.
    int32_t Pulse(uint32_t address);

    // Waits for one or several objects. `timeout100ns` follows the NT convention: nullopt waits
    // forever, a negative value is relative, a positive one is an absolute system time.
    // Returns STATUS_WAIT_0 + index of the object that satisfied the wait (0 for wait-all) or STATUS_TIMEOUT.
    uint32_t Wait(const uint32_t* addresses, uint32_t count, bool waitAll, std::optional<int64_t> timeout100ns);

    // Logs every guest thread that has been waiting at least this long, and on what.
    void DumpWaits(double minimumSeconds);

    // Reads an NT LARGE_INTEGER* timeout argument (0 = no pointer = infinite).
    std::optional<int64_t> ReadTimeout(uint32_t largeIntegerAddress);
}
