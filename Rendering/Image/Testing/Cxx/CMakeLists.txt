if (NOT TARGET VTK::RenderingOpenGL2 AND NOT TARGET VTK::RenderingImageWebGPU)
  # There is nothing to render with.
  return ()
endif ()

set(cxx_tests
  TestCellPickerImage.cxx
  TestImageResliceMapperAlpha.cxx
  TestImageResliceMapperBackground.cxx
  TestImageResliceMapperBorder.cxx
  TestImageResliceMapperInterpolation.cxx
  TestImageResliceMapperOffAxis.cxx
  TestImageResliceMapperOrient3D.cxx
  TestImageResliceMapperOriented3D.cxx
  TestImageResliceMapperOrientedFlip.cxx
  TestImageResliceMapperSlab.cxx
  TestImageSliceMapperAlpha.cxx
  TestImageSliceMapperBackground.cxx
  TestImageSliceMapperBorder.cxx
  TestImageSliceMapperInterpolation.cxx
  TestImageSliceMapperLargeImage.cxx
  TestImageSliceMapperOrient2D.cxx
  TestImageSliceMapperOrient3D.cxx
  TestImageSliceMapperOriented3D.cxx
  TestImageSliceMapperSelection.cxx
  TestImageStack.cxx
  )

# The tests only talk to the mappers through their base classes, so each backend that is built
# runs the whole list. The backend is named because the order in which the libraries register
# their factories would otherwise pick it.
if (TARGET VTK::RenderingOpenGL2)
  set(vtk_test_prefix "OpenGL-")
  vtk_add_test_cxx(vtkRenderingImageCxxTests tests
    --vtk-factory-prefer RenderingBackend=OpenGL
    ${cxx_tests})
  unset(vtk_test_prefix)
endif ()

if (TARGET VTK::RenderingImageWebGPU)
  set(vtk_test_prefix "WebGPU-")
  vtk_add_test_cxx(vtkRenderingImageCxxTests tests
    --vtk-factory-prefer RenderingBackend=WebGPU
    ${cxx_tests})
  unset(vtk_test_prefix)
endif ()

vtk_test_cxx_executable(vtkRenderingImageCxxTests tests)
