= Introduction
This project saught to explore the effects and use of different filters applied to the levels of a log-structure merge-tree (LSM-tree). While most modern systems use a Bloom filter, it occurred to me that the traditional Bloom filter does not allow for insertions and deletions, as such I hypothesiszed a filter that allows for insertions and deletions might obtain a speedup for some operations. The filter I chose to test this theory was the cuckoo filter. Because the size (in bytes) of the input is not large enough to be kept on disk, all "disk" pages are simulated and are actually resident in DRAM. Because of this, some of the speedup is not as apparent as it would be if the structure were on disk.
= Speedup Compared to Baseline
#figure(
	image("../plots/1_speedup_vs_size.png")
)
The baseline implementation does not use any filters at all, and as expected both filtered implementations are consistently faster for point lookup. It is also clear that the implementation with the cuckoo filter trends faster than the Bloom filter implementation. Because filtering is not used in range queries the filters have no noticable implementation. However, because of the need to update the filters when merging insertion and deletion events, the time is negatively impacted and the baseline performs better.
= Extra Reads
#figure(
	image("../plots/2_reads_per_op.png", width: 50%)
)
As expected, the number of page reads per operation is consistently larger for the non-filtered implementation, though there is no noticable difference between the Bloom filter and the cuckoo filter.
= Memory Overhead
#figure(
	image("../plots/5_memory_overhead.png")
)
Because of the extra memory required for the filters, the memory overhead of the filtered versions are consistently greater than those for the non-filtered version. The design of the cuckoo hash fundamentally requires more than that of the Bloom filter, and this design difference is very clearly demonstrated by the above figure.
= Citations
O’Neil, P., Cheng, E., Gawlick, D., & O’Neil, E. (1996). The log-structured merge-tree (LSM-tree).\ $quad quad$ _Acta Informatica, 33(4)_, 351–385. https://doi.org/10.1007/s002360050048 \
Fan, B., Andersen, D. G., Kaminsky, M., & Mitzenmacher, M. D. (2014). Cuckoo filter. _Proceedings of \ $quad quad$the 10th ACM International on Conference on Emerging Networking Experiments and Technologies_,  \ $quad quad$75–88. https://doi.org/10.1145/2674005.2674994 \
Bloom, B. H. (1970). Space/time trade-offs in hash coding with allowable errors. _Communications of  \ $quad quad$the ACM, 13(7)_, 422–426. https://doi.org/10.1145/362686.362692 
