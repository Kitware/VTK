vtk_add_test_cxx(vtkFiltersImagingCxxTests tests
  NO_DATA NO_VALID NO_OUTPUT
  TestExtractHistogram2D.cxx
  )

vtk_test_cxx_executable(vtkFiltersImagingCxxTests tests)
