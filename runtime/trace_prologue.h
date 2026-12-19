#pragma once
// Force-included into every recompiled file (see CMakeLists.txt): each recompiled function registers
// itself on its first call and counts its calls after that (one unsynchronised counter per function;
// a lost increment now and then doesn't matter). See runtime/import_stats.cpp:
//   NFSC_TRACE_FIRST_CALLS=seconds  logs functions that run for the first time after that point;
//   NFSC_TRACE_STOPPED=seconds      every 10 s after that point, logs functions that ran in the previous
//                                   10 s but not in the last 10 s (what stopped when a game stalls).
extern "C" unsigned* nfsc_register_function(const char* name);
#define PPC_FUNC_PROLOGUE()                                              \
    __builtin_assume(((size_t)base & 0x1F) == 0);                        \
    {                                                                    \
        static unsigned* nfscCount_ = nullptr;                           \
        if (__builtin_expect(!nfscCount_, 0)) nfscCount_ = nfsc_register_function(__func__); \
        ++*nfscCount_;                                                   \
    }
