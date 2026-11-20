## Partitioned arrays: per-block results, `nonzero()` and `where()`

`VTKPartitionedArray` now supports blocks that are scalars, such as the
result of `functions.max_per_block()`, `numpy.nonzero()` and a `nonzero()`
method, whose per-block indices can index and assign, and `numpy.where()`.
