## Python reductions count every point and cell once

The reductions in `vtkmodules.util.functions` (`sum`, `mean`, `var`, `std`,
`min`, `max`, `all` and the count used by `mean`), over all the tuples, now
skip ghost cells, duplicate points and hidden points and cells. The pieces of
a mesh, the partitions of a `vtkPartitionedDataSet` or one dataset per MPI
rank, usually share the points on their boundaries without marking them:
they have no ghost array, or one that marks only hidden points, as a blanked
structured grid's does. For the reductions that count values, those points
are now found with `vtkGhostCellsGenerator` and counted once, so the results
are those of the whole mesh. The data isn't changed.

The numpy statistics on partitioned arrays (`numpy.median`, `percentile`,
`quantile`, `average`, `histogram`, `bincount`, `prod`, `count_nonzero`,
`any` and the NaN-ignoring reductions) skip the same points and cells.

The per-block reductions skip ghosts only where a ghost array marks them.
