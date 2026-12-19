#pragma once
// Force-included into every recompiled file (see CMakeLists.txt): the first time each recompiled
// function runs, it reports its name, so NFSC_TRACE_FIRST_CALLS=seconds can list which functions start
// running after that point. That shows how far a sequence (such as starting a race) gets before it
// stops. One unsynchronised flag per function: a function may be reported twice, never zero times.
extern "C" void nfsc_first_call(const char* name);
#define PPC_FUNC_PROLOGUE()                                    \
    __builtin_assume(((size_t)base & 0x1F) == 0);              \
    {                                                          \
        static bool nfscSeen_ = false;                         \
        if (__builtin_expect(!nfscSeen_, 0))                   \
        {                                                      \
            nfscSeen_ = true;                                  \
            nfsc_first_call(__func__);                         \
        }                                                      \
    }
