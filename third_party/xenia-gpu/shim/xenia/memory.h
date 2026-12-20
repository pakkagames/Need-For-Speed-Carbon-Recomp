// nfsc shim for Xenia's guest memory: the recompiled game's runtime owns guest memory (one reservation
// with physical memory mapped at 0xA0000000, 0xC0000000 and 0xE0000000); this gives Xenia's GPU code the
// view of it that it expects, including write watches on physical pages (textures, vertex data) through
// page protection.
#ifndef XENIA_MEMORY_H_
#define XENIA_MEMORY_H_

#include <string>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

#include "xenia/base/byte_order.h"
#include "xenia/base/memory.h"
#include "xenia/base/mutex.h"
#include "xenia/cpu/mmio_handler.h"
#include "xenia/guest_pointers.h"

namespace xe {

enum MemoryAllocationFlag : uint32_t {
  kMemoryAllocationReserve = 1 << 0,
  kMemoryAllocationCommit = 1 << 1,
};

enum MemoryProtectFlag : uint32_t {
  kMemoryProtectRead = 1 << 0,
  kMemoryProtectWrite = 1 << 1,
  kMemoryProtectNoCache = 1 << 2,
  kMemoryProtectWriteCombine = 1 << 3,
  kMemoryProtectNoAccess = 0,
};

// Equivalent to the Win32 MEMORY_BASIC_INFORMATION struct.
struct HeapAllocationInfo {
  uint32_t base_address;
  uint32_t allocation_base;
  uint32_t allocation_protect;
  uint32_t allocation_size;
  uint32_t region_size;
  uint32_t state;
  uint32_t protect;
};

class Memory;

// Only region queries are made on the physical heap (is a resolve destination still writable memory).
class VirtualHeap {
 public:
  explicit VirtualHeap(Memory* memory) : memory_(memory) {}
  bool QueryRegionInfo(uint32_t base_address, HeapAllocationInfo* out_info);
  // Physical memory is always mapped read-write.
  xe::memory::PageAccess QueryRangeAccess(uint32_t, uint32_t) { return xe::memory::PageAccess::kReadWrite; }

 private:
  Memory* memory_;
};

class Memory {
 public:
  // guest_base: host address of guest address 0. The physical memory views are at guest_base +
  // 0xA0000000, + 0xC0000000 and + 0xE0000000.
  // physical_view: an unprotected view of physical memory for host access (or nullptr to use the
  // 0xA0000000 guest view).
  explicit Memory(uint8_t* guest_base, uint8_t* physical_view = nullptr);
  ~Memory();

  inline uint8_t* virtual_membase() const { return virtual_membase_; }
  template <typename T = uint8_t*>
  inline T TranslateVirtual(uint32_t guest_address) const {
    return reinterpret_cast<T>(virtual_membase_ + guest_address);
  }
  template <typename T>
  inline T* TranslateVirtual(TypedGuestPointer<T> guest_address) {
    return TranslateVirtual<T*>(guest_address.m_ptr);
  }
  inline uint8_t* physical_membase() const { return physical_membase_; }
  template <typename T = uint8_t*>
  inline T TranslatePhysical(uint32_t guest_address) const {
    return reinterpret_cast<T>(physical_membase_ + (guest_address & 0x1FFFFFFF));
  }

  // The GPU's MMIO registers are handled by the runtime, which forwards them to GraphicsSystem.
  bool AddVirtualMappedRange(uint32_t virtual_address, uint32_t mask, uint32_t size, void* context,
                             cpu::MMIOReadCallback read_callback, cpu::MMIOWriteCallback write_callback);
  void* mmio_context() const { return mmio_context_; }
  cpu::MMIOReadCallback mmio_read_callback() const { return mmio_read_; }
  cpu::MMIOWriteCallback mmio_write_callback() const { return mmio_write_; }

  typedef std::pair<uint32_t, uint32_t> (*PhysicalMemoryInvalidationCallback)(void* context_ptr,
                                                                              uint32_t physical_address_start,
                                                                              uint32_t length, bool exact_range);
  void* RegisterPhysicalMemoryInvalidationCallback(PhysicalMemoryInvalidationCallback callback,
                                                   void* callback_context);
  void UnregisterPhysicalMemoryInvalidationCallback(void* callback_handle);

  typedef std::pair<uint32_t, uint32_t> (*PhysicalMemoryReadCallback)(void* context_ptr,
                                                                      uint32_t physical_address_start,
                                                                      uint32_t length);
  void* RegisterPhysicalMemoryReadCallback(PhysicalMemoryReadCallback callback, void* callback_context);
  void UnregisterPhysicalMemoryReadCallback(void* callback_handle);

  // Protects the system pages of the range so that the first CPU write calls the invalidation
  // callbacks (and read watches are not supported: those ranges are treated as write watches).
  void EnablePhysicalMemoryAccessCallbacks(uint32_t physical_address, uint32_t length,
                                           bool enable_invalidation_notifications, bool enable_data_providers);
  void UnwatchPhysicalMemoryReads(uint32_t physical_address, uint32_t length);

  // For the runtime: before the host writes guest physical memory with something that is not a
  // plain CPU store (ReadFile into a guest buffer), call this so watched pages are released first.
  void TriggerPhysicalWrite(uint32_t physical_address, uint32_t length);

  VirtualHeap* GetPhysicalHeap() { return &physical_heap_; }

  // Watched-page faults so far and the time spent handling them (for the status report).
  uint64_t fault_count() const;
  uint64_t fault_nanoseconds() const;
  std::string FaultReport();

  // Handles an access fault at host_address; true if it was a watched page (now accessible).
  bool HandleWriteFault(void* host_address, bool write);

 private:
  void InvalidateRange(uint32_t physical_start, uint32_t length, bool write);
  void SetProtection(uint32_t page_first, uint32_t page_count, bool watched);

  uint8_t* virtual_membase_;
  uint8_t* physical_membase_;
  uint32_t page_size_;
  void* fault_handler_ = nullptr;
  VirtualHeap physical_heap_;
  void* mmio_context_ = nullptr;
  cpu::MMIOReadCallback mmio_read_ = nullptr;
  cpu::MMIOWriteCallback mmio_write_ = nullptr;
  std::recursive_mutex lock_;
  std::vector<uint8_t> watched_;  // one byte per system page of the 512 MB of physical memory
  std::vector<std::pair<PhysicalMemoryInvalidationCallback, void*>*> invalidation_callbacks_;
  std::vector<std::pair<PhysicalMemoryReadCallback, void*>*> read_callbacks_;
};

}  // namespace xe

#endif  // XENIA_MEMORY_H_
