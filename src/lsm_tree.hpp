#pragma once
// Basic LSM-tree after O'Neil, Cheng, Gawlick, O'Neil, "The Log-Structured Merge-Tree" (Acta Informatica 1996).
//
//   C0            : memory resident ordered tree (std::map)
//   C1 .. C(K)    : "disk" components, sorted runs packed 100% full into 4 KiB pages,
//                   with an in-memory fence-pointer directory (first key of each page)
//
// Simplifications w.r.t. the paper (see README):
//   * "Disk" components live in RAM, but all access goes through a page model and
//     page reads/writes are counted in Stats.
//   * The rolling merge is replaced by a whole-component merge: when Ci-1 exceeds its
//     threshold it is merged completely into Ci. No concurrency control / recovery.
//
// The filter policy is a template parameter, so baseline / bloom / cuckoo share
// exactly the same code; the only difference is the Filter type.
#include <algorithm>
#include <cassert>
#include <map>
#include <optional>
#include <vector>

#include "entry.hpp"
#include "filters.hpp"

namespace lsm {

struct Config {
  size_t c0_capacity = size_t(1) << 15;  // entries in C0 before it is flushed
  size_t size_ratio = 16;                // |Ci| / |Ci-1|  (the paper's r)
  size_t num_levels = 4;                 // C0 + three disk components C1, C2, C3
};

struct Stats {
  uint64_t page_reads = 0;        // 4 KiB pages read (queries and merges)
  uint64_t page_writes = 0;       // 4 KiB pages written (merges)
  uint64_t filter_probes = 0;
  uint64_t filter_negatives = 0;  // probes that let us skip a page read
  uint64_t false_positives = 0;   // filter said "maybe" but the key was not in the page
};

template <class Filter>
class LSMTree {
 public:
  static constexpr const char* name() { return Filter::kName; }

  explicit LSMTree(Config cfg = {}) : cfg_(cfg) {
    assert(cfg.num_levels >= 2);
    disk_.resize(cfg.num_levels - 1);
    size_t cap = cfg.c0_capacity;
    for (size_t i = 0; i + 1 < disk_.size(); ++i) {
      cap *= cfg.size_ratio;
      cap_.push_back(cap);
    }
  }

  // ---------------------------------------------------------------- updates
  void insert(uint64_t key, uint64_t value) {
    assert(value != kTombstone);
    put(key, value);
  }
  void erase(uint64_t key) { put(key, kTombstone); }

  // ----------------------------------------------------------- point lookup
  std::optional<uint64_t> get(uint64_t key) {
    auto it = c0_.find(key);
    if (it != c0_.end()) return live(it->second);
    for (const Level& L : disk_) {
      if (L.data.empty() || key < L.data.front().key || key > L.data.back().key) continue;
      if constexpr (Filter::kEnabled) {
        ++stats_.filter_probes;
        if (!L.filter.may_contain(key)) { ++stats_.filter_negatives; continue; }
      }
      // fence pointers (memory) locate the one page that can hold the key
      size_t p = std::upper_bound(L.fences.begin(), L.fences.end(), key) - L.fences.begin() - 1;
      ++stats_.page_reads;
      size_t b = p * kEntriesPerPage, e = std::min(L.data.size(), b + kEntriesPerPage);
      auto first = L.data.begin() + b, last = L.data.begin() + e;
      auto pos = std::lower_bound(first, last, key, [](const Entry& x, uint64_t k) { return x.key < k; });
      if (pos != last && pos->key == key) return live(pos->value);  // newest version wins
      if constexpr (Filter::kEnabled) ++stats_.false_positives;
    }
    return std::nullopt;
  }

  // ------------------------------------------------------------ range query
  // Returns all live entries with lo <= key <= hi, sorted. Every component must be
  // consulted (point filters cannot help with ranges).
  void range(uint64_t lo, uint64_t hi, std::vector<Entry>& out) {
    out.clear();
    std::vector<Entry> acc, tmp;
    for (auto it = c0_.lower_bound(lo); it != c0_.end() && it->first <= hi; ++it)
      acc.push_back({it->first, it->second});
    for (const Level& L : disk_) {  // newest component first
      if (L.data.empty() || hi < L.data.front().key || lo > L.data.back().key) continue;
      auto b = std::lower_bound(L.data.begin(), L.data.end(), lo,
                                [](const Entry& x, uint64_t k) { return x.key < k; });
      auto e = std::upper_bound(L.data.begin(), L.data.end(), hi,
                                [](uint64_t k, const Entry& x) { return k < x.key; });
      size_t s = b - L.data.begin(), t = e - L.data.begin();
      size_t first_page = s / kEntriesPerPage;
      size_t last_page = (t > s ? t - 1 : s) / kEntriesPerPage;
      stats_.page_reads += last_page - first_page + 1;
      if (t > s) {
        tmp.clear();
        merge_runs(acc.data(), acc.size(), &*b, t - s, tmp, false);
        acc.swap(tmp);
      }
    }
    for (const Entry& e : acc)
      if (e.value != kTombstone) out.push_back(e);
  }

