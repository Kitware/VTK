## Python reductions count every point and cell once

The reductions in `vtkmodules.util.functions` (`sum`, `mean`, `var`, `std`,
`min`, `max`, `all` and the count used by `mean`), over all the tuples, now
skip ghost cells, duplicate points and hidden points and cells. The partitions of a
`vtkPartitionedDataSet`, or the pieces of one mesh on different MPI ranks,
must have the same dataset type. Mixed types raise `ValueError`.
For point reductions that count values, `vtkGhostCellsGenerator` from
`vtkFiltersParallelDIY2` finds shared points even when only some interfaces
have duplicate flags. Existing ghost flags determine which copies are
eligible to contribute. The input datasets are unchanged.

The numpy statistics on partitioned arrays (`numpy.median`, `percentile`,
`quantile`, `average`, `histogram`, `bincount`, `prod`, `count_nonzero`,
`any` and the NaN-ignoring reductions) skip the same points and cells.

The per-block reductions skip ghosts only where a ghost array marks them.

`len()` and `.shape` still count every point and cell of every piece, so when
pieces share points, `functions.sum(a) / len(a)` differs from `functions.mean(a)`.
