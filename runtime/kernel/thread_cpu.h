#pragma once
#include <cstdint>

namespace nfsc::kernel
{
    // Records that the calling host thread runs guest thread guestId (for ReportThreadCpu).
    void NoteGuestThread(uint32_t guestId);
    // Guest thread priorities (KeSetBasePriorityThread increments, -2..2, or +-15 for time-critical
    // and idle) applied to the host thread, clamped to THREAD_PRIORITY_LOWEST..HIGHEST. Set before the
    // thread has registered, the priority is applied when it does. NFSC_THREAD_PRIORITIES=0: ignore.
    void RegisterHostThread(uint32_t kthread);
    void SetGuestThreadPriority(uint32_t kthread, int32_t increment);
    // Logs CPU use per thread since the last call; seconds is the time since then.
    void ReportThreadCpu(double seconds);
}
