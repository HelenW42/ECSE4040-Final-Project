// Benchmark driver: latency, reads/op and memory overhead for baseline / bloom / cuckoo LSM-trees.
// Writes results/latency.csv and results/memory.csv (consumed by scripts/plot_results.py).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <random>
#include <string>

#include "lsm_tree.hpp"

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
#if defined(__GLIBC__)
#include <malloc.h>
#define HAVE_HEAP_TRACKING 1
#endif

// ---------------------------------------------------------------------------
// Heap tracking: replace global operator new/delete so we can report the *actual*
// number of live heap bytes (including allocator padding and std::map node overhead).
// ---------------------------------------------------------------------------
static std::atomic<long long> g_heap_live{0};
#ifdef HAVE_HEAP_TRACKING
void* operator new(std::size_t n) {
  void* p = std::malloc(n ? n : 1);
  if (!p) throw std::bad_alloc();
  g_heap_live.fetch_add(static_cast<long long>(malloc_usable_size(p)), std::memory_order_relaxed);
  return p;
}
void operator delete(void* p) noexcept {
  if (!p) return;
  g_heap_live.fetch_sub(static_cast<long long>(malloc_usable_size(p)), std::memory_order_relaxed);
  std::free(p);
}
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
#endif
static long long heap_live() { return g_heap_live.load(std::memory_order_relaxed); }

using Clock = std::chrono::steady_clock;
using lsm::Entry;
using lsm::mix64;

struct Options {
  int min_log2 = 15, max_log2 = 25, step = 2;
  size_t ops = 100000;
  uint64_t range_len = 100;   // expected number of entries returned by a range query
  double hit_ratio = 0.5;     // fraction of point lookups that target an existing key
  uint64_t seed = 1;
  size_t max_ops = 400000;    // cap on ops per workload
  double min_flushes = 4;     // update workloads run until >= this many C0 flushes' worth of inserts
  std::string out = "results";
  std::string variants = "baseline,bloom,cuckoo";
};

struct Workload {
  const char* name;
  double range, point, insdel;  // fractions
};
// first three = single-operation workloads; the rest are the mixed loads
static const Workload kWorkloads[] = {
    {"range", 1, 0, 0},         {"point", 0, 1, 0},          {"insdel", 0, 0, 1},
    {"mixed_33", 1 / 3., 1 / 3., 1 / 3.}, {"range60", 0.6, 0.2, 0.2},
    {"point60", 0.2, 0.6, 0.2}, {"insdel60", 0.2, 0.2, 0.6}};
constexpr double kInsertFraction = 0.7;  // insdel = 70% insert / 30% delete

enum class OpType { Range, Point, Insert, Delete };
struct Op { OpType t; uint64_t a, b; };

// Workloads that modify the tree run long enough to trigger several C0 flushes, otherwise
// the amortized merge I/O would be invisible (or dominated by whether a flush happened to
// fall inside a short measurement window). Same op count for every variant.
static size_t ops_for(const Workload& w, const Options& o, const lsm::Config& cfg) {
  if (w.insdel == 0) return o.ops;
  size_t need = static_cast<size_t>(o.min_flushes * cfg.c0_capacity / (w.insdel * kInsertFraction)) + 1;
  return std::min(std::max(o.ops, need), o.max_ops);
}

static std::vector<Op> gen_ops(const Workload& w, size_t widx, size_t nops, size_t N, const Options& o) {
  std::mt19937_64 rng(o.seed * 0x9E3779B97F4A7C15ULL ^ (N * 1000003ULL) ^ (widx * 7919ULL));
  std::uniform_real_distribution<double> u(0, 1);
  const uint64_t width = (UINT64_MAX / N) * o.range_len;
  uint64_t fresh = N + widx * (uint64_t(1) << 24);  // ids never used by the initial load or by other workloads
  std::vector<Op> ops;
  ops.reserve(nops);
  for (size_t i = 0; i < nops; ++i) {
    double r = u(rng);
    if (r < w.range) {
      uint64_t lo = rng(), hi = lo + width < lo ? UINT64_MAX : lo + width;
      ops.push_back({OpType::Range, lo, hi});
    } else if (r < w.range + w.point) {
      uint64_t key = u(rng) < o.hit_ratio ? mix64(rng() % N) : mix64((1ULL << 62) + (rng() >> 2));
      ops.push_back({OpType::Point, key, 0});
    } else if (u(rng) < kInsertFraction) {
      ops.push_back({OpType::Insert, mix64(fresh++), i + 1});
    } else {
      ops.push_back({OpType::Delete, mix64(rng() % N), 0});
    }
  }
  return ops;
}

static volatile uint64_t g_sink;

