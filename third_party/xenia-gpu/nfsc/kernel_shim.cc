// nfsc: host threads for Xenia's GPU code (see shim/xenia/kernel/xthread.h).
#include "xenia/kernel/xthread.h"

#include "xenia/base/threading.h"

namespace xe {
namespace kernel {
namespace {
thread_local XThread* g_current_thread = nullptr;
}

bool XThread::IsInThread(XThread* thread) { return g_current_thread == thread; }
bool XThread::IsInThread() { return g_current_thread != nullptr; }

int XHostThread::Create() {
  thread_ = std::thread([this] {
    g_current_thread = this;
    if (!name_.empty()) xe::threading::set_name(name_);
    host_fn_();
    g_current_thread = nullptr;
  });
  thread_id_ = thread_.get_id();
  return 0;
}

}  // namespace kernel
}  // namespace xe
