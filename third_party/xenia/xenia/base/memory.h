// Minimal stand-in for Xenia's base/memory.h.
#pragma once
#include <cstring>
#include <cstdint>
namespace xe {
using fourcc_t = uint32_t;
constexpr fourcc_t make_fourcc(char a, char b, char c, char d) {
  return fourcc_t((uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) | (uint32_t(uint8_t(c)) << 8) | uint32_t(uint8_t(d)));
}
}
namespace xe {
constexpr fourcc_t make_fourcc(const char (&s)[5]) { return make_fourcc(s[0], s[1], s[2], s[3]); }
}
namespace xe {
template <typename T> inline void copy_and_swap(T* dest, const T* src, size_t count) {
  for (size_t i = 0; i < count; i++) {
    T v = src[i];
    if constexpr (sizeof(T) == 4) { uint32_t u; __builtin_memcpy(&u, &v, 4); u = __builtin_bswap32(u); __builtin_memcpy(&v, &u, 4); }
    dest[i] = v;
  }
}
}
