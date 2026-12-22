#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

// Per-import call counters. NFSC_IMPORT_STATS=1 logs the most-called system imports every 10 s, to see
// what the game keeps asking the system for when it's stuck.
namespace nfsc::importstats
{
    struct Counter
    {
        const char* name;
        std::atomic<uint64_t> calls{0};
        // Time spent inside the import: by guest thread 1 (the main thread), thread 2, and any other.
        std::atomic<uint64_t> ns[3]{};
        Counter* next;
        explicit Counter(const char* n);
    };
    void Start();

    // The guest thread id of the calling host thread (set by BindCurrentThread).
    inline thread_local uint32_t tGuestThread = 0;
    // The import each guest thread (ids below 64) is inside right now, for the stack sampler.
    inline std::atomic<const char*> gCurrentImport[64] = {};

    struct Scope
    {
        Counter& counter;
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        const char* previous = nullptr;
        explicit Scope(Counter& c) : counter(c)
        {
            if (tGuestThread < 64) previous = gCurrentImport[tGuestThread].exchange(c.name, std::memory_order_relaxed);
        }
        ~Scope()
        {
            if (tGuestThread < 64) gCurrentImport[tGuestThread].store(previous, std::memory_order_relaxed);
            uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
            counter.ns[tGuestThread == 1 ? 0 : tGuestThread == 2 ? 1 : 2].fetch_add(ns, std::memory_order_relaxed);
        }
    };
}

// Counts the call and times the rest of the enclosing function (a scope object, so the macro must be
// used as a statement at function level).
#define NFSC_IMPORT_CALL(name)                                                     \
    static nfsc::importstats::Counter nfscImportCounter_(#name);                   \
    nfscImportCounter_.calls.fetch_add(1, std::memory_order_relaxed);              \
    nfsc::importstats::Scope nfscImportScope_(nfscImportCounter_)
