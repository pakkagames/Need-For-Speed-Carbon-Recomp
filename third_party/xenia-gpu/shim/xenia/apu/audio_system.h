// nfsc shim.
#ifndef XENIA_APU_AUDIO_SYSTEM_H_
#define XENIA_APU_AUDIO_SYSTEM_H_
#include <string>
namespace xe {
namespace apu {
class AudioSystem {
 public:
  std::string name() const { return {}; }
};
}  // namespace apu
}  // namespace xe
#endif
