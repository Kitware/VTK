## Parallel reductions in Python no longer need mpi4py

The parallel reductions in `vtkmodules.util.functions` and the legacy
`vtkmodules.numpy_interface.algorithms` now communicate through
`vtkMultiProcessController.AllReduce`, so they give global results in any VTK
built with MPI, with or without `VTK::ParallelMPI4Py`. Passing
`controller=vtkDummyController()` keeps a reduction local.

This also fixes `functions.all()` under MPI, reductions on ranks without
data, infinite `min()` and `max()` results, and `IndexError`s from
`unstructured_from_composite_arrays()`.
