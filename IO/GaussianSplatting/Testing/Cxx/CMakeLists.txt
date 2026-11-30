if (CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_vtk_test_cxx_wasm_enabled_in_browser ON)
endif ()

vtk_add_test_cxx(vtkIOGaussianSplattingCxxTests tests
  TestSPZReader.cxx,NO_VALID,NO_SERDES
  TestSplatReader.cxx,NO_VALID,NO_SERDES)

# Keep one rendering case per format/version. TestSPZReader checks all SH
# degrees; the OpenGL2 SH test checks their evaluated colors independently.
vtk_add_test_cxx(vtkIOGaussianSplattingCxxTests tests
  TestGaussianSplat,TestGaussianSplatReaders.cxx,NO_SERDES
  --file bicycle_small.splat)
vtk_add_test_cxx(vtkIOGaussianSplattingCxxTests tests
  TestGaussianSPZDegree3,TestGaussianSplatReaders.cxx,NO_SERDES
  --file hornedlizard_small_d3.spz)
vtk_add_test_cxx(vtkIOGaussianSplattingCxxTests tests
  TestGaussianSPZVersion3,TestGaussianSplatReaders.cxx,NO_SERDES
  --file bonsai.spz)

# GPU sorting uses geometry shaders, which are unavailable on OpenGL ES/WebGL2.
# Reuse the CPU-instancing baselines to compare the two rendering paths.
if (NOT VTK_OPENGL_USE_GLES)
  vtk_add_test_cxx(vtkIOGaussianSplattingCxxTests tests
    TestGaussianSplatGPUSorting,TestGaussianSplatReaders.cxx,NO_VALID,NO_SERDES
    --file bicycle_small.splat --gpu-sorting
    -V "DATA{../Data/Baseline/TestGaussianSplat.png}")
  vtk_add_test_cxx(vtkIOGaussianSplattingCxxTests tests
    TestGaussianSPZVersion3GPUSorting,TestGaussianSplatReaders.cxx,NO_VALID,NO_SERDES
    --file bonsai.spz --gpu-sorting
    -V "DATA{../Data/Baseline/TestGaussianSPZVersion3.png}")
endif ()

vtk_test_cxx_executable(vtkIOGaussianSplattingCxxTests tests)
