#include "dettrace/hash.hpp"

#include <cstring>

namespace dettrace {

namespace {
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;
}  // namespace

uint64_t fnv1a64(const void* data, size_t n) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  uint64_t hash = kFnvOffset;
  for (size_t i = 0; i < n; ++i) {
    hash ^= static_cast<uint64_t>(bytes[i]);
    hash *= kFnvPrime;
  }
  return hash;
}

uint64_t hash_doubles(const std::vector<double>& values) {
  // Deliberately hash the raw representation. +0.0 and -0.0 differ, and any
  // change in summation order produces a different byte sequence.
  return fnv1a64(values.data(), values.size() * sizeof(double));
}

uint64_t hash_bytes(const std::vector<uint8_t>& bytes) {
  return fnv1a64(bytes.data(), bytes.size());
}

uint64_t hash_string(const std::string& value) {
  return fnv1a64(value.data(), value.size());
}

uint64_t hash_u64(uint64_t value) {
  uint8_t bytes[8];
  for (int i = 0; i < 8; ++i) {
    bytes[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xffu);
  }
  return fnv1a64(bytes, sizeof(bytes));
}

uint64_t hash_combine(uint64_t seed, uint64_t value) {
  uint64_t h = seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
  return h;
}

uint64_t splitmix64(uint64_t value) {
  value += 0x9e3779b97f4a7c15ULL;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
  return value ^ (value >> 31);
}

}  // namespace dettrace
