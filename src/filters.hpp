#pragma once
// Membership filters used as a compile-time policy of LSMTree<Filter>.
//   NoFilter     -> baseline
//   BloomFilter  -> B. H. Bloom, "Space/time trade-offs in hash coding with allowable errors", CACM 1970
//   CuckooFilter -> Fan et al., "Cuckoo Filter: Practically Better Than Bloom", CoNEXT 2014
#include <algorithm>
#include <cmath>
#include <vector>

#include "entry.hpp"

namespace lsm {

// ---------------------------------------------------------------- baseline
struct NoFilter {
  static constexpr bool kEnabled = false;
  static constexpr const char* kName = "baseline";
  void build(const std::vector<Entry>&) {}
  bool may_contain(uint64_t) const { return true; }
  size_t memory_bytes() const { return 0; }
};

// ------------------------------------------------------------------- Bloom
class BloomFilter {
 public:
  static constexpr bool kEnabled = true;
  static constexpr const char* kName = "bloom";
  static constexpr double kBitsPerKey = 10.0;  // ~0.8% false positives
  static constexpr unsigned kNumHashes = 7;    // round(ln2 * bits/key)

  void build(const std::vector<Entry>& es) {
    if (es.empty()) {
      std::vector<uint64_t>().swap(bits_);
      nbits_ = 0;
      return;
    }
    nbits_ = (static_cast<uint64_t>(std::ceil(es.size() * kBitsPerKey)) + 63) / 64 * 64;
    bits_.assign(nbits_ / 64, 0);
    for (const Entry& e : es) add(e.key);
  }

  bool may_contain(uint64_t key) const {
    if (nbits_ == 0) return false;
    uint64_t h1 = mix64(key), h2 = mix64(h1) | 1;
    for (unsigned i = 0; i < kNumHashes; ++i) {
      uint64_t pos = (h1 + i * h2) % nbits_;
      if (!(bits_[pos >> 6] & (1ULL << (pos & 63)))) return false;
    }
    return true;
  }

  size_t memory_bytes() const { return bits_.capacity() * sizeof(uint64_t); }

 private:
  void add(uint64_t key) {
    uint64_t h1 = mix64(key), h2 = mix64(h1) | 1;
    for (unsigned i = 0; i < kNumHashes; ++i) {
      uint64_t pos = (h1 + i * h2) % nbits_;
      bits_[pos >> 6] |= 1ULL << (pos & 63);
    }
  }
  std::vector<uint64_t> bits_;
  uint64_t nbits_ = 0;
};

// ------------------------------------------------------------------ Cuckoo
// Partial-key cuckoo filter: 4-way buckets, 16-bit fingerprints (0 = empty slot).
// The bucket count is not restricted to a power of two; the alternate bucket is
//   alt(i, fp) = (c(fp) - i) mod nb      (an involution, so alt(alt(i)) == i)
class CuckooFilter {
 public:
  static constexpr bool kEnabled = true;
  static constexpr const char* kName = "cuckoo";
  static constexpr unsigned kSlots = 4;
  static constexpr int kMaxKicks = 500;
  static constexpr double kTargetLoad = 0.90;

  void build(const std::vector<Entry>& es) {
    if (es.empty()) {
      std::vector<uint16_t>().swap(table_);
      nb_ = 0;
      return;
    }
    nb_ = static_cast<uint64_t>(std::ceil(es.size() / (kSlots * kTargetLoad)));
    while (!try_build(es)) nb_ = nb_ + nb_ / 20 + 1;  // grow 5% and retry on (rare) failure
  }

  bool may_contain(uint64_t key) const {
    if (nb_ == 0) return false;
    uint64_t h = mix64(key);
    uint16_t fp = fingerprint(h);
    uint64_t i1 = h % nb_, i2 = alt(i1, fp);
    return has(i1, fp) || has(i2, fp);
  }

  size_t memory_bytes() const { return table_.capacity() * sizeof(uint16_t); }

 private:
  static uint16_t fingerprint(uint64_t h) {
    uint16_t fp = static_cast<uint16_t>(h >> 48);
    return fp ? fp : 1;
  }
  uint64_t alt(uint64_t i, uint16_t fp) const { return (mix64(fp) % nb_ + nb_ - i) % nb_; }
  bool has(uint64_t b, uint16_t fp) const {
    const uint16_t* s = &table_[b * kSlots];
    return s[0] == fp || s[1] == fp || s[2] == fp || s[3] == fp;
  }
  bool put(uint64_t b, uint16_t fp) {
    uint16_t* s = &table_[b * kSlots];
    for (unsigned i = 0; i < kSlots; ++i)
      if (s[i] == 0) { s[i] = fp; return true; }
    return false;
  }
  uint64_t next_rand() {
    rng_ ^= rng_ << 13; rng_ ^= rng_ >> 7; rng_ ^= rng_ << 17;
    return rng_;
  }
  bool insert(uint64_t key) {
    uint64_t h = mix64(key);
    uint16_t fp = fingerprint(h);
    uint64_t i1 = h % nb_, i2 = alt(i1, fp);
    if (put(i1, fp) || put(i2, fp)) return true;
    uint64_t i = (next_rand() & 1) ? i1 : i2;
    for (int k = 0; k < kMaxKicks; ++k) {
      unsigned slot = next_rand() % kSlots;
      std::swap(fp, table_[i * kSlots + slot]);
      i = alt(i, fp);
      if (put(i, fp)) return true;
    }
    return false;
  }
  bool try_build(const std::vector<Entry>& es) {
    table_.assign(nb_ * kSlots, 0);
    rng_ = 0x9E3779B97F4A7C15ULL;
    for (const Entry& e : es)
      if (!insert(e.key)) return false;
    return true;
  }
  std::vector<uint16_t> table_;
  uint64_t nb_ = 0;
  uint64_t rng_ = 0x9E3779B97F4A7C15ULL;
};

}  // namespace lsm
