#pragma once
#include <cstddef>
namespace xe::literals { constexpr size_t operator""_KiB(unsigned long long v){return size_t(v)*1024;} constexpr size_t operator""_MiB(unsigned long long v){return size_t(v)*1024*1024;} }
