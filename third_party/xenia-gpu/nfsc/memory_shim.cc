// nfsc: guest memory for Xenia's GPU code (see shim/xenia/memory.h).
//
// Physical memory is one section mapped three times (0xA0000000, 0xC0000000, 0xE0000000 views), so a
// watched page is protected in all three views. Write watches use read-only pages; read watches (the
// GPU providing data on first access, used for resolve read-back) use no-access pages. A vectored
// exception handler catches the faults, runs the callbacks and makes the pages accessible again.

#include "xenia/memory.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "xenia/base/platform_win.h"

namespace nfsc::kernel { std::string HostThreadName(uint32_t hostThreadId); }

namespace xe {
namespace {
// Per thread: write faults handled and the time spent in the handler (most of it waiting for the
// global critical region, which the GPU thread holds while it works). Reported by FaultReport().
struct ThreadFaults {
  uint32_t tid = 0;
  std::atomic<uint64_t> count{0}, ns{0}, max_ns{0};
};
std::mutex g_thread_faults_lock;
std::vector<ThreadFaults*> g_thread_faults;
ThreadFaults& MyFaults() {
  thread_local ThreadFaults* mine = [] {
    auto* t = new ThreadFaults;
    t->tid = GetCurrentThreadId();
    std::lock_guard lock(g_thread_faults_lock);
    g_thread_faults.push_back(t);
    return t;
  }();
  return *mine;
}

constexpr uint32_t kPhysicalSize = 0x20000000;
constexpr uint32_t kViews[] = {0xA0000000u, 0xC0000000u, 0xE0000000u};
constexpr uint8_t kWatchWrite = 1, kWatchRead = 2;

Memory* g_memory = nullptr;
std::atomic<uint64_t> g_fault_count{0}, g_fault_ns{0};
// Fault statistics since the last FaultReport (updated under the global lock).
uint64_t g_region_faults[kPhysicalSize >> 22], g_read_faults, g_write_faults, g_released_pages, g_releases,
    g_rewatched_pages, g_hot_releases;

LONG CALLBACK FaultHandler(PEXCEPTION_POINTERS info) {
  if (!g_memory || info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
      info->ExceptionRecord->NumberParameters < 2) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  void* address = reinterpret_cast<void*>(info->ExceptionRecord->ExceptionInformation[1]);
  bool write = info->ExceptionRecord->ExceptionInformation[0] == 1;
  LARGE_INTEGER t0, t1, f;
  QueryPerformanceCounter(&t0);
  bool handled = g_memory->HandleWriteFault(address, write);
  if (handled) {
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    g_fault_count++;
    uint64_t ns = uint64_t((t1.QuadPart - t0.QuadPart) * 1000000000.0 / double(f.QuadPart));
    g_fault_ns += ns;
    ThreadFaults& mine = MyFaults();
    mine.count++;
    mine.ns += ns;
    if (ns > mine.max_ns) mine.max_ns = ns;
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  // Not a watched page: say so (the crash handler may not get to), then let it crash as before.
  static std::atomic<int> reported{0};
  if (reported++ < 8) {
    uint8_t* base = g_memory->virtual_membase();
    auto* a = static_cast<uint8_t*>(address);
    std::fprintf(stderr, "[nfsc] memory: access violation (%s) at host %p (guest 0x%08llX) from %p\n",
                 info->ExceptionRecord->ExceptionInformation[0] == 1 ? "write" : info->ExceptionRecord->ExceptionInformation[0] == 8 ? "execute" : "read",
                 address, (unsigned long long)(a >= base && a < base + 0x100000000ull ? a - base : 0),
                 info->ExceptionRecord->ExceptionAddress);
    std::fflush(stderr);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

uint64_t Memory::fault_count() const { return g_fault_count; }
uint64_t Memory::fault_nanoseconds() const { return g_fault_ns; }

std::string Memory::FaultReport() {
  auto lock = global_critical_region::Acquire();
  char text[512];
  int n = std::snprintf(text, sizeof(text), "%llu write, %llu read; %llu releases of %.1f pages avg (%llu whole hot regions); %llu pages watched; top 4 MB regions:",
                        (unsigned long long)g_write_faults, (unsigned long long)g_read_faults,
                        (unsigned long long)g_releases, g_releases ? double(g_released_pages) / g_releases : 0.0, (unsigned long long)g_hot_releases,
                        (unsigned long long)g_rewatched_pages);
  for (int k = 0; k < 6; k++) {
    size_t best = 0;
    for (size_t i = 1; i < std::size(g_region_faults); i++)
      if (g_region_faults[i] > g_region_faults[best]) best = i;
    if (!g_region_faults[best]) break;
    n += std::snprintf(text + n, sizeof(text) - n, " %08zX=%llu", best << 22, (unsigned long long)g_region_faults[best]);
    g_region_faults[best] = 0;
  }
  std::fill(std::begin(g_region_faults), std::end(g_region_faults), 0);
  g_read_faults = g_write_faults = g_released_pages = g_releases = g_rewatched_pages = g_hot_releases = 0;
  std::string out = text;
  {
    std::lock_guard tl(g_thread_faults_lock);
    std::vector<std::pair<uint64_t, ThreadFaults*>> order;
    for (ThreadFaults* t : g_thread_faults) order.push_back({t->ns.load(), t});
    std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.first > b.first; });
    out += "; by thread (faults/total ms/longest ms):";
    for (size_t i = 0; i < order.size() && i < 6; i++) {
      ThreadFaults* t = order[i].second;
      if (!t->count) break;
      char item[96];
      std::snprintf(item, sizeof(item), " %s=%llu/%.1f/%.1f", nfsc::kernel::HostThreadName(t->tid).c_str(),
                    (unsigned long long)t->count.load(), t->ns.load() / 1e6, t->max_ns.load() / 1e6);
      out += item;
    }
    for (ThreadFaults* t : g_thread_faults) t->count = t->ns = t->max_ns = 0;
  }
  return out;
}

bool VirtualHeap::QueryRegionInfo(uint32_t base_address, HeapAllocationInfo* out_info) {
  // All of physical memory is committed and read-write as far as the GPU code is concerned.
  // One region from the page to the end of physical memory (callers check that a write fits in it).
  uint32_t page = (base_address & 0x1FFFFFFF) & ~0xFFFu;
  out_info->base_address = page;
  out_info->allocation_base = 0;
  out_info->allocation_protect = kMemoryProtectRead | kMemoryProtectWrite;
  out_info->allocation_size = kPhysicalSize;
  out_info->region_size = kPhysicalSize - page;
  out_info->state = kMemoryAllocationReserve | kMemoryAllocationCommit;
  out_info->protect = kMemoryProtectRead | kMemoryProtectWrite;
  return true;
}

Memory::Memory(uint8_t* guest_base, uint8_t* physical_view)
    : virtual_membase_(guest_base), physical_membase_(physical_view ? physical_view : guest_base + kViews[0]), physical_heap_(this) {
  SYSTEM_INFO system_info;
  GetSystemInfo(&system_info);
  page_size_ = system_info.dwPageSize;
  watched_.assign(kPhysicalSize / page_size_, 0);
  g_memory = this;
  fault_handler_ = AddVectoredExceptionHandler(1, FaultHandler);
}

Memory::~Memory() {
  if (fault_handler_) RemoveVectoredExceptionHandler(fault_handler_);
  if (g_memory == this) g_memory = nullptr;
  for (auto* entry : invalidation_callbacks_) delete entry;
  for (auto* entry : read_callbacks_) delete entry;
}

bool Memory::AddVirtualMappedRange(uint32_t, uint32_t, uint32_t, void* context, cpu::MMIOReadCallback read_callback,
                                   cpu::MMIOWriteCallback write_callback) {
  mmio_context_ = context;
  mmio_read_ = read_callback;
  mmio_write_ = write_callback;
  return true;
}

void* Memory::RegisterPhysicalMemoryInvalidationCallback(PhysicalMemoryInvalidationCallback callback,
                                                         void* callback_context) {
  auto lock = global_critical_region::Acquire();
  auto* entry = new std::pair<PhysicalMemoryInvalidationCallback, void*>(callback, callback_context);
  invalidation_callbacks_.push_back(entry);
  return entry;
}

void Memory::UnregisterPhysicalMemoryInvalidationCallback(void* callback_handle) {
  auto lock = global_critical_region::Acquire();
  auto* entry = static_cast<std::pair<PhysicalMemoryInvalidationCallback, void*>*>(callback_handle);
  invalidation_callbacks_.erase(std::remove(invalidation_callbacks_.begin(), invalidation_callbacks_.end(), entry),
                                invalidation_callbacks_.end());
  delete entry;
}

void* Memory::RegisterPhysicalMemoryReadCallback(PhysicalMemoryReadCallback callback, void* callback_context) {
  auto lock = global_critical_region::Acquire();
  auto* entry = new std::pair<PhysicalMemoryReadCallback, void*>(callback, callback_context);
  read_callbacks_.push_back(entry);
  return entry;
}

void Memory::UnregisterPhysicalMemoryReadCallback(void* callback_handle) {
  auto lock = global_critical_region::Acquire();
  auto* entry = static_cast<std::pair<PhysicalMemoryReadCallback, void*>*>(callback_handle);
  read_callbacks_.erase(std::remove(read_callbacks_.begin(), read_callbacks_.end(), entry), read_callbacks_.end());
  delete entry;
}

void Memory::SetProtection(uint32_t page_first, uint32_t page_count, bool) {
  // Pages with the same watch state are protected together.
  uint32_t end = page_first + page_count;
  for (uint32_t run = page_first; run < end;) {
    uint8_t state = watched_[run];
    uint32_t run_end = run + 1;
    while (run_end < end && watched_[run_end] == state) run_end++;
    DWORD protect = (state & kWatchRead) ? PAGE_NOACCESS : (state & kWatchWrite) ? PAGE_READONLY : PAGE_READWRITE;
    for (uint32_t view : kViews) {
      DWORD old;
      VirtualProtect(virtual_membase_ + view + size_t(run) * page_size_, size_t(run_end - run) * page_size_, protect,
                     &old);
    }
    run = run_end;
  }
}

void Memory::EnablePhysicalMemoryAccessCallbacks(uint32_t physical_address, uint32_t length,
                                                 bool enable_invalidation_notifications, bool enable_data_providers) {
  physical_address &= 0x1FFFFFFF;
  if (!length || physical_address >= kPhysicalSize) return;
  length = std::min(length, kPhysicalSize - physical_address);
  uint8_t add = (enable_invalidation_notifications ? kWatchWrite : 0) | (enable_data_providers ? kWatchRead : 0);
  if (!add) return;
  auto lock = global_critical_region::Acquire();
  uint32_t first = physical_address / page_size_, last = (physical_address + length - 1) / page_size_;
  bool changed = false;
  for (uint32_t page = first; page <= last; page++) {
    if ((watched_[page] & add) != add) {
      watched_[page] |= add;
      g_rewatched_pages++;
      changed = true;
    }
  }
  if (changed) SetProtection(first, last - first + 1, true);
}

void Memory::UnwatchPhysicalMemoryReads(uint32_t physical_address, uint32_t length) {
  physical_address &= 0x1FFFFFFF;
  if (!length || physical_address >= kPhysicalSize) return;
  length = std::min(length, kPhysicalSize - physical_address);
  uint32_t first = physical_address / page_size_, last = (physical_address + length - 1) / page_size_;
  for (uint32_t page = first; page <= last; page++) watched_[page] &= ~kWatchRead;
  SetProtection(first, last - first + 1, false);
}

void Memory::InvalidateRange(uint32_t physical_start, uint32_t length, bool write) {
  // Called with the global lock held.
  uint32_t page_count = uint32_t(watched_.size());
  uint32_t first = physical_start / page_size_, last = (physical_start + length - 1) / page_size_;
  bool read_watched = false;
  for (uint32_t page = first; page <= last; page++) read_watched |= (watched_[page] & kWatchRead) != 0;
  if (read_watched) {
    // Read watches: the GPU provides the data. It copies a whole resolve at once, so the whole run of
    // read-watched pages around the access is opened up first (otherwise every page it touches would
    // fault again, inside this handler).
    uint32_t run_first = first, run_last = last;
    while (run_first > 0 && (watched_[run_first - 1] & kWatchRead)) run_first--;
    while (run_last + 1 < page_count && (watched_[run_last + 1] & kWatchRead)) run_last++;
    std::vector<uint8_t> write_state(watched_.begin() + run_first, watched_.begin() + run_last + 1);
    for (uint32_t page = run_first; page <= run_last; page++) watched_[page] = 0;
    SetProtection(run_first, run_last - run_first + 1, false);
    for (auto* entry : read_callbacks_)
      entry->first(entry->second, run_first * page_size_, (run_last - run_first + 1) * page_size_);
    // Write watches stay (the data provided is what the texture cache expects to be there).
    for (uint32_t page = run_first; page <= run_last; page++)
      watched_[page] |= write_state[page - run_first] & kWatchWrite;
    SetProtection(run_first, run_last - run_first + 1, true);
  }
  if (!write) return;
  bool write_watched = false;
  for (uint32_t page = first; page <= last; page++) write_watched |= (watched_[page] & kWatchWrite) != 0;
  if (!write_watched) return;
  // Write watches: tell the caches, then release what every one of them agrees can be unwatched (and
  // at least the pages written).
  uint64_t unwatch_start = 0, unwatch_end = kPhysicalSize;
  for (auto* entry : invalidation_callbacks_) {
    std::pair<uint32_t, uint32_t> range = entry->first(entry->second, physical_start, length, false);
    unwatch_start = std::max<uint64_t>(unwatch_start, range.first);
    unwatch_end = std::min<uint64_t>(unwatch_end, uint64_t(range.first) + range.second);
  }
  uint32_t release_first = first, release_last = last;
  if (unwatch_end > unwatch_start) {
    release_first = std::min<uint32_t>(release_first, uint32_t(unwatch_start / page_size_));
    release_last = std::max<uint32_t>(release_last, uint32_t((unwatch_end - 1) / page_size_));
  }
  release_last = std::min<uint32_t>(release_last, page_count - 1);
  for (uint32_t page = release_first; page <= release_last; page++) watched_[page] &= ~kWatchWrite;
  g_releases++;
  g_released_pages += release_last - release_first + 1;
  SetProtection(release_first, release_last - release_first + 1, false);
}

void Memory::TriggerPhysicalWrite(uint32_t physical_address, uint32_t length) {
  physical_address &= 0x1FFFFFFF;
  if (!length || physical_address >= kPhysicalSize) return;
  length = std::min(length, kPhysicalSize - physical_address);
  auto lock = global_critical_region::Acquire();
  InvalidateRange(physical_address, length, true);
}

bool Memory::HandleWriteFault(void* host_address, bool write) {
  auto* address = static_cast<uint8_t*>(host_address);
  for (uint32_t view : kViews) {
    uint8_t* view_base = virtual_membase_ + view;
    if (address < view_base || address >= view_base + kPhysicalSize) continue;
    uint32_t physical = uint32_t(address - view_base);
    auto lock = global_critical_region::Acquire();
    if (!watched_[physical / page_size_]) {
      // Not watched any more: another thread may have unwatched the page (and made it writable)
      // between this thread's faulting access and taking the lock. If it is accessible now, retry the
      // access instead of treating it as a crash (seen as rare writes to physical memory at race end).
      MEMORY_BASIC_INFORMATION info;
      if (VirtualQuery(address, &info, sizeof(info)) == sizeof(info) && info.State == MEM_COMMIT) {
        DWORD p = info.Protect & 0xFF;
        bool writable = p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE || p == PAGE_WRITECOPY ||
                        p == PAGE_EXECUTE_WRITECOPY;
        bool readable = writable || p == PAGE_READONLY || p == PAGE_EXECUTE_READ;
        if (write ? writable : readable) return true;
      }
      return false;
    }
    g_region_faults[physical >> 22]++;
    (write ? g_write_faults : g_read_faults)++;
    // Hot regions: the game rewrites some 4 MB regions every frame (dynamic vertex data), and each
    // fault only releases what the caches had uploaded from around the page (about 256 KB), so one
    // region faulted about 19 times a frame. After NFSC_HOT_REGION_FAULTS (default 120) write faults
    // in a region within one second, a write fault there invalidates and releases the whole region.
    // The caches are told about all of it, so nothing goes stale (data that wasn't rewritten is just
    // uploaded again). Skipped if the region has read-watched pages (resolve data). 0 turns it off.
    static const uint32_t hot_threshold = [] {
      const char* e = std::getenv("NFSC_HOT_REGION_FAULTS");
      return e ? uint32_t(std::atoi(e)) : 120u;
    }();
    if (write && hot_threshold) {
      static uint32_t window_faults[kPhysicalSize >> 22], last_window_faults[kPhysicalSize >> 22];
      static uint64_t window_start = 0;
      uint64_t now = GetTickCount64();
      if (now - window_start >= 1000) {
        std::copy(std::begin(window_faults), std::end(window_faults), std::begin(last_window_faults));
        std::fill(std::begin(window_faults), std::end(window_faults), 0);
        window_start = now;
      }
      uint32_t region = physical >> 22;
      window_faults[region]++;
      if (last_window_faults[region] >= hot_threshold || window_faults[region] >= hot_threshold) {
        uint32_t region_first = (region << 22) / page_size_, region_pages = (1u << 22) / page_size_;
        bool has_read = false;
        for (uint32_t i = 0; i < region_pages && !has_read; i++) has_read = (watched_[region_first + i] & kWatchRead) != 0;
        if (!has_read) {
          g_hot_releases++;
          InvalidateRange(region << 22, 1u << 22, true);
          return true;
        }
      }
    }
    InvalidateRange(physical & ~(page_size_ - 1), page_size_, write);
    return true;
  }
  return false;
}

}  // namespace xe
