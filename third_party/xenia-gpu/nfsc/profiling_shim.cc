// nfsc: Xenia's profiler (microprofile) is compiled out (XE_OPTION_PROFILING=0); these are its entry points.
#include "xenia/base/profiling.h"

namespace xe {
bool Profiler::is_enabled() { return false; }
bool Profiler::is_visible() { return false; }
void Profiler::Initialize() {}
void Profiler::Dump() {}
void Profiler::Shutdown() {}
uint32_t Profiler::GetColor(const char*) { return 0; }
void Profiler::ThreadEnter(const char*) {}
void Profiler::ThreadExit() {}
void Profiler::ToggleDisplay() {}
void Profiler::TogglePause() {}
void Profiler::SetUserIO(size_t, ui::Window*, ui::Presenter*, ui::ImmediateDrawer*) {}
void Profiler::Present(ui::UIDrawContext&) {}
void Profiler::Flip() {}
}  // namespace xe
