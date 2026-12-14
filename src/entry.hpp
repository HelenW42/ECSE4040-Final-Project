#pragma once
#include <cstddef>
#include <cstdint>

namespace lsm {

// A deleted key is stored as an entry whose value is the tombstone marker.
constexpr uint64_t kTombstone = UINT64_MAX;

struct Entry {
  uint64_t key;
  uint64_t value;
};
static_assert(sizeof(Entry) == 16, "Entry must be 16 bytes (same as the paper's index entry)");

// Simulated disk page: 4 KiB, as in the paper's examples.
constexpr size_t kPageBytes = 4096;
constexpr size_t kEntriesPerPage = kPageBytes / sizeof(Entry);  // 256

// splitmix64 finalizer. It is a bijection on 64-bit integers, so distinct inputs
// give distinct outputs (the benchmark relies on this to generate unique keys).
inline uint64_t mix64(uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

}  // namespace lsm
