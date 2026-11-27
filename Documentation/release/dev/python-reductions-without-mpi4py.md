## Parallel reductions in Python no longer need mpi4py

The parallel reductions in `vtkmodules.util.functions` and the legacy
`vtkmodules.numpy_interface.algorithms` now communicate through
`vtkMultiProcessController.AllReduce`, so they give global results in any VTK
built with MPI, with or without `VTK::ParallelMPI4Py`. Passing
`controller=vtkDummyController()` keeps a reduction local.

This also fixes `functions.all()` under MPI, reductions on ranks without
data or whose arrays have no tuples, infinite `min()` and `max()` results, and
errors from `unstructured_from_composite_arrays()`, including on ranks with no
blocks. A reduction over data with no values now gives `NoneArray`, in serial
as in parallel.
