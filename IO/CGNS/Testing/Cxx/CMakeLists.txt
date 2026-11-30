vtk_add_test_cxx(vtkIOCGNSReaderCxxTests tests
  NO_VALID NO_OUTPUT
  TestCGNSFaceMesh.cxx
  TestCGNSNoFlowSolutionPointers.cxx
  TestCGNSReader.cxx
  TestCGNSReaderBCDirichlet.cxx
  TestCGNSReaderBCNeumann.cxx
  TestCGNSReaderHOElements.cxx
  TestCGNSReaderIgnoreMesh.cxx
  TestCGNSReaderLargeElementRange.cxx
  TestCGNSReaderMeshCaching.cxx
  TestCGNSReaderMissingBase.cxx
  TestCGNSReaderMixedElementNodes.cxx
  TestCGNSReaderUserDefinedData.cxx
  TestCGNSReaderZonePointers.cxx
  TestCGNSUnsteadyFields.cxx
  TestCGNSUnsteadyGrid.cxx
  TestCGNSUnsteadyTemporalSolution.cxx
  TestCGNSReaderPatchesAsElementNodes.cxx
  TestCGNSReaderSharedFaces.cxx
  TestCGNSFlipFaceNormals.cxx
  TestReadCGNSSolution.cxx
  TestCGNSReaderLibVersionFree.cxx
  TestCONVERGECFDCGNSReader.cxx)
vtk_test_cxx_executable(vtkIOCGNSReaderCxxTests tests)

if (TARGET VTK::ParallelMPI)
  set(TestCGNSReaderZonePointersMPI_NUMPROCS 2)
  vtk_add_test_mpi(vtkIOCGNSReaderCxxTests-MPI mpiTests TESTING_DATA NO_VALID
    TestCGNSReaderZonePointersMPI.cxx)
  vtk_test_cxx_executable(vtkIOCGNSReaderCxxTests-MPI mpiTests)
endif()
