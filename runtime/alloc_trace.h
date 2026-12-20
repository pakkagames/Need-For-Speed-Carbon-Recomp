#pragma once

namespace nfsc
{
    // Logs the host stacks recorded for large 64-byte-aligned allocations (see alloc_trace.cpp).
    void DumpAllocTraces();
}
