#pragma once
#include <cstdint>

namespace nfsc::kernel
{
    // Records that the calling host thread runs guest thread guestId (for ReportThreadCpu).
    void NoteGuestThread(uint32_t guestId);
    // Guest thread priorities (KeSetBasePriorityThread increments, -2..2, or +-15 for time-critical
    // and idle) applied to the host thread, clamped to THREAD_PRIORITY_LOWEST..HIGHEST. Set before the
    // thread has registered, the priority is applied when it does. Off unless NFSC_THREAD_PRIORITIES=1: with it on, most of
    // the game's threads ran at HIGHEST and the audio mixer fell further behind (A/B, 2026-12-23).
    void RegisterHostThread(uint32_t kthread);
    // Names the calling host thread for the CPU report (SetThreadDescription).
    void NameHostThread(const wchar_t* name);
    void SetGuestThreadPriority(uint32_t kthread, int32_t increment);
    // Logs CPU use per thread since the last call; seconds is the time since then.
    void ReportThreadCpu(double seconds);
}
