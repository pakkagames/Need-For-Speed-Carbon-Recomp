// nfsc shim: no Xenia emulator object; the GPU code only checks it for null.
#ifndef XENIA_EMULATOR_H_
#define XENIA_EMULATOR_H_
#include <string>
namespace xe {
namespace apu {
class AudioSystem;
}
class Emulator {
 public:
  apu::AudioSystem* audio_system() const { return nullptr; }
  bool ShowNativeCrashDialog(std::string) { return false; }
};
}  // namespace xe
#endif
