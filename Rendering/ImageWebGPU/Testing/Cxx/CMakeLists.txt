# The accuracy cases and the compositing checks are split in groups that run as tests of their
# own, so that each stays well within the time a test is given on a software implementation of
# the device.
set(TestWebGPUImageResliceMapperAccuracyColors_ARGS --group colors)
set(TestWebGPUImageResliceMapperCompositingPasses_ARGS --group passes)
set(TestWebGPUImageResliceMapperCompositingLifetimes_ARGS --group lifetimes)

# These exercise what only the WebGPU mapper offers, so there is one backend to ask for.
vtk_add_test_cxx(vtkRenderingImageWebGPUCxxTests tests
  --vtk-factory-prefer RenderingBackend=WebGPU
  TestWebGPUImageResliceMapperAccuracy.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperAccuracyColors,TestWebGPUImageResliceMapperAccuracy.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperCompositing.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperCompositingPasses,TestWebGPUImageResliceMapperCompositing.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperCompositingLifetimes,TestWebGPUImageResliceMapperCompositing.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperFallback.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperSelection.cxx,NO_DATA,NO_VALID
  TestWebGPUImageResliceMapperUpdates.cxx,NO_DATA,NO_VALID)
# The groups of a test share its source, which the test driver needs once.
list(REMOVE_DUPLICATES tests)

vtk_test_cxx_executable(vtkRenderingImageWebGPUCxxTests tests
  RENDERING_FACTORY
  )

# A draw call that fails validation is dropped, which the tests could mistake for an empty frame.
set_property(TEST
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperAccuracy
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperAccuracyColors
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperCompositing
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperCompositingPasses
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperCompositingLifetimes
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperFallback
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperSelection
  VTK::RenderingImageWebGPUCxx-TestWebGPUImageResliceMapperUpdates
  APPEND PROPERTY FAIL_REGULAR_EXPRESSION "Validation error")
