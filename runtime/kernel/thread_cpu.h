#pragma once
#include <cstdint>

namespace nfsc::kernel
{
    // Records that the calling host thread runs guest thread guestId (for ReportThreadCpu).
    void NoteGuestThread(uint32_t guestId);
    // Logs CPU use per thread since the last call; seconds is the time since then.
    void ReportThreadCpu(double seconds);
}
