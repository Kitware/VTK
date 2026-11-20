## Partitioned arrays pair operands with all their tuples

Operators and numpy ufuncs on a `VTKPartitionedArray` now treat it as one
array holding all its tuples, so `p + numpy.arange(len(p))` works, and results
don't depend on how the tuples are split into blocks.
