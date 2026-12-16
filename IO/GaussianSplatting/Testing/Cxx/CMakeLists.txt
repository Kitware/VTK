vtk_add_test_cxx(vtkIOGaussianSplattingCxxTests tests
  TestSPZReader.cxx,NO_VALID,NO_SERDES
  TestSplatReader.cxx,NO_VALID,NO_SERDES)

vtk_test_cxx_executable(vtkIOGaussianSplattingCxxTests tests)
