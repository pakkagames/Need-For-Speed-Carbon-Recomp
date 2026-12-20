// nfsc: replaces Xenia's xbyak-based CPU feature detection with CPUID (only BMI1 and MOVDIR64B are used
// by the GPU and memory code).
#include "xenia/base/platform.h"
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif

namespace xe {
namespace amd64 {
namespace {
uint64_t g_feature_flags = 0;
bool g_initialized = false;
void Cpuid(int leaf, int subleaf, int regs[4]) {
#if defined(_MSC_VER)
  __cpuidex(regs, leaf, subleaf);
#else
  __cpuid_count(leaf, subleaf, regs[0], regs[1], regs[2], regs[3]);
#endif
}
}  // namespace

void InitFeatureFlags() {
  int r[4];
  Cpuid(0, 0, r);
  uint64_t flags = 0;
  if (r[0] >= 7) {
    Cpuid(7, 0, r);
    if (r[1] & (1 << 3)) flags |= kX64EmitBMI1;
    if (r[1] & (1 << 8)) flags |= kX64EmitBMI2;
    if (r[1] & (1 << 5)) flags |= kX64EmitAVX2;
    if (r[2] & (1 << 28)) flags |= kX64EmitMovdir64M;
  }
  g_feature_flags = flags;
  g_initialized = true;
}

uint64_t GetFeatureFlags() {
  if (!g_initialized) InitFeatureFlags();
  return g_feature_flags;
}
}  // namespace amd64
}  // namespace xe