template <class Tree>
static void run_variant(int log2n, const Options& o, std::ofstream& lat, std::ofstream& mem) {
  const size_t N = size_t(1) << log2n;
  const long long heap_before = heap_live();
  Tree tree;
  auto t0 = Clock::now();
  for (size_t i = 0; i < N; ++i) tree.insert(mix64(i), i);
  double load_s = std::chrono::duration<double>(Clock::now() - t0).count();

  // ---- memory overhead: actual live heap - bytes of stored data
  long long heap = heap_live() - heap_before;
  long long data = static_cast<long long>(tree.entry_count() * sizeof(Entry));
  mem << Tree::name() << ',' << log2n << ',' << tree.entry_count() << ',' << data << ',' << heap << ','
      << (heap - data) << ',' << tree.filter_bytes() << '\n';
  std::fprintf(stderr, "  %-8s 2^%-2d load %.1fs  data %.1f MiB  overhead %.1f MiB (filters %.1f MiB)\n",
               Tree::name(), log2n, load_s, data / 1048576.0, (heap - data) / 1048576.0,
               tree.filter_bytes() / 1048576.0);

  // ---- workloads
  std::vector<Entry> buf;
  for (size_t w = 0; w < sizeof(kWorkloads) / sizeof(kWorkloads[0]); ++w) {
    std::vector<Op> ops = gen_ops(kWorkloads[w], w, ops_for(kWorkloads[w], o, tree.config()), N, o);
    tree.reset_stats();
    uint64_t sink = 0;
    auto s = Clock::now();
    for (const Op& op : ops) {
      switch (op.t) {
        case OpType::Range: tree.range(op.a, op.b, buf); sink += buf.size(); break;
        case OpType::Point: { auto r = tree.get(op.a); sink += r ? *r : 1; break; }
        case OpType::Insert: tree.insert(op.a, op.b); break;
        case OpType::Delete: tree.erase(op.a); break;
      }
    }
    double ns = std::chrono::duration<double, std::nano>(Clock::now() - s).count();
    g_sink = g_sink + sink;
    const lsm::Stats& st = tree.stats();
    lat << Tree::name() << ',' << log2n << ',' << kWorkloads[w].name << ',' << ops.size() << ','
        << ns / ops.size() << ',' << double(st.page_reads) / ops.size() << ','
        << double(st.page_writes) / ops.size() << ',' << st.filter_probes << ',' << st.filter_negatives
        << ',' << st.false_positives << '\n';
    lat.flush();
  }
}

int main(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    auto arg = [&](const char* f) { return std::strcmp(argv[i], f) == 0 && i + 1 < argc; };
    if (arg("--min-log2")) o.min_log2 = std::atoi(argv[++i]);
    else if (arg("--max-log2")) o.max_log2 = std::atoi(argv[++i]);
    else if (arg("--step")) o.step = std::atoi(argv[++i]);
    else if (arg("--ops")) o.ops = std::strtoull(argv[++i], nullptr, 10);
    else if (arg("--range-len")) o.range_len = std::strtoull(argv[++i], nullptr, 10);
    else if (arg("--hit-ratio")) o.hit_ratio = std::atof(argv[++i]);
    else if (arg("--max-ops")) o.max_ops = std::strtoull(argv[++i], nullptr, 10);
    else if (arg("--min-flushes")) o.min_flushes = std::atof(argv[++i]);
    else if (arg("--seed")) o.seed = std::strtoull(argv[++i], nullptr, 10);
    else if (arg("--out")) o.out = argv[++i];
    else if (arg("--variants")) o.variants = argv[++i];
    else if (std::strcmp(argv[i], "--quick") == 0) o.max_log2 = 20;
    else {
      std::fprintf(stderr,
                   "usage: %s [--min-log2 15] [--max-log2 25] [--step 2] [--ops 100000] [--range-len 100]\n"
                   "          [--hit-ratio 0.5] [--min-flushes 4] [--max-ops 400000] [--seed 1] [--out results] [--variants baseline,bloom,cuckoo] [--quick]\n",
                   argv[0]);
      return 1;
    }
  }
#ifndef HAVE_HEAP_TRACKING
  std::fprintf(stderr, "warning: heap tracking needs glibc; memory.csv will be meaningless on this platform\n");
#endif
  std::filesystem::create_directories(o.out);
  std::ofstream lat(o.out + "/latency.csv"), mem(o.out + "/memory.csv");
  lat << "variant,log2n,workload,ops,avg_latency_ns,reads_per_op,writes_per_op,filter_probes,filter_negatives,false_positives\n";
  mem << "variant,log2n,entries,data_bytes,heap_bytes,overhead_bytes,filter_bytes\n";

  auto want = [&](const char* v) { return o.variants.find(v) != std::string::npos; };
  // always make sure the largest size is measured
  for (int k = o.min_log2; k <= o.max_log2; k += o.step) {
    std::fprintf(stderr, "size 2^%d\n", k);
    if (want("baseline")) run_variant<lsm::BaselineLSM>(k, o, lat, mem);
    if (want("bloom")) run_variant<lsm::BloomLSM>(k, o, lat, mem);
    if (want("cuckoo")) run_variant<lsm::CuckooLSM>(k, o, lat, mem);
    mem.flush();
    if (k + o.step > o.max_log2 && k != o.max_log2) k = o.max_log2 - o.step;  // land exactly on max
  }
  std::fprintf(stderr, "done -> %s/{latency,memory}.csv\n", o.out.c_str());
  return 0;
}
