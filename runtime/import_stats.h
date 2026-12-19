#pragma once
#include <atomic>
#include <cstdint>

// Per-import call counters. NFSC_IMPORT_STATS=1 logs the most-called system imports every 10 s, to see
// what the game keeps asking the system for when it's stuck.
namespace nfsc::importstats
{
    struct Counter
    {
        const char* name;
        std::atomic<uint64_t> calls{0};
        Counter* next;
        explicit Counter(const char* n);
    };
    void Start();
}

#define NFSC_IMPORT_CALL(name)                                       \
    do                                                               \
    {                                                                \
        static nfsc::importstats::Counter nfscImportCounter_(#name); \
        nfscImportCounter_.calls.fetch_add(1, std::memory_order_relaxed); \
    } while (0)
