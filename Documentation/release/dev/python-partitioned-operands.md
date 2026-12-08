## Partitioned arrays pair operands with all their tuples

Operators and numpy ufuncs on a `VTKPartitionedArray` now treat it as one
array holding all its tuples, so `p + numpy.arange(len(p))` works, and results
don't depend on how the tuples are split into blocks.

Two partitioned arrays split into different blocks pair tuple by tuple, so
`a + b` works when `a` has blocks of 4 and 2 tuples and `b` blocks of 2 and 4;
it used to raise. When the tuples can't be the first axis of the result, as in
`p + x` with a 1-component `p` and an `x` of shape `(3, 1)`, the result is a
plain numpy array, without the `dataset` and `association` of `p`.

The results of the `*_per_block()` functions of `vtkmodules.util.functions`,
and results computed from them alone, are marked as per-block results and pair
block by block, so `p - mean_per_block(p, axis=0)` subtracts the mean of each
block from its tuples. A per-block value goes with the components of its
block, also in a block with as many tuples as components, where it used to go
with the tuples. Other partitioned arrays with as many blocks but a different
number of tuples no longer pair block by block.
