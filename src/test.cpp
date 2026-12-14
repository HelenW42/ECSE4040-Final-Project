// Correctness test: random operations checked against std::map for every variant.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

#include "lsm_tree.hpp"

template <class Tree>
static int check(const char* name) {
  lsm::Config cfg;
  cfg.c0_capacity = 64;  // tiny thresholds so merges reach every level
  cfg.size_ratio = 4;
  cfg.num_levels = 4;
  Tree t(cfg);
  std::map<uint64_t, uint64_t> ref;
  std::mt19937_64 rng(123);
  const uint64_t U = 20000;
  std::vector<lsm::Entry> got;
  int errors = 0;
  auto fail = [&](const char* what) { if (++errors < 10) std::printf("  [%s] mismatch: %s\n", name, what); };

  for (int i = 0; i < 300000; ++i) {
    uint64_t r = rng() % 100, k = rng() % U;
    if (r < 50) { uint64_t v = rng() % 1000000; t.insert(k, v); ref[k] = v; }
    else if (r < 70) { t.erase(k); ref.erase(k); }
    else if (r < 85) {
      auto g = t.get(k); auto it = ref.find(k);
      if (g.has_value() != (it != ref.end()) || (g && *g != it->second)) fail("get");
    } else {
      uint64_t hi = k + rng() % 300;
      t.range(k, hi, got);
      std::vector<lsm::Entry> want;
      for (auto it = ref.lower_bound(k); it != ref.end() && it->first <= hi; ++it) want.push_back({it->first, it->second});
      bool ok = got.size() == want.size();
      for (size_t j = 0; ok && j < got.size(); ++j) ok = got[j].key == want[j].key && got[j].value == want[j].value;
      if (!ok) fail("range");
    }
  }
  for (uint64_t k = 0; k < U; ++k) {  // exhaustive final check (also catches filter false negatives)
    auto g = t.get(k); auto it = ref.find(k);
    if (g.has_value() != (it != ref.end()) || (g && *g != it->second)) fail("final get");
  }
  auto sz = t.level_sizes();
  std::printf("%-9s %s  levels:", name, errors ? "FAIL" : "ok  ");
  for (size_t s : sz) std::printf(" %zu", s);
  std::printf("  filter bytes: %zu\n", t.filter_bytes());
  return errors;
}

int main() {
  int e = 0;
  e += check<lsm::BaselineLSM>("baseline");
  e += check<lsm::BloomLSM>("bloom");
  e += check<lsm::CuckooLSM>("cuckoo");
  return e ? 1 : 0;
}
