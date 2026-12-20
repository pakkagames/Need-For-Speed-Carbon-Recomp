// nfsc: counters for diagnosing GPU memory use (logged by the runtime's status thread).
#pragma once
#include <atomic>
#include <cstdint>

namespace xe::nfsc_stats {
inline std::atomic<uint64_t> upload_pages{0}, upload_page_bytes{0}, readback_bytes{0}, texture_bytes{0},
    texture_count{0}, pipelines{0}, shaders{0}, render_targets{0};
// Called on the GPU thread with each swap texture (one frame late), when set.
inline void (*swap_output)(const void* data, uint32_t width, uint32_t height, uint32_t pitch_bytes,
                           uint32_t dxgi_format) = nullptr;
}  // namespace xe::nfsc_stats
