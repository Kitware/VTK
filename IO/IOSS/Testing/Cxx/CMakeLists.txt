vtk_add_test_cxx(vtkIOIOSSCxxTests tests
  TestIOSSApplyDisplacementsCGNS.cxx
  TestIOSSAssemblies.cxx,NO_VALID
  TestIOSSAttributes.cxx,NO_VALID
  TestIOSSCGNS.cxx
  TestIOSSExodus2DVector.cxx,NO_VALID
  TestIOSSExodus.cxx,NO_VALID
  TestIOSSExodusDynamicTopology.cxx,NO_VALID
  TestIOSSExodusFilters.cxx,NO_VALID
  TestIOSSExodusMergeEntityBlocks.cxx,NO_VALID
  TestIOSSExodusParallelWriter.cxx,NO_SERDES
  TestIOSSExodusRestarts.cxx,NO_VALID
  TestIOSSExodusSetArrays.cxx
  TestIOSSExodusWriterCrinkleClip.cxx
  TestIOSSExodusWriterClip.cxx
  TestIOSSExodusWriter.cxx
  TestIOSSFilePatternMatching.cxx,NO_VALID
  TestIOSSGroupAlphabeticVectorFieldComponents.cxx,NO_VALID,NO_OUTPUT
  TestIOSSNoElementBlocks.cxx,NO_VALID
  TestIOSSReadAllFilesToDetermineStructure.cxx,NO_VALID
  TestIOSSTri6.cxx
  TestIOSSUnsupported.cxx,NO_VALID
  TestIOSSWedge21.cxx
  TestIOSSWriterMultipleEntityTypes.cxx,NO_VALID
  TestIOSSGhostArray.cxx,NO_VALID
)

if (TARGET VTK::catalyst)
  vtk_add_test_cxx(vtkIOIOSSCxxTests tests
    TestIOSSCatalystCGNS.cxx
    TestIOSSCatalystExodus.cxx
  )
endif()

if (VTK_USE_LARGE_DATA)
  vtk_add_test_cxx(vtkIOIOSSCxxTests tests
    TestIOSSSuperelements.cxx,NO_VALID)
endif()

if (TARGET VTK::FiltersParallel AND TARGET VTK::RenderingParallel AND TARGET VTK::mpi)
  set (vtkIOIOSSCxxTests_NUMPROCS 4)
  vtk_add_test_mpi(vtkIOIOSSCxxTests tests
    TestIOSSExodusDynamicTopology.cxx,NO_VALID,TESTING_DATA
    TestIOSSExodusParallelWriter.cxx,TESTING_DATA
    TestIOSSExodusPartitionedFiles.cxx,TESTING_DATA
    TestIOSSExodusRanksWithoutCells.cxx,NO_VALID,TESTING_DATA
    TestIOSSExodusRestarts.cxx,NO_VALID,TESTING_DATA
    TestIOSSExodusSingleFileParallel.cxx,NO_VALID,TESTING_DATA)
  if (TARGET VTK::catalyst)
    vtk_add_test_mpi(vtkIOIOSSCxxTests tests
      TestIOSSCatalystExodus.cxx,TESTING_DATA
      TestIOSSCatalystOneCell.cxx,NO_VALID,TESTING_DATA
    )
  endif ()
endif()

vtk_test_cxx_executable(vtkIOIOSSCxxTests tests)
