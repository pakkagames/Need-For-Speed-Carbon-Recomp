// nfsc: counters for diagnosing GPU memory use (logged by the runtime's status thread).
#pragma once
#include <atomic>
#include <cstdint>

namespace xe::nfsc_stats {
inline std::atomic<uint64_t> upload_pages{0}, upload_page_bytes{0}, readback_bytes{0}, texture_bytes{0},
    texture_count{0};
}  // namespace xe::nfsc_stats
