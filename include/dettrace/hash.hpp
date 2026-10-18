#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dettrace {

// FNV-1a 64-bit hash over an arbitrary byte range.
uint64_t fnv1a64(const void* data, size_t n);

// Hash the raw IEEE-754 bit patterns of a vector of doubles. Reordering the
// elements changes the hash, which is exactly what DetTrace needs to detect
// order-sensitive reductions.
uint64_t hash_doubles(const std::vector<double>& values);

// Convenience overloads used by graph/ops/trace code.
uint64_t hash_bytes(const std::vector<uint8_t>& bytes);
uint64_t hash_string(const std::string& value);
uint64_t hash_u64(uint64_t value);
uint64_t hash_combine(uint64_t seed, uint64_t value);

// Stateless mixing function used to derive per-node RNG seeds.
uint64_t splitmix64(uint64_t value);

}  // namespace dettrace
