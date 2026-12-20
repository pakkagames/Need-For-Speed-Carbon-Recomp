// nfsc shim: the small part of Xenia's kernel threads that the GPU code uses (host threads only).
#ifndef XENIA_KERNEL_XTHREAD_H_
#define XENIA_KERNEL_XTHREAD_H_

#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "xenia/base/threading.h"

namespace xe {
namespace kernel {

class KernelState;
class XProcess;

enum class X_KPROCESSOR_MODE { KernelMode = 0, UserMode = 1 };

class XThread {
 public:
  virtual ~XThread() = default;
  static bool IsInThread(XThread* thread);
  static bool IsInThread();
  void set_name(const std::string& name) { name_ = name; }
  const std::string& name() const { return name_; }
  void set_can_debugger_suspend(bool) {}
  void SetPriority(int) {}
  std::thread::id thread_id() const { return thread_id_; }

 protected:
  std::string name_;
  std::thread::id thread_id_;
};

// Runs a host function on its own std::thread.
class XHostThread : public XThread {
 public:
  XHostThread(KernelState*, uint32_t /*stack_size*/, uint32_t /*creation_flags*/,
              std::function<int()> host_fn, XProcess* = nullptr)
      : host_fn_(std::move(host_fn)) {}
  ~XHostThread() override {
    if (thread_.joinable()) thread_.join();
  }
  int Create();
  // Xenia's XThread::thread() is the host thread object; only these two calls are made on it.
  struct HostThread {
    void Resume() {}
    void set_priority(int32_t) {}
  };
  HostThread* thread() { return &host_thread_; }
  int Wait(uint32_t, X_KPROCESSOR_MODE, uint32_t, uint64_t*) {
    if (thread_.joinable()) thread_.join();
    return 0;
  }

 private:
  std::function<int()> host_fn_;
  std::thread thread_;
  HostThread host_thread_;
};

// Xenia's intrusive reference; here a plain owner (the GPU code only ever holds one).
template <typename T>
class object_ref {
 public:
  object_ref() = default;
  explicit object_ref(T* value) : value_(value) {}
  T* get() const { return value_.get(); }
  T* operator->() const { return value_.get(); }
  explicit operator bool() const { return bool(value_); }
  void reset() { value_.reset(); }

 private:
  std::unique_ptr<T> value_;
};

}  // namespace kernel
}  // namespace xe

#endif
