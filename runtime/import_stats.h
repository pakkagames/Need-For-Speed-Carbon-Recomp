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
        // The longest single call in the current 10 s window, per the same thread groups.
        std::atomic<uint64_t> maxNs[3]{};
        Counter* next;
        explicit Counter(const char* n);
    };
    void Start();

    // The guest thread id of the calling host thread (set by BindCurrentThread).
    inline thread_local uint32_t tGuestThread = 0;

    // Set by the audio mixer hook while a mixer pass runs (runtime/kernel/audio_hooks.cpp): import
    // time inside the pass is summed, and calls of 5 ms or more are logged by NoteSlowInPass.
    inline thread_local bool tInMixerPass = false;
    inline thread_local uint64_t tImportNsInPass = 0;
    // Per-import time and calls inside the current mixer pass (small fixed table).
    struct PassEntry { const Counter* counter; uint64_t ns; uint32_t calls; };
    inline thread_local PassEntry tPassEntries[16]{};
    inline thread_local int tPassEntryCount = 0;
    void NoteSlowInPass(const char* name, uint64_t ns);

    struct Scope
    {
        Counter& counter;
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        explicit Scope(Counter& c) : counter(c) {}
        ~Scope()
        {
            uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
            int group = tGuestThread == 1 ? 0 : tGuestThread == 2 ? 1 : 2;
            counter.ns[group].fetch_add(ns, std::memory_order_relaxed);
            // Cheap: one relaxed load; a store only when this call is a new maximum.
            if (ns > counter.maxNs[group].load(std::memory_order_relaxed))
                counter.maxNs[group].store(ns, std::memory_order_relaxed);
            if (tInMixerPass)
            {
                tImportNsInPass += ns;
                int i = 0;
                while (i < tPassEntryCount && tPassEntries[i].counter != &counter) i++;
                if (i == tPassEntryCount && i < 16) tPassEntries[tPassEntryCount++] = { &counter, 0, 0 };
                if (i < 16) { tPassEntries[i].ns += ns; tPassEntries[i].calls++; }
                if (ns >= 5000000) NoteSlowInPass(counter.name, ns);
            }
        }
    };
}

// Counts the call and times the rest of the enclosing function (a scope object, so the macro must be
// used as a statement at function level).
#define NFSC_IMPORT_CALL(name)                                                     \
    static nfsc::importstats::Counter nfscImportCounter_(#name);                   \
    nfscImportCounter_.calls.fetch_add(1, std::memory_order_relaxed);              \
    nfsc::importstats::Scope nfscImportScope_(nfscImportCounter_)
