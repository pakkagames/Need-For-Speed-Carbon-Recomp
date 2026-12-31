// nfsc: counters for diagnosing GPU memory use (logged by the runtime's status thread).
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

namespace xe::nfsc_stats {
inline std::atomic<uint64_t> upload_pages{0}, upload_page_bytes{0}, readback_bytes{0}, texture_bytes{0},
    texture_count{0}, pipelines{0}, shaders{0}, render_targets{0};
// Time spent in a code path: total, count and the longest single call (reset by the reporter).
struct Timer {
  std::atomic<uint64_t> ns{0}, count{0}, max_ns{0};
  void add(uint64_t t) {
    ns += t;
    count++;
    uint64_t m = max_ns.load();
    while (t > m && !max_ns.compare_exchange_weak(m, t)) {}
  }
};
struct ScopedTimer {
  Timer& timer;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  explicit ScopedTimer(Timer& t) : timer(t) {}
  ~ScopedTimer() {
    timer.add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count()));
  }
};
inline Timer gpu_wait, texture_create, texture_load, resolve_wait;
// Called on the GPU thread with each swap texture (one frame late), when set.
inline void (*swap_output)(const void* data, uint32_t width, uint32_t height, uint32_t pitch_bytes,
                           uint32_t dxgi_format) = nullptr;
// Direct presentation: the runtime's window (an HWND) to present the swap texture to through a DXGI
// swap chain, without reading it back. While present_suspended (the runtime is drawing its own menu on
// the read-back frames), or for formats it can't copy, the read-back path is used for every frame;
// otherwise frames are still read back every readback_interval frames (menu detection, shots, photos).
inline std::atomic<void*> present_hwnd{nullptr};
inline std::atomic<bool> present_suspended{false};
inline std::atomic<int> readback_interval{4};
inline std::atomic<uint64_t> presented_frames{0};
// Direct presentation's post-processing (the runtime's settings): FXAA 0 = off, 1 = FXAA, 2 = FXAA
// extreme. The game's gamma ramp is always applied there, as Xenia's own presenter does.
inline std::atomic<int> fxaa{0};
// "auto" resolve readback (the runtime's default): Xenia's "none", except for resolves into memory where
// the CPU has written over GPU-written data. Such a write makes Xenia upload that page again from guest
// memory, which (with no readback) still holds an old picture: patches of a stale frame flash in the
// texture (the pause-menu background). Those destinations then go through "full" (copied to guest memory
// when the CPU touches them). Pages are counted in shared-memory pages (conflict_page_log2).
inline std::atomic<bool> readback_auto{false};
inline std::atomic<uint64_t> cpu_over_gpu_pages{0}, auto_readbacks{0};
inline std::atomic<uint32_t> conflict_page_log2{12};
inline std::atomic<uint64_t> conflict_pages[((512u << 20) >> 12) / 64];
inline void MarkConflict(uint32_t block, uint64_t bits) {
  if (block < sizeof(conflict_pages) / sizeof(conflict_pages[0])) conflict_pages[block] |= bits;
}
inline bool AnyConflict(uint32_t address, uint32_t length) {
  if (!length) return false;
  uint32_t log2 = conflict_page_log2, first = address >> log2, last = (address + length - 1) >> log2;
  for (uint32_t page = first; page <= last; page++) {
    uint32_t block = page >> 6;
    if (block >= sizeof(conflict_pages) / sizeof(conflict_pages[0])) return false;
    if (!(page & 63) && last - page >= 63) {
      if (conflict_pages[block]) return true;
      page += 63;
      continue;
    }
    if (conflict_pages[block] & (uint64_t(1) << (page & 63))) return true;
  }
  return false;
}
}  // namespace xe::nfsc_stats
