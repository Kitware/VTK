# Three ranks, so that some blocks are on more than one rank.
set(vtkParallelMPI_NUMPROCS 3)
vtk_add_test_python_mpi(TestParallelFunctions.py NO_DATA NO_OUTPUT NO_VALID)
