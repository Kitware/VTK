vtk_add_test_cxx(vtkIOHDFCxxTests tests
  TestHDFReader.cxx,NO_VALID
  TestHDFReaderTemporal.cxx,NO_VALID,NO_OUTPUT
  TestHDFWriter.cxx,NO_VALID
  TestHDFWriterTemporal.cxx,NO_VALID
  TestHDFWriterHTGTemporal.cxx,NO_VALID
  TestHDFWriterTableTemporal.cxx,NO_VALID
  TestHDFWriterChangingTopology.cxx,NO_VALID
  TestHDFWriterPolyhedra.cxx,NO_VALID
  )

if (TARGET VTK::ParallelMPI)
  set(configuration_tests
    TestHDFWriterUGConfigs.cxx,TESTING_DATA,NO_VALID
    TestHDFWriterPDConfigs.cxx,TESTING_DATA,NO_VALID
    TestHDFWriterPolyhedraConfigs.cxx,TESTING_DATA,NO_VALID
    TestHDFWriterCompositeConfigs.cxx,TESTING_DATA,NO_VALID
    TestHDFWriterCompositeMixedConfigs.cxx,TESTING_DATA,NO_VALID
  )
  set(shared_test_sources
    HDFWriterDistributedTestConfigurations.cxx
    HDFWriterDistributedTestSource.cxx
    HDFWriterDistributedTestUtilities.cxx
  )

  vtk_add_test_cxx(vtkIOHDFCxxTests tests ${configuration_tests})

  set(vtkIOHDFCxxTests-MPI_NUMPROCS 3)
  vtk_add_test_mpi(vtkIOHDFCxxTests-MPI mpi_test
    TestHDFConfigurationSource.cxx,NO_VALID,NO_OUTPUT
    TestHDFWriterDistributed.cxx,TESTING_DATA,NO_VALID
    TestHDFWriterHTGDistributed.cxx,TESTING_DATA,NO_VALID
    TestHDFReaderDistributed.cxx,TESTING_DATA,NO_VALID
    ${configuration_tests}
  )

  vtk_test_cxx_executable(vtkIOHDFCxxTests-MPI mpi_test
    ${shared_test_sources}
  )

  # Multi-Configuration tests can take more time
  foreach (configuration_test IN LISTS configuration_tests)
    string(REGEX REPLACE "\\.cxx.*$" "" test_name "${configuration_test}")
    if (NOT VTK_TEST_TIMEOUT_${test_name})
      set(VTK_TEST_TIMEOUT_${test_name} 500)
    endif ()
    set_tests_properties(
      VTK::IOHDFCxx-${test_name}
      VTK::IOHDFCxx-MPI-${test_name}
      PROPERTIES TIMEOUT ${VTK_TEST_TIMEOUT_${test_name}})
  endforeach ()

  if (NOT VTK_TEST_TIMEOUT_TestHDFWriterDistributed)
    set(VTK_TEST_TIMEOUT_TestHDFWriterDistributed 500)
  endif ()
  set_tests_properties(VTK::IOHDFCxx-MPI-TestHDFWriterDistributed
    PROPERTIES TIMEOUT ${VTK_TEST_TIMEOUT_TestHDFWriterDistributed})
endif()

vtk_test_cxx_executable(vtkIOHDFCxxTests tests ${shared_test_sources})