  // --------------------------------------------------------- introspection
  const Config& config() const { return cfg_; }
  const Stats& stats() const { return stats_; }
  void reset_stats() { stats_ = Stats{}; }

  size_t entry_count() const {  // entries physically stored (incl. tombstones)
    size_t n = c0_.size();
    for (const Level& L : disk_) n += L.data.size();
    return n;
  }
  size_t filter_bytes() const {
    size_t n = 0;
    for (const Level& L : disk_) n += L.filter.memory_bytes();
    return n;
  }
  std::vector<size_t> level_sizes() const {
    std::vector<size_t> v{c0_.size()};
    for (const Level& L : disk_) v.push_back(L.data.size());
    return v;
  }

 private:
  struct Level {
    std::vector<Entry> data;        // sorted, unique keys, 100% packed
    std::vector<uint64_t> fences;   // first key of every page
    Filter filter;

    void install(std::vector<Entry>&& d) {
      data = std::move(d);
      fences.clear();
      fences.reserve((data.size() + kEntriesPerPage - 1) / kEntriesPerPage);
      for (size_t i = 0; i < data.size(); i += kEntriesPerPage) fences.push_back(data[i].key);
      filter.build(data);
    }
    void clear() {
      std::vector<Entry>().swap(data);
      std::vector<uint64_t>().swap(fences);
      filter.build(data);
    }
  };

  static std::optional<uint64_t> live(uint64_t v) {
    return v == kTombstone ? std::nullopt : std::optional<uint64_t>(v);
  }
  static uint64_t pages(size_t n) { return (n + kEntriesPerPage - 1) / kEntriesPerPage; }

  // Merge two sorted runs; entries of `a` (newer) shadow equal keys of `b` (older).
  static void merge_runs(const Entry* a, size_t na, const Entry* b, size_t nb,
                         std::vector<Entry>& out, bool drop_tombstones) {
    auto push = [&](const Entry& e) {
      if (!(drop_tombstones && e.value == kTombstone)) out.push_back(e);
    };
    size_t i = 0, j = 0;
    while (i < na && j < nb) {
      if (a[i].key < b[j].key) push(a[i++]);
      else if (b[j].key < a[i].key) push(b[j++]);
      else { push(a[i]); ++i; ++j; }
    }
    while (i < na) push(a[i++]);
    while (j < nb) push(b[j++]);
  }

  void put(uint64_t key, uint64_t value) {
    c0_[key] = value;
    if (c0_.size() >= cfg_.c0_capacity) flush_c0();
  }

  // Migrate C0 into C1; cascade into C2, C3 whenever a component exceeds its threshold.
  void flush_c0() {
    std::vector<Entry> run;
    run.reserve(c0_.size());
    for (const auto& kv : c0_) run.push_back({kv.first, kv.second});
    c0_.clear();
    for (size_t i = 0; i < disk_.size(); ++i) {
      Level& L = disk_[i];
      const bool last = (i + 1 == disk_.size());
      std::vector<Entry> merged;
      merged.reserve(run.size() + L.data.size());
      stats_.page_reads += pages(L.data.size());  // the run itself is in memory
      merge_runs(run.data(), run.size(), L.data.data(), L.data.size(), merged, last);
      if (!last && merged.size() > cap_[i]) {  // overflow: keep going without writing Ci
        L.clear();
        run = std::move(merged);
        continue;
      }
      if (merged.size() != merged.capacity()) merged.shrink_to_fit();
      stats_.page_writes += pages(merged.size());
      L.install(std::move(merged));
      break;
    }
  }

  Config cfg_;
  std::map<uint64_t, uint64_t> c0_;
  std::vector<Level> disk_;
  std::vector<size_t> cap_;  // thresholds of C1..C(K-1); the last component is unbounded
  Stats stats_;
};

using BaselineLSM = LSMTree<NoFilter>;
using BloomLSM = LSMTree<BloomFilter>;
using CuckooLSM = LSMTree<CuckooFilter>;

}  // namespace lsm
