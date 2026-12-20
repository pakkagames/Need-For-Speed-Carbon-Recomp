// nfsc shim: the game is statically recompiled, there is no guest CPU emulator; this only carries memory.
#ifndef XENIA_CPU_PROCESSOR_H_
#define XENIA_CPU_PROCESSOR_H_
#include "xenia/base/byte_stream.h"
#include "xenia/cpu/mmio_handler.h"
namespace xe {
class Memory;
namespace cpu {
class Processor {
 public:
  explicit Processor(Memory* memory) : memory_(memory) {}
  Memory* memory() const { return memory_; }

 private:
  Memory* memory_;
};
}  // namespace cpu
}  // namespace xe
#endif
