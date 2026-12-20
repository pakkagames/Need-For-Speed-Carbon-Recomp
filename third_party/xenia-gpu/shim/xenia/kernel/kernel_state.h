// nfsc shim: the kernel services Xenia's GPU code calls, provided by the recompiled game's runtime.
#ifndef XENIA_KERNEL_KERNEL_STATE_H_
#define XENIA_KERNEL_KERNEL_STATE_H_

#include <cstdint>

#include "xenia/kernel/xthread.h"
#include "xenia/xbox.h"

namespace xe {
class Emulator;
class Memory;
namespace cpu {
class Processor;
}
namespace kernel {

// Only title_id() is asked of the executable module (for trace file names).
class UserModule {
 public:
  uint32_t title_id() const { return 0; }
};

class KernelState {
 public:
  UserModule* GetExecutableModule() { return &module_; }
  // Called for each graphics interrupt (vblank, CP_INTERRUPT): run the title's callback.
  using InterruptHandler = void (*)(void* context, uint32_t callback, uint32_t user_data, uint32_t source,
                                    uint32_t cpu);

  KernelState(Memory* memory, InterruptHandler handler, void* handler_context)
      : memory_(memory), handler_(handler), handler_context_(handler_context) {}

  Memory* memory() const { return memory_; }
  cpu::Processor* processor() const { return nullptr; }
  Emulator* emulator() const { return nullptr; }
  XProcess* GetIdleProcess() const { return nullptr; }
  bool is_title_open() const { return true; }

  void EmulateCPInterruptDPC(uint32_t interrupt_callback, uint32_t interrupt_callback_data, uint32_t source,
                             uint32_t cpu) {
    if (handler_ && interrupt_callback) handler_(handler_context_, interrupt_callback, interrupt_callback_data, source, cpu);
  }

 private:
  Memory* memory_;
  InterruptHandler handler_;
  void* handler_context_;
  UserModule module_;
};

}  // namespace kernel
}  // namespace xe

#endif
