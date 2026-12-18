// Minimal stand-in for Xenia's base/math.h: the helpers the vendored GPU headers use.
#pragma once
#include <cstddef>
#include <cstdint>
#include <type_traits>
namespace xe {
template <typename T, size_t N> constexpr size_t countof(T (&)[N]) { return N; }
template <typename T> constexpr T align(T value, T alignment) { return (value + alignment - 1) / alignment * alignment; }
template <typename T> constexpr T round_up(T value, T multiple) { return value ? (value + multiple - 1) / multiple * multiple : 0; }
template <typename T> constexpr bool is_pow2(T value) { return value && !(value & (value - 1)); }
inline uint32_t log2_ceil(uint32_t v) { uint32_t r = 0; while ((1u << r) < v) r++; return r; }
inline uint32_t log2_floor(uint32_t v) { uint32_t r = 0; while (v >>= 1) r++; return r; }
}
namespace xe {
inline uint32_t bit_count(uint32_t v) { return uint32_t(__builtin_popcount(v)); }
inline uint32_t bit_count(uint64_t v) { return uint32_t(__builtin_popcountll(v)); }
}
