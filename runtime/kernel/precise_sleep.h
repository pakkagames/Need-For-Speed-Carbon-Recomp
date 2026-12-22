#pragma once
#include <cstdint>

namespace nfsc::kernel
{
    // Sleeps for ticks x 100 ns with a high-resolution waitable timer (not limited to the system
    // timer's period, which Windows may raise for a background process).
    void PreciseSleep100ns(int64_t ticks);
}
