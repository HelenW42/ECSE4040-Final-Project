#!/usr/bin/env python3
"""Plot the CSVs written by lsm_bench.

	python3 scripts/plot_results.py --results results --out plots [--size 25] [--show]

Figures:
  1_speedup_vs_size.png      speedup over baseline (range / point / insert+delete) vs. size
  2_reads_per_op.png         page reads per operation vs. size
  3_workload_latency.png     latency of every workload at one size (default: 2^25 or largest available)
  4_mixed33_latency_vs_size  latency of the 33/33/33 workload vs. size
  5_memory_overhead.png      (heap in use - bytes of data) vs. size
"""
import argparse
import os

import matplotlib
import pandas as pd

VARIANTS = ["baseline", "bloom", "cuckoo"]
COLORS = {"baseline": "#555555", "bloom": "#1f77b4", "cuckoo": "#d62728"}
MARKERS = {"baseline": "o", "bloom": "s", "cuckoo": "^"}
SINGLE = [("range", "Range query"), ("point", "Point lookup"), ("insdel", "Insert/delete (70/30)")]
WORKLOAD_LABELS = {
	"range": "100% range",
	"point": "100% point",
	"insdel": "100% ins/del\n(70/30)",
	"mixed_33": "33/33/33",
	"range60": "60% range\n20 point, 20 ins/del",
	"point60": "60% point\n20 range, 20 ins/del",
	"insdel60": "60% ins/del\n20 point, 20 range",
}


def size_ticks(ax, sizes):
	ax.set_xticks(sizes)
	ax.set_xticklabels([f"2^{s}" for s in sizes])
	ax.set_xlabel("Size (elements)")


def save(fig, out, name):
	path = os.path.join(out, name)
	fig.tight_layout()
	fig.savefig(path, dpi=150)
	print("wrote", path)


def main():
	ap = argparse.ArgumentParser()
	ap.add_argument("--results", default="results")
	ap.add_argument("--out", default="plots")
	ap.add_argument("--size", type=int, default=25, help="log2 size for the per-workload figure")
	ap.add_argument("--show", action="store_true")
	a = ap.parse_args()
	if not a.show:
		matplotlib.use("Agg")
	import matplotlib.pyplot as plt

	os.makedirs(a.out, exist_ok=True)
	lat = pd.read_csv(os.path.join(a.results, "latency.csv"))
	mem = pd.read_csv(os.path.join(a.results, "memory.csv"))
	variants = [v for v in VARIANTS if v in set(lat.variant)]
	sizes = sorted(lat.log2n.unique())

	def series(df, v, col):
		d = df[df.variant == v].sort_values("log2n")
		return d.log2n.values, d[col].values

	# 1 ---- speedup vs baseline ------------------------------------------------
	fig, axes = plt.subplots(1, 3, figsize=(15, 4))
	for ax, (wl, title) in zip(axes, SINGLE):
		d = lat[lat.workload == wl]
		bx, by = series(d, "baseline", "avg_latency_ns")
		for v in variants:
			if v == "baseline":
				continue
			x, y = series(d, v, "avg_latency_ns")
			ax.plot(x, by / y, marker=MARKERS[v], color=COLORS[v], label=v)
		ax.axhline(1.0, color=COLORS["baseline"], ls="--", lw=1, label="baseline")
		ax.set_title(title)
		ax.set_ylabel("speedup vs baseline (times faster)")
		size_ticks(ax, sizes)
		ax.grid(alpha=0.3)
		ax.legend()
	fig.suptitle("Speedup over baseline (>1 = faster than baseline)")
	save(fig, a.out, "1_speedup_vs_size.png")

	# 2 ---- reads per op ------------------------------------------------------
	fig, axes = plt.subplots(figsize=(6, 4))
	d = lat[lat.workload == "point"]
	for v in variants:
		x, y = series(d, v, "reads_per_op")
		axes.plot(x, y, marker=MARKERS[v], color=COLORS[v], label=v)
	axes.set_title("Point lookup")
	axes.set_ylabel("4 KiB page reads per operation")
	size_ticks(axes, sizes)
	axes.grid(alpha=0.3)
	axes.legend()
	fig.suptitle("Page reads per operation (inserts/deletes: amortized merge reads)")
	save(fig, a.out, "2_reads_per_op.png")

	# 3 ---- latency per workload at one size ---------------------------------
	size = a.size if a.size in sizes else max(sizes)
	if size != a.size:
		print(f"note: size 2^{a.size} not in results, using 2^{size}")
	d = lat[lat.log2n == size]
	wls = [w for w in WORKLOAD_LABELS if w in set(d.workload)]
	fig, ax = plt.subplots(figsize=(13, 5))
	width = 0.8 / len(variants)
	for i, v in enumerate(variants):
		vals = [d[(d.variant == v) & (d.workload == w)].avg_latency_ns.iloc[0] / 1000 for w in wls]
		xs = [j + (i - (len(variants) - 1) / 2) * width for j in range(len(wls))]
		bars = ax.bar(xs, vals, width, color=COLORS[v], label=v)
		ax.bar_label(bars, fmt="%.1f", fontsize=7, padding=1)
	ax.set_xticks(range(len(wls)))
	ax.set_xticklabels([WORKLOAD_LABELS[w] for w in wls], fontsize=8)
	ax.set_yscale("log")
	ax.set_ylabel("average latency per operation (µs, log scale)")
	ax.set_title(f"Latency per workload, size 2^{size}")
	ax.grid(axis="y", alpha=0.3)
	ax.legend()
	save(fig, a.out, "3_workload_latency.png")

	# 4 ---- mixed 33% latency vs size -----------------------------------------
	fig, ax = plt.subplots(figsize=(7, 4.5))
	d = lat[lat.workload == "mixed_33"]
	for v in variants:
		x, y = series(d, v, "avg_latency_ns")
		ax.plot(x, y / 1000, marker=MARKERS[v], color=COLORS[v], label=v)
	ax.set_ylabel("average latency per operation (µs)")
	ax.set_title("33% range / 33% point / 33% insert-delete")
	size_ticks(ax, sizes)
	ax.grid(alpha=0.3)
	ax.legend()
	save(fig, a.out, "4_mixed33_latency_vs_size.png")

	# 5 ---- memory overhead ---------------------------------------------------
	fig, axes = plt.subplots(1, 2, figsize=(12, 4.5))
	msizes = sorted(mem.log2n.unique())
	for v in variants:
		x, y = series(mem, v, "overhead_bytes")
		_, n = series(mem, v, "entries")
		axes[0].plot(x, y / 2**20, marker=MARKERS[v], color=COLORS[v], label=v)
		axes[1].plot(x, y / n * 8, marker=MARKERS[v], color=COLORS[v], label=v)
	axes[0].set_ylabel("overhead (MiB) = heap in use − data bytes")
	axes[0].set_yscale("symlog", linthresh=0.1)
	axes[1].set_ylabel("overhead (bits per stored entry)")
	for ax in axes:
		size_ticks(ax, msizes)
		ax.grid(alpha=0.3)
		ax.legend()
	fig.suptitle("Memory overhead (measured live heap minus 16 B * entries)")
	save(fig, a.out, "5_memory_overhead.png")

	if a.show:
		plt.show()


if __name__ == "__main__":
	main()
