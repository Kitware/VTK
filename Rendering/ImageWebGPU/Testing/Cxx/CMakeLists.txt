# These exercise what only the WebGPU mapper offers, so there is one backend to ask for.
vtk_add_test_cxx(vtkRenderingImageWebGPUCxxTests tests
  --vtk-factory-prefer RenderingBackend=WebGPU
  TestWebGPUImageResliceMapperAccuracy.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperCompositing.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperFallback.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperSelection.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperUpdates.cxx,NO_DATA,NO_VALID)

vtk_test_cxx_executable(vtkRenderingImageWebGPUCxxTests tests
  RENDERING_FACTORY
  )

# A draw call that fails validation is dropped, which the tests could mistake for an empty frame.
set_property(TEST
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperAccuracy
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperCompositing
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperFallback
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperSelection
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperUpdates
  APPEND PROPERTY FAIL_REGULAR_EXPRESSION "Validation error")
