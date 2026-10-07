vtk_add_test_cxx(vtkIOCGNSReaderCxxTests tests
  NO_VALID NO_OUTPUT
  TestCGNSFaceMesh.cxx
  TestCGNSNoFlowSolutionPointers.cxx
  TestCGNSReader.cxx
  TestCGNSReaderBCDirichlet.cxx
  TestCGNSReaderBCNeumann.cxx
  TestCGNSReaderHOElements.cxx
  TestCGNSReaderIgnoreMesh.cxx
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
