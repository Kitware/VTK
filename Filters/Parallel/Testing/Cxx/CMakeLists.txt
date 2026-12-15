vtk_add_test_cxx(vtkFiltersParallelCxxTests testsStd
  TestAlignImageDataSetFilter.cxx,NO_VALID
  TestAngularPeriodicFilter.cxx
  TestGaussianQuadratureIntegration.cxx,NO_VALID
  TestGeometryFilterDispatcher.cxx
  TestGeometryFilterDispatcherPointIdentity.cxx,NO_VALID
  TestMultiVariateToRGBA.cxx
  TestMultiVariateToRGBADegenerate.cxx,NO_VALID
  TestMultiVariateToRGBALens.cxx,NO_VALID
  TestMultiVariateToRGBATableTypes.cxx,NO_VALID
  TestMultiVariateToRGBAVisibleVariables.cxx,NO_VALID
  TestPOutlineFilter.cxx,NO_VALID
  )
vtk_test_cxx_executable(vtkFiltersParallelCxxTests testsStd)

if (TARGET VTK::ParallelMPI)
  set(vtkFiltersParallelCxxTests-MPI_NUMPROCS 2)
  vtk_add_test_mpi(vtkFiltersParallelCxxTests-MPI tests
    TESTING_DATA
    DistributedData.cxx
    DistributedDataRenderPass.cxx
    PTextureMapToSphere.cxx
    TestMultiVariateToRGBA.cxx
    TestPHyperTreeGridProbeFilter.cxx
    TestPExtractDataArraysOverTime.cxx,NO_VALID
    TestPartitionBalancer.cxx,NO_VALID
    TransmitImageData.cxx
    TransmitImageDataRenderPass.cxx
    TransmitRectilinearGrid.cxx
    TransmitStructuredGrid.cxx
    )
  vtk_add_test_mpi(vtkFiltersParallelCxxTests-MPI no_data_tests
    ParallelResampling.cxx
    TestMultiVariateToRGBAEmptyPiece.cxx,NO_VALID
    TestMultiVariateToRGBAParallel.cxx,NO_VALID
    UnitTestPMaskPoints.cxx
    TestGenerateProcessIds.cxx,NO_VALID
    TestGenerateProcessIdsHTG.cxx,NO_VALID
    TestGeometryFilterDispatcherPointIdentityMPI.cxx,NO_VALID
    TestPAxisAlignedReflectionFilter.cxx,NO_VALID
    TestPOutlineFilter.cxx,NO_VALID
    )

  # We want 4 processes to test the vtkAggregateDataSetFilter
  # and vtkHyperTreeGridGhostCellsGenerator properly
  set(vtkFiltersParallelCxxTests-MPI_NUMPROCS 4)
  vtk_add_test_mpi(vtkFiltersParallelCxxTests-MPI no_data_tests_4_procs
    AggregateDataSet.cxx
    TestGenerateGlobalIdsHTG.cxx,NO_VALID
    TestGroupDataSetHTGGhostCellsGeneration.cxx,NO_VALID
  )
  vtk_add_test_mpi(vtkFiltersParallelCxxTests-MPI tests_4_procs
    TESTING_DATA
    TestHyperTreeGridGhostCellsGenerator.cxx,NO_VALID
  )

  if (TARGET VTK::FiltersParallelMPI)
    set(vtkFiltersParallelCxxTests-MPI_NUMPROCS 2)
    vtk_add_test_mpi(vtkFiltersParallelCxxTests-MPI parallel_mpi_tests
        TestPHyperTreeGridGradient.cxx,NO_VALID
      )
  endif()

  set(all_tests
    ${tests}
    ${no_data_tests}
    ${no_data_tests_4_procs}
    ${tests_4_procs}
    ${parallel_mpi_tests}
    )
  vtk_test_cxx_executable(vtkFiltersParallelCxxTests-MPI all_tests)
endif()
