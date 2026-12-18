// Minimal stand-in for Xenia's base/byte_order.h.
#pragma once
#include <cstdint>
namespace xe {
inline uint16_t byte_swap(uint16_t v) { return __builtin_bswap16(v); }
inline uint32_t byte_swap(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t byte_swap(uint64_t v) { return __builtin_bswap64(v); }
inline int16_t byte_swap(int16_t v) { return int16_t(__builtin_bswap16(uint16_t(v))); }
inline int32_t byte_swap(int32_t v) { return int32_t(__builtin_bswap32(uint32_t(v))); }
inline float byte_swap(float v) { uint32_t u; __builtin_memcpy(&u, &v, 4); u = __builtin_bswap32(u); __builtin_memcpy(&v, &u, 4); return v; }
}
namespace xe {
// A little-endian stored value (the host is little-endian, so it's the plain value).
template <typename T> struct le { T value; operator T() const { return value; } le& operator=(T v) { value = v; return *this; } };
}
